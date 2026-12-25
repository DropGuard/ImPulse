#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>
#include <QFileDialog>
#include <QTimer>

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "gui/dialogs/settingsdialog.h"

#include "gui/crop/cropcontroller.h"
#include "gui/crop/cropoverlay.h"
#include "gui/crop/croppanel.h"
#include "gui/overlays/saveconfirmoverlay.h"
class TestCrop : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    QString m_base, m_alpha;

    void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }
    static void openKeyboardDocument(Core &core, const QString &path) {
        ASSERT_TRUE(core.loadPath(path));
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
        auto *window = core.mainWindow();
        window->show();
        ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
        window->activateWindow();
        ASSERT_TRUE(QTest::qWaitForWindowActive(window));
        window->viewer()->setFocus();
        ASSERT_TRUE(window->viewer()->hasFocus());
    }
    QString uniqueDir(const QString &tag) {
        const QString dir = QDir(m_base).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("crop");
        m_alpha = QDir(m_base).filePath("alpha");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

// entering crop used to force a fit window ("so CropOverlay won't go
// crazy") — throwing away the zoom the user had framed the crop in. The
// overlay's geometry is pushed from the viewer at entry and the zoom
// relays are physically disconnected while cropping, so there is nothing
// for the reset to guard: the view must be exactly where the user left it.
namespace coretest {

// A KeyPress the way ShortcutBuilder will see it: with a real native scan code,
// because a synthesized event's default 0 yields an empty shortcut name and
// would silently resolve to nothing.
inline QKeyEvent keyPressFor(Qt::Key key, const QString &keyName, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    return QKeyEvent(QEvent::KeyPress, key, modifiers, scanCodeFor(keyName), 0u, 0u, QString(), false, 0);
}

// a grid-targeted key press over keyPressFor: this suite drives its surface
// by name+scancode, not by raw Qt::Key
inline void pressGridKey(TestableFolderGridView &grid, const QString &keyName, Qt::Key key,
                         Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent press = keyPressFor(key, keyName, modifiers);
    grid.keyPressEvent(&press);
}

} // namespace coretest

TEST_F(TestCrop, cropShortcutTogglesAfterQueuedEventsAndReturnsToDocumentKeys) {
    const QString first = QDir(m_alpha).filePath("a.png");
    const QString second = QDir(m_alpha).filePath("b.png");
    writeImage(first);
    writeImage(second);
    Core core;
    ASSERT_NO_FATAL_FAILURE(openKeyboardDocument(core, first));
    auto *window = core.mainWindow();

    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    coretest::drainEvents(); // include queued focus changes from showing the side panel
    ASSERT_TRUE(window->crop()->isActive());
    auto *overlay = window->findChild<CropOverlay *>();
    ASSERT_NE(overlay, nullptr);
    EXPECT_TRUE(overlay->hasFocus());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    coretest::drainEvents();
    ASSERT_FALSE(window->crop()->isActive());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Right));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == second && core.isSettled(), 10000);

    actionManager->removeAllShortcuts(Scope::Document, "crop");
    actionManager->insertShortcut(Scope::Document, "7", "crop");
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_7));
    ASSERT_TRUE(window->crop()->isActive());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    EXPECT_TRUE(window->crop()->isActive());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_7));
    EXPECT_FALSE(window->crop()->isActive());
}

