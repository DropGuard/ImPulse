#include "gtest_qt.h"
#include "gui/overlays/floatingmessage.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>

#include "core_test_helpers.h"
#include "pool_hold.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/dialogs/settingsdialog.h"

#include "gui/overlayhost.h"
#include "gui/customwidgets/contextmenuitem.h"
#include "gui/folderview/folderview.h"
#include "gui/panels/mainpanel/thumbnailstrip.h"
#include "gui/viewers/viewerwidget.h"
#include "gui/customwidgets/floatingwidgetcontainer.h"
#include "gui/dialogs/resizedialog.h"
#include <QTimer>
#include "gui/crop/cropcontroller.h"
#include "gui/overlays/copyoverlay.h"
#include "gui/overlays/renameoverlay.h"
#include "gui/overlays/saveconfirmoverlay.h"
#include "gui/crop/cropoverlay.h"

import impulse.actions;
import impulse.input;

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

TEST_F(TestOverlayKeys, inspectHintShowsBothNavigationPairsOnceWithoutTakingInput) {
    const auto path = QDir(m_base).filePath("inspect.png");
    writeImage(path);
    Core core;
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *window = core.mainWindow();
    auto *viewer = window->viewer();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    viewer->setFocus();
    ASSERT_TRUE(viewer->hasFocus());
    EXPECT_FALSE(viewer->findChild<FloatingMessage *>("inspectHint"));

    window->overlays()->showMessage("Saved");
    auto *status = viewer->findChild<FloatingMessage *>();
    ASSERT_TRUE(status && status->isVisible());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_3));
    coretest::drainEvents();
    auto *hint = viewer->findChild<FloatingMessage *>("inspectHint");
    ASSERT_TRUE(hint && hint->isVisible());
    EXPECT_NE(hint, status);
    EXPECT_TRUE(status->isVisible());
    auto *label = hint->findChild<QLabel *>("textLabel");
    ASSERT_TRUE(label);
    EXPECT_TRUE(label->text().contains("J/K"));
    EXPECT_TRUE(label->text().contains("PgUp/PgDn"));
    EXPECT_TRUE(hint->testAttribute(Qt::WA_TransparentForMouseEvents));
    EXPECT_TRUE(viewer->hasFocus());
    EXPECT_TRUE(viewer->rect().contains(hint->geometry()));
    window->overlays()->toggleRenameOverlay("inspect.png");
    EXPECT_TRUE(hint->isVisible());
    EXPECT_TRUE(label->text().contains("pan"));
    EXPECT_FALSE(label->text().contains("J/K"));
    EXPECT_FALSE(label->text().contains("PgUp/PgDn"));
    window->overlays()->toggleRenameOverlay("inspect.png");
    EXPECT_TRUE(label->text().contains("J/K"));
    viewer->setFocus();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_1));
    coretest::drainEvents();
    EXPECT_TRUE(hint->isHidden());
    viewer->zoomIn();
    coretest::drainEvents();
    ASSERT_EQ(viewer->fitMode(), FIT_FREE);
    EXPECT_TRUE(hint->isHidden());
}

// These controls are custom widgets. A disabled QAction alone cannot clear
// a hover already on screen or update a menu opened before the edit.
TEST_F(TestOverlayKeys, pendingWorkWithdrawsLiveClickZonesAndMenuEntries) {
    settings->setClickableEdges(true);
    const auto path = QDir(m_base).filePath("controls.png");
    writeImage(path);
    Core core;
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *window = core.mainWindow();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
    auto *viewer = window->viewer();
    auto *image = viewer->findChild<ImageViewerV2 *>();
    auto *zones = viewer->findChild<ClickZoneOverlay *>();
    ASSERT_TRUE(image && zones && zones->isVisible());
    const QPointF edge(4, image->viewport()->height() / 2);
    QMouseEvent move(QEvent::MouseMove, edge, image->viewport()->mapToGlobal(edge), Qt::NoButton, Qt::NoButton,
                     Qt::NoModifier);
    QApplication::sendEvent(image->viewport(), &move);
    ASSERT_TRUE(zones->isHighlighted());
    viewer->showContextMenu(QPoint(20, 20));
    auto *menu = viewer->findChild<ContextMenu *>();
    ASSERT_TRUE(menu && menu->isVisible());
    auto *open = menu->findChild<ContextMenuItem *>("open");
    ASSERT_TRUE(open && open->isEnabled());
    QTest::keyClick(menu, Qt::Key_Down);
    ASSERT_GE(menu->navigationIndex(), 0);
    core.editing().flipH();
    EXPECT_FALSE(open->isEnabled());
    EXPECT_EQ(menu->navigationIndex(), -1);
    EXPECT_TRUE(zones->isHidden());
    EXPECT_FALSE(zones->isHighlighted());
    QApplication::sendEvent(image->viewport(), &move);
    EXPECT_NE(viewer->cursor().shape(), Qt::PointingHandCursor);
    EXPECT_FALSE(zones->isHighlighted());
    viewer->hideContextMenu();
    core.editing().discardEdits();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(open->isEnabled());
    EXPECT_TRUE(zones->isVisible());
}

