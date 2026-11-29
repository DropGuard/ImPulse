// Core-level navigation test. This is the layer where the folder-boundary
// setting is actually consumed, so it is where "the configured behavior happens"
// can be asserted end to end: key action -> ActionManager -> Core -> settings ->
// DirectoryManager -> engine.
//
// It builds a real MainWindow under the offscreen platform and initializes the
// same globals main.cpp does, because a half-wired app would prove nothing.
// That is this suite's identity, not a migration debt: the end-to-end chain
// (action -> window -> Core -> engine), the window-title projection, the crop
// panel, the grid selection and the tree teardown are window subjects — they
// stay here when other Core suites go headless.
// Navigation is triggered by emitting ActionManager::nextImage() — the very
// signal a bound key produces.

#include "gtest_qt.h"
#include <QtTest/QSignalSpy>
#ifdef Q_OS_WIN
#include <qt_windows.h> // CreateFileW: the exclusive lock is the platform's refusal channel
#endif
#include <QtTest/qtestcase.h>
#include <QQueue>
#include "utils/imagefactory.h"
#include "gui/overlays/imageinfooverlayproxy.h"
#include "gui/crop/cropcontroller.h"
#include "gui/overlayhost.h"
#include "gui/overlays/copyoverlay.h"
#include "gui/overlays/saveconfirmoverlay.h"
#include "gui/crop/cropoverlay.h"
#include "gui/overlays/floatingmessageproxy.h"
#include <utility>
#include <QApplication>

#include <cerrno>
#include <cstdio> // std::rename: the external rename below is what a file
                  // manager does, and QFile::rename is RENAME_NOREPLACE
#include <QSignalSpy>
#include <QThread>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <atomic>
#include <chrono>
#include <QTemporaryDir>
#include <QImage>
#include <QDir>
#include <QFile>

#include "core.h"
#include "settings.h"
#include "utils/fileoperations.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/directorymanager/enginebridge.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/dialogs/settingsdialog.h"
#include "gui/contextmenu.h"
#include "gui/windowshell.h"
#include "themestore.h"
#include "core_test_helpers.h"
#include "testhelpers.h"
#include "manual_scheduler.h"
#include "gui/customwidgets/floatingwidget.h"
#include "gui/customwidgets/floatingwidgetcontainer.h"
#include "gui/dialogs/resizedialog.h"
#include "gui/overlays/videocontrols.h"
#include "gui/crop/cropoverlay.h"
#include "gui/crop/croppanel.h"
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include "gui/overlays/clickzoneoverlay.h"
#include "gui/overlays/zoomindicatoroverlay.h"
#include "gui/panels/mainpanel/mainpanel.h"
#include "gui/viewers/imageviewerv2.h"
#include "gui/folderview/folderview.h"
#include "gui/folderview/fvoptionspopup.h"
#include "gui/folderview/foldergridview.h"
#include "gui/folderview/filesystemmodelcustom.h"
#include "gui/customwidgets/styledcombobox.h"
#include "gui/customwidgets/settingsidebar.h"
#include "gui/customwidgets/entryinfoitem.h"
#include "gui/customwidgets/iconwidget.h"
#include <QCheckBox>
#include <QSettings>

// The settings bus's pool wait, measured rather than asserted as a duration:
// the job releases itself at a deadline, so the narrow (owner-scoped) wait
// returns long before it and the old global wait could only return after it.
// A bound test, not a hang test.
class DeadlineJob : public PoolJob {
  public:
    DeadlineJob(std::atomic_bool *_gate, std::atomic_int *_holds) : m_gate(_gate), m_holds(_holds) {
    }
    void run() override {
        m_holds->store(1);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
        while(!m_gate->load() && std::chrono::steady_clock::now() < deadline)
            QThread::msleep(1);
        m_holds->store(0);
    }

  private:
    std::atomic_bool *m_gate;
    std::atomic_int *m_holds;
};

class TestCoreNav : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons; // the app's process-wide state, by construction
    QString m_base, m_alpha, m_beta;

    static bool sawDir(const QSignalSpy &spy, const QString &dir, int from = 0) {
        for(int i = from; i < spy.count(); ++i)
            if(spy.at(i).at(0).toString() == dir)
                return true;
        return false;
    }

    // 8x8 red PNG via the shared factory
    void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }

    void SetUp() override {
        // IsolatedHome redirected HOME and the config identity; the singletons
        // arrive with the AppSingletons member, so there is no list to keep in
        // sync here.
        EXPECT_TRUE(m_home.path() != nullptr);

        m_base = QDir(m_home.path()).filePath("nav");
        m_alpha = QDir(m_base).filePath("alpha");
        m_beta = QDir(m_base).filePath("beta");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        EXPECT_TRUE(QDir().mkpath(m_beta));
        writeImage(QDir(m_alpha).filePath("a.png"));
        writeImage(QDir(m_beta).filePath("b.png"));
    }

    QString uniqueDir(const QString &tag) {
        const QString dir = QDir(m_base).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }
};

TEST_F(TestCoreNav, titleFollowsTheProjection) {
    writeImage(QDir(m_base).filePath("t.png"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("t.png")));
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), QDir(m_base).filePath("t.png"), 10000);
    EXPECT_TRY_TRUE_TIMEOUT(core.mainWindow()->windowTitle().contains(QStringLiteral("t.png")), 10000);

    // the slideshow toggle rides the same wiring
    core.toggleSlideshow();
    EXPECT_TRY_TRUE_TIMEOUT(core.mainWindow()->windowTitle().contains(QStringLiteral("[slideshow]")), 10000);
    core.toggleSlideshow();
    EXPECT_TRY_TRUE_TIMEOUT(!core.mainWindow()->windowTitle().contains(QStringLiteral("[slideshow]")), 10000);
}

TEST_F(TestCoreNav, theDisplayedFileFollowsItsOwnRenameWhenAnOldNameIsReused) {
    settings->setSortingMode(SORT_NAME);
    const QString original = QDir(m_alpha).filePath("a.png");
    const QString other = QDir(m_alpha).filePath("b.png");
    const QString movedOther = QDir(m_alpha).filePath("c.png");
    writeImage(other);

    Core core;
    ASSERT_TRUE(core.loadPath(original));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == original, 10000);

    auto &bridge = EngineBridge::instance();
    const auto awaitNamesWithoutPumpingQt = [&bridge](const QStringList &expected) {
        QElapsedTimer deadline;
        deadline.start();
        while(deadline.elapsed() < 10000) {
            EngineBridge::Snapshot snapshot;
            if(bridge.readSnapshot(snapshot) && snapshot.session == bridge.session()) {
                QStringList names;
                for(const auto &file : snapshot.files)
                    names << file.name;
                if(names == expected)
                    return true;
            }
            QThread::msleep(2);
        }
        return false;
    };
    ASSERT_TRUE(QFile::rename(other, movedOther));
    ASSERT_TRUE(awaitNamesWithoutPumpingQt({"a.png", "c.png"}));
    ASSERT_TRUE(QFile::rename(original, other));
    ASSERT_TRUE(awaitNamesWithoutPumpingQt({"b.png", "c.png"}));

    EXPECT_EQ(core.currentFilePath(), original);
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() != original, 10000);
    EXPECT_EQ(core.currentFilePath(), other);
}

TEST_F(TestCoreNav, folderViewFollowsTheDirectoryState) {
    QDir().mkpath(QDir(m_base).filePath("projdir"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("projdir")));
    EXPECT_TRY_EQ_TIMEOUT(core.mainWindow()->getFolderView()->directoryPath(), QDir(m_base).filePath("projdir"), 10000);
}

