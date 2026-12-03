// Core's file operations: copy, move, rename, permanent delete and trash, and
// the scripted dialogs they run through. Split out of core_nav_tests.cpp, where
// 21 of these tests sat among navigation, editing and slideshow — and split
// again when the delivery/convergence/reload tests drifted back in: those are
// core_delivery_tests.cpp, and the disclaimer below is true again.
//
// The boundary is what a test needs: these drive Core with a FakeInteractions
// answering the overwrite and confirm questions, and read the filesystem back.
// None of them reads an engine listing.
#include <QtTest/qtestcase.h>
#include "gtest_qt.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QThread>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <utility>

#include "components/directorymanager/enginebridge.h"
#include "components/workerpool/workerpool.h"
#include "core.h"
#include "core_test_helpers.h"
#include "headless_core_fixture.h"
#include "settings.h"
#include "engine_stack_fixture.h"
#include "testhelpers.h"
#include "utils/fileoperations.h"

namespace {
struct FileOpsGateState {
    std::atomic_bool started{false};
    std::atomic_bool released{false};
    std::atomic_bool finishedAfterRelease{false};
};

// A separate owner holds the only worker without interfering with FileOps'
// cancellation. The deadline also bounds teardown when an assertion fails.
class FileOpsGateJob final : public PoolJob {
  public:
    explicit FileOpsGateJob(std::shared_ptr<FileOpsGateState> state) : m_state(std::move(state)) {
    }

    void run() override {
        m_state->started.store(true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while(!m_state->released.load() && std::chrono::steady_clock::now() < deadline)
            QThread::msleep(1);
        m_state->finishedAfterRelease.store(m_state->released.load());
    }

  private:
    std::shared_ptr<FileOpsGateState> m_state;
};

class FileOpsPoolGate {
  public:
    explicit FileOpsPoolGate(WorkerPool &pool) : state(std::make_shared<FileOpsGateState>()), m_pool(pool) {
        m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FileOpsGateJob>(state));
    }

    ~FileOpsPoolGate() {
        state->released.store(true);
        m_pool.waitForOwner(PoolOwner::Maintenance);
    }

    std::shared_ptr<FileOpsGateState> state;

  private:
    WorkerPool &m_pool;
};

class RemovalView : public coretest::RecordingView {
  public:
    QList<bool> updateChanges;
    std::function<void()> onUpdatesDisabled;

    void setUpdatesEnabled(bool enabled) override {
        updateChanges << enabled;
        if(!enabled && onUpdatesDisabled)
            onUpdatesDisabled();
    }
};
} // namespace

class TestCoreFileOps : public ::testing::Test, protected EngineStackFixture, protected HeadlessCore {
  protected:
    TestCoreFileOps() : EngineStackFixture("core-fileops") {
    }

    // The tree the operations run against: one folder of images, addressed the
    // way these tests read it. Named here rather than inherited because this
    // suite does not share core_nav's fixture any more.
    QString m_base, m_alpha;

    static void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }

    static void writeAnimation(const QString &path) {
        const QByteArray gif =
            QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                   "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                   "QEAA7");
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(gif), gif.size());
    }

    QString uniqueDir(const QString &tag) {
        const QString dir =
            QDir(m_home.path()).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("ops");
        m_alpha = QDir(m_base).filePath("alpha");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        writeImage(QDir(m_alpha).filePath("a.png"));
    }
};

TEST_F(TestCoreFileOps, quickCopyLandsInTheConfiguredFolder) {
    QString dest = QDir(m_home.path()).filePath("quickcopy-dest");
    settings->setQuickCopyDirectory(dest);
    EXPECT_TRUE(QDir().mkpath(dest));

    QString img = QDir(m_base).filePath("qc.png");
    writeImage(img);
    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRY_EQ_TIMEOUT(core().currentFilePath(), img, 10000);

    actionManager->invokeAction(QStringLiteral("quickCopy"));
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_TRUE(QFileInfo::exists(QDir(dest).filePath("qc.png")));

    // second press: the same-name file is skipped, still exactly one copy
    actionManager->invokeAction(QStringLiteral("quickCopy"));
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_EQ(QDir(dest).entryList(QDir::Files).size(), 1);
}