// Thumbnail activation bypasses the QAction shortcut map. Keep the views
// interactive while a panel owns input, but emit no requests to open rows.
TEST_F(TestOverlayKeys, pendingInputDisarmsThumbnailActivationWithoutDisablingSelection) {
    settings->setPanelEnabled(true);
    settings->setPanelPinned(true);
    const auto first = QDir(m_base).filePath("a.png");
    const auto second = QDir(m_base).filePath("b.png");
    writeImage(first);
    writeImage(second);
    Core core;
    ASSERT_TRUE(core.loadPath(first));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *window = core.mainWindow();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
    auto *strip = window->getThumbnailPanel();
    ASSERT_TRUE(strip && strip->isVisible());
    ASSERT_EQ(strip->itemCount(), 2);
    const int targetRow = core.directoryModel()->listing().indexOfFile(second);
    const auto target = strip->model()->index(targetRow, 0);
    const auto pos = strip->visualRect(target).center();
    ASSERT_EQ(strip->indexAt(pos), target);
    QSignalSpy opened(strip, &ThumbnailStrip::itemActivated);
    window->overlays()->triggerCopyOverlay();
    ASSERT_TRUE(window->overlays()->hasPendingSurface());
    EXPECT_TRUE(strip->isEnabled());
    QTest::mouseClick(strip->viewport(), Qt::LeftButton, Qt::NoModifier, pos);
    EXPECT_TRUE(opened.isEmpty());
    EXPECT_NE(strip->currentRow(), targetRow);
    window->overlays()->hideTransientOverlays();
    QTest::mouseClick(strip->viewport(), Qt::LeftButton, Qt::NoModifier, pos);
    ASSERT_EQ(opened.size(), 1);
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == second && core.isSettled(), 10000);

    core.enableFolderView();
    auto *folder = window->getFolderView();
    auto *grid = folder->findChild<FolderGridView *>();
    ASSERT_TRUE(grid && grid->isVisible());
    QSignalSpy activated(folder, &FolderView::itemActivated);
    window->overlays()->toggleRenameOverlay("b.png");
    ASSERT_TRUE(window->overlays()->hasPendingSurface());
    EXPECT_TRUE(grid->isEnabled());
    grid->selectFirst();
    ASSERT_EQ(grid->currentRow(), 0);
    emit grid->doubleClicked(grid->currentIndex());
    EXPECT_TRUE(activated.isEmpty());
    EXPECT_EQ(window->currentViewMode(), MODE_FOLDERVIEW);
    window->overlays()->hideTransientOverlays();
    emit grid->doubleClicked(grid->currentIndex());
    EXPECT_EQ(activated.size(), 1);
    EXPECT_EQ(window->currentViewMode(), MODE_DOCUMENT);
}

