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
#include <QScopeGuard>
#include <QThread>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <filesystem>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "components/directorymanager/enginebridge.h"
#include "components/workerpool/workerpool.h"
#include "core.h"
#include "core_test_helpers.h"
#include "gui/folderview/folderview.h"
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

struct CoreShutdownProbeState {
    std::mutex mutex;
    std::condition_variable changed;
    bool started = false;
    bool cancelled = false;
    bool finished = false;
    std::vector<std::string> destroyed;
    std::vector<std::string> atPoolShutdown;
    int liveDependencyChecks = 0;
};

class SelectionDirectoryView final : public IDirectoryView {
  public:
    QList<int> selected;

    void populate(int rows) override {
        m_rows = rows;
    }
    void applyRows(const QList<DirectoryViewRow> &rows) override {
        m_rows = rows.size();
        selected.erase(std::remove_if(selected.begin(), selected.end(),
                                      [this](int row) {
                                          return row < 0 || row >= m_rows;
                                      }),
                       selected.end());
    }
    void setThumbnail(int, std::shared_ptr<Thumbnail>) override {
    }
    void select(QList<int> rows) override {
        selected = std::move(rows);
    }
    void select(int row) override {
        selected = {row};
    }
    void focusOn(int) override {
    }
    void focusOnSelection() override {
    }
    int currentRow() const override {
        return selected.isEmpty() ? -1 : selected.constFirst();
    }
    QList<int> selectedRows() const override {
        return selected;
    }
    void setDirectoryPath(QString) override {
    }
    void setDragHover(int) override {
    }

  private:
    int m_rows = 0;
};

class CoreShutdownProbeJob final : public PoolJob {
  public:
    explicit CoreShutdownProbeJob(std::shared_ptr<CoreShutdownProbeState> state) : m_state(std::move(state)) {
    }

    void run() override {
        std::unique_lock lock(m_state->mutex);
        m_state->started = true;
        m_state->changed.notify_all();
        m_state->changed.wait(lock, [this] {
            return m_state->cancelled;
        });
        m_state->finished = true;
    }

  protected:
    void onCancelLocked() override {
        {
            std::lock_guard lock(m_state->mutex);
            m_state->atPoolShutdown = m_state->destroyed;
            m_state->cancelled = true;
        }
        m_state->changed.notify_all();
    }

  private:
    std::shared_ptr<CoreShutdownProbeState> m_state;
};

std::shared_ptr<CoreShutdownProbeState> traceCoreShutdown(std::unique_ptr<Core> subject) {
    auto state = std::make_shared<CoreShutdownProbeState>();
    QObject context;
    Core *core = subject.get();
    const auto observe = [state, core, &context](QObject *object, const char *name) {
        QObject::connect(object, &QObject::destroyed, &context, [state, core, name = std::string(name)] {
            // Every graph object must retire while the borrowed model, State,
            // selection and presenters can still be read. ASan also checks
            // these accesses, rather than only observing QObject signal order.
            EXPECT_NE(core->directoryModel(), nullptr);
            (void)core->viewState().slideshow.value();
            (void)core->selection().currentSelection();
            std::lock_guard lock(state->mutex);
            state->destroyed.push_back(name);
            ++state->liveDependencyChecks;
        });
    };
    observe(&subject->editing(), "editing");
    observe(&subject->transfer(), "transfer");
    observe(&subject->fileOps(), "fileOps");
    // Navigation has no Core accessor; its QObject child is found by its
    // concrete type while the assembly is alive.
    for(QObject *child : subject->children())
        if(auto *navigation = dynamic_cast<NavigationController *>(child))
            observe(navigation, "navigation");
    if(subject->mainWindow())
        observe(subject->mainWindow(), "window");

    subject->executor().submitSerial(PoolOwner::Animation, std::make_unique<CoreShutdownProbeJob>(state));
    {
        std::unique_lock lock(state->mutex);
        if(!state->changed.wait_for(lock, std::chrono::seconds(10), [&] {
               return state->started;
           }))
            qFatal("Core shutdown probe did not start");
    }
    subject.reset();
    return state;
}

