#include "gtest_qt.h"
#include "components/documentinput.h"
#include <array>

namespace {
using namespace DocumentInput;

const EntryRef original{7, 10};

DiskStamp stamp(qint64 milliseconds = 1700000000000LL) {
    return {true, QDateTime::fromMSecsSinceEpoch(milliseconds), 42};
}

MirrorSnapshot mirror(EntryRef entry, quint64 revision, const DiskStamp &disk) {
    return {entry, revision, MirrorMetadata{disk.modified.toMSecsSinceEpoch(), disk.size}};
}

SaveOutput saved(EntryRef entry, const QString &path, const DiskStamp &disk) {
    SaveOutput output;
    output.input.entry = entry;
    output.input.path = path;
    output.input.contentRevision = 1;
    output.input.stamp = stamp();
    output.destination = path;
    output.result = SaveJob::Result::Saved;
    output.replacingSource = true;
    output.receipt = {path, disk.modified, disk.size};
    return output;
}
} // namespace

TEST(TestDocumentInput, deferredAttributesBindToDiskAndDoNotAuthorizeLaterRevisions) {
    const QString path = QStringLiteral("/images/a.png");
    const MirrorSnapshot deferred{original, 1, std::nullopt};
    const auto disk = stamp();
    EXPECT_FALSE(mirrorMatchesStamp(deferred, disk));
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.capture(deferred, disk));
    EXPECT_EQ(binding.state(), BindingState::Bound);
    EXPECT_TRUE(binding.observe(mirror(original, 1, disk), disk));
    EXPECT_FALSE(binding.observe(mirror(original, 2, disk), disk));

    SourceBinding successor(original, path);
    ASSERT_TRUE(successor.acceptSave(saved(original, path, disk), ExecutionPhase::Queued, deferred, disk));
    EXPECT_EQ(successor.state(), BindingState::AwaitingOwnSave);
    ASSERT_TRUE(successor.observe(mirror(original, 2, disk), disk));
    EXPECT_EQ(successor.state(), BindingState::Bound);
}

TEST(TestDocumentInput, ordinaryInputCanCatchUpOnlyUntilItsExactStamp) {
    const QString path = QStringLiteral("/images/a.png");
    SourceBinding binding(original, path);
    const auto captured = stamp(1700000002000LL);
    ASSERT_TRUE(binding.capture(mirror(original, 1, stamp()), captured));
    EXPECT_EQ(binding.state(), BindingState::CatchingUp);

    ASSERT_TRUE(binding.observe(mirror(original, 2, stamp(1700000001000LL)), captured));
    EXPECT_EQ(binding.state(), BindingState::CatchingUp);
    ASSERT_TRUE(binding.observe(mirror(original, 3, captured), captured));
    EXPECT_EQ(binding.state(), BindingState::Bound);
    EXPECT_EQ(binding.contentRevision(), 3U);

    EXPECT_FALSE(binding.observe(mirror(original, 4, captured), captured));
    EXPECT_EQ(binding.state(), BindingState::Retired);
    EXPECT_FALSE(binding.observe(mirror(original, 3, captured), captured));
}

TEST(TestDocumentInput, anUnownedReplacementCannotBorrowTheCapturedStamp) {
    const QString path = QStringLiteral("/images/a.png");
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.capture(mirror(original, 1, stamp()), stamp()));
    EXPECT_FALSE(binding.observe(mirror({7, 21}, 1, stamp()), stamp()));
    EXPECT_EQ(binding.state(), BindingState::Retired);
}

TEST(TestDocumentInput, aSaveCanHandOffOnlyWhileItsSuccessorIsQueued) {
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    const auto output = saved(original, path, committed);
    for(const auto phase : {ExecutionPhase::Running, ExecutionPhase::Delivering, ExecutionPhase::Finished}) {
        SCOPED_TRACE(static_cast<int>(phase));
        SourceBinding binding(original, path);
        EXPECT_FALSE(binding.acceptSave(output, phase, mirror(original, 2, committed), committed));
        EXPECT_FALSE(binding.receipt().has_value());
    }
    SourceBinding queued(original, path);
    ASSERT_TRUE(queued.acceptSave(output, ExecutionPhase::Queued, mirror(original, 2, committed), committed));
    EXPECT_EQ(queued.entry(), original);
    EXPECT_EQ(queued.state(), BindingState::Bound);
    EXPECT_EQ(queued.contentRevision(), 2U);
}