TEST_F(TestOverlayKeys, originalSizeAtStartupHintsOnlyEffectiveKeyboardBindings) {
    settings->setImageFitMode(FIT_ORIGINAL);
    const auto path = QDir(m_base).filePath("original.png");
    writeImage(path);
    Core core;
    auto keys = actionManager->keymap();
    keys[Scope::Inspect].insert("J", "scrollLeft");
    keys[Scope::Inspect].remove("Left");
    keys[Scope::Document].remove("Left");
    keys[Scope::Document].remove("K");
    keys[Scope::Document].remove("PgUp");
    keys[Scope::Document].remove("PgDown");
    keys[Scope::Document].insert("N", "nextImage");
    keys[Scope::Global].insert("B", "prevImage");
    actionManager->applyKeymap(keys);
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *viewer = core.mainWindow()->viewer();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(core.mainWindow()));
    auto *hint = viewer->findChild<FloatingMessage *>("inspectHint");
    ASSERT_TRUE(hint && hint->isVisible());
    auto *label = hint->findChild<QLabel *>("textLabel");
    ASSERT_TRUE(label);
    EXPECT_TRUE(label->text().contains("J/Right"));
    EXPECT_TRUE(label->text().contains("N/B"));
    EXPECT_FALSE(label->text().contains("PgUp"));
    EXPECT_FALSE(label->text().contains("J/K"));
    EXPECT_FALSE(label->text().contains("Wheel"));
    ASSERT_TRY_TRUE_TIMEOUT(hint->isHidden(), 5000);
    viewer->zoomIn();
    coretest::drainEvents();
    EXPECT_TRUE(hint->isHidden());
}

TEST_F(TestOverlayKeys, narrowHintBreaksBetweenPanAndBrowse) {
    FloatingWidgetContainer viewer;
    FloatingMessage hint(&viewer);
    auto *label = hint.findChild<QLabel *>("textLabel");
    ASSERT_TRUE(label);
    const QString pan = QStringLiteral("Arrow keys to pan");
    const QString browse = QStringLiteral("J/K or PgUp/PgDn to switch images");
    viewer.resize(label->fontMetrics().horizontalAdvance(browse) + 50, 240);
    viewer.show();
    hint.showHint({pan, browse}, 3000);
    coretest::drainEvents();
    EXPECT_EQ(label->text(), pan + '\n' + browse);
    EXPECT_TRUE(viewer.rect().contains(hint.geometry()));
}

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
    EXPECT_FALSE(actionManager->action("open")->isEnabled());

    // a bare Enter is no answer in a digits-answer menu: it must not
    // toggle the folder view behind the overlay
    QKeyEvent enterKey(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, nativeKeyNames().key(QStringLiteral("Enter")),
                       0u, 0u);
    QApplication::sendEvent(copyOverlay, &enterKey);
    QSignalSpy toggle(actionManager->action("toggleFolderView"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(copyOverlay, Qt::Key_Enter, Qt::KeypadModifier));
    EXPECT_TRUE(toggle.isEmpty());
    EXPECT_EQ(core.mainWindow()->currentViewMode(), MODE_DOCUMENT);
    EXPECT_TRUE(copyOverlay->isVisible());

    QApplication::sendEvent(copyOverlay, &esc);
    EXPECT_TRUE(!copyOverlay->isVisible());
    EXPECT_TRUE(actionManager->action("open")->isEnabled());

    // crop surface: Esc = cancel the selection and leave crop
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    EXPECT_TRUE(actionManager->action("nextImage")->isEnabled());
    auto *cropOverlay = core.mainWindow()->findChild<CropOverlay *>();
    EXPECT_TRUE(cropOverlay);
    QApplication::sendEvent(cropOverlay, &esc);
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return !core.mainWindow()->crop()->isActive();
        },
        5000));
}