TEST_F(TestCrop, explicitSelectionEditorsKeepTheirKeysUntilCropCloses) {
    const QString path = QDir(m_alpha).filePath("selection.png");
    writeImage(path);
    Core core;
    ASSERT_NO_FATAL_FAILURE(openKeyboardDocument(core, path));
    auto *window = core.mainWindow();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    auto *panel = window->findChild<CropPanel *>();
    ASSERT_NE(panel, nullptr);
    auto *width = panel->findChild<QSpinBox *>("width");
    auto *height = panel->findChild<QSpinBox *>("height");
    auto *cancel = panel->findChild<QPushButton *>("cancelButton");
    ASSERT_TRUE(width && height && cancel);
    actionManager->insertShortcut(Scope::Document, "F", "scrollRight");
    QSignalSpy fullscreen(actionManager->action("toggleFullscreen"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Tab));
    ASSERT_TRUE(width->hasFocus());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_F));
    EXPECT_TRUE(fullscreen.isEmpty()); // entering a field cannot resurrect the overridden parent key
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    EXPECT_TRUE(window->crop()->isActive());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Tab));
    ASSERT_TRUE(height->hasFocus());
    // SpinBoxInputFix needs a native scan code to pass a digit to QSpinBox.
    height->selectAll();
    QKeyEvent digit(QEvent::KeyPress, Qt::Key_3, Qt::NoModifier, coretest::scanCodeFor("3"), 0u, 0u, "3");
    QApplication::sendEvent(height, &digit);
    QTest::mouseClick(width, Qt::LeftButton);
    ASSERT_TRUE(width->hasFocus());
    EXPECT_EQ(height->value(), 3);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    EXPECT_TRUE(window->crop()->isActive());
    QTest::mouseClick(cancel, Qt::LeftButton);
    ASSERT_FALSE(window->crop()->isActive());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    EXPECT_TRUE(window->crop()->isActive());
}

TEST_F(TestCrop, escapeFromFieldCancelsOnlySelectionAndUndoStepsBackThroughEdits) {
    const QString path = QDir(m_alpha).filePath("undo.png");
    coretest::writeRectImage(path);
    QImage original(path);
    original.setPixelColor(1, 1, Qt::green);
    ASSERT_TRUE(original.save(path));
    const auto before = readTestFile(path);
    Core core;
    ASSERT_NO_FATAL_FAILURE(openKeyboardDocument(core, path));
    auto *window = core.mainWindow();
    const auto pixels = [&] {
        return *core.directoryModel()->cachedImage(path)->getImage();
    };
    const auto source = pixels();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_R, Qt::ControlModifier));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto rotated = pixels();
    ASSERT_EQ(rotated.size(), source.size().transposed());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    auto *overlay = window->findChild<CropOverlay *>();
    auto *panel = window->findChild<CropPanel *>();
    ASSERT_TRUE(overlay && panel);
    auto *width = panel->findChild<QSpinBox *>("width");
    ASSERT_TRUE(width);
    overlay->selectAll();
    width->setValue(4);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Tab));
    ASSERT_TRUE(width->hasFocus());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Escape));
    ASSERT_FALSE(window->crop()->isActive());
    ASSERT_TRUE(window->isVisible());
    ASSERT_EQ(pixels(), rotated);
    auto *prompt = window->findChild<SaveConfirmOverlay *>();
    ASSERT_TRUE(prompt && prompt->hasFocus());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Escape));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_TRUE(window->isVisible());
    ASSERT_FALSE(core.directoryModel()->documents().hasEdit(path));
    ASSERT_EQ(pixels(), source);
    ASSERT_EQ(readTestFile(path), before);

    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_R, Qt::ControlModifier));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_H));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto flipped = pixels();
    ASSERT_NE(flipped, rotated);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    ASSERT_TRUE(window->crop()->isActive());
    EXPECT_EQ(width->value(), 0);
    overlay->selectAll();
    width->setValue(5);
    for(auto mod : {Qt::ControlModifier, Qt::AltModifier, Qt::ShiftModifier, Qt::MetaModifier}) {
        ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Escape, mod));
        ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Return, mod));
        ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Enter, mod | Qt::KeypadModifier));
        ASSERT_TRUE(window->crop()->isActive());
    }
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Enter, Qt::KeypadModifier));
    ASSERT_FALSE(window->crop()->isActive());
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(pixels().width(), 5);
    for(const auto &expected : {flipped, rotated, source}) {
        ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Z, Qt::ControlModifier));
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
        EXPECT_EQ(pixels(), expected);
        EXPECT_EQ(core.directoryModel()->documents().hasEdit(path), expected != source);
    }
    EXPECT_EQ(readTestFile(path), before);
}

