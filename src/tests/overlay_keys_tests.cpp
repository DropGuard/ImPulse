#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>
#include <QLabel>

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "gui/dialogs/settingsdialog.h"

#include "gui/overlayhost.h"
#include "gui/customwidgets/floatingwidgetcontainer.h"
#include "gui/customwidgets/iconbutton.h"
#include "gui/crop/cropcontroller.h"
#include "gui/overlays/copyoverlay.h"
#include "gui/overlays/saveconfirmoverlay.h"
#include "gui/crop/cropoverlay.h"
class TestOverlayKeys : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    QString m_base;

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
        m_base = QDir(m_home.path()).filePath("okeys");
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

// surfaced floating panels own Esc: it dismisses the surface and never
// reaches the action system, where "Esc" maps to closeFullScreenOrExit
// (app exit in windowed mode). Each surface's own key door handles it.
TEST_F(TestOverlayKeys, overlayEscDismissesTheSurface) {
    writeImage(QDir(m_base).filePath("esc.png"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("esc.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("esc.png");
        },
        10000));
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("esc.png"));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, 0, 1);

    // copy overlay (serves copy and move alike)
    core.mainWindow()->overlays()->triggerCopyOverlay();
    auto *copyOverlay = core.mainWindow()->findChild<CopyOverlay *>();
    // ASSERT: the lines below dereference it; a missing overlay is a
    // failure with a name, not a segfault
    ASSERT_TRUE(copyOverlay && copyOverlay->isVisible());

    // a bare Enter is no answer in a digits-answer menu: it must not
    // toggle the folder view behind the overlay
    QKeyEvent enterKey(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, coretest::scanCodeFor(QStringLiteral("Enter")),
                       0u, 0u);
    QApplication::sendEvent(copyOverlay, &enterKey);
    EXPECT_EQ(core.mainWindow()->currentViewMode(), MODE_DOCUMENT);
    EXPECT_TRUE(copyOverlay->isVisible());

    QApplication::sendEvent(copyOverlay, &esc);
    EXPECT_TRUE(!copyOverlay->isVisible());

    // save-confirm prompt (surfaced by edits — flips H/V land here too):
    // Esc means "discard edits", the same chain as the discard button
    settings->setShowSaveOverlay(true);
    core.mainWindow()->overlays()->showSaveOverlay();
    auto *saveOverlay = core.mainWindow()->findChild<SaveConfirmOverlay *>();
    EXPECT_TRUE(saveOverlay && saveOverlay->isVisible());
    QApplication::sendEvent(saveOverlay, &esc);
    EXPECT_TRUE(!saveOverlay->isVisible());

    // crop surface: Esc = cancel the selection and leave crop
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    auto *cropOverlay = core.mainWindow()->findChild<CropOverlay *>();
    EXPECT_TRUE(cropOverlay);
    QApplication::sendEvent(cropOverlay, &esc);
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return !core.mainWindow()->crop()->isActive();
        },
        5000));
}

