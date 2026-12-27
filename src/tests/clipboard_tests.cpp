#include <algorithm>
#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>
#include <QDrag>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QPointer>
#include <QTimer>
#include <QThread>
#include <QScopeGuard>

#include "pool_hold.h"
#include "sourcecontainers/imagestatic.h"

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "navigationcontroller.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/dialogs/settingsdialog.h"
#include "gui/idirectoryview.h"

import impulse.pixels;
import impulse.images;
import impulse.selection;

class ClipboardDirectoryView final : public QObject, public IDirectoryView {
    Q_OBJECT
    Q_INTERFACES(IDirectoryView)
  public:
    void populate(int) override {
    }
    void applyRows(const QList<DirectoryViewRow> &) override {
    }
    void setThumbnail(int, std::shared_ptr<Thumbnail>) override {
    }
    void select(QList<int> indexes) override {
        m_selection = std::move(indexes);
    }
    void select(int index) override {
        m_selection = {index};
    }
    void focusOn(int) override {
    }
    void focusOnSelection() override {
    }
    int currentRow() const override {
        return m_selection.isEmpty() ? -1 : m_selection.constLast();
    }
    QList<int> selectedRows() const override {
        QList<int> rows = m_selection;
        std::sort(rows.begin(), rows.end());
        return rows;
    }
    void setDirectoryPath(QString) override {
    }
    void setDragHover(int) override {
    }

  signals:
    void itemActivated(int index);
    void thumbnailsRequested(QList<int> indexes, int priority, bool force, bool clearTasks);
    void draggedOut();
    void draggedOver(int index);
    void droppedInto(const QMimeData *data, QObject *source, int targetIndex);

  private:
    QList<int> m_selection;
};

class TestClipboard : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    QString m_base, m_alpha, m_beta;
    coretest::FakeInteractions m_ui;
    coretest::FakeOverlayHost m_overlays;
    coretest::RecordingView m_view;

    Core::Deps headlessDeps(WorkerPool &pool) {
        Core::Deps deps;
        deps.headless = true;
        deps.pool = &pool;
        deps.ui = &m_ui;
        deps.overlays = &m_overlays;
        deps.view = &m_view;
        return deps;
    }

    void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }
    QString uniqueDir(const QString &tag) {
        const QString dir = QDir(m_base).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("clipboard");
        m_alpha = QDir(m_base).filePath("alpha");
        m_beta = QDir(m_base).filePath("beta");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        writeImage(QDir(m_alpha).filePath("a.png"));
        EXPECT_TRUE(QDir().mkpath(m_beta));
    }

    // the QTRY_* vocabulary's gtest form: pump events until the condition
    // holds or the deadline expires. QTRY_VERIFY_WITH_TIMEOUT wraps QVERIFY,
    // whose failure path is a bare return that reports nothing outside a
    // QTest::qExec run — measured in this migration.
    static bool waitLoaded(Core &core) {
        const bool loaded = QTest::qWaitFor(
            [&core] {
                return core.isSettled();
            },
            10000);
        if(!loaded) {
            // Name the unfinished leg before another navigation resets it.
            qInfo() << "[clipboard waitLoaded] path" << core.currentFilePath();
            const auto &model = core.directoryModel();
            qInfo() << "[clipboard waitLoaded] model" << bool(model);
            if(model) {
                qInfo() << "[clipboard waitLoaded] listingSettled" << model->listing().isSettled() << "appliedRevision"
                        << model->listing().appliedRevision() << "loaderBusy" << model->loaderBusy() << "editBusy"
                        << model->documents().editBusy() << "pixelsBusy" << model->documents().pixelsBusy();
            }
            const auto *navigation = core.findChild<NavigationController *>();
            if(navigation)
                qInfo() << "[clipboard waitLoaded] framePending" << navigation->framePending();
            else
                qInfo() << "[clipboard waitLoaded] navigation unavailable";
        }
        return loaded;
    }
};

TEST_F(TestClipboard, dropIntoTheAppOpensTheDroppedFileAndIgnoresItself) {
    const QString dir = uniqueDir("dropin");
    const QString target = dir + QStringLiteral("/dropped.png");
    writeImage(target);

    Core::Deps deps;
    deps.overlays = &m_overlays;
    Core core(deps);
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(waitLoaded(core));
    const QString before = core.currentFilePath();

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(target)});

    // The accept cursor must disappear even if the lock arrives mid-drag.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const QPointF pos(10, 10);
#else
    const QPoint pos(10, 10);
#endif
    auto *window = core.mainWindow();
    QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(window, &enter);
    ASSERT_TRUE(enter.isAccepted());
    m_overlays.setPendingSurfaces(true);
    QDragMoveEvent move(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    move.acceptProposedAction();
    QApplication::sendEvent(window, &move);
    EXPECT_FALSE(move.isAccepted());
    QSignalSpy drops(window, &MW::droppedIn);
    QDropEvent drop(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(window, &drop);
    EXPECT_TRUE(drops.isEmpty());
    EXPECT_EQ(core.currentFilePath(), before);
    m_overlays.setPendingSurfaces(false);

    // the self-drop guard: a drag that started in this app must not re-open
    core.transfer().onDropIn(&mime, &core.transfer());
    EXPECT_EQ(core.currentFilePath(), before);

    core.transfer().onDropIn(&mime, nullptr);
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == target;
        },
        10000));
    EXPECT_EQ(core.currentFilePath(), target);
}