TEST_F(TestCoreFileOps, moveCurrentFileRelandsOnDiskAndCopyKeepsTheOriginal) {
    const QString src = uniqueDir("mvsrc");
    const QString copyDst = uniqueDir("mvcopydst");
    const QString moveDst = uniqueDir("mvmovedst");
    const QString file = src + QStringLiteral("/moving.png");
    writeImage(file);

    EXPECT_TRUE(core().loadPath(file));
    EXPECT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    core().fileOps().copyCurrentFile(copyDst);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_TRUE(QFileInfo::exists(copyDst + QStringLiteral("/moving.png")))
        << "copy did not produce the file at the destination";
    EXPECT_TRUE(QFileInfo::exists(file)) << "copy consumed the original";

    // Separate destinations keep the move free of collisions; replacement
    // decisions are covered by the scripted tests below.
    core().fileOps().moveCurrentFile(moveDst);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_TRY_TRUE_TIMEOUT(!QFileInfo::exists(file), 10000) << "move left the original behind";
    EXPECT_TRUE(QFileInfo::exists(moveDst + QStringLiteral("/moving.png")));
    EXPECT_EQ(m_ui.replaceCalls, 0); // no collision on this path
    EXPECT_EQ(m_ui.confirmCalls, 0);
}

TEST_F(TestCoreFileOps, declinedCollisionLeavesBothFilesWhereTheyWere) {
    const QString src = uniqueDir("colsrc");
    const QString dst = uniqueDir("coldst");
    const QString file = src + QStringLiteral("/same.png");
    const QString clash = dst + QStringLiteral("/same.png");
    writeImage(file);
    writeImage(clash);
    const QByteArray clashBytes = coretest::contentOf(clash);

    m_ui.replaceAnswers << DialogResult{false, false, false} << DialogResult{false, false, false};
    ASSERT_TRUE(core().loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const int imagesBefore = m_view.showImageCalls;
    const int closesBefore = m_view.closeImageCalls;
    const int successesBefore = m_overlays.successCalls;

    core().fileOps().moveCurrentFile(dst);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1);
    EXPECT_EQ(m_ui.confirmCalls, 0);
    EXPECT_TRUE(QFileInfo::exists(file)) << "a declined overwrite still moved the file";
    EXPECT_TRUE(QFileInfo::exists(clash));
    EXPECT_EQ(core().currentFilePath(), file);
    EXPECT_EQ(m_view.closeImageCalls, closesBefore + 1);
    EXPECT_GT(m_view.showImageCalls, imagesBefore) << "the skipped move left the current image closed";
    EXPECT_EQ(m_view.lastImageSize, QSize(8, 8));
    EXPECT_EQ(m_overlays.successCalls, successesBefore) << "the skipped move was reported as successful";

    core().fileOps().copyCurrentFile(dst);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_EQ(m_ui.replaceCalls, 2);
    EXPECT_EQ(m_ui.confirmCalls, 0);
    // the destination kept its own bytes: the declined copy never wrote
    EXPECT_EQ(coretest::contentOf(clash), clashBytes);
    EXPECT_TRUE(QFileInfo::exists(file));
    EXPECT_EQ(m_overlays.successCalls, successesBefore) << "the skipped copy was reported as successful";
}

TEST_F(TestCoreFileOps, movingCurrentFileToItsOwnDirectoryRestoresTheImageWithoutSuccess) {
    const QString file = QDir(m_alpha).filePath("a.png");
    const QByteArray originalBytes = coretest::contentOf(file);
    ASSERT_TRUE(core().loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const int imagesBefore = m_view.showImageCalls;
    const int closesBefore = m_view.closeImageCalls;
    const int successesBefore = m_overlays.successCalls;

    core().fileOps().moveCurrentFile(m_alpha);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    EXPECT_EQ(core().currentFilePath(), file);
    ASSERT_TRUE(QFileInfo::exists(file));
    EXPECT_EQ(coretest::contentOf(file), originalBytes);
    EXPECT_EQ(m_ui.replaceCalls, 0);
    EXPECT_EQ(m_ui.confirmCalls, 0);
    EXPECT_EQ(m_view.closeImageCalls, closesBefore + 1);
    EXPECT_GT(m_view.showImageCalls, imagesBefore) << "the no-op move left the current image closed";
    EXPECT_EQ(m_view.lastImageSize, QSize(8, 8));
    EXPECT_EQ(m_overlays.successCalls, successesBefore) << "the no-op move was reported as successful";
}

TEST_F(TestCoreFileOps, interactiveCopyPlacesFileWithoutDialogs) {
    const QString src = makeTxt(m_base, "f1.txt", "one");
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));

    core().fileOps().interactiveCopy({src}, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 0); // no collision, nothing to ask
    EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath("f1.txt")), QByteArray("one"));
    EXPECT_TRUE(QFileInfo::exists(src)); // a copy leaves the source alone
}