// Every registered action does something: a constructed Core has connected
// each QAction's triggered signal. invokeAction resolves an action by
// triggering its QAction, so one without a connection shows in the keymap, can
// be bound and invoked, and does nothing. This replaced R12's text comparison
// of actionmanager.cpp against core.cpp's connectAction("...") strings: it asks
// the registry Core actually built, so it holds however the calls are written.
// connectAction is the only code that connects to an action's triggered
// signal (measured), and it records each name it wires. The other direction,
// a connectAction naming an unregistered action, is connectAction's own qFatal.
TEST_F(TestCoreNav, everyRegisteredActionIsConnectedByCore) {
    Core core;
    const QStringList names = actionManager->actionList();
    EXPECT_GE(names.size(), 75) << "the registry is nearly empty: this test would pass without looking";
    for(const QString &name : names) {
        EXPECT_TRUE(actionManager->isConnected(name))
            << qPrintable(QStringLiteral("registered action is never connected: ") + name +
                          QStringLiteral(" (add the connectAction in Core, or remove the row from actions_table.h)"));
    }
}

TEST_F(TestCoreNav, cropSurfaceHintsItsKeys) {
    writeImage(QDir(m_base).filePath("cropkeys.png"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("cropkeys.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    auto *panel = core.mainWindow()->findChild<CropPanel *>();
    ASSERT_TRUE(panel);

    EXPECT_TRUE(
        panel->findChild<QPushButton *>(QStringLiteral("cropButton"))->text().contains(QLatin1String("[Enter]")))
        << "the crop button carries no key hint";
    EXPECT_TRUE(!panel->findChild<QPushButton *>(QStringLiteral("cropSaveButton"))
                     ->text()
                     .contains(QLatin1String("[Shift+Enter]")))
        << "the disk-writing button still advertises a key";
    EXPECT_TRUE(
        panel->findChild<QPushButton *>(QStringLiteral("cancelButton"))->text().contains(QLatin1String("[Esc]")))
        << "the cancel button carries no key hint";

    auto *combo = panel->findChild<QComboBox *>(QStringLiteral("ARcomboBox"));
    ASSERT_TRUE(combo);
    EXPECT_EQ(combo->currentIndex(), 0); // Free: reset on image change
    EXPECT_EQ(combo->count(), 7);        // Free | Custom | Current Image | This Screen | 1:1 | 4:3 | 16:9

    // the hand-typed ratio's fields belong to Custom alone: hidden under
    // every other preset, visible only while it is the chosen one — and
    // they keep their own values instead of being seeded into confusion
    auto *arInput = panel->findChild<QWidget *>(QStringLiteral("ARInputWidget"));
    ASSERT_TRUE(arInput);
    EXPECT_TRUE(!arInput->isVisible()) << "the custom-ratio fields leak into the Free preset";
    combo->setCurrentIndex(1); // Custom
    EXPECT_TRUE(arInput->isVisible()) << "choosing Custom did not reveal its fields";
    combo->setCurrentIndex(4); // 1:1
    EXPECT_TRUE(!arInput->isVisible()) << "the custom-ratio fields leak into a numeric preset";
    combo->setCurrentIndex(0); // back to Free
    EXPECT_EQ(combo->currentIndex(), 0);

    auto *overlay = core.mainWindow()->findChild<CropOverlay *>();
    ASSERT_TRUE(overlay);

    // the keyboard's Apply is the in-memory crop and nothing else: the
    // Enter lands on the tool signal, and no bare key reaches the
    // disk-writing signal. (A REAL subset first: a whole-image selection
    // is refused by design — cropping everything changes no pixels — so
    // the boxes drive one row/column off.)
    auto *widthBox = panel->findChild<QSpinBox *>(QStringLiteral("width"));
    auto *heightBox = panel->findChild<QSpinBox *>(QStringLiteral("height"));
    ASSERT_TRUE(widthBox && heightBox);
    EXPECT_TRUE(widthBox->maximum() > 1 && heightBox->maximum() > 1)
        << "precondition broken: the fixture image is too small to crop";
    const int originalWidth = widthBox->maximum();
    const int originalHeight = heightBox->maximum();
    widthBox->setValue(originalWidth - 1);
    heightBox->setValue(originalHeight - 1);

    QSignalSpy applied(panel, &CropPanel::crop);
    QSignalSpy savedToDisk(panel, &CropPanel::cropAndSave);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, coretest::scanCodeFor(QStringLiteral("Enter")),
                    0u, 0u);
    QApplication::sendEvent(overlay, &enter);
    EXPECT_EQ(applied.count(), 1);     // the subset existed, and the answer fired
    EXPECT_EQ(savedToDisk.count(), 0); // the bare key never writes

    // Apply does not dismiss: the surface stays open and, once the
    // applied crop settles into the viewer, the selection becomes the
    // whole new image — re-cropping is dragging again, no key needed
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    // the crop computes on the pool: the readout's bounds follow the image
    // only once it lands (the value boxes were set by this test, so waiting
    // on them proves nothing)
    ASSERT_TRY_TRUE_TIMEOUT(widthBox->maximum() == originalWidth - 1 && heightBox->maximum() == originalHeight - 1,
                            10000);
    EXPECT_TRY_EQ_TIMEOUT(widthBox->value(), originalWidth - 1, 10000);
    EXPECT_TRY_EQ_TIMEOUT(heightBox->value(), originalHeight - 1, 10000);
    EXPECT_EQ(widthBox->maximum(), originalWidth - 1); // the readout tracks the new ground truth
    EXPECT_EQ(heightBox->maximum(), originalHeight - 1);

    // the save chord, pressed while a selection stands, commits the crop
    // and writes — end to end, disk included, from the surface that
    // never left
    widthBox->setValue(widthBox->maximum() - 1);
    heightBox->setValue(heightBox->maximum() - 1);

    QSignalSpy applied2(panel, &CropPanel::crop);
    QKeyEvent ctrlS(QEvent::KeyPress, Qt::Key_S, Qt::ControlModifier, coretest::scanCodeFor(QStringLiteral("S")), 0u,
                    0u);
    QApplication::sendEvent(overlay, &ctrlS);
    EXPECT_EQ(applied2.count(), 1); // the chord commits the pending crop...
    EXPECT_TRY_EQ_TIMEOUT(QImage(QDir(m_base).filePath("cropkeys.png")).size(),
                          QSize(originalWidth - 2, originalHeight - 2), 10000); // ...and writes it
    EXPECT_TRUE(core.mainWindow()->crop()->isActive())
        << "the write went through the global save action, which does not own the surface — Esc is the only exit";
}

// free zoom works mechanically on images that fit the viewport (small
// images included): + steps 1.0 -> 1.2 -> 1.44. Switching to a nominal
// fit mode collapses the free zoom back to that mode's scale — the
// FIT_FREE-is-ephemeral contract the mode-is-intent law rests on.
TEST_F(TestCoreNav, zoomInWorksAndFitSwitchCollapsesFreeZoom) {
    QImage img(400, 300, QImage::Format_RGB32);
    img.fill(Qt::magenta);
    EXPECT_TRUE(img.save(QDir(m_base).filePath("small.png"), "PNG"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("small.png")));
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), QDir(m_base).filePath("small.png"), 10000);
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *viewer = core.mainWindow()->findChild<ViewerWidget *>();
    ASSERT_TRUE(viewer);
    core.mainWindow()->fitOriginal();
    EXPECT_TRY_EQ_TIMEOUT(viewer->fitMode(), FIT_ORIGINAL, 5000);
    EXPECT_TRUE(qFuzzyCompare(viewer->currentScale(), 1.0f));

    viewer->zoomIn();
    EXPECT_TRUE(qFuzzyCompare(viewer->currentScale(), 1.2f));
    viewer->zoomIn();
    EXPECT_TRUE(qFuzzyCompare(viewer->currentScale(), 1.44f));

    core.mainWindow()->switchFitMode();
    EXPECT_TRY_EQ_TIMEOUT(viewer->fitMode(), FIT_WINDOW, 5000);
    EXPECT_TRUE(qFuzzyCompare(viewer->currentScale(), 1.0f));
}