// A local URL opens its file. If the clipboard also advertises pixels, a
// navigation refusal must never turn that same gesture into Save As.
TEST_F(TestClipboard, clipboardUrlOpensThatFileAndOtherFormsAreRefused) {
    const QString dir = uniqueDir("clip");
    const QString target = dir + QStringLiteral("/clip-target.png");
    writeImage(target);

    Core::Deps deps;
    deps.overlays = &m_overlays;
    Core core(deps);
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(waitLoaded(core));
    const QString before = core.currentFilePath();

    QMimeData *local = new QMimeData();
    local->setUrls({QUrl::fromLocalFile(target)});
    local->setImageData(QImage(target));
    QApplication::clipboard()->setMimeData(local);
    ASSERT_TRUE(QApplication::clipboard()->mimeData()->hasImage());
    auto *window = core.mainWindow();
    QTimer cancel;
    QObject::connect(&cancel, &QTimer::timeout, window, [window] {
        if(auto *dialog = window->findChild<QFileDialog *>()) {
            ADD_FAILURE() << "URL paste fell through to saving clipboard pixels";
            dialog->reject();
        }
    });
    cancel.start(10);
    m_overlays.setPendingSurfaces(true);
    const int messages = m_overlays.messageCalls;
    EXPECT_FALSE(actionManager->invokeAction("pasteFile"));
    EXPECT_EQ(m_overlays.messageCalls, messages);
    core.transfer().openFromClipboard();
    EXPECT_EQ(m_overlays.messageCalls, messages + 1);
    EXPECT_EQ(core.currentFilePath(), before);
    m_overlays.setPendingSurfaces(false);

    // 1. the same local file URL opens when the panel is dismissed
    core.transfer().openFromClipboard();
    cancel.stop();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == target;
        },
        10000));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), target);

    // 2. a remote url: toLocalFile() is empty, so nothing is opened and the
    // screen keeps showing what it showed
    QMimeData *remote = new QMimeData();
    remote->setUrls({QUrl(QStringLiteral("https://example.com/notlocal.png"))});
    QApplication::clipboard()->setMimeData(remote);
    core.transfer().openFromClipboard();
    // "nothing happens" is checked after the queue is drained, not after an
    // arbitrary 200 ms: a sleep would pass for the wrong reason on a fast
    // machine and fail on a slow one, and neither says anything about the
    // behavior
    coretest::drainEvents();
    EXPECT_EQ(core.currentFilePath(), target);

    // 3. text only: no urls, no image, no action
    QMimeData *textOnly = new QMimeData();
    textOnly->setText(QStringLiteral("just a sentence"));
    QApplication::clipboard()->setMimeData(textOnly);
    core.transfer().openFromClipboard();
    // "nothing happens" is checked after the queue is drained, not after an
    // arbitrary 200 ms: a sleep would pass for the wrong reason on a fast
    // machine and fail on a slow one, and neither says anything about the
    // behavior
    coretest::drainEvents();
    EXPECT_EQ(core.currentFilePath(), target);
    EXPECT_TRUE(!before.isEmpty());
}

// copyFileClipboard builds the GNOME/KDE companion formats out of
// mimeData->text(), while the MIME builder only sets urls. Whether
// text() sees the url list at all is a Qt behaviour, so this test decides it
// by measurement rather than by reading the comment that claims it. If the
// companion format ends up carrying no url, a file manager is handed the
// bare word "copy" and cannot paste the file.
// The edited-image branch is pinned in the same run because it is the one
// that writes: the temp file is uniquely named per clipboard entry and
// owned by the mime data it serves, so it autoremoves when that entry is
// replaced — unique names without accumulating litter.
TEST_F(TestClipboard, clipboardFileCopyAdvertisesTheFileInEveryFormat) {
    const QString dir = uniqueDir("clipcopy");
    const QString img = dir + QStringLiteral("/one.png");
    writeImage(img);

    Core core;
    EXPECT_TRUE(core.loadPath(img));
    EXPECT_TRUE(waitLoaded(core));

    core.transfer().copyFileClipboard();
    ASSERT_TRUE(waitLoaded(core));
    const QMimeData *cb = QApplication::clipboard()->mimeData();
    EXPECT_TRUE(cb->hasUrls()) << "a copied file offered no urls";
    EXPECT_EQ(cb->urls().constFirst(), QUrl::fromLocalFile(img));
    qDebug() << "[clipcopy] text() =" << cb->text()
             << "gnome-copied-files =" << cb->data("x-special/gnome-copied-files");
    EXPECT_TRUE(cb->data("x-special/gnome-copied-files").contains("file://"))
        << qPrintable(QStringLiteral("the gnome companion format carries no file url, so a "
                                     "file manager cannot paste it; payload was \"") +
                      QString::fromUtf8(cb->data("x-special/gnome-copied-files")) + '\"');
    EXPECT_EQ(cb->data("application/x-kde-cutselection"), QByteArray("0"));

    // an edited image is written to a uniquely-named temp file and the url
    // points at what was written — never at the one fixed name two
    // concurrent consumers used to share
    core.editing().flipH();
    EXPECT_TRUE(waitLoaded(core));
    core.transfer().copyFileClipboard();
    ASSERT_TRUE(waitLoaded(core));
    const QUrl editedUrl = QApplication::clipboard()->mimeData()->urls().constFirst();
    const QString editedPath = editedUrl.toLocalFile();
    EXPECT_TRUE(editedPath.startsWith(settings->tmpDir()))
        << qPrintable(QStringLiteral("the edited copy advertised a file outside the tmp dir: ") + editedPath);
    EXPECT_TRUE(editedPath != settings->tmpDir() + QStringLiteral("image.png"))
        << qPrintable(QStringLiteral("the edited copy was handed the old fixed name: ") + editedPath);
    EXPECT_TRUE(QFileInfo::exists(editedPath))
        << qPrintable(QStringLiteral("the edited copy advertised a temp file that was never "
                                     "written: ") +
                      editedPath);
    EXPECT_TRUE(QFileInfo(editedPath).size() > 0) << "the edited temp image was written empty";

    // copying again replaces the clipboard entry, and the entry the file is
    // owned by dies with the replacement: a new unique name, and the old
    // file autoremoved — unique names without accumulating litter
    core.editing().flipV();
    EXPECT_TRUE(waitLoaded(core));
    core.transfer().copyFileClipboard();
    ASSERT_TRUE(waitLoaded(core));
    const QString secondPath = QApplication::clipboard()->mimeData()->urls().constFirst().toLocalFile();
    EXPECT_TRUE(secondPath != editedPath) << "two clipboard entries shared one temp name";
    EXPECT_TRUE(!QFileInfo::exists(editedPath))
        << qPrintable(QStringLiteral("the replaced clipboard entry left its temp file behind: ") + editedPath);
    EXPECT_TRUE(QFileInfo::exists(secondPath));
}