class RemovalView : public coretest::RecordingView {
  public:
    QList<bool> updateChanges;
    std::function<void()> onUpdatesDisabled;
    std::function<void()> onUpdatesEnabled;
    std::function<void()> onImageClosed;

    void setUpdatesEnabled(bool enabled) override {
        updateChanges << enabled;
        if(!enabled && onUpdatesDisabled)
            onUpdatesDisabled();
        if(enabled && onUpdatesEnabled)
            onUpdatesEnabled();
    }
    void closeImage() override {
        coretest::RecordingView::closeImage();
        if(onImageClosed)
            onImageClosed();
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

    void exerciseDirectorySymlinkTransfer(bool move) {
        SCOPED_TRACE(move ? "move directory tree" : "copy directory tree");
        const QString source = QDir(m_base).filePath("srcdir");
        const QString real = QDir(source).filePath("real");
        const QString outside = QDir(m_base).filePath("outside");
        const QString destination = QDir(m_base).filePath("destination");
        ASSERT_TRUE(QDir().mkpath(real));
        ASSERT_TRUE(QDir().mkpath(outside));
        ASSERT_TRUE(QDir().mkpath(destination));
        const QByteArray innerBytes("inside-tree contents");
        const QByteArray outsideBytes("outside-tree contents must survive");
        const QString inside = makeTxt(real, "inside.txt", innerBytes.constData());
        const QString precious = makeTxt(outside, "precious.txt", outsideBytes.constData());
        ASSERT_EQ(readTestFile(inside), innerBytes);
        ASSERT_EQ(readTestFile(precious), outsideBytes);
        const auto outsideIdentity = coretest::entryIdentity(outside);
        const auto preciousIdentity = coretest::entryIdentity(precious);
        ASSERT_TRUE(outsideIdentity.has_value());
        ASSERT_TRUE(preciousIdentity.has_value());

        // Internal, tree-external, and cyclic directory links all remain links.
        // Native creation is essential on Windows; QFile::link makes .lnk files.
        const std::pair<QString, QString> links[] = {{"linkdir", real}, {"external", outside}, {"real/up", source}};
        for(const auto &[relative, target] : links) {
            const QString link = QDir(source).filePath(relative);
            const bool created = FileOperations::createSymlink(target, link);
#ifdef Q_OS_WIN
            if(!created)
                GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
#else
            ASSERT_TRUE(created);
#endif
            ASSERT_TRUE(QFileInfo(link).isSymLink());
            std::error_code error;
            const auto text = std::filesystem::read_symlink(coretest::nativePath(link), error);
            ASSERT_FALSE(error) << error.message();
            ASSERT_EQ(text, coretest::nativePath(target));
        }

        if(move)
            core().fileOps().interactiveMove({source}, destination);
        else
            core().fileOps().interactiveCopy({source}, destination);
        ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);

        const QStringList rootEntries{"external", "linkdir", "real"};
        const QStringList realEntries{"inside.txt", "up"};
        const auto assertTree = [&](const QString &root) {
            ASSERT_TRUE(QFileInfo(root).isDir());
            ASSERT_FALSE(QFileInfo(root).isSymLink());
            const QString realRoot = QDir(root).filePath("real");
            ASSERT_TRUE(QFileInfo(realRoot).isDir());
            ASSERT_FALSE(QFileInfo(realRoot).isSymLink());
            EXPECT_EQ(readTestFile(QDir(realRoot).filePath("inside.txt")), innerBytes);
            EXPECT_EQ(
                QDir(root).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name),
                rootEntries);
            EXPECT_EQ(QDir(realRoot).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                                               QDir::Name),
                      realEntries);
            for(const auto &[relative, target] : links) {
                const QString link = QDir(root).filePath(relative);
                // The absolute internal/back links can dangle after a move:
                // their original link text must still be preserved verbatim.
                ASSERT_TRUE(QFileInfo(link).isSymLink()) << link.toStdString();
                std::error_code error;
                const auto text = std::filesystem::read_symlink(coretest::nativePath(link), error);
                ASSERT_FALSE(error) << error.message();
                EXPECT_EQ(text, coretest::nativePath(target));
            }
        };
        ASSERT_NO_FATAL_FAILURE(assertTree(QDir(destination).filePath("srcdir")));
        if(move) {
            EXPECT_FALSE(coretest::entryIdentity(source).has_value()) << "the source tree entry must be removed";
        } else {
            ASSERT_NO_FATAL_FAILURE(assertTree(source));
        }
        EXPECT_EQ(coretest::entryIdentity(outside), outsideIdentity);
        EXPECT_EQ(coretest::entryIdentity(precious), preciousIdentity);
        EXPECT_EQ(readTestFile(precious), outsideBytes);
        EXPECT_EQ(m_ui.replaceCalls, 0);
        EXPECT_EQ(m_ui.confirmCalls, 0);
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
    EXPECT_GT(m_ui.progressCalls, 0);
    const int copyProgressCalls = m_ui.progressCalls;
    EXPECT_TRUE(QFileInfo::exists(copyDst + QStringLiteral("/moving.png")))
        << "copy did not produce the file at the destination";
    EXPECT_TRUE(QFileInfo::exists(file)) << "copy consumed the original";

    // Separate destinations keep the move free of collisions; replacement
    // decisions are covered by the scripted tests below.
    core().fileOps().moveCurrentFile(moveDst);
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_GT(m_ui.progressCalls, copyProgressCalls);
    EXPECT_TRY_TRUE_TIMEOUT(!QFileInfo::exists(file), 10000) << "move left the original behind";
    EXPECT_TRUE(QFileInfo::exists(moveDst + QStringLiteral("/moving.png")));
    EXPECT_EQ(m_ui.replaceCalls, 0); // no collision on this path
    EXPECT_EQ(m_ui.confirmCalls, 0);

    ASSERT_TRUE(core().loadPath(moveDst + QStringLiteral("/moving.png")));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const int moveProgressCalls = m_ui.progressCalls;
    core().fileOps().renameCurrentSelection(QStringLiteral("renamed.png"));
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy(), 10000);
    EXPECT_GT(m_ui.progressCalls, moveProgressCalls);
    EXPECT_TRUE(QFileInfo::exists(moveDst + QStringLiteral("/renamed.png")));
}