TEST_F(TestCoreNav, preloaderFollowsTheDirectionOfTravel) {
    settings->setUsePreloader(true);
    EXPECT_TRUE(settings->usePreloader());

    // four files so both directions have an uncached neighbor to prove
    // themselves with: forward from c reaches d, backward from d reaches b
    QString seq = QDir(m_base).filePath("seq");
    EXPECT_TRUE(QDir().mkpath(seq));
    QStringList files;
    for(const char *n : {"a", "b", "c", "d"}) {
        const QString path = QDir(seq).filePath(QString(n) + ".png");
        writeImage(path);
        files << path;
    }

    // The bridge this test watches must be the one Core drives. Before
    // Deps these were the same object only because both reached for the
    // process-wide singleton; now the link is explicit, and a Core built
    // without the bridge would make every wait below time out.
    EngineBridge bridge;
    QSignalSpy listed(&bridge, &EngineBridge::dirListed);
    EXPECT_TRUE(listed.isValid());

    Core::Deps deps;
    deps.bridge = &bridge;
    Core core(deps);
    EXPECT_TRUE(core.loadPath(files.at(0)));
    EXPECT_TRY_TRUE_TIMEOUT(sawDir(listed, seq), 10000);
    // the cold-open load rides whenListed: it fires against a landed
    // listing, so the first preload has a real neighbor to decode

    // one flip forward: from b the forward neighbor c decodes
    actionManager->action("nextImage")->trigger();
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), files.at(1), 10000);
    EXPECT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(files.at(2)), 10000);

    // another flip forward: from c the forward neighbor is d
    actionManager->action("nextImage")->trigger();
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), files.at(2), 10000);
    EXPECT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(files.at(3)), 10000);

    // jump to the last file: still a forward move, so the backward
    // neighbor b must not decode — and the cache trim drops it
    EXPECT_TRUE(core.loadPath(files.at(3)));
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), files.at(3), 10000);
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(!core.directoryModel()->isLoaded(files.at(1)));

    // one backward move: the preload must follow the travel direction and
    // decode b, which a forward-facing policy would never have touched
    actionManager->action("prevImage")->trigger();
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), files.at(2), 10000);
    EXPECT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(files.at(1)), 10000);
}

// The full-res upgrade is a dwell decision, not a reflex: a file that
// holds the view gets its full-res pass after the dwell, and a file the
// flight left behind never starts one. Before the dwell, every
// intermediate file of a flight queued an upgrade the next flip made
// stale — measured at 5-19 zombies per flight, each burning 150-250ms of
// decode on exactly the cores the flight's own decodes need (flipbench on
// taskset-constrained cores, 2026-11-19: per-flip display latency ran to
// ~1s at 2 cores).
TEST_F(TestCoreNav, theFullResUpgradeWaitsForTheDwell) {
    // The dwell is a decision, not a duration: a tier-1 frame landing for the
    // file on screen SCHEDULES its full-res upgrade; when that deferred task
    // runs, it upgrades only if the file still holds the view. The scheduler
    // is handed in, so this test owns time: nothing fires until it says so.
    // That replaces the old wall-clock pin (sleep, then assert the tier gap
    // was >= 300 ms), which could not tell a late upgrade from a lost one and
    // twice went red on a loaded Windows box. It also pins the half the old
    // test had to leave out — a file left behind mid-flight never upgrades —
    // because the left-behind dwells now fire at a moment the test chooses,
    // not inside a pickup-vs-clearPool race.
    settings->setUsePreloader(true);
    QString dir = QDir(m_base).filePath("dwell");
    EXPECT_TRUE(QDir().mkpath(dir));
    QStringList files;
    for(const char *n : {"a", "b", "c"}) {
        const QString path = QDir(dir).filePath(QString(n) + ".jpg");
        EXPECT_TRUE(makeImageFile(path, QSize(3000, 2000), "JPG"));
        files << path;
    }

    EngineBridge bridge;
    QSignalSpy listed(&bridge, &EngineBridge::dirListed);
    ManualScheduler scheduler;
    Core::Deps deps;
    deps.bridge = &bridge;
    deps.scheduler = &scheduler;
    Core core(deps);

    QHash<QString, int> scaledFrames, fullFrames;
    QObject::connect(core.directoryModel().get(), &DirectoryModel::imageReady,
                     [&](std::shared_ptr<Image>, const QString &path, bool scaled) {
                         ++(scaled ? scaledFrames : fullFrames)[path];
                     });
    const auto tally = [&] {
        QString out;
        for(const QString &f : std::as_const(files))
            out += QStringLiteral(" %1:scaled=%2,full=%3")
                       .arg(QFileInfo(f).fileName())
                       .arg(scaledFrames.value(f))
                       .arg(fullFrames.value(f));
        return out.toStdString() + " pending=" + std::to_string(scheduler.pending().size());
    };

    ASSERT_TRUE(core.loadPath(files.at(0)));
    ASSERT_TRY_TRUE_TIMEOUT(sawDir(listed, dir), 10000);
    // a is on screen at tier 1 before the flight starts: its dwell is pending
    ASSERT_TRY_TRUE_TIMEOUT(scaledFrames.value(files.at(0)) == 1, 10000) << tally();

    // b is passed mid-flight; c holds the view. Whatever b's tier-1 did,
    // the flight settles with every dwell still unfired.
    actionManager->action("nextImage")->trigger();
    ASSERT_EQ(core.currentFilePath(), files.at(1));
    actionManager->action("nextImage")->trigger();
    ASSERT_EQ(core.currentFilePath(), files.at(2));
    ASSERT_TRY_TRUE_TIMEOUT(scaledFrames.value(files.at(2)) == 1 && core.isSettled(), 10000) << tally();

    // Before any dwell elapses, no file has been upgraded: the upgrade is
    // deferred, not started. Every deferral is the dwell's length.
    EXPECT_TRUE(fullFrames.isEmpty()) << "a full-res pass ran before any dwell elapsed:" << tally();
    ASSERT_GE(scheduler.pending().size(), 2u) << "a's and c's tier-1 frames scheduled no dwell:" << tally();
    for(const auto &deferred : scheduler.pending())
        EXPECT_GE(deferred.ms, 300) << "a dwell shorter than the flight it exists to outlast";

    // The dwells elapse. Only the file that held the view upgrades.
    scheduler.fireAll();
    ASSERT_TRY_TRUE_TIMEOUT(fullFrames.value(files.at(2)) == 1 && core.isSettled(), 10000) << tally();
    EXPECT_EQ(fullFrames.value(files.at(0)), 0) << "a, left before its dwell elapsed, was upgraded:" << tally();
    EXPECT_EQ(fullFrames.value(files.at(1)), 0) << "b, passed mid-flight, was upgraded:" << tally();
    EXPECT_TRUE(scheduler.pending().empty()) << "the full-res frame scheduled another dwell:" << tally();
}

// A cold open whose file does not decode must still show the window. The
// reveal was owned by the first READY frame alone; a failed load closed the
// view and announced itself, but never cleared the pending reveal, so the
// window main deliberately held back stayed hidden with the error in it.
TEST_F(TestCoreNav, coldOpenOfAnUndecodableFileStillRevealsTheWindow) {
    const QString dir = uniqueDir("coldbroken");
    const QString broken = QDir(dir).filePath("broken.png");
    {
        QFile file(broken);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write("this is not a png"), 0);
    }
    Core core;
    ASSERT_FALSE(core.mainWindow()->isVisible());
    ASSERT_TRUE(core.loadPath(broken));
    ASSERT_TRUE(core.firstFramePending());
    if(!core.firstFramePending()) // main's tail
        core.showGui();
    ASSERT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    EXPECT_TRUE(core.mainWindow()->isVisible()) << "the failed first load left the window hidden";
    EXPECT_EQ(core.currentFilePath(), broken);
}

// Opening a file is a navigation like any other: the tier-1 decode runs on
// the pool and the frame arrives as imageReady. It used to take the
// synchronous branch of loadFileIndex, a full-resolution decode on the UI
// thread for every open from the command line or a file manager.
TEST_F(TestCoreNav, openingAFileDecodesNothingOnTheUiThread) {
    const QString dir = uniqueDir("opennosync");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);
    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(a), 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), 0) << "the cold open decoded on the UI thread";
    // and a warm open in the same directory
    ASSERT_TRUE(core.loadPath(b));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(b), 10000);
    EXPECT_EQ(core.currentFilePath(), b);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), 0) << "the warm open decoded on the UI thread";
}