TEST_F(TestClipboard, copyingFullPixelsRunsOffThreadAndKeepsTheOriginalTarget) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString dir = uniqueDir("full-copy");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    const QSize fullSize(1600, 900);
    ASSERT_TRUE(makeImageFile(a, fullSize, "PNG", Qt::red));
    ASSERT_TRUE(makeImageFile(b, QSize(8, 8), "PNG", Qt::blue));
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRUE(waitLoaded(core));
    auto model = core.directoryModel();

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    model->unload(a);
    QApplication::clipboard()->setText("unchanged");
    QThread *writeThread = nullptr;
    QObject::connect(
        QApplication::clipboard(), &QClipboard::dataChanged, &core,
        [&] {
            writeThread = QThread::currentThread();
        },
        Qt::DirectConnection);
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    bool heartbeat = false;
    QTimer::singleShot(0, &core, [&] {
        heartbeat = true;
    });
    core.transfer().copyFileClipboard();
    EXPECT_TRUE(model->documents().pixelsBusy());
    ASSERT_TRUE(core.loadPath(b));
    QCoreApplication::processEvents();
    EXPECT_TRUE(heartbeat);
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model->documents().pixelsBusy()) << "worker idle retired a request before its UI delivery";
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    ASSERT_TRUE(waitLoaded(core));
    EXPECT_EQ(core.currentFilePath(), b);
    const auto *mime = QApplication::clipboard()->mimeData();
    ASSERT_TRUE(mime->hasImage());
    ASSERT_TRUE(mime->hasUrls());
    EXPECT_EQ(mime->urls().constFirst(), QUrl::fromLocalFile(a));
    EXPECT_EQ(QApplication::clipboard()->image().size(), fullSize);
    EXPECT_EQ(QApplication::clipboard()->image().pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(writeThread, QCoreApplication::instance()->thread());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestClipboard, anEditedFileCopyEncodesOnTheWorkerAndStaysPendingUntilPublished) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    core.editing().flipH();
    ASSERT_TRUE(waitLoaded(core));
    const auto model = core.directoryModel();
    QApplication::clipboard()->setText("unchanged");

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    bool heartbeat = false;
    QTimer::singleShot(0, &core, [&] {
        heartbeat = true;
    });
    core.transfer().copyFileClipboard();
    ASSERT_TRY_TRUE_TIMEOUT(model->documents().exportBusy(), 5000);
    ASSERT_TRY_TRUE_TIMEOUT(heartbeat, 5000);
    EXPECT_FALSE(core.isSettled());
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));

    hold.release();
    pool.waitForOwner(PoolOwner::Export);
    EXPECT_TRUE(model->documents().exportBusy()) << "worker completion retired the pending GUI publication";
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    ASSERT_TRUE(waitLoaded(core));
    const auto *mime = QApplication::clipboard()->mimeData();
    ASSERT_TRUE(mime->hasImage());
    ASSERT_TRUE(mime->hasUrls());
    const QString exported = mime->urls().constFirst().toLocalFile();
    EXPECT_NE(exported, file);
    EXPECT_TRUE(QFileInfo::exists(exported));
    EXPECT_EQ(QImage(exported).size(), QSize(8, 8));
    QApplication::clipboard()->clear();
    EXPECT_FALSE(QFileInfo::exists(exported));
}