TEST_F(TestCrop, enterCommitsTypedWidthBeforeThePromptCanSave) {
    const QString path = QDir(m_alpha).filePath("save.png");
    coretest::writeRectImage(path);
    const auto before = readTestFile(path);
    Core core;
    ASSERT_NO_FATAL_FAILURE(openKeyboardDocument(core, path));
    auto *window = core.mainWindow();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    auto *panel = window->findChild<CropPanel *>();
    ASSERT_TRUE(panel);
    window->findChild<CropOverlay *>()->selectAll();
    auto *width = panel->findChild<QSpinBox *>("width");
    width->setValue(9);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Tab));
    ASSERT_TRUE(width->hasFocus());
    width->clear();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Return));
    ASSERT_TRUE(window->crop()->isActive());
    QKeyEvent digit(QEvent::KeyPress, Qt::Key_6, Qt::NoModifier, coretest::scanCodeFor("6"), 0u, 0u, "6");
    QApplication::sendEvent(width, &digit);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier));
    ASSERT_TRUE(window->crop()->isActive());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Return));
    ASSERT_FALSE(window->crop()->isActive());
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(core.directoryModel()->cachedImage(path)->size(), QSize(6, 8));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Enter, Qt::KeypadModifier));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(window->currentViewMode(), MODE_DOCUMENT);
    ASSERT_EQ(readTestFile(path), before);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(QImage(path).size(), QSize(6, 8));
    EXPECT_FALSE(core.directoryModel()->documents().hasEdit(path));
}

TEST_F(TestCrop, cropButtonAppliesTypedPositionBeforeSaveAsCanOpen) {
    const QString path = QDir(m_alpha).filePath("save-as.png");
    coretest::writeRectImage(path);
    const auto before = readTestFile(path);
    Core core;
    ASSERT_NO_FATAL_FAILURE(openKeyboardDocument(core, path));
    auto *window = core.mainWindow();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_X));
    window->findChild<CropOverlay *>()->selectAll();
    auto *panel = window->findChild<CropPanel *>();
    panel->findChild<QSpinBox *>("width")->setValue(6);
    auto *left = panel->findChild<QSpinBox *>("posX");
    left->setFocus();
    left->selectAll();
    QKeyEvent digit(QEvent::KeyPress, Qt::Key_9, Qt::NoModifier, coretest::scanCodeFor("9"), 0u, 0u, "9");
    QApplication::sendEvent(left, &digit);
    bool sawDialog = false;
    QTimer cancel;
    QObject::connect(&cancel, &QTimer::timeout, window, [&] {
        if(auto *dialog = window->findChild<QFileDialog *>()) {
            sawDialog = true;
            dialog->reject();
        }
    });
    cancel.start(10);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier));
    ASSERT_TRUE(window->crop()->isActive());
    ASSERT_FALSE(sawDialog);
    QTest::mouseClick(panel->findChild<QPushButton *>("cropButton"), Qt::LeftButton);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_FALSE(window->crop()->isActive());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier));
    ASSERT_TRY_TRUE_TIMEOUT(sawDialog && core.isSettled(), 10000);
    EXPECT_EQ(core.directoryModel()->cachedImage(path)->size(), QSize(6, 8));
    EXPECT_EQ(core.directoryModel()->cachedImage(path)->getImage()->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(readTestFile(path), before);
    core.editing().undoEdit();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(core.directoryModel()->documents().hasEdit(path));
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    sawDialog = false;
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier));
    EXPECT_FALSE(sawDialog);
    EXPECT_EQ(readTestFile(path), before);
}