// A directory holding a symlink to a directory must not be followed. Qt's
// QFileInfo::isDir() answers true for a link that points at one, so the
// recursive copy treated it as a real subdirectory and copied the target's
// contents — and a link back up the tree would recurse without end.
TEST_F(TestCoreFileOps, interactiveCopyDoesNotFollowDirectorySymlinks) {

    const QString srcDir = QDir(m_base).filePath("srcdir");
    const QString realDir = QDir(srcDir).filePath("real");
    EXPECT_TRUE(QDir().mkpath(realDir));
    makeTxt(realDir, "inside.txt", "inner");
    // a link to a sibling directory, and one pointing back at the parent.
    // REAL symlinks via FileOperations::createSymlink: QFile::link writes a
    // .lnk shortcut on Windows, which would test the copy against shortcut
    // files. Where the host grants no link privilege, skip loudly - the same
    // discipline as the unreadable-fixture skips.
    if(!FileOperations::createSymlink(realDir, QDir(srcDir).filePath("linkdir")) ||
       !FileOperations::createSymlink(srcDir, QDir(realDir).filePath("up")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;

    const QString destDir = QDir(m_base).filePath("linkdst");
    EXPECT_TRUE(QDir().mkpath(destDir));

    core().fileOps().interactiveCopy({srcDir}, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    // the real directory and its file arrive; the links arrive as links (or
    // are skipped), and nothing recurses through them
    EXPECT_TRUE(QFileInfo::exists(QDir(destDir).filePath("srcdir/real/inside.txt")));
    // the link arrived as a link: if the copy had followed it, the destination
    // would hold a real directory with the target's contents inside
    const QFileInfo copiedLink(QDir(destDir).filePath("srcdir/linkdir"));
    EXPECT_TRUE(copiedLink.isSymLink()) << "the copy followed a directory symlink";
    EXPECT_EQ(copiedLink.symLinkTarget(), realDir);
    // and the upward link did not recurse the copy into itself
    EXPECT_TRUE(QFileInfo(QDir(destDir).filePath("srcdir/real/up")).isSymLink());
}

TEST_F(TestCoreFileOps, interactiveCopyOverwritesWhenScriptedYes) {
    const QString src = makeTxt(m_base, "f1.txt", "new");
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    makeTxt(destDir, "f1.txt", "old");
    m_ui.replaceAnswers << DialogResult{true, false, false};

    core().fileOps().interactiveCopy({src}, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1);
    EXPECT_EQ(m_ui.replaceArgs.at(0).first, src); // asked about THIS file
    EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath("f1.txt")), QByteArray("new"));
}

TEST_F(TestCoreFileOps, interactiveCopyYesToAllSticksAcrossTheBatch) {
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    QList<QString> sources;
    for(const char *n : {"f1", "f2", "f3"}) {
        sources << makeTxt(m_base, QString(n) + ".txt", n);
        makeTxt(destDir, QString(n) + ".txt", "old");
    }
    m_ui.replaceAnswers << DialogResult{true, true, false}; // one answer, whole batch

    core().fileOps().interactiveCopy(sources, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1); // the sticky answer suppresses the rest
    for(const char *n : {"f1", "f2", "f3"})
        EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray(n));
}

TEST_F(TestCoreFileOps, interactiveCopyNoToAllSkipsTheRestWithoutAsking) {
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    QList<QString> sources;
    for(const char *n : {"f1", "f2", "f3"}) {
        sources << makeTxt(m_base, QString(n) + ".txt", "new");
        makeTxt(destDir, QString(n) + ".txt", "old");
    }
    m_ui.replaceAnswers << DialogResult{false, true, false}; // no + apply to all

    core().fileOps().interactiveCopy(sources, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1); // asked once for the first collision only
    for(const char *n : {"f1", "f2", "f3"})
        EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray("old"));
}