TEST_F(TestClipboard, aSupersededPngExportDiscardsItsArtifactWithoutPublishing) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    core.editing().flipH();
    ASSERT_TRUE(waitLoaded(core));
    const auto model = core.directoryModel();
    QApplication::clipboard()->setText("unchanged");
    const QDir scratch(settings->tmpDir());
    const auto before = scratch.entryList(QDir::Files);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    core.transfer().copyFileClipboard();
    ASSERT_TRY_TRUE_TIMEOUT(model->documents().exportBusy(), 5000);
    const int messages = m_overlays.messageCalls;
    core.transfer().copyPathClipboard();
    EXPECT_EQ(QApplication::clipboard()->text(), file);

    hold.release();
    pool.waitForOwner(PoolOwner::Export);
    EXPECT_EQ(scratch.entryList(QDir::Files).size(), before.size() + 1);
    ASSERT_TRUE(waitLoaded(core));
    EXPECT_EQ(QApplication::clipboard()->text(), file);
    EXPECT_EQ(m_overlays.messageCalls, messages + 1);
    EXPECT_EQ(m_overlays.lastMessage, QStringLiteral("Path copied"));
    EXPECT_EQ(scratch.entryList(QDir::Files), before);
}

TEST_F(TestClipboard, aFailedEditedExportKeepsTheClipboardAndOffersNoDragFallback) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    core.editing().flipH();
    ASSERT_TRUE(waitLoaded(core));
    QApplication::clipboard()->setText("unchanged");
    const QString scratch = QDir::cleanPath(settings->tmpDir());
    const QString savedScratch = scratch + QStringLiteral(".export-blocked");
    ASSERT_FALSE(QFileInfo::exists(savedScratch));
    ASSERT_TRUE(QDir().rename(scratch, savedScratch));
    const auto restoreScratch = qScopeGuard([&] {
        if(QFileInfo(scratch).isFile()) {
            EXPECT_TRUE(QFile::remove(scratch));
        }
        EXPECT_TRUE(QDir().rename(savedScratch, scratch));
    });
    QFile blocker(scratch);
    ASSERT_TRUE(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    const int errors = m_overlays.errorCalls;
    core.transfer().copyFileClipboard();
    ASSERT_TRUE(waitLoaded(core));
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    EXPECT_EQ(m_overlays.errorCalls, errors + 1);
    EXPECT_EQ(core.transfer().mimeDataForPaths({file}), nullptr);
    EXPECT_TRUE(QDir(savedScratch).entryList(QDir::Files).isEmpty());
}

TEST_F(TestClipboard, aNewerImageCopySupersedesAnOlderPixelRequest) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString dir = uniqueDir("copy-newest");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    ASSERT_TRUE(makeImageFile(a, QSize(8, 8), "PNG", Qt::red));
    ASSERT_TRUE(makeImageFile(b, QSize(8, 8), "PNG", Qt::blue));
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRUE(waitLoaded(core));
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    core.directoryModel()->unload(a);
    core.directoryModel()->unload(b);
    QApplication::clipboard()->setText("unchanged");
    QSignalSpy changed(QApplication::clipboard(), &QClipboard::dataChanged);
    core.transfer().copyFileClipboard();
    ASSERT_TRUE(core.loadPath(b));
    core.transfer().copyFileClipboard();
    EXPECT_EQ(changed.count(), 0);
    hold.release();
    ASSERT_TRUE(waitLoaded(core));
    EXPECT_EQ(changed.count(), 1) << "the superseded copy replaced the clipboard";
    EXPECT_EQ(QApplication::clipboard()->image().pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(QApplication::clipboard()->mimeData()->urls().value(0), QUrl::fromLocalFile(b));
}

TEST_F(TestClipboard, aCopySupersededDuringClipboardInstallationDoesNotAnnounceOldSuccess) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    QApplication::clipboard()->setText("unchanged");
    bool redirected = false;
    QObject::connect(QApplication::clipboard(), &QClipboard::dataChanged, &core, [&] {
        if(redirected)
            return;
        redirected = true;
        core.transfer().copyPathClipboard();
    });
    const int messages = m_overlays.messageCalls;
    core.transfer().copyFileClipboard();
    ASSERT_TRUE(waitLoaded(core));
    EXPECT_TRUE(redirected);
    EXPECT_EQ(QApplication::clipboard()->text(), file);
    EXPECT_EQ(m_overlays.messageCalls, messages + 1);
    EXPECT_EQ(m_overlays.lastMessage, QStringLiteral("Path copied"));
}

TEST_F(TestClipboard, destroyingCoreDuringClipboardInstallationDoesNotUseTheOldReceiver) {
    WorkerPool pool(1);
    EngineBridge bridge;
    auto deps = headlessDeps(pool);
    deps.bridge = &bridge;
    auto core = std::make_unique<Core>(deps);
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core->loadPath(file));
    ASSERT_TRUE(waitLoaded(*core));
    const auto model = core->directoryModel();
    QApplication::clipboard()->setText("unchanged");
    const int messagesBefore = m_overlays.messageCalls;
    QObject receiver;
    QObject::connect(QApplication::clipboard(), &QClipboard::dataChanged, &receiver, [&] {
        core.reset();
    });

    core->transfer().copyFileClipboard();
    ASSERT_TRY_TRUE_TIMEOUT(!core && !model->documents().pixelsBusy(), 10000);
    EXPECT_EQ(QApplication::clipboard()->mimeData()->urls().value(0), QUrl::fromLocalFile(file));
    EXPECT_TRUE(QApplication::clipboard()->mimeData()->hasImage());
    EXPECT_EQ(m_overlays.messageCalls, messagesBefore) << "a destroyed receiver announced copy success";
    EXPECT_EQ(m_overlays.errorCalls, 0);
}