// The file the user names is listed by its content, not its name: the engine
// reads its head past the extension whitelist (scan.rs, meta::sniff), so a
// renamed image opens cold, and warm too — a folder already open is reopened
// with the name, since only an open carries it to the engine.
TEST_F(TestCoreNav, aNamedImageWithAnUnlistedExtensionOpensByItsContent) {
    const QString dir = uniqueDir("namedsniff");
    const QString a = QDir(dir).filePath("a.png");
    writeImage(a);
    const QString coldPng = QDir(dir).filePath("cold.png");
    const QString warmPng = QDir(dir).filePath("warm.png");
    writeImage(coldPng);
    writeImage(warmPng);
    const QString cold = QDir(dir).filePath("cold.dat");
    const QString warm = QDir(dir).filePath("warm.dat");
    ASSERT_TRUE(QFile::rename(coldPng, cold));
    ASSERT_TRUE(QFile::rename(warmPng, warm));

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(cold));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(cold), 10000);
    EXPECT_EQ(core.currentFilePath(), cold);

    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == a, 10000);
    ASSERT_TRUE(core.loadPath(warm));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(warm), 10000);
    EXPECT_EQ(core.currentFilePath(), warm);
    EXPECT_EQ(overlayFake.errorCalls, 0) << qPrintable(overlayFake.lastError);
}

// ...and a file whose content is not an image is refused by the same decision,
// whatever it is called: it never joins the listing, and the open says so.
TEST_F(TestCoreNav, aNamedFileThatIsNotAnImageIsRefused) {
    const QString dir = uniqueDir("namedtext");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(overlayFake.lastError.contains(txt)) << qPrintable(overlayFake.lastError);
    EXPECT_EQ(core.directoryModel()->listing().indexOfFile(txt), -1);
    EXPECT_NE(core.currentFilePath(), txt);
}

// The first frame of a named open no longer waits for enumeration: the decode
// is submitted while the engine is still scanning, and the landing adopts the
// row afterwards. Straight-line after the open, no event has been processed, so
// the landing provably has not happened and the decode provably has.
TEST_F(TestCoreNav, aColdOpenSubmitsTheFirstFrameBeforeTheListingLands) {
    const QString dir = uniqueDir("firstframe");
    const QString file = QDir(dir).filePath("first.png");
    writeImage(file);

    Core core;
    ASSERT_TRUE(core.loadPath(file));
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_FALSE(core.directoryModel()->listing().containsFile(file));
    EXPECT_FALSE(core.directoryModel()->listing().isSettled());
    EXPECT_TRUE(core.directoryModel()->loaderBusy()) << "the cold open waited for its listing";
    EXPECT_TRUE(core.firstFramePending());

    // the landing adopts: the row exists, the open completes, the frame stays
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(core.directoryModel()->listing().containsFile(file));
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_TRUE(core.directoryModel()->isLoaded(file));
}

// A refused name is retired, not merely hidden: the provisional path stops
// being current, nothing stays cached under it, and no load is left in flight.
TEST_F(TestCoreNav, aRefusedNamedOpenRetiresItsProvisionalFrame) {
    const QString dir = uniqueDir("refusednamed");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    EXPECT_EQ(core.currentFilePath(), txt); // provisional, from the open

    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(overlayFake.lastError.contains(txt));
    EXPECT_TRUE(core.currentFilePath().isEmpty()) << "the refused path stayed current";
    EXPECT_FALSE(core.directoryModel()->cachedImage(txt)) << "the refused frame stayed cached";
    EXPECT_EQ(core.directoryModel()->listing().indexOfFile(txt), -1);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(core.directoryModel()->loaderBusy()) << "a decode outlived the refusal";
}

// Opening the same file twice while its listing is in flight arms the same
// landing twice. The second arm must not mistake the first adoption's frame for
// an obsolete open and retire it.
TEST_F(TestCoreNav, aDuplicateColdOpenAdoptsTheSameFrameTwice) {
    const QString dir = uniqueDir("doubleopen");
    const QString file = QDir(dir).filePath("twice.png");
    writeImage(file);

    Core core;
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_TRUE(core.directoryModel()->listing().containsFile(file));
    EXPECT_TRUE(core.directoryModel()->isLoaded(file));
}

// The engine accepted the open and then failed its own scan: no landing will
// ever adopt the name, so the provisional frame is retired when the failure
// arrives. (The arrival itself is the engine's timing; the test drives the
// production signal, as the overlay tests drive loadFailed.)
TEST_F(TestCoreNav, anEngineOpenFailureRetiresTheProvisionalFrame) {
    const QString dir = uniqueDir("openfail");
    const QString file = QDir(dir).filePath("victim.png");
    writeImage(file);

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(file));
    EXPECT_EQ(core.currentFilePath(), file); // provisional

    emit core.directoryModel()->listing().loadingFailed(dir);
    EXPECT_TRUE(core.currentFilePath().isEmpty());
    EXPECT_FALSE(core.directoryModel()->isLoaded(file));
    EXPECT_TRUE(overlayFake.lastError.contains(dir)) << qPrintable(overlayFake.lastError);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
}

// A row step issued while the named open's row is still landing is queued, not
// run against the previous listing and not dropped. Straight-line after the
// open, the landing provably has not happened, so this is the window itself.
TEST_F(TestCoreNav, aRowStepIssuedDuringTheColdOpenRunsAtTheLanding) {
    const QString dir = uniqueDir("coldstep");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);

    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_EQ(core.currentFilePath(), a);
    ASSERT_FALSE(core.directoryModel()->listing().containsFile(a));
    actionManager->action("nextImage")->trigger();
    EXPECT_EQ(core.currentFilePath(), a) << "the step ran before its row existed";

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), b);
    EXPECT_TRUE(core.directoryModel()->isLoaded(b));
}

// A queued step is retired with the name it waited on: a refusal has no rows
// to step to.
TEST_F(TestCoreNav, aRowStepWaitingOnARefusedNameIsRetired) {
    const QString dir = uniqueDir("coldretire");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    actionManager->action("nextImage")->trigger();

    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(core.currentFilePath().isEmpty()) << "the retired step landed on a row anyway";
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
}

// Showing an image hands its EXIF to the info overlay, and the tags were read
// lazily on that first ask: an Exiv2 open and parse of the file on the UI
// thread for every image shown, decoded on the pool or not. The read belongs
// with the decode, on the worker, so the frame arrives with its metadata.
TEST_F(TestCoreNav, showingAnImageReadsNoExifOnTheUiThread) {
    const QString dir = uniqueDir("exifoffui");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);
    const int before = DocumentInfo::guiThreadExifReads();
    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_TRUE(core.directoryModel()->isLoaded(a));
    EXPECT_EQ(DocumentInfo::guiThreadExifReads(), before) << "the cold open read EXIF on the UI thread";
    ASSERT_TRUE(core.loadPath(b));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == b, 10000);
    EXPECT_EQ(DocumentInfo::guiThreadExifReads(), before) << "the next open read EXIF on the UI thread";
}