// The save prompt keeps the disk off the bare keys: Save and Save as are
// the platform chords (which live in the global table and work through
// this surface's fall-through), Esc discards — and a bare Enter is no
// answer at all, because Enter once fell through to the folder-view
// toggle behind the prompt and must now neither overwrite in place nor
// abandon the edits. The keys are driven as physical events — with a
// real scan code, because a synthesized key with scan code 0 has no name
// and would fall through.
TEST_F(TestOverlayKeys, saveConfirmOverlayAnswersItsKeys) {
    writeImage(QDir(m_base).filePath("svkeys.png"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("svkeys.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    settings->setShowSaveOverlay(true);
    core.mainWindow()->overlays()->showSaveOverlay();
    auto *saveOverlay = core.mainWindow()->findChild<SaveConfirmOverlay *>();
    EXPECT_TRUE(saveOverlay && saveOverlay->isVisible());

    // the hints are the platform chords and the way out
    EXPECT_TRUE(
        saveOverlay->findChild<QPushButton *>(QStringLiteral("saveButton"))->text().contains(QLatin1String("[Ctrl+S]")))
        << "the save button carries no key hint";
    EXPECT_TRUE(saveOverlay->findChild<QPushButton *>(QStringLiteral("saveAsButton"))
                    ->text()
                    .contains(QLatin1String("[Ctrl+Shift+S]")))
        << "the save-as button carries no key hint";
    EXPECT_TRUE(
        saveOverlay->findChild<QPushButton *>(QStringLiteral("discardButton"))->text().contains(QLatin1String("[Esc]")))
        << "the discard button carries no key hint";

    QSignalSpy discard(saveOverlay, &SaveConfirmOverlay::discardClicked);

    // the write chords are the global table's actions — the save-as one
    // ends at Core::requestSavePath, whose file dialog would block this
    // headless run forever, so its Core leg is disconnected and the
    // assertion is on the action emission itself
    QObject::disconnect(actionManager->action("saveAs"), &QAction::triggered, nullptr, nullptr);
    QSignalSpy saveAction(actionManager->action("save"), &QAction::triggered);
    QSignalSpy saveAsAction(actionManager->action("saveAs"), &QAction::triggered);
    QSignalSpy folderViewAction(actionManager->action("folderView"), &QAction::triggered);

    auto press = [&](Qt::Key key, const char *keyName, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QKeyEvent ev(QEvent::KeyPress, key, mods, coretest::scanCodeFor(QLatin1String(keyName)), 0u, 0u);
        QApplication::sendEvent(saveOverlay, &ev);
    };

    press(Qt::Key_S, "S", Qt::ControlModifier);
    EXPECT_EQ(saveAction.count(), 1);      // Ctrl+S: the deliberate write...
    EXPECT_TRUE(saveOverlay->isVisible()); // ...keeps Saving up until the result lands
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(!saveOverlay->isVisible());

    press(Qt::Key_S, "S", Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(saveAsAction.count(), 1); // Ctrl+Shift+S: save as

    core.mainWindow()->overlays()->showSaveOverlay(); // back up for the way out
    EXPECT_TRUE(saveOverlay->isVisible());

    press(Qt::Key_Return, "Enter");
    EXPECT_EQ(saveAction.count(), 1);
    EXPECT_EQ(saveAsAction.count(), 1);
    EXPECT_EQ(folderViewAction.count(), 0); // a bare Enter is swallowed, it toggles nothing
    EXPECT_TRUE(saveOverlay->isVisible());

    press(Qt::Key_Escape, "Esc");
    EXPECT_EQ(discard.count(), 1);
    EXPECT_TRUE(!saveOverlay->isVisible()); // discard also dismisses the surface

    // the QShortcutMap leg: with the surface focused, a window-delivered
    // Ctrl+S fires the save action through the map — the sendEvent legs
    // above ride the manual funnel instead, which the door keeps for the
    // keys only it can arbitrate
    core.mainWindow()->overlays()->showSaveOverlay();
    EXPECT_TRUE(saveOverlay->isVisible());
    saveOverlay->setFocus();
    EXPECT_TRUE(QApplication::focusWidget() == saveOverlay);
    core.mainWindow()->show();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(core.mainWindow()));
    QSignalSpy mapSave(actionManager->action("save"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(saveOverlay, Qt::Key_S, Qt::ControlModifier));
    EXPECT_EQ(mapSave.count(), 1); // through the map, no veto: the chord is the prompt's own answer
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(!saveOverlay->isVisible());
}

TEST_F(TestOverlayKeys, saveConfirmOverlaySavingDisablesAnswersAndRestoresThem) {
    FloatingWidgetContainer container;
    container.resize(640, 480);
    SaveConfirmOverlay overlay(&container);
    container.show();
    overlay.show();

    auto *header = overlay.findChild<QLabel *>(QStringLiteral("label"));
    auto *save = overlay.findChild<QPushButton *>(QStringLiteral("saveButton"));
    auto *saveAs = overlay.findChild<QPushButton *>(QStringLiteral("saveAsButton"));
    auto *discard = overlay.findChild<QPushButton *>(QStringLiteral("discardButton"));
    auto *close = overlay.findChild<IconButton *>(QStringLiteral("closeButton"));
    ASSERT_TRUE(header && save && saveAs && discard && close);
    const QString originalHeader = header->text();
    const QString originalSave = save->text();
    const QString originalSaveAs = saveAs->text();
    const QString originalDiscard = discard->text();
    QSignalSpy saves(&overlay, &SaveConfirmOverlay::saveClicked);
    QSignalSpy saveAsRequests(&overlay, &SaveConfirmOverlay::saveAsClicked);
    QSignalSpy discards(&overlay, &SaveConfirmOverlay::discardClicked);
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, coretest::scanCodeFor(QStringLiteral("Esc")), 0u,
                  0u);

    overlay.setSaving(true);
    overlay.setSaving(true); // repeated state projections must not reset the prompt
    EXPECT_EQ(header->text(), QCoreApplication::translate("SaveConfirmOverlay", "Saving…"));
    EXPECT_FALSE(save->isEnabled());
    EXPECT_FALSE(saveAs->isEnabled());
    EXPECT_FALSE(discard->isEnabled());
    EXPECT_FALSE(close->isEnabled());
    save->click();
    saveAs->click();
    discard->click();
    QApplication::sendEvent(&overlay, &esc);
    QTest::mouseClick(close, Qt::LeftButton);
    EXPECT_EQ(saves.count(), 0);
    EXPECT_EQ(saveAsRequests.count(), 0);
    EXPECT_EQ(discards.count(), 0);
    EXPECT_TRUE(overlay.isVisible());

    overlay.setSaving(false);
    EXPECT_EQ(header->text(), originalHeader);
    EXPECT_EQ(save->text(), originalSave);
    EXPECT_EQ(saveAs->text(), originalSaveAs);
    EXPECT_EQ(discard->text(), originalDiscard);
    EXPECT_TRUE(save->isEnabled());
    EXPECT_TRUE(saveAs->isEnabled());
    EXPECT_TRUE(discard->isEnabled());
    EXPECT_TRUE(close->isEnabled());
    save->click();
    saveAs->click();
    discard->click();
    QApplication::sendEvent(&overlay, &esc);
    EXPECT_EQ(saves.count(), 1);
    EXPECT_EQ(saveAsRequests.count(), 1);
    EXPECT_EQ(discards.count(), 2);
    QTest::mouseClick(close, Qt::LeftButton);
    EXPECT_TRUE(overlay.isHidden());
}

TEST_F(TestOverlayKeys, savingOverlayOutlivesImageRefreshesAndIgnoresPromptPreference) {
    const QString path = QDir(m_base).filePath("saving-overlay.png");
    writeImage(path);
    Core core;
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *overlays = core.mainWindow()->overlays();
    ASSERT_TRUE(overlays);

    for(bool promptEnabled : {false, true}) {
        SCOPED_TRACE(promptEnabled);
        settings->setShowSaveOverlay(promptEnabled);
        overlays->hideSaveOverlay();
        overlays->setSaving(true);
        auto *overlay = core.mainWindow()->findChild<SaveConfirmOverlay *>();
        ASSERT_TRUE(overlay && overlay->isVisible());
        auto *header = overlay->findChild<QLabel *>(QStringLiteral("label"));
        auto *save = overlay->findChild<QPushButton *>(QStringLiteral("saveButton"));
        ASSERT_TRUE(header && save);
        EXPECT_FALSE(overlays->hasPendingSurface()) << "saving is projected here, not owned by the navigation gate";

        // Core's image projection can request either visibility while the
        // save is in flight. Neither may hide or reset the saving surface.
        overlays->hideSaveOverlay();
        EXPECT_TRUE(overlay->isVisible());
        EXPECT_EQ(header->text(), QCoreApplication::translate("SaveConfirmOverlay", "Saving…"));
        overlays->showSaveOverlay();
        EXPECT_TRUE(overlay->isVisible());
        EXPECT_EQ(header->text(), QCoreApplication::translate("SaveConfirmOverlay", "Saving…"));
        EXPECT_FALSE(save->isEnabled());
        overlays->hideSaveOverlay();
        EXPECT_TRUE(overlay->isVisible());
        overlays->hideTransientOverlays();
        EXPECT_TRUE(overlay->isVisible());
        overlays->setSaving(false);
        EXPECT_TRUE(overlay->isHidden()); // the latest image projection requested no edit prompt
        EXPECT_TRUE(save->isEnabled());

        overlays->setSaving(true);
        overlays->showSaveOverlay();
        overlays->setSaving(false);
        EXPECT_EQ(overlay->isVisible(), promptEnabled);
        EXPECT_EQ(header->text(), QCoreApplication::translate("SaveConfirmOverlay", "Unsaved edits"));
        EXPECT_TRUE(save->isEnabled());
        overlays->hideSaveOverlay();
    }
}

// A floating surface that yields an unowned key to the action system is
// following the overlay idiom — and it is right to: zoom and fullscreen
// must keep working while a panel is open. The one class it must NOT yield
// is the actions that change WHICH FILE is being acted on. A copy menu
// whose Right arrow swapped the image no longer says which file it copies;
// a crop whose Right arrow swapped the image has already lost the
// selection (onImageChanged clears it). Pinned per surface, with the
// display keys as the control: they must still pass through.
TEST_F(TestOverlayKeys, surfacesConsumeTheWalkButStillYieldDisplayKeys) {
    const QString dir = uniqueDir("subjectkeys");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);
    Core core;
    EXPECT_TRUE(core.loadPath(a));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    EXPECT_EQ(core.currentFilePath(), a);

    auto press = [](QWidget *w, Qt::Key key, const char *keyName, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QKeyEvent ev(QEvent::KeyPress, key, mods, coretest::scanCodeFor(QLatin1String(keyName)), 0u, 0u);
        QApplication::sendEvent(w, &ev);
    };

    // The observation is at ActionManager's own signal: the registry lock
    // (hasPendingSurface) would also stop the walk one layer up, so the
    // file path alone cannot tell whether THIS guard fired. The signal
    // fires if and only if the surface yielded the event.
    QSignalSpy nextImage(actionManager->action("nextImage"), &QAction::triggered);
    QSignalSpy fullscreen(actionManager->action("toggleFullscreen"), &QAction::triggered);

    // --- the copy menu: Right must not be yielded at all
    core.mainWindow()->overlays()->triggerCopyOverlay();
    auto *copyOverlay = core.mainWindow()->findChild<CopyOverlay *>();
    // ASSERT: the lines below dereference it; a missing overlay is a
    // failure with a name, not a segfault
    ASSERT_TRUE(copyOverlay && copyOverlay->isVisible());
    press(copyOverlay, Qt::Key_Right, "Right");
    EXPECT_EQ(nextImage.count(), 0); // consumed: never reached the action system
    EXPECT_TRUE(copyOverlay->isVisible());
    // ...while a display key still is (F toggles fullscreen)
    press(copyOverlay, Qt::Key_F, "F");
    EXPECT_EQ(fullscreen.count(), 1);
    QKeyEvent closeCopy(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(copyOverlay, &closeCopy);

    // --- the save prompt: Right must not walk either, Ctrl+S still works
    settings->setShowSaveOverlay(true);
    core.mainWindow()->overlays()->showSaveOverlay();
    auto *saveOverlay = core.mainWindow()->findChild<SaveConfirmOverlay *>();
    EXPECT_TRUE(saveOverlay && saveOverlay->isVisible());
    QObject::disconnect(actionManager->action("saveAs"), &QAction::triggered, nullptr, nullptr);
    QSignalSpy saveAction(actionManager->action("save"), &QAction::triggered);
    press(saveOverlay, Qt::Key_Right, "Right");
    EXPECT_EQ(nextImage.count(), 0);
    EXPECT_TRUE(saveOverlay->isVisible());
    press(saveOverlay, Qt::Key_S, "S", Qt::ControlModifier);
    EXPECT_EQ(saveAction.count(), 1); // the chord still gets through
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(!saveOverlay->isVisible());

    // --- the crop surface: Right must not walk, and the selection survives
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    auto *cropOverlay = core.mainWindow()->findChild<CropOverlay *>();
    EXPECT_TRUE(cropOverlay);
    // the selection is private; its broadcast is not. selectAll emits it
    // synchronously, and a walk would clear it through onImageChanged.
    QSignalSpy selection(cropOverlay, &CropOverlay::selectionChanged);
    cropOverlay->selectAll();
    EXPECT_EQ(selection.count(), 1);
    press(cropOverlay, Qt::Key_Right, "Right");
    EXPECT_EQ(nextImage.count(), 0); // consumed: never reached the action system
    EXPECT_EQ(selection.count(), 1); // and the frame was not cleared
    const auto image = core.directoryModel()->cachedImage(a);
    ASSERT_TRUE(image);
    EXPECT_EQ(image->size(), QSize(8, 8));
}

// The list itself: what counts as "changes which file is being acted on".
// Checked by name, not by key, because bindings are user-editable and a
// remapped key must not silently reopen the hole.
TEST_F(TestOverlayKeys, subjectChangingActionListIsWhatItClaims) {
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("nextImage")));
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("prevImage")));
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("nextDirectory")));
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("folderView")));
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("toggleSlideshow")));
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("moveToTrash")));
    // the display keys are deliberately NOT in it — they are what the
    // overlay idiom exists to keep working
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("toggleFullscreen")));
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("zoomIn")));
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("fitWindow")));
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("save")));
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("saveAs")));
    EXPECT_TRUE(!isSubjectChangingAction(QString()));
}