// X on a framed view — mode 3, free-zoomed to 1.44x, panned, in a
// visible 1600x900 window — must preserve everything the user framed:
// scale, mode and the viewport rect, exactly. The old entry forced a
// fit window ("so CropOverlay won't go crazy"), resetting the very
// framing the user had composed.
TEST_F(TestCrop, cropEntryPreservesFramedView) {
    QImage big(2000, 1200, QImage::Format_RGB32);
    big.fill(Qt::darkMagenta);
    EXPECT_TRUE(big.save(QDir(m_base).filePath("framed.png"), "PNG"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("framed.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("framed.png");
        },
        10000));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("framed.png"));
    auto *viewer = core.mainWindow()->findChild<ViewerWidget *>();
    ASSERT_TRUE(viewer);
    core.mainWindow()->resize(1600, 900);
    core.mainWindow()->show();
    coretest::drainEvents();
    core.mainWindow()->fitOriginal();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return viewer->fitMode() == FIT_ORIGINAL;
        },
        5000));
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);
    viewer->zoomIn();
    viewer->zoomIn();
    viewer->scrollLeft();
    coretest::drainEvents();
    float scaleBefore = viewer->currentScale();
    QRect rectBefore = viewer->imageRect();
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    coretest::drainEvents();
    EXPECT_TRUE(qFuzzyCompare(viewer->currentScale(), scaleBefore));
    EXPECT_EQ(static_cast<int>(viewer->fitMode()), static_cast<int>(FIT_FREE));
    EXPECT_EQ(viewer->imageRect(), rectBefore);
}

// zoom stays available while crop is active (Framing policy): it is how
// the user fine-frames the selection, and the selection is image-anchored
// so it rides the zoom unchanged. Fit stays blocked — a fit would reset
// the view the user is framing in.
TEST_F(TestCrop, cropAllowsZoomFineTuning) {
    QImage big(2000, 1200, QImage::Format_RGB32);
    big.fill(Qt::darkYellow);
    EXPECT_TRUE(big.save(QDir(m_base).filePath("fine.png"), "PNG"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("fine.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("fine.png");
        },
        10000));
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("fine.png"));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *viewer = core.mainWindow()->findChild<ViewerWidget *>();
    ASSERT_TRUE(viewer);
    core.mainWindow()->fitOriginal();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return viewer->fitMode() == FIT_ORIGINAL;
        },
        5000));
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);
    const float entryScale = viewer->currentScale();
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);
    EXPECT_TRUE(qFuzzyCompare(viewer->currentScale(), entryScale));
    auto *overlay = core.mainWindow()->findChild<CropOverlay *>();
    ASSERT_TRUE(overlay);
    overlay->selectAll();

    viewer->zoomIn();
    EXPECT_TRUE(viewer->currentScale() > 1.0f);
    // the selection is image-anchored: zooming re-derives the mapping,
    // the selection itself does not move or scale
    EXPECT_EQ(overlay->imageScale(), viewer->currentScale());

    // panning works while framing: the image rect moves under the
    // overlay, and the mapping re-derives (canvasViewportChanged)
    QRect rectBefore = viewer->imageRect();
    viewer->scrollLeft();
    // scrollSmooth animates through a QTimeLine — poll until it moves
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return viewer->imageRect() != rectBefore;
        },
        2000));
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());

    // fit remains blocked while framing — a fit would reset the very
    // view the user is framing in
    float scale = viewer->currentScale();
    viewer->fitWindow();
    EXPECT_TRUE(qAbs(viewer->currentScale() - scale) < 0.001f);
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());

    // leaving crop releases the policy: the fit keys work again — the
    // mode semantics were never vetoed, only deferred while the overlay
    // held the canvas. (No navigation assert here: fork-per-slot means
    // this fork's directory holds only the files this test created, and
    // a cross-test file assumption is exactly what the isolation
    // forbids — prevImage in a one-file directory legitimately no-ops.
    // TestShortcutDelivery covers navigation across fit modes.)
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(!core.mainWindow()->crop()->isActive());
    viewer->fitWindow();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return viewer->fitMode() == FIT_WINDOW;
        },
        5000));
    EXPECT_EQ(viewer->fitMode(), FIT_WINDOW);
}