TEST_F(TestClipboard, destroyingCoreDuringPathCopyDoesNotAnnounceSuccess) {
    WorkerPool pool(1);
    auto core = std::make_unique<Core>(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core->loadPath(file));
    ASSERT_TRUE(waitLoaded(*core));
    QApplication::clipboard()->setText("unchanged");
    const int messages = m_overlays.messageCalls;
    QObject receiver;
    QObject::connect(QApplication::clipboard(), &QClipboard::dataChanged, &receiver, [&] {
        core.reset();
    });

    core->transfer().copyPathClipboard();
    EXPECT_FALSE(core);
    EXPECT_EQ(QApplication::clipboard()->text(), file);
    EXPECT_EQ(m_overlays.messageCalls, messages);
    EXPECT_EQ(m_overlays.errorCalls, 0);
}

TEST_F(TestClipboard, copyingAPathRetiresAPendingImageCopy) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    core.directoryModel()->unload(file);
    core.transfer().copyFileClipboard();
    core.transfer().copyPathClipboard();
    EXPECT_EQ(QApplication::clipboard()->text(), file);
    hold.release();
    ASSERT_TRUE(waitLoaded(core));
    EXPECT_EQ(QApplication::clipboard()->text(), file);
    EXPECT_FALSE(QApplication::clipboard()->mimeData()->hasImage());
}