TEST_F(TestCoreFileOps, interactiveCopyPlainYesAsksAgainForEachCollision) {
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    QList<QString> sources;
    for(const char *n : {"f1", "f2", "f3"}) {
        sources << makeTxt(m_base, QString(n) + ".txt", n);
        makeTxt(destDir, QString(n) + ".txt", "old");
    }
    for(int i = 0; i < 3; ++i)
        m_ui.replaceAnswers << DialogResult{true, false, false}; // plain yes, no all

    core().fileOps().interactiveCopy(sources, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 3); // the yes resets: one question per file
    for(const char *n : {"f1", "f2", "f3"})
        EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray(n));
}

TEST_F(TestCoreFileOps, interactiveCopyCancelStopsTheBatch) {
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    QList<QString> sources;
    for(const char *n : {"f1", "f2", "f3"}) {
        sources << makeTxt(m_base, QString(n) + ".txt", n);
        makeTxt(destDir, QString(n) + ".txt", "old");
    }
    m_ui.replaceAnswers << DialogResult{false, false, true}; // cancel

    core().fileOps().interactiveCopy(sources, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1); // the batch unwound at the first collision
    for(const char *n : {"f1", "f2", "f3"})
        EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray("old"));
}

TEST_F(TestCoreFileOps, interactiveCopyOverwritesADirectoryCollisionWhenScriptedYes) {
    const QString srcDir = QDir(m_base).filePath("sdir");
    EXPECT_TRUE(QDir().mkpath(srcDir));
    makeTxt(srcDir, "inner.txt", "inner");
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    makeTxt(destDir, "sdir", "old file");                    // a FILE where the directory lands
    m_ui.replaceAnswers << DialogResult{true, false, false}; // DIR_TO_FILE: yes

    core().fileOps().interactiveCopy({srcDir}, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1);
    EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath("sdir/inner.txt")), QByteArray("inner"));
}

TEST_F(TestCoreFileOps, interactiveCopyDeclinedDirectoryOverwriteKeepsTheFile) {
    const QString srcDir = QDir(m_base).filePath("sdir");
    EXPECT_TRUE(QDir().mkpath(srcDir));
    makeTxt(srcDir, "inner.txt", "inner");
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    makeTxt(destDir, "sdir", "old file");
    m_ui.replaceAnswers << DialogResult{false, false, false}; // no

    core().fileOps().interactiveCopy({srcDir}, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1);
    EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath("sdir")), QByteArray("old file")); // intact
    EXPECT_TRUE(!QFileInfo::exists(QDir(destDir).filePath("sdir/inner.txt")));
}