TEST_F(TestOverlayKeys, loadFailureOfUnviewedFileStaysSilent) {
    writeImage(QDir(m_base).filePath("keep.png"));
    // the load-failure message rides the overlay interface now — the
    // dialog layer asks questions, it does not announce
    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("keep.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("keep.png");
        },
        10000));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("keep.png"));
    // the constructor's version/first-run message already landed here —
    // baseline it, the way the old FakeInteractions test did
    int before = overlayFake.messageCalls;

    // a failure for a file the user never opened stays silent
    emit core.directoryModel()->loadFailed(QDir(m_base).filePath("never-seen.png"));
    EXPECT_EQ(overlayFake.messageCalls, before);

    // the on-screen file's own failure announces itself and closes the view
    emit core.directoryModel()->loadFailed(QDir(m_base).filePath("keep.png"));
    EXPECT_EQ(overlayFake.messageCalls, before + 1);
    EXPECT_TRUE(overlayFake.lastMessage.contains(QStringLiteral("Load failed")));
}

// The engine-side open failure (its own stat hit a since-vanished path, a
// permission change, a dangling link) arrives asynchronously, long after the
// caller's synchronous checks passed. loadingFailed shipped with zero
// production connects; this pins the connection that now carries it to the
// error surface, with the same text the synchronous refusal uses.
TEST_F(TestOverlayKeys, anEngineReportedLoadFailureReachesTheErrorSurface) {
    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    const int before = overlayFake.errorCalls;

    const QString dir = uniqueDir("enginefail");
    emit core.directoryModel()->listing().loadingFailed(dir);
    EXPECT_EQ(overlayFake.errorCalls, before + 1);
    EXPECT_EQ(overlayFake.lastError, QStringLiteral("Could not load folder: ") + dir);
}