TEST_F(TestOverlayKeys, saveChordsBelongOnlyToTheInteractiveDraftPrompt) {
    const auto path = QDir(m_base).filePath("svkeys.png");
    coretest::writeRectImage(path);
    const auto before = readTestFile(path);
    Core core;
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *window = core.mainWindow();
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    window->viewer()->setFocus();
    QSignalSpy saves(window->overlays(), &IOverlayHost::saveRequested);
    QSignalSpy saveAs(window->overlays(), &IOverlayHost::saveAsClicked);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier));
    ASSERT_TRUE(saves.isEmpty() && saveAs.isEmpty());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_H));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *prompt = window->findChild<SaveConfirmOverlay *>();
    ASSERT_TRUE(prompt && prompt->hasFocus());
    bool visitedResize = false;
    QTimer::singleShot(0, window, [&] {
        auto *resize = window->findChild<ResizeDialog *>();
        if(!resize)
            return;
        visitedResize = true;
        EXPECT_TRUE(coretest::deliverWindowKey(resize, Qt::Key_S, Qt::ControlModifier));
        EXPECT_TRUE(coretest::deliverWindowKey(resize, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier));
        resize->reject();
    });
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_R));
    ASSERT_TRUE(visitedResize);
    ASSERT_TRUE(saves.isEmpty() && saveAs.isEmpty());
    ASSERT_EQ(readTestFile(path), before);
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    ASSERT_TRUE(prompt->hasFocus());

    // A user binding outside the prompt cannot replace its fixed answer.
    actionManager->insertShortcut(Scope::Document, "Ctrl+S", "zoomIn");
    QSignalSpy zoom(actionManager->action("zoomIn"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(saves.count(), 1);
    EXPECT_TRUE(zoom.isEmpty());
    EXPECT_EQ(QImage(path).pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_FALSE(prompt->isVisible());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier));
    EXPECT_EQ(saves.count(), 1);
    EXPECT_EQ(zoom.count(), 1);
}

// Shortcut ownership alone cannot protect an edit when the window manager
// closes the window before the save prompt appears or the save completes.
TEST_F(TestOverlayKeys, closingTheWindowWaitsForTheEditAndItsSave) {
    const auto path = coretest::writeRectImage(QDir(m_base).filePath("closing.png"));
    WorkerPool pool(1);
    Core::Deps deps;
    deps.pool = &pool;
    Core core(deps);
    auto *window = core.mainWindow();
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && window->isVisible(), 10000);
    auto &documents = core.directoryModel()->documents();
    testpool::PoolHold edit(pool);
    ASSERT_TRY_TRUE_TIMEOUT(edit.started(), 5000);
    core.editing().flipH();
    ASSERT_TRUE(documents.editPending(path));
    ASSERT_FALSE(window->QWidget::close());
    edit.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && documents.hasEdit(path), 10000);

    window->overlays()->hideSaveOverlay();
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    window->viewer()->setFocus();
    QSignalSpy quit(actionManager->action("exit"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Q, Qt::ControlModifier));
    ASSERT_EQ(quit.count(), 1);
    ASSERT_TRUE(window->isVisible());
    ASSERT_TRUE(documents.hasEdit(path));
    auto *prompt = window->findChild<SaveConfirmOverlay *>();
    ASSERT_TRUE(prompt && prompt->isVisible() && prompt->isEnabled());
    testpool::PoolHold save(pool);
    ASSERT_TRY_TRUE_TIMEOUT(save.started(), 5000);
    core.editing().saveCurrentFile();
    ASSERT_TRUE(documents.savePending(path));
    EXPECT_FALSE(window->QWidget::close());
    save.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !documents.hasEdit(path), 10000);
    EXPECT_EQ(QImage(path).pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_TRUE(window->QWidget::close());
}