// WindowShell's fullscreen and windowed switches and its pre-show resize each
// ended in qApp->processEvents(): "try to repaint sooner". It bought no paint
// (a show schedules its own), only every queued and input event nested inside
// the switch, including the key-repeat of the very shortcut that toggles
// fullscreen, which re-entered triggerFullScreen half-way through. Each call
// now does its work and returns; the probe proves the queued call is real by
// running once the loop gets control back.
TEST_F(TestCoreNav, windowShellSwitchesRunNoEventLoopInsideThemselves) {
    const QString dir = uniqueDir("shellnoloop");
    writeImage(QDir(dir).filePath("a.png"));
    Core core;
    ASSERT_TRUE(core.loadPath(QDir(dir).filePath("a.png")));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.mainWindow()->isVisible(), 10000);
    WindowShell *shell = core.mainWindow()->shell();
    ASSERT_TRUE(shell);
    const auto probe = [&](const char *what, const std::function<void()> &call) {
        int ran = 0;
        QMetaObject::invokeMethod(
            core.mainWindow(),
            [&] {
                ++ran;
            },
            Qt::QueuedConnection);
        call();
        EXPECT_EQ(ran, 0) << what << " ran queued work nested inside itself";
        QCoreApplication::processEvents();
        EXPECT_EQ(ran, 1) << what << ": the probe's queued call never ran - this pin would pass vacuously";
    };
    probe("showFullScreen", [&] {
        shell->showFullScreen();
    });
    probe("showWindowed", [&] {
        shell->showWindowed();
    });
    probe("preShowResize", [&] {
        shell->preShowResize(QSize(320, 200));
    });
}

// 14a61f7a armed the cold open to the listing landing but left main's
// unconditional showGui in place: the window appeared empty first and the
// image arrived after. The reveal belongs to the first ready frame.
TEST_F(TestCoreNav, coldOpenKeepsTheWindowHiddenUntilTheFirstFrame) {
    QString dir = QDir(m_base).filePath("waitfirst");
    EXPECT_TRUE(QDir().mkpath(dir));
    QStringList files;
    for(const char *n : {"one", "two"}) {
        const QString path = QDir(dir).filePath(QString(n) + ".png");
        writeImage(path);
        files << path;
    }

    Core core;
    EXPECT_TRUE(!core.mainWindow()->isVisible());
    EXPECT_TRUE(core.loadPath(files.at(0)));
    EXPECT_TRUE(core.firstFramePending());
    // main's tail, faithfully: show only when nothing is pending
    if(!core.firstFramePending())
        core.showGui();
    EXPECT_TRUE(!core.mainWindow()->isVisible());

    EXPECT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    EXPECT_TRUE(core.mainWindow()->isVisible());
    EXPECT_EQ(core.currentFilePath(), files.at(0));
    // the heavy panels arrive with the window's own first show (shownOnce,
    // not a timer): crop panel existence is the probe — it is built in
    // setupFullUi and nowhere else
    EXPECT_TRY_TRUE_TIMEOUT(core.mainWindow()->findChild<CropPanel *>(), 10000);
}

// The scaling timing contract: requests are suppressed while the window
// is hidden (cold open), and the show itself triggers the fresh pass —
// "window ready, then act" — instead of leaking a visibility query into
// Core.
TEST_F(TestCoreNav, scalingWaitsForTheWindowThenActs) {
    QString dir = QDir(m_base).filePath("scalingtiming");
    EXPECT_TRUE(QDir().mkpath(dir));
    // a large image: at fit-window it is DOWNSCALED (scale < 1) — the one
    // shape requestScaling actually serves; an 8x8 fixture would sit at
    // scale 1.0 and legitimately request nothing
    const QString path = QDir(dir).filePath("s.png");
    QImage big(2000, 1200, QImage::Format_RGB32);
    big.fill(Qt::darkCyan);
    EXPECT_TRUE(big.save(path, "PNG"));

    Core core;
    EXPECT_TRUE(core.loadPath(path));
    EXPECT_TRUE(!core.mainWindow()->isVisible()); // hidden at load: the frame has not arrived
    auto *viewer = core.mainWindow()->viewer();
    QSignalSpy requests(viewer, &ViewerWidget::scalingRequested);
    EXPECT_TRUE(requests.isValid());

    // the frame arrives (the QTRY pumps the loop): the handshake raises
    // the window, and the show itself triggers the fresh scaling pass
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), path, 10000);
    EXPECT_TRY_TRUE_TIMEOUT(core.mainWindow()->isVisible(), 10000);
    EXPECT_TRY_TRUE_TIMEOUT(requests.count() >= 1, 10000); // ready → act
}

TEST_F(TestCoreNav, gotoAdjacentAtFolderEndEntersNextFolder) {
    settings->setFolderEndAction(FOLDER_END_GOTO_ADJACENT);
    EXPECT_TRUE(settings->folderEndAction() == FOLDER_END_GOTO_ADJACENT);

    QSignalSpy listed(&EngineBridge::instance(), &EngineBridge::dirListed);
    EXPECT_TRUE(listed.isValid());

    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    // opening a file defers the folder listing until the image is ready
    EXPECT_TRY_TRUE_TIMEOUT(sawDir(listed, m_alpha), 10000);
    EXPECT_EQ(core.currentFilePath(), QDir(m_alpha).filePath("a.png"));

    const int before = listed.count();
    actionManager->action("nextImage")->trigger();
    EXPECT_TRY_TRUE_TIMEOUT(sawDir(listed, m_beta, before), 10000);
    // it must land on the new folder's image, not on whatever the previous
    // folder's mirror still had at index 0
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), QDir(m_beta).filePath("b.png"), 10000);
}

TEST_F(TestCoreNav, noActionAtFolderEndStaysInThisFolder) {
    settings->setFolderEndAction(FOLDER_END_NO_ACTION);
    EXPECT_TRUE(settings->folderEndAction() == FOLDER_END_NO_ACTION);

    QSignalSpy listed(&EngineBridge::instance(), &EngineBridge::dirListed);
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRY_TRUE_TIMEOUT(sawDir(listed, m_alpha), 10000);

    const int before = listed.count();
    actionManager->action("nextImage")->trigger();
    // settled = nothing outstanding *and* no deferred hop armed; the old
    // 500ms sleep could only hope the 40ms one was slow enough to be seen
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(listed.count(), before);
    EXPECT_TRUE(!sawDir(listed, m_beta, before));
    EXPECT_EQ(core.currentFilePath(), QDir(m_alpha).filePath("a.png"));
}

TEST_F(TestCoreNav, setWallpaperDispatchesTheSelectedStaticPathToTheInjectedSink) {
    FreshSettings fresh;
    const QString wpBase = QDir(m_home.path()).filePath("wp");
    ASSERT_TRUE(QDir().mkpath(wpBase));
    const QString img = QDir(wpBase).filePath("w.png");
    writeImage(img);

    // A desktop-session variable is not isolation: Windows ignores it and
    // changes the real wallpaper. Intercept the effect on every platform,
    // including the successful path, not just a precondition expected to fail.
    QStringList applied;
    Core::Deps deps;
    deps.applyWallpaper = [&applied](const QString &path) {
        applied.append(path);
    };
    Core core(deps);
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_NE(core.directoryModel()->cachedImage(img), nullptr);
    ASSERT_EQ(core.selection().selectedPath(), img);

    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    core.setWallpaper();
    EXPECT_EQ(applied, QStringList{img});
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

// Set-as-wallpaper on a file that is listed but does not decode must not
// crash. It used to inspect the type through a full-image lookup, which for a
// broken file decoded on the UI thread, returned null and dereferenced
// it. The type now comes from what the model holds: nothing held is "not a
// static image", so the broken file is refused before the effect sink.
// A recording sink keeps even a regressed type check away from the real desktop.
TEST_F(TestCoreNav, setWallpaperOnAnUndecodableFileIsASafeRefusal) {
    FreshSettings fresh;

    const QString wpBase = QDir(m_home.path()).filePath("wpbroken");
    EXPECT_TRUE(QDir().mkpath(wpBase));
    const QString broken = QDir(wpBase).filePath("b.png");
    {
        QFile file(broken);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write("this is not a png"), 0);
    }

    QStringList applied;
    coretest::FakeOverlayHost overlays;
    Core::Deps deps;
    deps.overlays = &overlays;
    deps.applyWallpaper = [&applied](const QString &path) {
        applied.append(path);
    };
    Core core(deps);
    ASSERT_TRUE(core.loadPath(broken));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(core.selection().selectedPath(), broken);

    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    const int messages = overlays.messageCalls;
    core.setWallpaper(); // must refuse before the injected effect too
    EXPECT_TRUE(applied.isEmpty());
    EXPECT_EQ(overlays.messageCalls, messages + 1);
    EXPECT_EQ(overlays.lastMessage, QStringLiteral("Set wallpaper: file not supported"));
    EXPECT_EQ(core.currentFilePath(), broken);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

// Core's file-operation and directory-navigation members: gcov reports
// execution_count == 0 for moveCurrentFile, copyCurrentFile, onDropIn,
// prevDirectory, nextDirectory, loadParentDir and toggleSlideshow. Each is
// asserted on disk state and on currentFilePath, and the collision paths
// run through the scripted IUserInteractions seam rather than a dialog.
// The directories are created per test: siblingDirectory() below needs a
// parent holding exactly two children, and this class's shared alpha/base
// accumulate files and directories from every earlier test.
TEST_F(TestCoreNav, adjacentDirectoryNavigationMovesBetweenSiblingFolders) {
    const QString parent = uniqueDir("adjparent");
    const QString dirA = parent + QStringLiteral("/aaa");
    const QString dirB = parent + QStringLiteral("/bbb");
    QDir().mkpath(dirA);
    QDir().mkpath(dirB);
    writeImage(dirA + QStringLiteral("/one.png"));
    writeImage(dirB + QStringLiteral("/two.png"));

    Core core;
    EXPECT_TRUE(core.loadPath(dirB + QStringLiteral("/two.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.directoryModel()->listing().directoryPath(), dirB);

    core.prevDirectory(false);
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), dirA + QStringLiteral("/one.png"));
    EXPECT_EQ(core.directoryModel()->listing().directoryPath(), dirA);

    core.nextDirectory();
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), dirB + QStringLiteral("/two.png"));

    // selectLast is the folder-view contract: arriving from the end of a
    // folder must land on the last file, not the first
    core.prevDirectory(true);
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), dirA + QStringLiteral("/one.png"));
}