TEST_F(TestClipboard, aCopyQueuedBehindAnEditUsesTheDraftWithoutWaitingOnTheUi) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    QImage split(8, 4, QImage::Format_RGB32);
    split.fill(Qt::red);
    for(int y = 0; y < split.height(); ++y)
        for(int x = split.width() / 2; x < split.width(); ++x)
            split.setPixelColor(x, y, Qt::blue);
    ASSERT_TRUE(split.save(file));
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QApplication::clipboard()->setText("unchanged");
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    core.editing().flipH();
    core.transfer().copyFileClipboard();
    QCoreApplication::processEvents();
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    EXPECT_TRUE(core.directoryModel()->documents().pixelsBusy());
    hold.release();
    ASSERT_TRUE(waitLoaded(core));
    const QImage copied = QApplication::clipboard()->image();
    ASSERT_FALSE(copied.isNull());
    EXPECT_EQ(copied.pixelColor(0, 0), QColor(Qt::blue));
    const QString exported = QApplication::clipboard()->mimeData()->urls().value(0).toLocalFile();
    EXPECT_TRUE(QFileInfo::exists(exported));
    EXPECT_NE(exported, file);
    EXPECT_EQ(QImage(exported).pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(QImage(file).pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    QApplication::clipboard()->clear();
    EXPECT_FALSE(QFileInfo::exists(exported));
}

TEST_F(TestClipboard, multipleEditsSavedBeforeCopyKeepOrderedPixelsAndOriginalUrl) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(uniqueDir("copy-after-edits")).filePath("ordered.png");
    coretest::writeRectImage(file);
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QApplication::clipboard()->setText("unchanged");
    bool saveFinished = false;
    DocumentOperations::SaveResult saveResult = DocumentOperations::SaveResult::Failed;
    core.editing().rotateRight();
    core.editing().flipV();
    core.directoryModel()->documents().saveFile(file, file, [&](DocumentOperations::SaveResult result) {
        saveResult = result;
        saveFinished = true;
    });
    core.directoryModel()->documents().afterEdits(file, [&core, file] {
        core.directoryModel()->unload(file);
    });
    core.transfer().copyFileClipboard();
    QCoreApplication::processEvents();
    EXPECT_FALSE(saveFinished);
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    EXPECT_TRUE(core.directoryModel()->documents().pixelsBusy());
    hold.release();

    ASSERT_TRUE(waitLoaded(core));
    ASSERT_TRUE(saveFinished);
    EXPECT_EQ(saveResult, DocumentOperations::SaveResult::Saved);
    EXPECT_FALSE(core.directoryModel()->documents().hasEdit(file));
    const QImage committed(file);
    ASSERT_EQ(committed.size(), QSize(8, 16));
    // writeRectImage is red on the left and blue on the right. The ordered
    // rotate-then-flip sequence puts blue at the top; reversing the edits would
    // leave it at the bottom.
    EXPECT_EQ(committed.pixelColor(4, 3), QColor(Qt::blue));
    EXPECT_EQ(committed.pixelColor(4, 12), QColor(Qt::red));

    const auto *mime = QApplication::clipboard()->mimeData();
    ASSERT_TRUE(mime->hasImage());
    ASSERT_TRUE(mime->hasUrls());
    EXPECT_EQ(mime->urls().constFirst(), QUrl::fromLocalFile(file));
    const QImage copied = QApplication::clipboard()->image();
    ASSERT_EQ(copied.size(), QSize(8, 16));
    EXPECT_EQ(copied.pixelColor(4, 3), QColor(Qt::blue));
    EXPECT_EQ(copied.pixelColor(4, 12), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestClipboard, copyAfterSaveUsesLaterDraftAndCapturedFileAfterFolderSelectionChanges) {
    WorkerPool pool(1);
    ClipboardDirectoryView folderView;
    Core core(headlessDeps(pool));
    core.folderPresenter().setView(&folderView);
    const QString dir = uniqueDir("copy-after-save-edit");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    coretest::writeRectImage(a);
    ASSERT_TRUE(makeImageFile(b, QSize(4, 4), "PNG", Qt::green));
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRUE(waitLoaded(core));
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();

    core.enableFolderView();
    ASSERT_EQ(core.viewState().viewMode.value(), MODE_FOLDERVIEW);
    core.folderPresenter().selectAndFocus(a);
    ASSERT_EQ(Selection::path(core.selection()), a);

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QApplication::clipboard()->setText("unchanged");
    bool saveFinished = false;
    DocumentOperations::SaveResult saveResult = DocumentOperations::SaveResult::Failed;
    const auto model = core.directoryModel();
    ASSERT_TRUE(model->documents().editImage(a, [](std::shared_ptr<const QImage> source) {
        return ImageLib::flippedH(source);
    }));
    model->documents().saveFile(a, a, [&](DocumentOperations::SaveResult result) {
        saveResult = result;
        saveFinished = true;
    });
    ASSERT_TRUE(model->documents().editImage(a, [](std::shared_ptr<const QImage> source) {
        return ImageLib::rotated(source, 90);
    }));
    core.transfer().copyFileClipboard();
    // A user navigation command would be refused while A's edit is pending.
    // Keep the real Core in its already-entered folder view and change the
    // DirectoryPresenter selection instead; the transfer controller reads it
    // synchronously, without cancelling the queued A save/edit/copy sequence.
    core.folderPresenter().selectAndFocus(b);
    ASSERT_EQ(Selection::path(core.selection()), b);
    QCoreApplication::processEvents();
    EXPECT_FALSE(saveFinished);
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    EXPECT_TRUE(model->documents().pixelsBusy());
    hold.release();

    ASSERT_TRUE(waitLoaded(core));
    ASSERT_TRUE(saveFinished);
    EXPECT_EQ(saveResult, DocumentOperations::SaveResult::Saved);
    EXPECT_TRUE(model->documents().hasEdit(a)) << "the post-save edit was lost";
    EXPECT_EQ(Selection::path(core.selection()), b);
    const QImage saved(a);
    ASSERT_EQ(saved.size(), QSize(16, 8));
    EXPECT_EQ(saved.pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(saved.pixelColor(15, 0), QColor(Qt::red));
    EXPECT_EQ(QImage(b).pixelColor(0, 0), QColor(Qt::green));

    const auto *mime = QApplication::clipboard()->mimeData();
    ASSERT_TRUE(mime->hasImage());
    ASSERT_TRUE(mime->hasUrls());
    const QString exported = mime->urls().value(0).toLocalFile();
    EXPECT_TRUE(exported.startsWith(settings->tmpDir()));
    EXPECT_NE(exported, a);
    EXPECT_NE(exported, b);
    EXPECT_TRUE(QFileInfo::exists(exported));
    const QImage copied = QApplication::clipboard()->image();
    ASSERT_EQ(copied.size(), QSize(8, 16));
    // The save leaves A blue-left/red-right on disk; its later rotation is
    // blue-top/red-bottom in the temp export, unlike the selected green B.
    EXPECT_EQ(copied.pixelColor(4, 3), QColor(Qt::blue));
    EXPECT_EQ(copied.pixelColor(4, 12), QColor(Qt::red));
    EXPECT_EQ(QImage(exported).pixelColor(4, 3), QColor(Qt::blue));
    EXPECT_EQ(QImage(exported).pixelColor(4, 12), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    QApplication::clipboard()->clear();
    EXPECT_FALSE(QFileInfo::exists(exported));
}

TEST_F(TestClipboard, copyingAnimationsAndVideosDoesNotReadPixelsOnTheUi) {
    FreshSettings fresh;
    settings->setVideoPlayback(true);
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString dir = uniqueDir("copy-types");
    const QString animation = QDir(dir).filePath("anim.gif");
    const QString video = QDir(dir).filePath("clip.mp4");
    writeTestFile(animation,
                  QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                         "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                         "QEAA7"));
    writeTestFile(video, "video classified by its suffix; no frame needed for a file URL");
    for(const auto &file : {animation, video}) {
        SCOPED_TRACE(file.toStdString());
        ASSERT_TRUE(core.loadPath(file));
        ASSERT_TRUE(waitLoaded(core));
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        QApplication::clipboard()->setText("unchanged");
        const int uiDecodes = UiDecodePermit::unpermittedDecodes();
        core.transfer().copyFileClipboard();
        QCoreApplication::processEvents();
        EXPECT_TRUE(core.directoryModel()->documents().pixelsBusy());
        EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"))
            << "a cached animation was decoded or installed without its worker request";
        hold.release();
        ASSERT_TRUE(waitLoaded(core));
        const auto *mime = QApplication::clipboard()->mimeData();
        ASSERT_TRUE(mime->hasUrls());
        EXPECT_EQ(mime->urls().constFirst(), QUrl::fromLocalFile(file));
        if(file == animation) {
            ASSERT_TRUE(mime->hasImage());
            EXPECT_EQ(QApplication::clipboard()->image().size(), QSize(2, 2));
            EXPECT_EQ(QApplication::clipboard()->image().pixelColor(0, 0), QColor(Qt::red));
        } else {
            EXPECT_FALSE(mime->hasImage());
        }
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    }
}

TEST_F(TestClipboard, failedCopiesKeepTheClipboardAndReportFailure) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(waitLoaded(core));
    writeTestFile(file, "not an image");
    core.directoryModel()->unload(file);
    QApplication::clipboard()->setText("unchanged");
    const int successBefore = m_overlays.messageCalls;
    core.transfer().copyFileClipboard();
    ASSERT_TRUE(waitLoaded(core));
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
    EXPECT_EQ(m_overlays.errorCalls, 1);
    EXPECT_EQ(m_overlays.lastError, QStringLiteral("Could not open image"));
    EXPECT_EQ(m_overlays.messageCalls, successBefore);
}

TEST_F(TestClipboard, changingDirectoryOrClosingRetiresPendingClipboardResults) {
    const QString file = QDir(m_alpha).filePath("a.png");
    for(const bool close : {false, true}) {
        SCOPED_TRACE(close ? "close" : "directory change");
        WorkerPool pool(1);
        Core core(headlessDeps(pool));
        ASSERT_TRUE(core.loadPath(file));
        ASSERT_TRUE(waitLoaded(core));
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.directoryModel()->unload(file);
        QApplication::clipboard()->setText("unchanged");
        core.transfer().copyFileClipboard();
        if(close) {
            ASSERT_TRUE(QMetaObject::invokeMethod(&core, "close", Qt::DirectConnection));
        } else {
            ASSERT_TRUE(core.loadPath(m_beta));
        }
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(!core.directoryModel()->documents().pixelsBusy(), 10000);
        EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
        EXPECT_EQ(m_overlays.errorCalls, 0);
        if(close) {
            const int messagesBefore = m_overlays.messageCalls;
            core.transfer().copyFileClipboard();
            core.transfer().copyPathClipboard();
            coretest::drainEvents();
            EXPECT_FALSE(core.directoryModel()->documents().pixelsBusy());
            EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
            EXPECT_EQ(m_overlays.messageCalls, messagesBefore);
        }
    }
}

TEST_F(TestClipboard, destroyingTheCopyReceiverDiscardsAnAlreadyPostedPixelResult) {
    WorkerPool pool(1);
    EngineBridge bridge;
    auto deps = headlessDeps(pool);
    deps.bridge = &bridge;
    auto core = std::make_unique<Core>(deps);
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core->loadPath(file));
    ASSERT_TRUE(waitLoaded(*core));
    const auto model = core->directoryModel(); // keep the sender alive after its receiver dies
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    model->unload(file);
    QApplication::clipboard()->setText("unchanged");
    core->transfer().copyFileClipboard();
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model->documents().pixelsBusy());
    core.reset();
    coretest::drainEvents();
    EXPECT_FALSE(model->documents().pixelsBusy());
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("unchanged"));
}