// After an external removal the next image has no edits. Checking only that
// image on close would lose the detached pixels after a cancelled prompt.
TEST_F(TestOverlayKeys, cancelledDetachedEditIsOfferedAgainOnCloseUntilDiscarded) {
    const auto source = coretest::writeRectImage(QDir(m_base).filePath("source.png"));
    const auto neighbour = QDir(m_base).filePath("other.png");
    writeImage(neighbour);
    Core core;
    auto *window = core.mainWindow();
    ASSERT_TRUE(core.loadPath(source));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && window->isVisible(), 10000);
    auto &documents = core.directoryModel()->documents();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && documents.hasEdit(source), 10000);
    const auto prompts = [window] {
        auto boxes = window->findChildren<QMessageBox *>();
        boxes.removeIf([](const auto *box) {
            return !box->isVisible();
        });
        return boxes;
    };
    ASSERT_TRUE(QFile::remove(source));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == neighbour && prompts().size() == 1, 10000);
    auto *first = prompts().constFirst();
    ASSERT_TRUE(first->button(QMessageBox::Save));
    ASSERT_TRUE(first->button(QMessageBox::Cancel));
    ASSERT_EQ(first->defaultButton(), first->button(QMessageBox::Cancel));
    first->button(QMessageBox::Cancel)->click();
    ASSERT_TRY_TRUE_TIMEOUT(prompts().isEmpty(), 5000);
    ASSERT_EQ(documents.detachedEdits().size(), 1);
    ASSERT_FALSE(window->QWidget::close());
    ASSERT_TRY_EQ_TIMEOUT(prompts().size(), 1, 5000);
    ASSERT_FALSE(window->QWidget::close());
    coretest::drainEvents();
    ASSERT_EQ(prompts().size(), 1);
    auto *discard = prompts().constFirst()->button(QMessageBox::Discard);
    ASSERT_TRUE(discard);
    discard->click();
    ASSERT_TRY_TRUE_TIMEOUT(documents.detachedEdits().isEmpty() && prompts().isEmpty(), 5000);
    EXPECT_TRUE(window->isVisible());
    EXPECT_TRUE(window->QWidget::close());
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
    ASSERT_TRUE(header && save && saveAs && discard);
    const QString originalHeader = header->text();
    const QString originalSave = save->text();
    const QString originalSaveAs = saveAs->text();
    const QString originalDiscard = discard->text();
    QSignalSpy saves(&overlay, &SaveConfirmOverlay::saveClicked);
    QSignalSpy saveAsRequests(&overlay, &SaveConfirmOverlay::saveAsClicked);
    QSignalSpy discards(&overlay, &SaveConfirmOverlay::discardClicked);
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, nativeKeyNames().key(QStringLiteral("Esc")), 0u,
                  0u);

    overlay.setSaving(true);
    overlay.setSaving(true); // repeated state projections must not reset the prompt
    EXPECT_EQ(header->text(), QCoreApplication::translate("SaveConfirmOverlay", "Saving…"));
    EXPECT_FALSE(save->isEnabled());
    EXPECT_FALSE(saveAs->isEnabled());
    EXPECT_FALSE(discard->isEnabled());
    save->click();
    saveAs->click();
    discard->click();
    QApplication::sendEvent(&overlay, &esc);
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
    save->click();
    saveAs->click();
    discard->click();
    QApplication::sendEvent(&overlay, &esc);
    EXPECT_EQ(saves.count(), 1);
    EXPECT_EQ(saveAsRequests.count(), 1);
    EXPECT_EQ(discards.count(), 2);
}

TEST_F(TestOverlayKeys, savingOverlayOutlivesImageRefreshes) {
    const QString path = QDir(m_base).filePath("saving-overlay.png");
    writeImage(path);
    Core core;
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *overlays = core.mainWindow()->overlays();
    ASSERT_TRUE(overlays);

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
    EXPECT_TRUE(overlay->isVisible());
    EXPECT_EQ(header->text(), QCoreApplication::translate("SaveConfirmOverlay", "Unsaved edits"));
    EXPECT_TRUE(save->isEnabled());
    overlays->hideSaveOverlay();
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
        QKeyEvent ev(QEvent::KeyPress, key, mods, nativeKeyNames().key(QLatin1String(keyName)), 0u, 0u);
        QApplication::sendEvent(w, &ev);
    };

    // Copy and save disable the navigation action. Crop leaves the action
    // live and has to claim its own keys before Qt dispatches the shortcut.
    QSignalSpy nextImage(actionManager->action("nextImage"), &QAction::triggered);
    QSignalSpy fullscreen(actionManager->action("toggleFullscreen"), &QAction::triggered);

    // --- the copy menu: Right must not be yielded at all
    core.mainWindow()->overlays()->triggerCopyOverlay();
    auto *copyOverlay = core.mainWindow()->findChild<CopyOverlay *>();
    // ASSERT: the lines below dereference it; a missing overlay is a
    // failure with a name, not a segfault
    ASSERT_TRUE(copyOverlay && copyOverlay->isVisible());
    EXPECT_FALSE(actionManager->action("nextImage")->isEnabled());
    press(copyOverlay, Qt::Key_Right, "Right");
    EXPECT_EQ(nextImage.count(), 0); // consumed: never reached the action system
    EXPECT_TRUE(copyOverlay->isVisible());
    // ...while a display key still is (F toggles fullscreen)
    press(copyOverlay, Qt::Key_F, "F");
    EXPECT_EQ(fullscreen.count(), 1);
    QKeyEvent closeCopy(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(copyOverlay, &closeCopy);

    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *saveOverlay = core.mainWindow()->findChild<SaveConfirmOverlay *>();
    ASSERT_TRUE(saveOverlay && saveOverlay->isVisible());
    press(saveOverlay, Qt::Key_Right, "Right");
    EXPECT_EQ(nextImage.count(), 0);
    press(saveOverlay, Qt::Key_Escape, "Esc");
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(saveOverlay->isVisible());

    // --- the crop surface: Right must not walk, and the selection survives
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    EXPECT_TRUE(actionManager->action("nextImage")->isEnabled());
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
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("toggleFolderView")));
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("toggleSlideshow")));
    EXPECT_TRUE(isSubjectChangingAction(QStringLiteral("moveToTrash")));
    // the display keys are deliberately NOT in it — they are what the
    // overlay idiom exists to keep working
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("toggleFullscreen")));
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("zoomIn")));
    EXPECT_TRUE(!isSubjectChangingAction(QStringLiteral("fitWindow")));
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