// The neighbours arrive after the listing, so a folder key pressed the moment a
// folder opens (an empty folder sits at its boundary from the start) waits for
// them: it neither reports a boundary that is not there nor jumps on the
// previous folder's answer.
TEST_F(TestCoreNav, aFolderKeyPressedBeforeTheNeighboursArriveWaitsForThem) {
    const QString parent = uniqueDir("adjearly");
    const QString dirA = parent + QStringLiteral("/aaa");
    const QString dirB = parent + QStringLiteral("/bbb");
    const QString dirC = parent + QStringLiteral("/ccc");
    for(const QString &dir : {dirA, dirB, dirC})
        QDir().mkpath(dir);
    writeImage(dirA + QStringLiteral("/one.png"));
    writeImage(dirB + QStringLiteral("/two.png"));
    writeImage(dirC + QStringLiteral("/three.png"));

    Core core;
    EXPECT_TRUE(core.loadPath(dirA + QStringLiteral("/one.png")));
    core.nextDirectory(); // no snapshot yet: nothing about aaa's neighbours is known
    EXPECT_FALSE(core.isSettled());
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == dirB + QStringLiteral("/two.png"), 10000);
    // and again at once: bbb's own neighbours, never aaa's
    core.nextDirectory();
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == dirC + QStringLiteral("/three.png"), 10000);
}