TEST(TestDocumentInput, saveAsFailureConflictAndAnotherSourceCannotAuthorizeAReplacement) {
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    std::array<SaveOutput, 8> invalid;
    invalid.fill(saved(original, path, committed));
    invalid[0].replacingSource = false;
    invalid[0].destination = QStringLiteral("/images/export.png");
    invalid[0].receipt.path = invalid[0].destination;
    invalid[1].result = SaveJob::Result::Failed;
    invalid[2].result = SaveJob::Result::SourceChanged;
    invalid[3].input.entry = {7, 99};
    invalid[4].input.entry = {8, 10};
    invalid[5].input.path = QStringLiteral("/images/other.png");
    invalid[6].receipt.size = -1;
    invalid[7].receipt.modified = {};
    for(size_t index = 0; index < invalid.size(); ++index) {
        SCOPED_TRACE(index);
        SourceBinding binding(original, path);
        // the same row catching up to the committed stamp: only a valid own
        // save could make that observation acceptable
        EXPECT_FALSE(
            binding.acceptSave(invalid[index], ExecutionPhase::Queued, mirror(original, 2, committed), committed));
        EXPECT_EQ(binding.entry(), original);
        EXPECT_FALSE(binding.receipt().has_value());
    }
}

TEST(TestDocumentInput, aNewRowWithTheSavedStampIsNeverTheOwnSave) {
    // The engine keeps a row's ID across an in-place replace on both platforms
    // (the Windows REMOVED + rename pair included), so a different row bearing
    // the committed stamp is someone else's file, whether it arrives before the
    // save's own catch-up or after it.
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    for(const bool caughtUp : {false, true}) {
        SCOPED_TRACE(caughtUp);
        SourceBinding binding(original, path);
        ASSERT_TRUE(binding.acceptSave(saved(original, path, committed), ExecutionPhase::Queued,
                                       mirror(original, 1, stamp()), committed));
        EXPECT_EQ(binding.state(), BindingState::AwaitingOwnSave);
        if(caughtUp) {
            ASSERT_TRUE(binding.observe(mirror(original, 2, committed), committed));
            EXPECT_EQ(binding.state(), BindingState::Bound);
        }
        EXPECT_FALSE(binding.observe(mirror({7, 21}, 2, committed), committed));
        EXPECT_EQ(binding.state(), BindingState::Retired);
        EXPECT_EQ(binding.entry(), original);
        EXPECT_FALSE(binding.accepts({7, 21}));
    }
}

TEST(TestDocumentInput, anObservedDiskChangePermanentlyRetiresTheSavedInput) {
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.acceptSave(saved(original, path, committed), ExecutionPhase::Queued,
                                   mirror(original, 1, stamp()), committed));
    EXPECT_FALSE(binding.observe(mirror(original, 2, stamp()), stamp(1700000003000LL)));
    EXPECT_EQ(binding.state(), BindingState::Retired);
    EXPECT_FALSE(binding.observe(mirror(original, 3, committed), committed));
    EXPECT_EQ(binding.state(), BindingState::Retired);
}