// Enter is the crop's own key: with no selection it is consumed — it
// must not resolve as folder view (its global binding), with or without
// the pending-work lock. Owned keys do not pass through.
TEST_F(TestCrop, cropOwnsEnterEvenWithoutSelection) {
    QImage img(64, 32, QImage::Format_RGB32);
    img.fill(Qt::red);
    EXPECT_TRUE(img.save(QDir(m_base).filePath("enter.png"), "PNG"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("enter.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("enter.png");
        },
        10000));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("enter.png"));
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    auto *overlay = core.mainWindow()->findChild<CropOverlay *>();
    ASSERT_TRUE(overlay);

    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(overlay, &enter);

    EXPECT_TRUE(core.mainWindow()->crop()->isActive());                    // the surface stayed
    EXPECT_EQ(core.viewState().viewMode.value(), MODE_DOCUMENT);           // no folder switch
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("enter.png")); // no navigation
    const auto image = core.directoryModel()->cachedImage(QDir(m_base).filePath("enter.png"));
    ASSERT_TRUE(image);
    EXPECT_FALSE(image->isEdited()); // nothing applied
}

TEST_F(TestCrop, cropPanelSurvivesAnEarlyTrigger) {
    writeImage(QDir(m_base).filePath("crop.png"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("crop.png")));
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    core.mainWindow()->crop()->toggle();
    EXPECT_TRUE(!core.mainWindow()->crop()->isActive());
}

namespace {
struct CropPanelScene {
    CropPanelScene() {
        QPixmap image(100, 100);
        image.fill(Qt::red);
        viewer.showImage(std::make_unique<QPixmap>(image));
        overlay = std::make_unique<CropOverlay>(&viewer);
        panel = std::make_unique<CropPanel>(overlay.get());
        panel->setImageRealSize(QSize(100, 100));
    }

    ViewerWidget viewer;
    std::unique_ptr<CropOverlay> overlay;
    std::unique_ptr<CropPanel> panel;
};

enum class CropPanelInput {
    Cancel,
    Width,
    Position,
    Crop,
    Escape,
    Apply
};
struct CropPanelCase {
    const char *name;
    CropPanelInput input;
};
} // namespace

class CropPanelConnections : public TestCrop, public ::testing::WithParamInterface<CropPanelCase> {};

TEST_P(CropPanelConnections, DeliversOnlyTheRequestedAction) {
    CropPanelScene scene;
    auto &panel = *scene.panel;
    auto &overlay = *scene.overlay;
    auto *cancelBtn = panel.findChild<QPushButton *>("cancelButton");
    auto *cropBtn = panel.findChild<QPushButton *>("cropButton");
    auto *posX = panel.findChild<QSpinBox *>("posX");
    auto *width = panel.findChild<QSpinBox *>("width");
    auto *height = panel.findChild<QSpinBox *>("height");
    ASSERT_TRUE(cancelBtn && cropBtn && posX && width && height);
    QSignalSpy cancel(&panel, &CropPanel::cancel);
    QSignalSpy crop(&panel, &CropPanel::crop);
    QSignalSpy selection(&panel, &CropPanel::selectionChanged);
    QSignalSpy overlaySelection(&overlay, &CropOverlay::selectionChanged);

    // Every case gets the same real viewer/overlay geometry and a fresh scene.
    emit panel.selectAll();
    ASSERT_EQ(overlaySelection.count(), 1);
    ASSERT_EQ(width->value(), 100);
    ASSERT_EQ(height->value(), 100);
    ASSERT_TRUE(cancel.isEmpty() && crop.isEmpty());
    width->setValue(50);
    selection.clear();
    const auto input = GetParam().input;
    switch(input) {
    case CropPanelInput::Cancel: cancelBtn->click(); break;
    case CropPanelInput::Width:
        width->setValue(40);
        EXPECT_EQ(selection.count(), 1);
        break;
    case CropPanelInput::Position:
        posX->setValue(7);
        EXPECT_EQ(selection.count(), 1);
        break;
    case CropPanelInput::Crop: cropBtn->click(); break;
    case CropPanelInput::Escape: emit overlay.escPressed(); break;
    case CropPanelInput::Apply: emit overlay.cropApply(); break;
    }
    const bool cancels = input == CropPanelInput::Cancel || input == CropPanelInput::Escape;
    const bool crops = input == CropPanelInput::Crop || input == CropPanelInput::Apply;
    EXPECT_EQ(cancel.count(), cancels ? 1 : 0);
    ASSERT_EQ(crop.count(), crops ? 1 : 0);
    if(crops)
        EXPECT_EQ(crop.first().first().toRect(), QRect(0, 0, 50, 100));
}