// The neighbours are the engine's open-time capture, and the parent is not
// watched: a sibling renamed after this folder opened keeps being offered, and
// the open that answers it fails at the synchronous usability check. One
// recompute — the folder re-open, which is when the engine reads the parent
// again — is worth a keypress: the command lands on whatever now sorts
// adjacent, and no error is reported for an answer it recovered from.
TEST_F(TestCoreNav, aSiblingRenamedBehindTheAppIsRetriedOnceOntoItsNewName) {
    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    const QString parent = uniqueDir("adjrename");
    const QString dirA = parent + QStringLiteral("/aaa");
    const QString dirB = parent + QStringLiteral("/bbb");
    QDir().mkpath(dirA);
    QDir().mkpath(dirB);
    writeImage(dirA + QStringLiteral("/one.png"));
    writeImage(dirB + QStringLiteral("/two.png"));

    EXPECT_TRUE(core.loadPath(dirA + QStringLiteral("/one.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    // the engine watches aaa, not the parent: the rename is invisible to it
    // until the next open re-reads the parent
    const QString dirB2 = parent + QStringLiteral("/bbb2");
    ASSERT_TRUE(QDir().rename(dirB, dirB2));

    const int errorsBefore = overlayFake.errorCalls;
    core.nextDirectory();
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled() && core.directoryModel()->listing().directoryPath() == dirB2, 10000);
    EXPECT_EQ(core.currentFilePath(), dirB2 + QStringLiteral("/two.png"));
    EXPECT_EQ(overlayFake.errorCalls, errorsBefore);
}

// The deleted half of the same staleness: the recompute's fresh answer is
// trusted as-is, so a neighbour that vanished without a replacement is skipped
// and the command lands on the folder that now sorts adjacent.
TEST_F(TestCoreNav, aSiblingDeletedBehindTheAppRetriesOntoWhateverNowSortsAdjacent) {
    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    const QString parent = uniqueDir("adjdeleted");
    const QString dirA = parent + QStringLiteral("/aaa");
    const QString dirB = parent + QStringLiteral("/bbb");
    const QString dirC = parent + QStringLiteral("/ccc");
    for(const QString &dir : {dirA, dirB, dirC})
        QDir().mkpath(dir);
    writeImage(dirA + QStringLiteral("/one.png"));
    writeImage(dirB + QStringLiteral("/two.png"));
    writeImage(dirC + QStringLiteral("/three.png"));

    EXPECT_TRUE(core.loadPath(dirA + QStringLiteral("/one.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    ASSERT_TRUE(QDir(dirB).removeRecursively());

    const int errorsBefore = overlayFake.errorCalls;
    core.nextDirectory();
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled() && core.directoryModel()->listing().directoryPath() == dirC, 10000);
    EXPECT_EQ(core.currentFilePath(), dirC + QStringLiteral("/three.png"));
    EXPECT_EQ(overlayFake.errorCalls, errorsBefore);
}

// The bound on the recompute: an answer that still fails usability after the
// refresh is setDirectory's to report, not a second refresh's to chase. The
// one sibling the fresh report can name and the usability check still refuse
// is an unreadable directory (the parent scan lists directories by type, not
// readability), so this is the POSIX-only construction; without the one-chain
// arm this command re-opens the folder forever and isSettled never returns.
TEST_F(TestCoreNav, aNeighbourStillUnusableAfterTheRefreshReportsAndDoesNotLoop) {
#ifndef Q_OS_UNIX
    GTEST_SKIP() << "needs a directory a mode bit can make unreadable";
#endif
    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    const QString parent = uniqueDir("adjlocked");
    const QString dirA = parent + QStringLiteral("/aaa");
    const QString dirB = parent + QStringLiteral("/bbb");
    QDir().mkpath(dirA);
    QDir().mkpath(dirB);
    writeImage(dirA + QStringLiteral("/one.png"));

    EXPECT_TRUE(core.loadPath(dirA + QStringLiteral("/one.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    ASSERT_TRUE(QFile::setPermissions(dirB, QFileDevice::Permissions())); // mode 0
    const int errorsBefore = overlayFake.errorCalls;
    core.nextDirectory();
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(overlayFake.errorCalls, errorsBefore + 1);
    EXPECT_EQ(overlayFake.lastError, QStringLiteral("Could not load folder: ") + dirB);
    // the chain ended where it started: the failed open left the folder, and
    // settling proves no recompute loop is chasing the same answer
    EXPECT_EQ(core.directoryModel()->listing().directoryPath(), dirA);
    ASSERT_TRUE(QFile::setPermissions(dirB, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
}

TEST_F(TestCoreNav, destroyingTheCoreFreesTheWholeWindowTree) {
    const QMap<QString, int> before = coretest::widgetClasses();
    const int beforeTotal = QApplication::allWidgets().size();
    {
        Core core;
        // the probe only means something if the window tree is really live
        EXPECT_TRUE(QApplication::allWidgets().size() > beforeTotal);
    }
    const QMap<QString, int> after = coretest::widgetClasses();
    QStringList surplus;
    for(auto it = after.constBegin(); it != after.constEnd(); ++it) {
        const int left = it.value() - before.value(it.key(), 0);
        if(left > 0)
            surplus << QStringLiteral("%1 x%2").arg(it.key()).arg(left);
    }
    EXPECT_TRUE(surplus.isEmpty()) << qPrintable(QStringLiteral("widgets outliving the destroyed core: ") +
                                                 surplus.join(", "));
}

TEST_F(TestCoreNav, settingsBusWaitsOnlyForThePipelineItsSettingsActuallyFeed) {
    Core core;
    std::atomic_bool gate{false};
    std::atomic_int holds{0};
    core.executor().submit(PoolOwner::Loader, 0, std::make_unique<DeadlineJob>(&gate, &holds));
    EXPECT_TRY_EQ_TIMEOUT(holds.load(), 1, 10000);

    QElapsedTimer t;
    t.start();
    settings->sendChangeNotification(); // what the settings dialog's Save does
    const qint64 elapsed = t.elapsed();

    EXPECT_EQ(holds.load(), 1); // the Loader job was still running when it returned
    EXPECT_TRUE(elapsed < 1000) << qPrintable(QStringLiteral("the settings bus waited %1 ms — a pool drain that is not "
                                                             "owner-scoped waits for work none of its settings feed")
                                                  .arg(elapsed));
    gate = true;
    EXPECT_TRY_EQ_TIMEOUT(holds.load(), 0, 10000);
}

TEST_F(TestCoreNav, settingsBusReachesTheThumbnailStripThroughThePanelChain) {
    Core core;
    const int original = settings->panelPreviewsSize(); // singleton: snapshot and restore
    auto *strip = core.mainWindow()->findChild<ThumbnailStrip *>();
    ASSERT_TRUE(strip) << "no ThumbnailStrip under MW — the chain is not what this claims";

    settings->setPanelPreviewsSize(30);
    settings->sendChangeNotification();
    const QSize small = strip->itemSize();
    settings->setPanelPreviewsSize(200);
    settings->sendChangeNotification();
    const QSize big = strip->itemSize();

    settings->setPanelPreviewsSize(original);
    settings->sendChangeNotification();

    EXPECT_TRUE(big.height() > small.height() || big.width() > small.width())
        << qPrintable(QStringLiteral("the settings bus does not reach ThumbnailStrip::readSettings "
                                     "(30 -> %1x%2, 200 -> %3x%4)")
                          .arg(small.width())
                          .arg(small.height())
                          .arg(big.width())
                          .arg(big.height()));
}

TEST_F(TestCoreNav, gridActionsDriveTheGridThroughTheFullChain) {
    const QString dir = uniqueDir("gridact");
    writeImage(QDir(dir).filePath("a.png"));
    writeImage(QDir(dir).filePath("b.png"));

    Core core;
    EXPECT_TRUE(core.loadPath(QDir(dir).filePath("a.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    core.enableFolderView();
    core.folderPresenter().selectAndFocus(0);
    EXPECT_TRY_TRUE_TIMEOUT(core.selection().currentSelection().count() == 1, 10000)
        << "precondition broken: the folder view holds no selection";

    EXPECT_TRUE(actionManager->invokeAction(QStringLiteral("gridSelectNext")));
    EXPECT_EQ(core.selection().currentSelection().count(), 1);
    EXPECT_EQ(core.selection().currentSelection().constFirst(), QDir(dir).filePath("b.png"));

    EXPECT_TRUE(actionManager->invokeAction(QStringLiteral("gridOpen")));
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), QDir(dir).filePath("b.png"), 10000);
}

// Leaving the folder view with nothing on screen opens the row the keyboard is
// on. It used to open the first selected row: the selection was an ordered
// list read as "last is current" everywhere but here, which took value(0).
TEST_F(TestCoreNav, leavingTheFolderViewOpensTheCurrentRowNotTheFirstSelected) {
    const QString dir = uniqueDir("doccurrent");
    writeImage(QDir(dir).filePath("a.png"));
    writeImage(QDir(dir).filePath("b.png"));
    writeImage(QDir(dir).filePath("c.png"));
    Core core;
    EXPECT_TRUE(core.loadPath(dir));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_TRUE(core.currentFilePath().isEmpty()) << "precondition broken: opening a folder put a file on screen";
    core.enableFolderView();
    // a and c selected; select() makes its last row current, so c
    core.mainWindow()->getFolderView()->select(QList<int>{0, 2});
    ASSERT_TRY_TRUE_TIMEOUT(core.selection().currentSelection().count() == 2, 10000)
        << "precondition broken: the folder view holds no two-file selection";
    ASSERT_EQ(core.selection().selectedPath(), QDir(dir).filePath("c.png"));

    EXPECT_TRUE(actionManager->invokeAction(QStringLiteral("documentView")));
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), QDir(dir).filePath("c.png"), 10000);
}

// #467's silent half: a batch reported only its successes. Qt's moveToTrash
// refuses a name whose trash target (files/ prefix + name) exceeds
// NAME_MAX, and that refusal used to vanish — "Moved to trash: 1 files"
// for a two-file selection. The report must carry both numbers, and each
// refusal also leaves its path and decoded reason in the session log. The
// exact split is a property of the trash topology (a mount with no trash
// at all fails every member), so the pin is the format, not the counts.
TEST_F(TestCoreNav, batchTrashReportsHowManyFailed) {
    // The refusable subject: a file moveToTrash will refuse. The long name
    // (250 'l' + ".png" — fits the source directory at 254 <= NAME_MAX but
    // cannot fit any real trash: even HOME=/ gives a 26-char files/ prefix)
    // is tried FIRST on every host — it stays a name, not an API. Where the
    // path limit refuses to stage it at all (the path crosses MAX_PATH
    // before any NAME_MAX: writeImage fails silently and exists() answers
    // false for a file that never existed), the fallback subject is a file
    // held open with no sharing — the shell's recycle cannot take it while
    // the handle lives, and it stays a visible, existing refusal. That
    // fallback needs CreateFileW, a genuine compile-time fact, so it alone
    // stays behind the platform macro.
    const QString longName = QString(250, QLatin1Char('l')) + QStringLiteral(".png");
    QString longFile = QDir(m_alpha).filePath(longName);
    writeImage(longFile);
#ifdef Q_OS_WIN
    HANDLE held = INVALID_HANDLE_VALUE; // the compile-time fact: the lock mechanism
    // Staging the name is half the premise; the other half is that the trash
    // REFUSES it — a host with long-path support, or a trash whose own path
    // still fits, would take the name happily. The premise is verified with
    // a sacrificial twin of the same name length: where the twin is trashed,
    // the long name is not a refusal and the lock answers instead.
    const QString twin = QDir(m_alpha).filePath(QString(250, QLatin1Char('p')) + QStringLiteral(".png"));
    writeImage(twin);
    FileOpResult twinResult = FileOpResult::OTHER_ERROR;
    if(QFileInfo::exists(twin))
        FileOperations::moveToTrash(twin, twinResult);
    if(!QFileInfo::exists(longFile) || twinResult == FileOpResult::SUCCESS) {
        // the staged long name is not a refusal here, and it must not join
        // the listing this test navigates — the folder view is selected by
        // position, so exactly two subjects: a.png and the refusable one
        if(QFileInfo::exists(longFile)) {
            FileOpResult cleanup = FileOpResult::OTHER_ERROR;
            FileOperations::removeFile(longFile, cleanup);
            EXPECT_EQ(cleanup, FileOpResult::SUCCESS);
        }
        longFile = QDir(m_alpha).filePath(QStringLiteral("locked.png"));
        writeImage(longFile);
        held = CreateFileW(reinterpret_cast<const WCHAR *>(longFile.utf16()), GENERIC_READ | GENERIC_WRITE,
                           0 /* no sharing */, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        EXPECT_TRUE(held != INVALID_HANDLE_VALUE) << "the lock fixture failed to open the refusable subject";
    }
    if(QFileInfo::exists(twin)) {
        // refused, so still in place: the twin must not join the listing the
        // test is about to navigate
        FileOpResult cleanup = FileOpResult::OTHER_ERROR;
        FileOperations::removeFile(twin, cleanup);
        EXPECT_EQ(cleanup, FileOpResult::SUCCESS);
    }
#else
    EXPECT_TRUE(QFileInfo::exists(longFile)) << "the refusable subject failed to stage on a POSIX host";
#endif

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    coretest::FakeInteractions fake;
    fake.confirmAnswer = true;
    core.setUserInteractions(&fake);
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    core.enableFolderView();
    core.mainWindow()->getFolderView()->select(QList<int>{0, 1});
    EXPECT_TRY_TRUE_TIMEOUT(core.selection().currentSelection().count() == 2, 10000)
        << "precondition broken: the folder view holds no two-file selection";

    core.fileOps().moveToTrash();

    EXPECT_TRUE(QFileInfo::exists(longFile)) << "the refused file vanished anyway";
    EXPECT_TRUE(overlayFake.errorCalls > 0) << "the failure report never reached the injected host";
    static const QRegularExpression bothHalves(QStringLiteral("\\d+ files, \\d+ failed"));
    EXPECT_TRUE(bothHalves.match(overlayFake.lastError).hasMatch())
        << qPrintable(QStringLiteral("batch report lost a half: \"") + overlayFake.lastError + "\"");
#ifdef Q_OS_WIN
    if(held != INVALID_HANDLE_VALUE)
        EXPECT_TRUE(CloseHandle(held));
#endif
}

TEST_F(TestCoreNav, batchTrashAllSuccessStillReportsTheCount) {
    const QString dir = uniqueDir("trashok");
    // the topology probe is empirical (trashOnThisMount): the trash is
    // selected on the source's filesystem, and this fixture's mount may host
    // no trash at all
    const coretest::Capability trash = coretest::trashOnThisMount(dir);
    if(!trash.ok)
        GTEST_SKIP() << qPrintable(trash.reason);

    writeImage(QDir(dir).filePath("a.png"));
    writeImage(QDir(dir).filePath("b.png"));

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    coretest::FakeInteractions fake;
    fake.confirmAnswer = true;
    core.setUserInteractions(&fake);
    EXPECT_TRUE(core.loadPath(QDir(dir).filePath("a.png")));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    core.enableFolderView();
    core.mainWindow()->getFolderView()->select(QList<int>{0, 1});
    EXPECT_TRY_TRUE_TIMEOUT(core.selection().currentSelection().count() == 2, 10000)
        << "precondition broken: the folder view holds no two-file selection";

    core.fileOps().moveToTrash();

    EXPECT_TRUE(!QFileInfo::exists(QDir(dir).filePath("a.png")));
    EXPECT_TRUE(!QFileInfo::exists(QDir(dir).filePath("b.png")));
    EXPECT_TRUE(overlayFake.successCalls > 0) << "the success report never reached the injected host";
    EXPECT_TRUE(overlayFake.lastSuccess.contains(QStringLiteral("2 files")) &&
                !overlayFake.lastSuccess.contains(QStringLiteral("failed")))
        << qPrintable(QStringLiteral("all-success batch reported: \"") + overlayFake.lastSuccess + "\"");
}

// The NavigationController pilot moved here from core_fileops_tests.cpp with
// its recording host: constructing, attaching and walking WITHOUT Core is a
// navigation subject, and the fakes it needs are this suite's usual seams.
// The coordinator kernel, recorded: NavigationController's calls into
// guiSetImage / updateInfoString / showGui are the INavigationHost contract —
// a real Core forwards the first into the window's display sink; this fake
// keeps counts, which is what makes those calls assertable without a window.
class RecordingNavHost : public INavigationHost {
  public:
    int guiSetImageCalls = 0;
    int updateInfoStringCalls = 0;
    int showGuiCalls = 0;
    void guiSetImage(std::shared_ptr<Image> img) override {
        Q_UNUSED(img)
        ++guiSetImageCalls;
    }
    void updateInfoString() override {
        ++updateInfoStringCalls;
    }
    void showGui() override {
        ++showGuiCalls;
    }
    int viewModeChanges = 0;
    ViewMode lastMode = MODE_DOCUMENT;
    void onViewModeChanged(ViewMode mode) override {
        ++viewModeChanges;
        lastMode = mode;
    }
};

// The NavigationController pilot's payoff pin: the controller constructs,
// attaches and walks WITHOUT Core — no crop seam, no DialogHost, no ui_
// fake, no window tree. The kernel contract lands on the recording host,
// which is the first time guiSetImage/updateInfoString/showGui are
// assertable independently of the window. The engine stack below is the
// same shape Core's constructor builds, minus everything that is not
// navigation's.
TEST_F(TestCoreNav, navigationControllerConstructsAndWalksStandalone) {
    WorkerPool pool(2);
    EngineBridge &bridge = EngineBridge::instance();
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter thumbPresenter(thumbnailer);
    DirectoryPresenter folderPresenter(thumbnailer);

    State state;
    RecordingNavHost host;
    coretest::RecordingView view;
    coretest::FakeOverlayHost overlays;

    // no dwell is driven here: the production scheduler, as Core hands it
    NavigationController nav(&state, &host, &view, &overlays, thumbPresenter, folderPresenter, QtScheduler::instance());
    DirectoryModel model(pool, bridge);
    nav.attachModel(&model);

    const QString dir = uniqueDir("navstandalone");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);

    EXPECT_TRUE(nav.loadPath(a));
    EXPECT_TRY_EQ_TIMEOUT(state.currentFilePath.value(), a, 10000);
    EXPECT_TRY_TRUE_TIMEOUT(host.guiSetImageCalls >= 1, 10000);
    EXPECT_TRUE(host.updateInfoStringCalls >= 1);
    // State's default delayModel IS the cold-open handshake: the first
    // ready item raises the GUI — the controller honoring the state, not
    // a load event of its own. Exactly once: the handshake consumes it.
    EXPECT_EQ(host.showGuiCalls, 1);

    nav.nextImage();
    EXPECT_TRY_EQ_TIMEOUT(state.currentFilePath.value(), b, 10000);
    EXPECT_EQ(host.showGuiCalls, 1); // the handshake is spent; later items do not re-raise
    // the path moving is not the frame landing: navigation is asynchronous
    ASSERT_TRY_TRUE_TIMEOUT(!nav.framePending() && !model.loaderBusy(), 10000);

    nav.startSlideshow();
    EXPECT_TRUE(nav.slideshowTickArmed());
    nav.stopSlideshow();
    EXPECT_TRUE(!nav.slideshowTickArmed());

    // and a slideshow started while the frame is still decoding arms its clock
    // when the frame lands: the type is unknown until then, and guessing
    // "still" would cut an animation short
    model.unload(a);
    nav.jumpToFirst();
    ASSERT_EQ(state.currentFilePath.value(), a);
    nav.startSlideshow();
    ASSERT_TRY_TRUE_TIMEOUT(nav.slideshowTickArmed(), 10000);
    nav.stopSlideshow();
}

// The executor pool sizes itself from the hardware: decode, scale and
// thumbnails share one pool, and no knob divides them anymore — the
// thumbnailerThreads slider is gone (upstream never needed this much
// concurrency, and the knob's name stopped being true the day the pool
// went shared). Pinned at the seam Core owns: construction sizes the
// owned pool. Never below 2, so a stuck mpv frame grab cannot starve
// decoding.
TEST_F(TestCoreNav, thePoolIsSizedByTheHardware) {
    FreshSettings fresh;
    Core core;
    EXPECT_EQ(core.executor().threadCount(), qMax(2, QThread::idealThreadCount()));
}