TEST(TestDocumentInput, aContextCannotRewriteAnAlreadyCapturedRequestsInput) {
    const QString path = QStringLiteral("/images/a.png");
    const auto first = stamp(1700000002000LL);
    OperationContext context(original, path);
    context.applySave(saved(original, path, first), mirror(original, 2, first), first);
    ASSERT_EQ(context.source.state(), BindingState::Bound);
    SourceBinding running = context.source;
    const auto captured = running.version();

    const auto second = stamp(1700000004000LL);
    context.applySave(saved(original, path, second), mirror(original, 3, second), second);
    EXPECT_EQ(context.source.stamp(), second);
    EXPECT_EQ(context.source.contentRevision(), 3U);
    EXPECT_EQ(captured.stamp, first);
    EXPECT_EQ(captured.contentRevision, 2U);
    EXPECT_EQ(running.stamp(), captured.stamp);
    EXPECT_EQ(running.contentRevision(), captured.contentRevision);
    ASSERT_TRUE(running.receipt());
    EXPECT_EQ(running.receipt()->modified, first.modified);
}

TEST(TestDocumentInput, aReplacingSaveCanUseAnEquivalentDestinationSpelling) {
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    auto output = saved(original, path, committed);
    // The saver has already established replacingSource with QFileInfo; this
    // pure transition must not substitute string equality for that observation.
    output.destination = QStringLiteral("/images/./a.png");
    output.receipt.path = output.destination;
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.acceptSave(output, ExecutionPhase::Queued, mirror(original, 2, committed), committed));
    EXPECT_EQ(binding.state(), BindingState::Bound);
    ASSERT_TRUE(binding.receipt());
}

TEST(TestDocumentInput, aBindingRecognizesOnlyItsOwnRow) {
    const QString path = QStringLiteral("/images/a.png");
    const auto first = stamp(1700000002000LL);
    OperationContext context(original, path);
    context.applySave(saved(original, path, first), mirror(original, 2, first), first);
    const auto second = stamp(1700000004000LL);
    context.applySave(saved(original, path, second), mirror(original, 3, second), second);
    EXPECT_TRUE(context.source.accepts(original));
    EXPECT_FALSE(context.source.accepts({7, 99}));
    EXPECT_FALSE(context.source.accepts({8, 10}));
    EXPECT_FALSE(context.source.accepts({7, 0}));
    EXPECT_FALSE(context.source.observe(mirror({7, 99}, 1, second), second));
    EXPECT_FALSE(context.source.accepts(original));
    EXPECT_TRUE(context.source.recognizes(original));
}

TEST(TestDocumentInput, retiringAnInputDoesNotEraseItsOperationsRowLineage) {
    const QString path = QStringLiteral("/images/a.png");
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.capture(mirror(original, 1, stamp()), stamp()));
    EXPECT_FALSE(binding.observe(mirror(original, 2, stamp(1700000002000LL)), stamp(1700000002000LL)));
    EXPECT_EQ(binding.state(), BindingState::Retired);
    EXPECT_FALSE(binding.accepts(original));
    EXPECT_TRUE(binding.recognizes(original));
    EXPECT_FALSE(binding.recognizes({7, 99}));
    EXPECT_FALSE(binding.recognizes({8, 10}));
}

TEST(TestDocumentInput, aNewSuccessfulSaveCreatesANewVersionWithoutRevivingRetiredRequests) {
    const QString path = QStringLiteral("/images/a.png");
    const auto first = stamp(1700000002000LL);
    OperationContext context(original, path);
    context.applySave(saved(original, path, first), mirror(original, 2, first), first);
    SourceBinding running = context.source;
    const auto external = stamp(1700000003000LL);
    EXPECT_FALSE(context.source.observe(mirror(original, 3, external), external));
    EXPECT_FALSE(running.observe(mirror(original, 3, external), external));
    ASSERT_EQ(running.state(), BindingState::Retired);

    const auto second = stamp(1700000004000LL);
    const auto output = saved(original, path, second);
    context.applySave(output, mirror(original, 4, second), second);
    EXPECT_EQ(context.source.state(), BindingState::Bound);
    EXPECT_EQ(context.source.contentRevision(), 4U);
    EXPECT_TRUE(context.source.accepts(original));
    EXPECT_EQ(running.state(), BindingState::Retired);
    EXPECT_FALSE(running.observe(mirror(original, 4, second), second));
    EXPECT_FALSE(running.acceptSave(output, ExecutionPhase::Queued, mirror(original, 4, second), second));
}