INSTANTIATE_TEST_SUITE_P(Inputs, CropPanelConnections,
                         ::testing::Values(CropPanelCase{"CancelButton", CropPanelInput::Cancel},
                                           CropPanelCase{"WidthBox", CropPanelInput::Width},
                                           CropPanelCase{"PositionBox", CropPanelInput::Position},
                                           CropPanelCase{"CropButton", CropPanelInput::Crop},
                                           CropPanelCase{"Escape", CropPanelInput::Escape},
                                           CropPanelCase{"Apply", CropPanelInput::Apply}),
                         [](const ::testing::TestParamInfo<CropPanelCase> &caseInfo) {
                             return caseInfo.param.name;
                         });

// The AR resize, characterized case by case before its "split this up"
// refactor: with the aspect locked to 16:9 and the selection at the full
// image, a press on each of the overlay's eight handles and a drag inward
// must keep the ratio through the KeepAspectRatio + toSize() rounding, move
// the dragged edge, and leave the anchor corner exactly where it was (the
// cases without an anchor move keep the top-left). The press points come
// from the selection rect the signal reports — the corner/edge/center of the
// rect, which is where the handles sit by construction; which case a press
// selects stays production's decision, asserted here through the outcomes.
namespace {
struct ArScenario {
    ArScenario(const char *description, int handleIndex, QPoint drag, int anchorCorner)
        : what(description), handle(handleIndex), delta(drag), anchor(anchorCorner) {
    }

    const char *what;
    int handle;   // the overlay's own handle index (0..7)
    QPoint delta; // the drag, chosen to shrink inward
    int anchor;   // the pre-rect corner that must not move: 1 bottomRight,
                  // 2 bottomLeft, 3 topRight, 0 none (topLeft stays)
};
} // namespace

class ArResizeTest : public TestCrop, public ::testing::WithParamInterface<ArScenario> {};

