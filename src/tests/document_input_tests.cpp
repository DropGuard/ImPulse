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
    return {entry, revision, disk.modified.toMSecsSinceEpoch(), disk.size};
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
    output.receipt = {path, disk.modified, disk.size, QByteArray(32, 's')};
    return output;
}
} // namespace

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
        EXPECT_FALSE(binding.acceptSave(output, phase, mirror({7, 21}, 1, committed), committed));
        EXPECT_EQ(binding.entry(), original);
        EXPECT_FALSE(binding.receipt().has_value());
    }
    SourceBinding queued(original, path);
    ASSERT_TRUE(queued.acceptSave(output, ExecutionPhase::Queued, mirror({7, 21}, 1, committed), committed));
    EXPECT_EQ(queued.entry(), (EntryRef{7, 21}));
    EXPECT_EQ(queued.state(), BindingState::Bound);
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
    invalid[6].receipt.digest.clear();
    invalid[7].receipt.modified = {};
    for(size_t index = 0; index < invalid.size(); ++index) {
        SCOPED_TRACE(index);
        SourceBinding binding(original, path);
        EXPECT_FALSE(
            binding.acceptSave(invalid[index], ExecutionPhase::Queued, mirror({7, 21}, 1, committed), committed));
        EXPECT_EQ(binding.entry(), original);
        EXPECT_FALSE(binding.receipt().has_value());
    }
}

TEST(TestDocumentInput, theOriginalRowsExactSavedStampAlsoClosesTheHandoff) {
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.acceptSave(saved(original, path, committed), ExecutionPhase::Queued,
                                   mirror(original, 2, committed), committed));
    EXPECT_EQ(binding.state(), BindingState::Bound);
    EXPECT_FALSE(binding.observe(mirror({7, 21}, 1, committed), committed));
    EXPECT_EQ(binding.state(), BindingState::Retired);
}

TEST(TestDocumentInput, aLateReplacementRequiresANewWorkerVerification) {
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.acceptSave(saved(original, path, committed), ExecutionPhase::Queued,
                                   mirror(original, 1, stamp()), committed));
    EXPECT_EQ(binding.state(), BindingState::AwaitingOwnSave);
    const auto submitted = binding.verificationGeneration();
    const auto input = binding.version();
    ASSERT_TRUE(binding.observe(mirror({7, 21}, 1, committed), committed));
    EXPECT_GT(binding.verificationGeneration(), submitted);
    EXPECT_EQ(binding.state(), BindingState::Bound);
    EXPECT_EQ(input.entry, original);
    EXPECT_EQ(binding.version().entry, (EntryRef{7, 21}));
    ASSERT_TRUE(binding.receipt());
    EXPECT_EQ(binding.receipt()->digest, QByteArray(32, 's'));
}

TEST(TestDocumentInput, anObservedDiskChangePermanentlyRetiresTheSavedInput) {
    const QString path = QStringLiteral("/images/a.png");
    const auto committed = stamp(1700000002000LL);
    SourceBinding binding(original, path);
    ASSERT_TRUE(binding.acceptSave(saved(original, path, committed), ExecutionPhase::Queued,
                                   mirror(original, 1, stamp()), committed));
    EXPECT_FALSE(binding.observe(mirror(original, 2, stamp()), stamp(1700000003000LL)));
    EXPECT_EQ(binding.state(), BindingState::Retired);
    EXPECT_FALSE(binding.observe(mirror({7, 21}, 1, committed), committed));
    EXPECT_EQ(binding.state(), BindingState::Retired);
}

TEST(TestDocumentInput, aContextCannotRewriteAnAlreadyCapturedRequestsInput) {
    const QString path = QStringLiteral("/images/a.png");
    const auto first = stamp(1700000002000LL);
    OperationContext context(original, path);
    context.applySave(saved(original, path, first), mirror({7, 21}, 1, first), first);
    ASSERT_EQ(context.source.entry(), (EntryRef{7, 21}));
    SourceBinding running = context.source;
    const auto captured = running.version();
    const auto submitted = running.verificationGeneration();

    const auto second = stamp(1700000004000LL);
    context.applySave(saved({7, 21}, path, second), mirror({7, 42}, 1, second), second);
    EXPECT_EQ(context.source.entry(), (EntryRef{7, 42}));
    EXPECT_EQ(captured.entry, (EntryRef{7, 21}));
    EXPECT_EQ(captured.stamp, first);
    EXPECT_EQ(running.entry(), captured.entry);
    EXPECT_EQ(running.stamp(), captured.stamp);
    EXPECT_EQ(running.verificationGeneration(), submitted);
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
    ASSERT_TRUE(binding.acceptSave(output, ExecutionPhase::Queued, mirror({7, 21}, 1, committed), committed));
    EXPECT_EQ(binding.entry(), (EntryRef{7, 21}));
}

TEST(TestDocumentInput, aLaterSaveRecognizesOnlyItsCausalPredecessors) {
    const QString path = QStringLiteral("/images/a.png");
    const auto first = stamp(1700000002000LL);
    OperationContext context(original, path);
    context.applySave(saved(original, path, first), mirror({7, 21}, 1, first), first);
    const auto second = stamp(1700000004000LL);
    context.applySave(saved({7, 21}, path, second), mirror({7, 42}, 1, second), second);
    ASSERT_EQ(context.source.entry(), (EntryRef{7, 42}));
    EXPECT_TRUE(context.source.accepts(original));
    EXPECT_TRUE(context.source.accepts({7, 21}));
    EXPECT_TRUE(context.source.accepts({7, 42}));
    EXPECT_FALSE(context.source.accepts({7, 99}));
    EXPECT_FALSE(context.source.accepts({8, 21}));
    EXPECT_FALSE(context.source.observe(mirror({7, 99}, 1, second), second));
    EXPECT_FALSE(context.source.accepts(original));
    EXPECT_FALSE(context.source.accepts({7, 21}));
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
    context.applySave(saved(original, path, first), mirror({7, 21}, 1, first), first);
    SourceBinding running = context.source;
    const auto external = stamp(1700000003000LL);
    EXPECT_FALSE(context.source.observe(mirror({7, 21}, 2, external), external));
    EXPECT_FALSE(running.observe(mirror({7, 21}, 2, external), external));
    ASSERT_EQ(running.state(), BindingState::Retired);

    const auto second = stamp(1700000004000LL);
    const auto output = saved({7, 21}, path, second);
    context.applySave(output, mirror({7, 42}, 1, second), second);
    EXPECT_EQ(context.source.state(), BindingState::Bound);
    EXPECT_EQ(context.source.entry(), (EntryRef{7, 42}));
    EXPECT_TRUE(context.source.accepts(original));
    EXPECT_EQ(running.state(), BindingState::Retired);
    EXPECT_FALSE(running.observe(mirror({7, 42}, 1, second), second));
    EXPECT_FALSE(running.acceptSave(output, ExecutionPhase::Queued, mirror({7, 42}, 1, second), second));
}