// The same guard on the move side: a directory holding a symlink to another
// directory must move the link, not walk into the target.
TEST_F(TestCoreFileOps, interactiveMoveDoesNotFollowDirectorySymlinks) {

    const QString srcDir = QDir(m_base).filePath("mvsrcdir");
    const QString realDir = QDir(srcDir).filePath("real");
    EXPECT_TRUE(QDir().mkpath(realDir));
    makeTxt(realDir, "inside.txt", "inner");
    if(!FileOperations::createSymlink(realDir, QDir(srcDir).filePath("linkdir")) ||
       !FileOperations::createSymlink(srcDir, QDir(realDir).filePath("up")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;

    const QString destDir = QDir(m_base).filePath("mvdst");
    EXPECT_TRUE(QDir().mkpath(destDir));

    core().fileOps().interactiveMove({srcDir}, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_TRUE(QFileInfo::exists(QDir(destDir).filePath("mvsrcdir/real/inside.txt")));
    // The links moved as links, so nothing recursed. The source directory
    // itself survives with no regular contents — removeDir refuses a
    // non-empty directory, and a directory of links is still non-empty.
    const QStringList left = QDir(srcDir).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
    EXPECT_TRUE(left.isEmpty()) << "the move left behind: " << left.join(", ").toStdString();
}

TEST_F(TestCoreFileOps, interactiveMoveOverwritesADirectoryCollisionWhenScriptedYes) {
    const QString srcDir = QDir(m_base).filePath("sdir");
    EXPECT_TRUE(QDir().mkpath(srcDir));
    makeTxt(srcDir, "inner.txt", "inner");
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    makeTxt(destDir, "sdir", "old file");
    m_ui.replaceAnswers << DialogResult{true, false, false}; // DIR_TO_FILE: yes

    core().fileOps().interactiveMove({srcDir}, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1);
    EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath("sdir/inner.txt")), QByteArray("inner"));
    EXPECT_TRUE(!QFileInfo::exists(QDir(m_base).filePath("sdir/inner.txt")))
        << "a move that overwrote a file with a directory left the source behind";
}

TEST_F(TestCoreFileOps, interactiveMoveYesToAllSticksAcrossTheBatch) {
    // Its own bridge, so it cannot use the fixture's Core: the global one
    // keeps its inotify watch state for the life of the process, and two tests
    // sharing it would be sharing a watch.
    EngineBridge bridge;
    Core::Deps deps = headlessDeps();
    deps.bridge = &bridge;
    Core core(deps);
    const QString destDir = QDir(m_base).filePath("dst");
    EXPECT_TRUE(QDir().mkpath(destDir));
    QList<QString> sources;
    for(const char *n : {"m1", "m2", "m3"}) {
        sources << makeTxt(m_base, QString(n) + ".txt", n);
        makeTxt(destDir, QString(n) + ".txt", "old");
    }
    m_ui.replaceAnswers << DialogResult{true, true, false};

    core.fileOps().interactiveMove(sources, destDir);
    ASSERT_TRY_TRUE_TIMEOUT(!core.fileOps().fileOperationBusy(), 10000);

    EXPECT_EQ(m_ui.replaceCalls, 1);
    for(const char *n : {"m1", "m2", "m3"}) {
        EXPECT_EQ(coretest::contentOf(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray(n));
        EXPECT_TRUE(!QFileInfo::exists(QDir(m_base).filePath(QString(n) + ".txt")))
            << qPrintable(QString(n) + " survived a move"); // a move removes the source
    }
}

// upstream issue #612: dragging a directory onto another one corrupted
// every dotted directory name ("1. What" -> "1") — the dir move built
// its destination from baseName() — and let a directory be dropped into
// its own subtree, recursing until the reporter's 5000 entries shredded.
TEST_F(TestCoreFileOps, directoryMoveKeepsDottedNamesAndRefusesSelfMoves) {
    QString root = QDir(m_home.path()).filePath("issue612");
    QDir().mkpath(root + "/thetop/1. What/3. This is weird/X. Okay whatever");
    QDir().mkpath(root + "/thetop/1. What/5. Another one/Normal name works");
    QDir().mkpath(root + "/thetop/Another normal name/This works");
    makeTxt(root, "thetop/Another normal name/5. This is a file with a prefix but no extension", "x");
    makeTxt(root, "thetop/Another normal name/6. This is a file with a prefix and extension.png", "x");
    EXPECT_TRUE(QDir().mkpath(root + "/otherdir"));

    core().fileOps().interactiveMove({QDir(root).filePath("thetop")}, QDir(root).filePath("otherdir"));
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    // dotted directory names survive the move whole
    EXPECT_TRUE(QDir(root + "/otherdir/thetop/1. What/3. This is weird/X. Okay whatever").exists());
    EXPECT_TRUE(QDir(root + "/otherdir/thetop/1. What/5. Another one/Normal name works").exists());
    EXPECT_TRUE(QFileInfo::exists(
        root + "/otherdir/thetop/Another normal name/5. This is a file with a prefix but no extension"));
    EXPECT_TRUE(!QDir(root + "/otherdir/thetop/1").exists()); // the corruption signature
    EXPECT_TRUE(!QFileInfo::exists(root + "/thetop"));        // moved, not copied

    // a directory dropped into its own subtree is refused flat
    core().fileOps().interactiveMove({root + "/otherdir/thetop"}, root + "/otherdir/thetop/1. What");
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_TRUE(QDir(root + "/otherdir/thetop/1. What/3. This is weird").exists());
    EXPECT_TRUE(!QDir(root + "/otherdir/thetop/1. What/thetop").exists());
    EXPECT_TRUE(!QDir(root + "/otherdir/thetop/1. What/1").exists());
}

// upstream issue #505: a preload failing for a file the user is not
// viewing used to surface "Load failed" over the image on screen. Only
// the on-screen file may announce its own failure.
TEST_F(TestCoreFileOps, removePermanentDeletesAfterScriptedConfirmation) {
    EXPECT_TRUE(core().loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const int before = core().directoryModel()->listing().fileCount();

    core().fileOps().removePermanent();
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_TRY_EQ_TIMEOUT(static_cast<int>(core().directoryModel()->listing().fileCount()), before - 1, 10000);
    EXPECT_TRUE(!QFileInfo::exists(QDir(m_alpha).filePath("a.png"))) << "the confirmed removal never reached the disk";
    EXPECT_EQ(m_ui.confirmCalls, 1);
}

TEST_F(TestCoreFileOps, cancellingQueuedRemovalRestoresTheCurrentAnimation) {
    const QString animation = QDir(m_alpha).filePath("queued.gif");
    writeAnimation(animation);
    WorkerPool pool(1);
    RemovalView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    Core subject(deps);
    ASSERT_TRUE(subject.loadPath(animation));
    ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
    ASSERT_EQ(view.showAnimationCalls, 1);

    FileOpsPoolGate gate(pool);
    ASSERT_TRY_TRUE_TIMEOUT(gate.state->started.load(), 1000);
    const int closesBefore = view.closeImageCalls;
    subject.fileOps().removePermanent();

    EXPECT_TRUE(subject.fileOps().fileOperationBusy());
    EXPECT_FALSE(subject.isSettled());
    EXPECT_TRUE(QFileInfo::exists(animation)) << "removal ran before the queued worker could start";
    EXPECT_EQ(view.closeImageCalls, closesBefore + 1);
    EXPECT_EQ(view.updateChanges, QList<bool>({false}));
    subject.fileOps().removePermanent();
    EXPECT_EQ(m_ui.confirmCalls, 1) << "a busy operation opened another confirmation";

    subject.fileOps().cancelFileOperation();
    ASSERT_TRY_TRUE_TIMEOUT(!subject.fileOps().fileOperationBusy(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
    EXPECT_TRUE(QFileInfo::exists(animation));
    EXPECT_EQ(subject.currentFilePath(), animation);
    EXPECT_EQ(view.showAnimationCalls, 2) << "cancellation left the current animation closed";
    EXPECT_EQ(view.updateChanges, QList<bool>({false, true}));
}

TEST_F(TestCoreFileOps, cancellingTrashFromTheViewSetupDoesNotCloseTheRestoredAnimation) {
    const QString animation = QDir(m_alpha).filePath("reentrant.gif");
    writeAnimation(animation);
    WorkerPool pool(1);
    RemovalView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    Core subject(deps);
    ASSERT_TRUE(subject.loadPath(animation));
    ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
    ASSERT_EQ(view.showAnimationCalls, 1);

    FileOpsPoolGate gate(pool);
    ASSERT_TRY_TRUE_TIMEOUT(gate.state->started.load(), 1000);
    const int closesBefore = view.closeImageCalls;
    view.onUpdatesDisabled = [&] {
        subject.fileOps().cancelFileOperation();
    };
    subject.fileOps().moveToTrash();

    ASSERT_TRY_TRUE_TIMEOUT(!subject.fileOps().fileOperationBusy(), 10000);
    EXPECT_TRUE(QFileInfo::exists(animation));
    EXPECT_EQ(subject.currentFilePath(), animation);
    EXPECT_EQ(view.updateChanges, QList<bool>({false, true}));
    EXPECT_EQ(view.showAnimationCalls, 2);
    EXPECT_EQ(view.closeImageCalls, closesBefore)
        << "setup continued after synchronous cancellation restored the image";
}

TEST_F(TestCoreFileOps, removingAnimationThroughADirectoryAliasDoesNotRestoreTheDeletedSource) {
    const QString animation = QDir(m_alpha).filePath("aliased.gif");
    writeAnimation(animation);
    const QString alias = QDir(m_base).filePath("alias");
    if(!FileOperations::createSymlink(m_alpha, alias))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    const QString selectedPath = QDir(alias).filePath("aliased.gif");
    ASSERT_TRUE(core().loadPath(selectedPath));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    ASSERT_EQ(core().currentFilePath(), selectedPath);
    ASSERT_EQ(m_view.showAnimationCalls, 1);
    const int closesBefore = m_view.closeImageCalls;

    core().fileOps().removePermanent();
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    EXPECT_FALSE(QFileInfo::exists(animation));
    EXPECT_TRUE(QFileInfo(alias).isSymLink());
    EXPECT_GE(m_view.closeImageCalls, closesBefore + 1);
    EXPECT_EQ(m_view.showAnimationCalls, 1) << "the successful aliased removal restored cached deleted media";
}

TEST_F(TestCoreFileOps, destroyingCoreDeletesFileOperationsBeforeItsOwnedPool) {
    auto state = std::make_shared<FileOpsGateState>();
    bool controllerDestroyed = false;
    auto subject = std::make_unique<Core>(headlessDeps());
    QObject::connect(&subject->fileOps(), &QObject::destroyed, [&, state] {
        controllerDestroyed = true;
        state->released.store(true);
    });
    // With no injected executor, this job belongs to Core's own pool. A pool
    // destroyed before the controller must hit the bounded deadline instead
    // of observing the controller's destruction signal while still running.
    subject->executor().submit(PoolOwner::Maintenance, 2, std::make_unique<FileOpsGateJob>(state));
    ASSERT_TRY_TRUE_TIMEOUT(state->started.load(), 1000);

    subject.reset();

    EXPECT_TRUE(controllerDestroyed);
    EXPECT_TRUE(state->finishedAfterRelease.load()) << "the owned pool joined its worker before deleting FileOps";
}

// Removing the file on screen used to fetch the full image to decide whether it
// was animated or a video (those hold the file open, so the view closes first).
// For a file that does not decode, that could synchronously decode again, return
// no image and dereference it. A broken file is exactly the kind a user deletes.
TEST_F(TestCoreFileOps, removingAnUndecodableFileOnScreenRemovesIt) {
    const QString broken = QDir(m_alpha).filePath("broken.png");
    {
        QFile file(broken);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write("this is not a png"), 0);
    }
    EXPECT_TRUE(core().loadPath(broken));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    ASSERT_EQ(core().currentFilePath(), broken);
    const int before = core().directoryModel()->listing().fileCount();

    core().fileOps().removePermanent();
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

    ASSERT_TRY_EQ_TIMEOUT(static_cast<int>(core().directoryModel()->listing().fileCount()), before - 1, 10000);
    EXPECT_FALSE(QFileInfo::exists(broken)) << "the confirmed removal never reached the disk";
    EXPECT_EQ(m_ui.confirmCalls, 1);
}
// The dialog and overlay seams are replaceable after construction
// (Core::setUserInteractions / setOverlayHost), and the file operations now
// live in a controller Core builds in its constructor. A controller that
// copied the two pointers once would keep asking the provider the caller
// just replaced: the confirmation would go to the old fake and the message
// to the old host. This pins that a replacement reaches the file operations.
TEST_F(TestCoreFileOps, aSeamReplacedAfterConstructionReachesTheFileOperations) {
    EXPECT_TRUE(core().loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    coretest::FakeInteractions replacementUi;
    replacementUi.confirmAnswer = false; // the fixture's fake would say yes
    coretest::FakeOverlayHost replacementOverlays;
    core().setUserInteractions(&replacementUi);
    core().setOverlayHost(&replacementOverlays);

    core().fileOps().removePermanent();
    EXPECT_EQ(replacementUi.confirmCalls, 1) << "the confirmation never reached the replacement";
    EXPECT_EQ(m_ui.confirmCalls, 0) << "the confirmation went to the replaced provider";
    EXPECT_TRUE(QFileInfo::exists(QDir(m_alpha).filePath("a.png"))) << "the replaced provider's yes deleted the file";

    settings->setQuickCopyDirectory(QString()); // unconfigured: the command answers with a message
    const int oldHostMessages = m_overlays.messageCalls;
    core().fileOps().quickCopyToFixedDirectory();
    EXPECT_EQ(replacementOverlays.messageCalls, 1) << "the message never reached the replacement host";
    EXPECT_EQ(m_overlays.messageCalls, oldHostMessages) << "the message went to the replaced host";
    // the clipboard half borrows the same seam
    core().transfer().copyPathClipboard();
    EXPECT_EQ(replacementOverlays.messageCalls, 2) << "the clipboard's message never reached the replacement host";
    EXPECT_EQ(m_overlays.messageCalls, oldHostMessages) << "the clipboard's message went to the replaced host";

    // the fixture's fakes outlive the test body; the replacements do not
    core().setUserInteractions(&m_ui);
    core().setOverlayHost(&m_overlays);
}

TEST_F(TestCoreFileOps, moveToTrashKeepsFilesWhenConfirmationDeclined) {
    m_ui.confirmAnswer = false;
    EXPECT_TRUE(core().loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const int before = core().directoryModel()->listing().fileCount();

    core().fileOps().moveToTrash();

    EXPECT_EQ(m_ui.confirmCalls, 1);
    EXPECT_EQ(core().directoryModel()->listing().fileCount(), before);
    EXPECT_TRUE(QFileInfo::exists(QDir(m_alpha).filePath("a.png")));
}

TEST_F(TestCoreFileOps, saveRequestTravelingTheInjectedHostWritesTheEdit) {
    const QString dir = uniqueDir("ioverlay");
    const QString img = QDir(dir).filePath("a.png");
    writeImage(img);

    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    // an in-memory crop: the disk still carries the full-size file (a
    // uniform-color fixture would make flipH byte-identical, so the edit
    // must be one a file diff can see)
    core().editing().crop(QRect(0, 0, 6, 8));
    // the crop lands from the pool; its landing is what lights the prompt,
    // so the reset below must come after it
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->hasEdit(img) && core().isSettled(), 10000);
    EXPECT_EQ(QImage(img).size(), QSize(8, 8));
    // the edit itself lit the prompt (the edited-state nudge); the leg
    // under test is measured from a clean slate
    m_overlays.saveOverlayShows = 0;
    m_overlays.saveOverlayHides = 0;

    emit m_overlays.saveRequested();
    EXPECT_TRY_EQ_TIMEOUT(QImage(img).size(), QSize(6, 8), 10000);
    EXPECT_EQ(m_overlays.saveOverlayShows, 0); // the request leg saves; it never opens the prompt
}

TEST_F(TestCoreFileOps, headlessCoreConstructsWithoutAnyWidget) {
    const int widgetsBefore = QApplication::allWidgets().size();
    struct ReportingInteractions : coretest::FakeInteractions {
        int reportCalls = 0;
        QStringList details;

        void showFileOperationReport(const QString &, const QStringList &reportDetails) override {
            ++reportCalls;
            details = reportDetails;
        }
    } ui;
    Core::Deps deps = headlessDeps();
    deps.ui = &ui;
    Core subject(deps);

    EXPECT_EQ(QApplication::allWidgets().size(), widgetsBefore);
    EXPECT_TRUE(subject.mainWindow() == nullptr) << "a headless Core still built a window";

    // Display and failure delivery both reach their injected sinks without
    // constructing widgets, including the asynchronous operation report.
    const QString img = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(subject.loadPath(img));
    ASSERT_TRY_EQ_TIMEOUT(subject.currentFilePath(), img, 10000);
    ASSERT_TRY_EQ_TIMEOUT(m_view.showImageCalls, 1, 10000);
    EXPECT_EQ(m_view.lastImageSize, QSize(8, 8));

    const QString invalidDestination = makeTxt(m_alpha, "not-a-directory", "blocked");
    subject.fileOps().copyCurrentFile(invalidDestination);
    ASSERT_TRY_TRUE_TIMEOUT(!subject.fileOps().fileOperationBusy(), 10000);
    EXPECT_EQ(ui.reportCalls, 1) << "the failed copy never reached the injected interactions";
    EXPECT_FALSE(ui.details.isEmpty());
    EXPECT_TRUE(QFileInfo::exists(img));
    EXPECT_EQ(coretest::contentOf(invalidDestination), QByteArray("blocked"));
    EXPECT_EQ(QApplication::allWidgets().size(), widgetsBefore);

    subject.enableFolderView();
    EXPECT_EQ(subject.viewState().viewMode.value(), MODE_FOLDERVIEW); // the state is the truth
}