TEST_P(ArResizeTest, arResizeKeepsTheRatioAndTheAnchor) {
    const ArScenario scenario = GetParam();
    QPixmap pm(480, 300);
    pm.fill(Qt::darkCyan);
    ViewerWidget viewer;
    viewer.resize(800, 600);
    viewer.show();
    coretest::drainEvents();
    viewer.showImage(std::make_unique<QPixmap>(pm));
    coretest::drainEvents();
    CropOverlay overlay(&viewer);
    overlay.setAspectRatio(QPointF(16, 9));
    overlay.setLockAspectRatio(true);
    QSignalSpy selection(&overlay, &CropOverlay::selectionChanged);
    overlay.selectAll();
    ASSERT_GE(selection.count(), 1);
    ASSERT_EQ(selection.last().size(), 1);
    const QRect pre = selection.last().at(0).toRect();
    ASSERT_EQ(pre, QRect(0, 0, 480, 300)) << "selectAll selected the whole image";

    // the press point: the handles sit on the selection's SCREEN rect, so the
    // probe is placed from viewer->imageRect() — corners hold their corner
    // point, edges a few pixels in — well inside a 16 px handle. The drag is
    // a screen-space delta; the overlay divides it by the live scale before
    // the AR math sees it.
    const QRect screen = viewer.imageRect();
    const int sx = screen.x(), sy = screen.y(), sw = screen.width(), sh = screen.height();
    const int scx = sx + sw / 2, scy = sy + sh / 2;
    QPoint press;
    switch(scenario.handle) {
    case 0: press = {sx + 8, sy + 8}; break;
    case 1: press = {sx + sw - 8, sy + 8}; break;
    case 2: press = {sx + 8, sy + sh - 8}; break;
    case 3: press = {sx + sw - 8, sy + sh - 8}; break;
    case 4: press = {sx + 8, scy - 8}; break;
    case 5: press = {sx + sw - 8, scy - 8}; break;
    case 6: press = {scx - 8, sy + 8}; break;
    default: press = {scx - 8, sy + sh - 8}; break;
    }

    QMouseEvent pressEvent(QEvent::MouseButtonPress, press, press, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&overlay, &pressEvent);
    QMouseEvent moveEvent(QEvent::MouseMove, press + scenario.delta, press + scenario.delta, Qt::NoButton,
                          Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&overlay, &moveEvent);

    ASSERT_GT(selection.count(), 1) << scenario.what << ": the drag produced no selection";
    ASSERT_EQ(selection.last().size(), 1);
    const QRect post = selection.last().at(0).toRect();
    EXPECT_NE(post.size(), pre.size()) << scenario.what << ": the drag did nothing";
    // the ratio survives KeepAspectRatio followed by toSize() rounding
    // (about a pixel per edge on a few-hundred-pixel rect)
    const double ratio = double(post.width()) / double(post.height());
    EXPECT_NEAR(ratio, 16.0 / 9.0, 0.06) << qPrintable(
        QStringLiteral("%1: %2x%3").arg(scenario.what).arg(post.width()).arg(post.height()));
    switch(scenario.anchor) {
    case 1: EXPECT_EQ(post.bottomRight(), pre.bottomRight()) << scenario.what; break;
    case 2: EXPECT_EQ(post.bottomLeft(), pre.bottomLeft()) << scenario.what; break;
    case 3: EXPECT_EQ(post.topRight(), pre.topRight()) << scenario.what; break;
    default: EXPECT_EQ(post.topLeft(), pre.topLeft()) << scenario.what; break;
    }
}

INSTANTIATE_TEST_SUITE_P(
    ar, ArResizeTest,
    ::testing::Values(ArScenario{"top_left_handle", 0, {60, 40}, 1}, ArScenario{"top_right_handle", 1, {-60, 40}, 2},
                      ArScenario{"bottom_left_handle", 2, {60, -40}, 3},
                      ArScenario{"bottom_right_handle", 3, {-60, -40}, 0}, ArScenario{"left_edge", 4, {60, 0}, 3},
                      ArScenario{"right_edge", 5, {-60, 0}, 0}, ArScenario{"top_edge", 6, {0, 40}, 2},
                      ArScenario{"bottom_edge", 7, {0, -40}, 0}),
    [](const ::testing::TestParamInfo<ArScenario> &scenarioInfo) {
        return scenarioInfo.param.what;
    });

// ---- FolderGridView's navigation cluster: the selection math (columns,
// shifted columns on irregular last rows, page jumps) and the zoom clamps,
// driven on a real sized+shown grid. Column counts are self-calibrated
// from the observed selectBelow jump instead of hardcoding layout
// arithmetic, so the tests survive spacing/margin changes.