TEST_F(TestClipboard, draggingAnUndecodedEntryStillOffersTheFile) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(waitLoaded(core));
    // far.png sits beyond the preload neighborhood: a.png preloads its
    // immediate neighbor (mid.png), never the far one — undecoded
    writeImage(QDir(m_alpha).filePath("mid.png"));
    const QString farPath = QDir(m_alpha).filePath("far.png");
    writeImage(farPath);
    EXPECT_TRUE(!core.directoryModel()->isLoaded(farPath))
        << "precondition broken: the far image is decoded, the test measures nothing";

    std::unique_ptr<QMimeData> mime(core.transfer().mimeDataForPaths({farPath}));

    EXPECT_TRUE(mime->hasUrls()) << "dragging an undecoded entry produced a mime without urls";
    EXPECT_EQ(mime->urls().constFirst(), QUrl::fromLocalFile(farPath));
}

// This observes Qt's pending deletion after an offscreen rejection, not an
// external XCB consumer. Source destruction must not destroy a still-live MIME;
// the platform's eventual QDrag deletion releases exactly its temporary PNG.
TEST_F(TestClipboard, destroyingTheDragSourceKeepsItsMimeUntilQtDeletesTheDrag) {
    WorkerPool pool(1);
    auto core = std::make_unique<Core>(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core->loadPath(file));
    ASSERT_TRUE(waitLoaded(*core));
    core->editing().flipH();
    ASSERT_TRUE(waitLoaded(*core));
    QObject *source = &core->transfer();
    core->transfer().onDraggedOut({file});

    // Observe either ownership arrangement so the old controller-parented
    // implementation reaches the destruction/file assertions below.
    auto drags = qApp->findChildren<QDrag *>();
    drags.append(core->findChildren<QDrag *>());
    QPointer<QDrag> pending;
    for(QDrag *drag : std::as_const(drags))
        if(drag->source() == source)
            pending = drag;
    ASSERT_TRUE(pending);
    const QString exported = pending->mimeData()->urls().value(0).toLocalFile();
    ASSERT_NE(exported, file);
    ASSERT_TRUE(QFileInfo::exists(exported));

    core.reset();
    EXPECT_TRUE(pending) << "source destruction reclaimed a platform-owned drag";
    EXPECT_TRUE(QFileInfo::exists(exported));
    if(pending) {
        EXPECT_EQ(pending->mimeData()->urls().value(0), QUrl::fromLocalFile(exported));
        EXPECT_EQ(QImage(exported).size(), QSize(8, 8));
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_FALSE(pending);
    EXPECT_FALSE(QFileInfo::exists(exported));
}

TEST_F(TestClipboard, destroyingTheDragSourceCancelsItsNestedEventLoop) {
    // Offscreen's drag() returns immediately. Run this case with -platform
    // minimal for Qt's real QSimpleDrag nested event loop; the test executable
    // never relaunches itself (the suite's R13 ownership rule).
    if(QGuiApplication::platformName() != QStringLiteral("minimal"))
        GTEST_SKIP() << "requires -platform minimal and this test's exact --gtest_filter";

    WorkerPool pool(1);
    auto core = std::make_unique<Core>(headlessDeps(pool));
    const QString file = QDir(m_alpha).filePath("a.png");
    ASSERT_TRUE(core->loadPath(file));
    ASSERT_TRUE(waitLoaded(*core));
    bool sourceDestroyed = false;
    bool watchdogFired = false;
    QObject receiver;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, &receiver, [&] {
        watchdogFired = true;
        QDrag::cancel(); // bound the failure if source destruction leaves exec stuck
    });
    QTimer::singleShot(0, &receiver, [&] {
        core.reset();
        sourceDestroyed = true;
    });
    watchdog.start(2000);
    core->transfer().onDraggedOut({file});
    watchdog.stop();
    EXPECT_TRUE(sourceDestroyed) << "the platform did not enter its nested event loop";
    EXPECT_FALSE(watchdogFired) << "source destruction left exec running until the watchdog canceled it";
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

// Qt owns each drag and its MIME until the platform completes the transfer.
// Offscreen rejects these drags; deferred deletion must reclaim them from both
// possible QObject owners. Native XCB's delayed consumer is outside this test.
TEST_F(TestClipboard, repeatedDragOutsRetainNothing) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(waitLoaded(core));
    const QString file = QDir(m_alpha).filePath("a.png");
    const int before = qApp->findChildren<QDrag *>().size();

    for(int i = 0; i < 8; ++i)
        core.transfer().onDraggedOut({file});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    EXPECT_TRUE(core.findChildren<QDrag *>().isEmpty());
    EXPECT_EQ(qApp->findChildren<QDrag *>().size(), before);
}