TEST_F(TestCoreFileOps, declinedCollisionLeavesBothFilesWhereTheyWere) {
    const QString src = uniqueDir("colsrc");
    const QString dst = uniqueDir("coldst");
    const QString file = src + QStringLiteral("/same.png");
    const QString clash = dst + QStringLiteral("/same.png");
    writeImage(file);
    writeImage(clash);
    const QByteArray clashBytes = readTestFile(clash);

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
    EXPECT_EQ(readTestFile(clash), clashBytes);
    EXPECT_TRUE(QFileInfo::exists(file));
    EXPECT_EQ(m_overlays.successCalls, successesBefore) << "the skipped copy was reported as successful";
}

TEST_F(TestCoreFileOps, movingCurrentFileToItsOwnDirectoryRestoresTheImageWithoutSuccess) {
    const QString file = QDir(m_alpha).filePath("a.png");
    const QByteArray originalBytes = readTestFile(file);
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
    EXPECT_EQ(readTestFile(file), originalBytes);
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
    EXPECT_EQ(readTestFile(QDir(destDir).filePath("f1.txt")), QByteArray("one"));
    EXPECT_TRUE(QFileInfo::exists(src)); // a copy leaves the source alone
}

// A directory holding a symlink to a directory must not be followed. Qt's
// QFileInfo::isDir() answers true for a link that points at one, so the
// recursive copy treated it as a real subdirectory and copied the target's
// contents — and a link back up the tree would recurse without end.
TEST_F(TestCoreFileOps, interactiveCopyDoesNotFollowDirectorySymlinks) {
    exerciseDirectorySymlinkTransfer(false);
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
        EXPECT_EQ(readTestFile(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray(n));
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
        EXPECT_EQ(readTestFile(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray("old"));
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

    ASSERT_EQ(m_ui.replaceCalls, 3); // the yes resets: one question per file
    ASSERT_EQ(m_ui.replaceArgs.size(), sources.size());
    for(qsizetype i = 0; i < sources.size(); ++i)
        EXPECT_EQ(m_ui.replaceArgs.at(i).first, sources.at(i));
    for(const char *n : {"f1", "f2", "f3"})
        EXPECT_EQ(readTestFile(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray(n));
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
        EXPECT_EQ(readTestFile(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray("old"));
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
    EXPECT_EQ(readTestFile(QDir(destDir).filePath("sdir/inner.txt")), QByteArray("inner"));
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
    EXPECT_EQ(readTestFile(QDir(destDir).filePath("sdir")), QByteArray("old file")); // intact
    EXPECT_TRUE(!QFileInfo::exists(QDir(destDir).filePath("sdir/inner.txt")));
}

// The same guard on the move side: a directory holding a symlink to another
// directory must move the link, not walk into the target.
TEST_F(TestCoreFileOps, interactiveMoveDoesNotFollowDirectorySymlinks) {
    exerciseDirectorySymlinkTransfer(true);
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
    EXPECT_EQ(readTestFile(QDir(destDir).filePath("sdir/inner.txt")), QByteArray("inner"));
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
        EXPECT_EQ(readTestFile(QDir(destDir).filePath(QString(n) + ".txt")), QByteArray(n));
        EXPECT_TRUE(!QFileInfo::exists(QDir(m_base).filePath(QString(n) + ".txt")))
            << qPrintable(QString(n) + " survived a move"); // a move removes the source
    }
}

// The interactive move preserves dotted names at every depth and refuses
// destinations inside the source tree before changing its contents.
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

TEST_F(TestCoreFileOps, singleAndBatchRemovalNeverShowProgressAndReportTheirOutcome) {
    for(const bool trash : {false, true}) {
        for(const int count : {1, 2}) {
            SCOPED_TRACE(::testing::Message() << "trash=" << trash << " count=" << count);
            const QString dir = uniqueDir(QStringLiteral("removal-%1-%2").arg(trash).arg(count));
            writeImage(QDir(dir).filePath("a.png"));
            if(count == 2)
                writeImage(QDir(dir).filePath("b.png"));
            coretest::FakeInteractions ui;
            coretest::FakeOverlayHost overlays;
            coretest::RecordingView view;
            SelectionDirectoryView folderView;
            Core::Deps deps;
            deps.headless = true;
            deps.ui = &ui;
            deps.overlays = &overlays;
            deps.view = &view;
            deps.directoryView = &folderView;
            Core subject(deps);
            subject.setUserInteractions(&ui);
            ASSERT_TRUE(subject.loadPath(QDir(dir).filePath("a.png")));
            ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
            if(count == 2) {
                subject.enableFolderView();
                folderView.selected = {0, 1};
                ASSERT_EQ(subject.selection().currentSelection().size(), 2);
            }

            if(trash)
                subject.fileOps().moveToTrash();
            else
                subject.fileOps().removePermanent();
            EXPECT_EQ(ui.progressCalls, 0);
            ASSERT_TRY_TRUE_TIMEOUT(!subject.fileOps().fileOperationBusy(), 10000);
            EXPECT_EQ(ui.progressCalls, 0);
            int removed = !QFileInfo::exists(QDir(dir).filePath("a.png"));
            if(count == 2)
                removed += !QFileInfo::exists(QDir(dir).filePath("b.png"));
            if(!trash) {
                EXPECT_EQ(removed, count);
            }
            if(removed == count) {
                EXPECT_EQ(overlays.successCalls, 1);
                EXPECT_EQ(overlays.lastSuccess,
                          count == 1 ? (trash ? QStringLiteral("Moved to trash") : QStringLiteral("File removed"))
                                     : (trash ? QStringLiteral("Moved to trash: 2 files")
                                              : QStringLiteral("Removed: 2 files")));
            } else {
                // A host without a usable trash still exercises production failure delivery.
                EXPECT_EQ(overlays.errorCalls, 1);
                EXPECT_FALSE(overlays.lastError.isEmpty());
                EXPECT_EQ(overlays.successCalls, 0);
            }
        }
    }
}

TEST_F(TestCoreFileOps, failedRemovalReportsAnOverlayWithoutProgress) {
    // Confirmation removes the source synchronously, before the service starts:
    // no watcher delivery or worker scheduling is needed to induce the failure.
    struct VanishingSourceUi : coretest::FakeInteractions {
        QStringList sources;
        bool showConfirmation(const QString &, const QString &) override {
            for(const auto &source : std::as_const(sources))
                EXPECT_TRUE(QFile::remove(source));
            return true;
        }
    };
    settings->setConfirmTrash(true);
    for(const bool trash : {false, true}) {
        for(const int count : {1, 2}) {
            SCOPED_TRACE(::testing::Message() << "trash=" << trash << " count=" << count);
            const QString dir = uniqueDir(QStringLiteral("failed-removal-%1-%2").arg(trash).arg(count));
            VanishingSourceUi ui;
            ui.sources << QDir(dir).filePath("a.png");
            if(count == 2)
                ui.sources << QDir(dir).filePath("b.png");
            for(const auto &source : std::as_const(ui.sources))
                writeImage(source);
            coretest::FakeOverlayHost overlays;
            coretest::RecordingView view;
            SelectionDirectoryView folderView;
            Core::Deps deps;
            deps.headless = true;
            deps.ui = &ui;
            deps.overlays = &overlays;
            deps.view = &view;
            deps.directoryView = &folderView;
            Core subject(deps);
            subject.setUserInteractions(&ui);
            ASSERT_TRUE(subject.loadPath(ui.sources.constFirst()));
            ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
            if(count == 2) {
                subject.enableFolderView();
                folderView.selected = {0, 1};
                ASSERT_EQ(subject.selection().currentSelection().size(), 2);
            }
            if(trash)
                subject.fileOps().moveToTrash();
            else
                subject.fileOps().removePermanent();
            ASSERT_TRY_TRUE_TIMEOUT(!subject.fileOps().fileOperationBusy(), 10000);
            EXPECT_EQ(ui.progressCalls, 0);
            EXPECT_EQ(overlays.errorCalls, 1);
            if(count == 1)
                EXPECT_TRUE(overlays.lastError.contains(ui.sources.constFirst()));
            else
                EXPECT_EQ(overlays.lastError, trash ? QStringLiteral("Moved to trash: 0 files, 2 failed")
                                                    : QStringLiteral("Removed: 0 files, 2 failed"));
            EXPECT_EQ(overlays.successCalls, 0);
        }
    }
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
    EXPECT_EQ(m_ui.progressCalls, 0);
    EXPECT_EQ(m_overlays.lastMessage,
              QStringLiteral("Deletion cancelled. Removed: 0 entries; completed deletions cannot be undone."));
}

TEST_F(TestCoreFileOps, cancellingTrashFromTheViewSetupLeavesTheCurrentAnimationOpen) {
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
    EXPECT_EQ(view.showAnimationCalls, 1) << "setup cancellation restored media that was never closed";
    EXPECT_EQ(view.closeImageCalls, closesBefore) << "setup continued after synchronous cancellation";
    EXPECT_EQ(m_ui.progressCalls, 0);
    EXPECT_EQ(m_overlays.lastMessage, QStringLiteral("Move to trash cancelled. Moved to trash: 0 items."));
}

TEST_F(TestCoreFileOps, cancellingRemovalFromTheCloseCallbackRestoresTheReleasedAnimation) {
    const QString animation = QDir(m_alpha).filePath("close-cancel.gif");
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
    view.onImageClosed = [&] {
        subject.fileOps().cancelFileOperation();
    };
    subject.fileOps().removePermanent();

    EXPECT_FALSE(subject.fileOps().fileOperationBusy()) << "queued cancellation did not finish inside closeImage";
    EXPECT_TRUE(subject.isSettled());
    EXPECT_TRUE(QFileInfo::exists(animation));
    EXPECT_EQ(subject.currentFilePath(), animation);
    EXPECT_EQ(view.closeImageCalls, closesBefore + 1);
    EXPECT_EQ(view.showAnimationCalls, 2) << "the close callback cancelled without restoring released media";
    EXPECT_EQ(view.updateChanges, QList<bool>({false, true}));
}

TEST_F(TestCoreFileOps, finishingRemovalStopsAfterItsViewCallbackStartsAndFinishesARename) {
    class CleanupInteractions : public coretest::FakeInteractions {
      public:
        int dismissCalls = 0;
        int hideCalls = 0;
        void dismissFileReplacement() override {
            ++dismissCalls;
        }
        void hideFileOperationProgress() override {
            ++hideCalls;
        }
    } ui;
    const QString animation = QDir(m_alpha).filePath("finish-reentry.gif");
    const QString renamed = QDir(m_alpha).filePath("nested.gif");
    writeAnimation(animation);
    WorkerPool pool(1);
    RemovalView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    deps.ui = &ui;
    Core subject(deps);
    ASSERT_TRUE(subject.loadPath(animation));
    ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
    ASSERT_EQ(view.showAnimationCalls, 1);

    FileOpsPoolGate gate(pool);
    ASSERT_TRY_TRUE_TIMEOUT(gate.state->started.load(), 1000);
    const int closesBefore = view.closeImageCalls;
    const int messagesBefore = m_overlays.messageCalls;
    bool nestedStarted = false;
    bool nestedFinishedInCallback = false;
    view.onUpdatesEnabled = [&] {
        if(nestedStarted)
            return;
        nestedStarted = true;
        EXPECT_FALSE(subject.fileOps().fileOperationBusy());
        subject.fileOps().renameCurrentSelection(QStringLiteral("nested.gif"));
        EXPECT_TRUE(subject.fileOps().fileOperationBusy());
        subject.fileOps().cancelFileOperation();
        nestedFinishedInCallback = !subject.fileOps().fileOperationBusy();
    };
    subject.fileOps().removePermanent();
    ASSERT_TRUE(subject.fileOps().fileOperationBusy());
    subject.fileOps().cancelFileOperation();

    EXPECT_TRUE(nestedStarted);
    EXPECT_TRUE(nestedFinishedInCallback) << "the test did not exercise a complete nested operation";
    EXPECT_FALSE(subject.fileOps().fileOperationBusy());
    EXPECT_TRUE(subject.isSettled());
    EXPECT_TRUE(QFileInfo::exists(animation));
    EXPECT_FALSE(QFileInfo::exists(renamed));
    EXPECT_EQ(subject.currentFilePath(), animation);
    EXPECT_EQ(view.closeImageCalls, closesBefore + 2);
    EXPECT_EQ(view.showAnimationCalls, 2) << "the retired removal restored media after the rename already restored it";
    EXPECT_EQ(view.updateChanges, QList<bool>({false, true, false, true}));
    EXPECT_EQ(ui.dismissCalls, 1);
    EXPECT_EQ(ui.hideCalls, 1) << "the retired removal hid progress after a newer operation finished";
    EXPECT_EQ(m_overlays.messageCalls, messagesBefore + 1) << "the retired removal displayed a second result";
}

TEST_F(TestCoreFileOps, destroyingCoreFromTheMediaSetupDoesNotContinueClosingTheView) {
    const QString animation = QDir(m_alpha).filePath("destroy-setup.gif");
    writeAnimation(animation);
    WorkerPool pool(1);
    RemovalView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    auto subject = std::make_unique<Core>(deps);
    ASSERT_TRUE(subject->loadPath(animation));
    ASSERT_TRY_TRUE_TIMEOUT(subject->isSettled(), 10000);
    ASSERT_EQ(view.showAnimationCalls, 1);

    FileOpsPoolGate gate(pool);
    ASSERT_TRY_TRUE_TIMEOUT(gate.state->started.load(), 1000);
    const int closesBefore = view.closeImageCalls;
    view.onUpdatesDisabled = [&] {
        subject.reset();
    };
    subject->fileOps().renameCurrentSelection(QStringLiteral("never-renamed.gif"));

    EXPECT_FALSE(subject);
    EXPECT_TRUE(QFileInfo::exists(animation));
    EXPECT_FALSE(QFileInfo::exists(QDir(m_alpha).filePath("never-renamed.gif")));
    EXPECT_EQ(view.showAnimationCalls, 1);
    EXPECT_EQ(view.closeImageCalls, closesBefore) << "media setup continued after the controller was destroyed";
    EXPECT_EQ(view.updateChanges, QList<bool>({false}));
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

TEST_F(TestCoreFileOps, destroyingCoreRetiresControllersBeforeMembersInBothConstructionModes) {
    const std::vector<std::string> headlessOrder{"editing", "transfer", "navigation", "fileOps"};
    auto headless = traceCoreShutdown(std::make_unique<Core>(headlessDeps()));
    {
        std::lock_guard lock(headless->mutex);
        EXPECT_EQ(headless->atPoolShutdown, headlessOrder);
        EXPECT_EQ(headless->destroyed, headlessOrder);
        EXPECT_EQ(headless->liveDependencyChecks, 4);
        EXPECT_TRUE(headless->finished) << "Core returned before its worker finished";
    }

    const std::vector<std::string> windowedOrder{"editing", "transfer", "navigation", "fileOps", "window"};
    auto windowed = traceCoreShutdown(std::make_unique<Core>());
    {
        std::lock_guard lock(windowed->mutex);
        EXPECT_EQ(windowed->atPoolShutdown, windowedOrder);
        EXPECT_EQ(windowed->destroyed, windowedOrder);
        EXPECT_EQ(windowed->liveDependencyChecks, 5);
        EXPECT_TRUE(windowed->finished) << "Core returned before its worker finished";
    }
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

TEST_F(TestCoreFileOps, replacingOverlayMovesNavigationGuardsActionsAndRequests) {
    const QString first = QDir(m_alpha).filePath("a.png");
    const QString second = QDir(m_alpha).filePath("b.png");
    writeImage(second);
    ASSERT_TRUE(core().loadPath(first));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    coretest::FakeOverlayHost replacement;
    const auto restore = qScopeGuard([this] {
        core().setOverlayHost(&m_overlays);
        m_overlays.pendingSurfaces = false;
    });
    core().setOverlayHost(&replacement);
    core().setOverlayHost(&replacement);
    const int oldCopyCalls = m_overlays.copyMenuTriggers;
    const int oldMoveCalls = m_overlays.moveMenuTriggers;
    ASSERT_TRUE(actionManager->invokeAction("copyFile"));
    ASSERT_TRUE(actionManager->invokeAction("moveFile"));
    EXPECT_EQ(replacement.copyMenuTriggers, 1);
    EXPECT_EQ(replacement.moveMenuTriggers, 1);
    EXPECT_EQ(m_overlays.copyMenuTriggers, oldCopyCalls);
    EXPECT_EQ(m_overlays.moveMenuTriggers, oldMoveCalls);

    replacement.pendingSurfaces = true;
    const int oldMessages = m_overlays.messageCalls;
    EXPECT_FALSE(core().loadPath(second));
    EXPECT_EQ(core().currentFilePath(), first);
    EXPECT_EQ(replacement.messageCalls, 1);
    EXPECT_EQ(m_overlays.messageCalls, oldMessages);
    replacement.pendingSurfaces = false;
    m_overlays.pendingSurfaces = true;
    ASSERT_TRUE(core().loadPath(second));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_EQ(core().currentFilePath(), second);

    emit m_overlays.renameRequested("old-host.png");
    EXPECT_FALSE(core().fileOps().fileOperationBusy());
    EXPECT_TRUE(QFileInfo::exists(second));
    emit replacement.renameRequested("new-host.png");
    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy() && core().isSettled(), 10000);
    EXPECT_FALSE(QFileInfo::exists(second));
    EXPECT_TRUE(QFileInfo::exists(QDir(m_alpha).filePath("new-host.png")));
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
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->documents().hasEdit(img) && core().isSettled(), 10000);
    EXPECT_EQ(QImage(img).size(), QSize(8, 8));
    // the edit itself lit the prompt (the edited-state nudge); the leg
    // under test is measured from a clean slate
    m_overlays.saveOverlayShows = 0;
    m_overlays.saveOverlayHides = 0;

    emit m_overlays.saveRequested();
    // Opening the destination while saving can block its replacement on Windows.
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
    EXPECT_EQ(QImage(img).size(), QSize(6, 8));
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
    EXPECT_EQ(readTestFile(invalidDestination), QByteArray("blocked"));
    EXPECT_EQ(QApplication::allWidgets().size(), widgetsBefore);

    subject.enableFolderView();
    EXPECT_EQ(subject.viewState().viewMode.value(), MODE_FOLDERVIEW); // the state is the truth
}

TEST_F(TestCoreFileOps, cancellingQueuedRenameRestoresTheCurrentAnimation) {
    const QString animation = QDir(m_alpha).filePath("queued-rename.gif");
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
    subject.fileOps().renameCurrentSelection("renamed.gif");
    EXPECT_TRUE(subject.fileOps().fileOperationBusy());
    EXPECT_FALSE(subject.isSettled());
    EXPECT_TRUE(QFileInfo::exists(animation));
    EXPECT_FALSE(QFileInfo::exists(QDir(m_alpha).filePath("renamed.gif")));
    EXPECT_EQ(view.closeImageCalls, closesBefore + 1);
    subject.fileOps().renameCurrentSelection("second.gif");
    subject.fileOps().removePermanent();
    EXPECT_EQ(m_ui.confirmCalls, 0);
    subject.fileOps().cancelFileOperation();
    ASSERT_TRY_TRUE_TIMEOUT(!subject.fileOps().fileOperationBusy(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
    EXPECT_TRUE(QFileInfo::exists(animation));
    EXPECT_FALSE(QFileInfo::exists(QDir(m_alpha).filePath("second.gif")));
    EXPECT_EQ(subject.currentFilePath(), animation);
    EXPECT_EQ(view.showAnimationCalls, 2);
    EXPECT_EQ(view.updateChanges, QList<bool>({false, true}));
}

TEST_F(TestCoreFileOps, navigatingDuringRenameViewSetupDoesNotCloseTheNewImage) {
    const QString still = QDir(m_alpha).filePath("a.png");
    const QString animation = QDir(m_alpha).filePath("navigation-rename.gif");
    writeAnimation(animation);
    WorkerPool pool(1);
    RemovalView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    Core subject(deps);
    ASSERT_TRUE(subject.loadPath(still));
    ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
    ASSERT_TRUE(subject.loadPath(animation));
    ASSERT_TRY_TRUE_TIMEOUT(subject.isSettled(), 10000);
    ASSERT_EQ(view.showAnimationCalls, 1);

    FileOpsPoolGate gate(pool);
    ASSERT_TRY_TRUE_TIMEOUT(gate.state->started.load(), 1000);
    int closesAfterNavigation = -1;
    view.onUpdatesDisabled = [&] {
        EXPECT_TRUE(subject.loadPath(still));
        closesAfterNavigation = view.closeImageCalls;
    };
    subject.fileOps().renameCurrentSelection("renamed.gif");
    ASSERT_GE(closesAfterNavigation, 0);
    EXPECT_EQ(subject.currentFilePath(), still);
    EXPECT_EQ(view.closeImageCalls, closesAfterNavigation);
    EXPECT_EQ(view.updateChanges, QList<bool>({false, true}));
    subject.fileOps().cancelFileOperation();
    ASSERT_TRY_TRUE_TIMEOUT(!subject.fileOps().fileOperationBusy(), 10000);
    EXPECT_EQ(subject.currentFilePath(), still);
    EXPECT_EQ(view.showAnimationCalls, 1);
    EXPECT_EQ(view.closeImageCalls, closesAfterNavigation);
}