// The cutover half of #365: a key event into the grid's keyPressEvent
// resolves through the grid's OWN scope table, whose defaults are the
// literal translation of the hardcoded switch this replaced — so each
// default binding is driven as a physical key and the grid must behave
// exactly as the hardcoded era did. The actions' receivers live in the
// Core window (proxy → view → grid, pinned by
// gridActionsDriveTheGridThroughTheFullChain); this pin is the key half,
// so the movement methods are connected locally. Scan codes are
// self-calibrated from the platform's own table — a synthesized event
// with scan code 0 yields an empty shortcut name and resolves to
// nothing, which is exactly the trap the sweep must not sit on.
TEST_F(TestCrop, gridKeysResolveThroughTheScopeTable) {
    coretest::TestableFolderGridView grid;
    grid.resize(500, 600);
    grid.populate(25);
    grid.show();
    grid.select(0);
    // the grid-scope wiring, re-created the way core.cpp's
    // connectWindowActions lands it: connectAction on the registry
    actionManager->connectAction("gridSelectNext", &grid, &FolderGridView::selectNext);
    actionManager->connectAction("gridSelectPrev", &grid, &FolderGridView::selectPrev);
    actionManager->connectAction("gridSelectAbove", &grid, &FolderGridView::selectAbove);
    actionManager->connectAction("gridSelectBelow", &grid, &FolderGridView::selectBelow);
    actionManager->connectAction("gridPageUp", &grid, &FolderGridView::pageUp);
    actionManager->connectAction("gridPageDown", &grid, &FolderGridView::pageDown);
    actionManager->connectAction("gridSelectFirst", &grid, &FolderGridView::selectFirst);
    actionManager->connectAction("gridSelectLast", &grid, &FolderGridView::selectLast);
    actionManager->connectAction("gridSelectAll", &grid, &FolderGridView::selectAll);
    actionManager->connectAction("gridOpen", &grid, &FolderGridView::activateCurrent);

    // the grid surface goes live: the scope's keys ride QShortcuts on the
    // grid and fire through QShortcutMap on window-delivered keys
    actionManager->attachGridSurface(&grid);
    grid.activateWindow();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(&grid));
    grid.setFocus();
    EXPECT_TRUE(grid.hasFocus());

    QSignalSpy nextImageGlobal(actionManager->action("nextImage"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Right));
    EXPECT_EQ(grid.currentRow(), 1);
    EXPECT_EQ(nextImageGlobal.count(), 0);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Left));
    EXPECT_EQ(grid.currentRow(), 0);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Left));
    EXPECT_EQ(grid.currentRow(), 0); // past the start: stays
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Down));
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Up));
    EXPECT_EQ(grid.currentRow(), 0);

    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_End));
    EXPECT_EQ(grid.currentRow(), 24);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Home));
    EXPECT_EQ(grid.currentRow(), 0);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_PageDown));
    const int paged = grid.currentRow();
    EXPECT_TRUE(paged > 0) << "PgDown never left the first row";
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_PageUp));
    EXPECT_EQ(grid.currentRow(), 0); // and back

    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_A, Qt::ControlModifier));
    EXPECT_EQ(grid.selectedRows().count(), 25); // Ctrl+A: everything

    QSignalSpy up(actionManager->action("goUp"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Backspace));
    EXPECT_EQ(up.count(), 1); // goUp is the grid scope's own binding

    QSignalSpy activated(&grid, &FolderGridView::itemActivated);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Return));
    EXPECT_EQ(activated.count(), 1);
    EXPECT_EQ(activated.first().first().toInt(), 0);

    grid.select(5);
    ASSERT_TRUE(coretest::deliverWindowKey(&grid, Qt::Key_Escape));
    EXPECT_EQ(grid.currentRow(), 5); // an unscoped key never moves the grid

    // activation on an empty selection is guarded, not emitted blind.
    // This grid is never attached or shown, so it has no QShortcut
    // surface: the pin is that an UNCLAIMED Return still cannot activate,
    // which is the grid's own guard rather than the map's.
    coretest::TestableFolderGridView emptyGrid;
    emptyGrid.resize(300, 300);
    emptyGrid.populate(2);
    emptyGrid.show();
    QSignalSpy emptyActivation(&emptyGrid, &FolderGridView::itemActivated);
    coretest::pressGridKey(emptyGrid, "Enter", Qt::Key_Return);
    EXPECT_EQ(emptyActivation.count(), 0);

    actionManager->attachGridSurface(nullptr);
}