// A cold open of a file the listing does not hold arms whenListed and reports
// the miss when the listing lands. The fallback names the reason the path is
// gone. The landing is UI-thread work queued behind this test body, so the
// mutation between the open and the spin decides what the fallback sees — no
// sleep, no race.
//
// The third branch, "No longer exists", is NOT staged here: deleting the
// target before the landing lets the engine's own open stat see it missing
// first, and the engine then fails the whole open — surfacing as the
// loadingFailed path above, not as a cold-open miss. The branch needs the
// file removed after the engine admitted it and before the mirror installs
// the listing; nothing in the harness can hold that interleaving, and a
// sleep-based attempt would be a flake by construction.
TEST_F(TestOverlayKeys, coldOpenMissesReportTheReasonThePathIsGone) {
    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);

    // a text file is a file at the synchronous check but never joins the
    // listing (the whitelist and the image sniff refuse it), so every case
    // provably takes the cold-open fallback
    const auto openUnlistedTextFile = [&](const QString &tag) {
        const QString dir = uniqueDir(tag);
        writeImage(QDir(dir).filePath("a.png"));
        // a .txt name: the extension whitelist does not admit it, and the head
        // is not an image, so the engine keeps it out of the listing even when
        // the open names it (a text file named .png WOULD be listed — the
        // whitelist reads the name)
        const QString path = QDir(dir).filePath("gone.txt");
        QFile text(path);
        EXPECT_TRUE(text.open(QIODevice::WriteOnly | QIODevice::Truncate));
        EXPECT_GT(text.write("not an image"), 0);
        text.close();
        const int before = overlayFake.errorCalls;
        EXPECT_TRUE(core.loadPath(path));
        EXPECT_EQ(overlayFake.errorCalls, before);
        return path;
    };

    {
        // became a directory between the open and the landing
        const QString path = openUnlistedTextFile("missfolder");
        const int before = overlayFake.errorCalls;
        ASSERT_TRUE(QFile::remove(path));
        ASSERT_TRUE(QDir().mkpath(path));
        ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls == before + 1, 10000);
        EXPECT_EQ(overlayFake.lastError, QStringLiteral("This is now a folder: ") + path);
    }
    {
        // still there, still not in the listing
        const QString path = openUnlistedTextFile("missunlisted");
        const int before = overlayFake.errorCalls;
        ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls == before + 1, 10000);
        EXPECT_EQ(overlayFake.lastError, QStringLiteral("Not in this folder's listing: ") + path);
    }
}