// The folder view's Ctrl+V: the clipboard holds file paths, the browsing
// directory is the destination. This is a different command from
// openFromClipboard (which SHOWS the clipboard's file), and the whole
// point of two tables declaring Ctrl+V is that each does its own kind of
// paste. The assertions are on the filesystem, not on the tables: what
// matters is that the files arrive and that nothing is copied onto itself.
TEST_F(TestClipboard, pastingFileUrlsPlacesThemInTheBrowsingDirectory) {
    const QString source = uniqueDir("paste-src");
    const QString dest = uniqueDir("paste-dest");
    const QString srcFile = source + QStringLiteral("/copied.png");
    writeImage(srcFile);

    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(waitLoaded(core));
    // make the destination the browsed directory
    EXPECT_TRUE(core.loadPath(dest)); // loadPath on a directory switches there
    EXPECT_TRUE(waitLoaded(core));

    QMimeData *mime = new QMimeData();
    mime->setUrls({QUrl::fromLocalFile(srcFile)});
    QApplication::clipboard()->setMimeData(mime);

    core.transfer().pasteFilesToCurrentDirectory();

    const QString pasted = dest + QStringLiteral("/copied.png");
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return QFileInfo::exists(pasted);
        },
        10000));
    EXPECT_TRUE(QFileInfo::exists(srcFile)) << "paste removed the source — that is a move";
    auto *remote = new QMimeData();
    remote->setUrls({QUrl(QStringLiteral("https://example.com/nope.png"))});
    QApplication::clipboard()->setMimeData(remote);
    core.transfer().pasteFilesToCurrentDirectory();
    QCoreApplication::processEvents();
    EXPECT_EQ(QDir(dest).entryList(QDir::Files), QStringList{QStringLiteral("copied.png")});
}

// A file already in the destination is skipped BEFORE interactiveCopy
// runs. copyFileTo would answer NOTHING_TO_DO on it, and interactiveCopy
// reports every non-SUCCESS result through showError — so without the
// filter, pressing Ctrl+V on a file that is already here surfaces
// "Nothing to do." as if it were a failure. The filesystem cannot show
// that difference (NOTHING_TO_DO changes nothing), so the assertion is on
// the overlay: a silent no-op, not an error.
TEST_F(TestClipboard, pastingAFileAlreadyInTheDirectoryIsSilent) {
    const QString dest = uniqueDir("paste-self");
    const QString file = dest + QStringLiteral("/here.png");
    writeImage(file);

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    EXPECT_TRUE(core.loadPath(file));
    EXPECT_TRUE(waitLoaded(core));

    QMimeData *mime = new QMimeData();
    mime->setUrls({QUrl::fromLocalFile(file)});
    QApplication::clipboard()->setMimeData(mime);

    core.transfer().pasteFilesToCurrentDirectory();
    coretest::drainEvents();

    EXPECT_TRUE(overlayFake.errorCalls == 0)
        << qPrintable(QStringLiteral("pasting into the same directory reported: ") + overlayFake.lastError);
    EXPECT_TRUE(QFileInfo::exists(file));
    EXPECT_TRUE(!QFileInfo::exists(dest + QStringLiteral("/here (1).png")))
        << "pasting a file into its own directory created a copy";
}

#include "clipboard_tests.moc"