TEST_F(TestOverlayKeys, onlyBareEscapeDiscardsAndNeitherReturnLeavesThePrompt) {
    const auto path = QDir(m_base).filePath("edited.png");
    coretest::writeRectImage(path);
    Core core;
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *window = core.mainWindow();
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    window->viewer()->setFocus();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_H));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.directoryModel()->documents().hasEdit(path), 10000);
    auto *prompt = window->findChild<SaveConfirmOverlay *>();
    ASSERT_TRUE(prompt && prompt->hasFocus());
    actionManager->insertShortcut(Scope::Document, "Ctrl+Enter", "zoomIn");
    actionManager->addShortcut("Alt+Esc", "zoomIn");
    QSignalSpy zoom(actionManager->action("zoomIn"), &QAction::triggered);
    QSignalSpy toggle(actionManager->action("toggleFolderView"), &QAction::triggered);
    QSignalSpy discard(prompt, &SaveConfirmOverlay::discardClicked);
    for(auto mod : {Qt::ControlModifier, Qt::AltModifier, Qt::ShiftModifier, Qt::MetaModifier})
        ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Escape, mod));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Return));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Enter, Qt::KeypadModifier));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Return, Qt::ControlModifier));
    EXPECT_TRUE(zoom.isEmpty());
    EXPECT_TRUE(toggle.isEmpty());
    EXPECT_TRUE(discard.isEmpty());
    EXPECT_TRUE(core.directoryModel()->documents().hasEdit(path));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Escape));
    EXPECT_EQ(discard.count(), 1);
    ASSERT_TRY_TRUE_TIMEOUT(!core.directoryModel()->documents().hasEdit(path), 10000);
}

TEST_F(TestOverlayKeys, renameKeepsItsAnswersWhenShortcutsAreRebound) {
    FloatingWidgetContainer window;
    window.resize(640, 480);
    actionManager->attachWindowSurface(&window);
    RenameOverlay rename(&window);
    actionManager->addShortcut("Ctrl+Enter", "exit");
    QSignalSpy exitAction(actionManager->action("exit"), &QAction::triggered);
    QSignalSpy renameAction(&rename, &RenameOverlay::renameRequested);
    window.show();
    window.activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(&window));
    rename.setName("photo.png");
    rename.show();
    auto *editor = rename.findChild<QLineEdit *>("fileName");
    ASSERT_NE(editor, nullptr);
    ASSERT_TRY_TRUE_TIMEOUT(editor->hasFocus(), 1000);
    ASSERT_TRUE(coretest::deliverWindowKey(editor, Qt::Key_Return, Qt::ControlModifier));
    ASSERT_TRUE(coretest::deliverWindowKey(editor, Qt::Key_Escape, Qt::ShiftModifier));
    EXPECT_TRUE(exitAction.isEmpty());
    EXPECT_TRUE(renameAction.isEmpty());
    ASSERT_TRUE(editor->hasFocus());
    ASSERT_TRUE(coretest::deliverWindowKey(editor, Qt::Key_Enter, Qt::KeypadModifier));
    EXPECT_EQ(renameAction.count(), 1);
    EXPECT_TRUE(rename.isHidden());
}
