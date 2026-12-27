// Widget-level tests for the GUI surfaces: overlays, panels, the folder grid's
// keyboard and drag behaviour, the settings dialog, and the small pure helpers.
//
// Split out of core_nav_tests.cpp, which had grown to 3595 lines and 112 tests
// covering eight unrelated surfaces. The line drawn here is dependency, not
// domain: nothing in this file constructs a Core, a DirectoryModel or a
// Thumbnailer, so none of it pays for an engine, a watcher or an async listing.
// The tests that DO need those stayed behind in core_nav_tests.cpp.
//
// The `base`/`alpha`/`beta` members of the old shared fixture are gone on
// purpose: a test that needs a directory makes its own. Sharing one tree across
// a file is how a test that forgets to clean up poisons its neighbours.
#include "gtest_qt.h"
#include "gui/overlays/fullscreeninfooverlayproxy.h"
#include "gui/overlays/zoomindicatoroverlayproxy.h"
#include "gui/overlays/videocontrolsproxy.h"
#include <QtTest/QSignalSpy>
#include <QtTest/qtestcase.h>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QMimeData>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QDialogButtonBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QSettings>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QTimeLine>
#include <QScrollBar>
#include <QStandardPaths>
#include <QSet>
#include <QWheelEvent>
#include <QFileSystemModel>
#include <QTreeView>
#include <cmath>
#include <QCursor>
#include <functional>

#include <algorithm>
#include <cerrno>
#include "gtest_qt.h"

#include "components/actionmanager/actionmanager.h"
#include "core.h"
#include "core_test_helpers.h"
#include "gui/contextmenu.h"
#include "gui/customwidgets/entryinfoitem.h"
#include "gui/customwidgets/floatingwidget.h"
#include "gui/customwidgets/floatingwidgetcontainer.h"
#include "gui/customwidgets/settingsidebar.h"
#include "gui/customwidgets/slidepanel.h"
#include "gui/panels/mainpanel/thumbnailstrip.h"
#include <QVBoxLayout>
#include <QSignalSpy>
#include <QTest>
#include "gui/customwidgets/styledcombobox.h"
#include "gui/dialogs/filereplacedialog.h"
#include "gui/dialogs/resizedialog.h"
#include "gui/dialogs/settingsdialog.h"
#include "gui/folderview/filesystemmodelcustom.h"
#include "gui/folderview/folderview.h"
#include "gui/folderview/foldergridview.h"
#include "gui/folderview/fvoptionspopup.h"
#include "gui/overlays/clickzoneoverlay.h"
#include "gui/crop/cropoverlay.h"
#include "gui/crop/cropcontroller.h"
#include "gui/overlays/copyoverlay.h"
#include "gui/overlayhost.h"
#include "gui/overlays/renameoverlay.h"
#include "gui/overlays/floatingmessageproxy.h"
#include "gui/overlays/imageinfooverlay.h"
#include "gui/overlays/imageinfooverlayproxy.h"
#include "gui/overlays/saveconfirmoverlay.h"
#include "gui/overlays/videocontrols.h"
#include "gui/overlays/zoomindicatoroverlay.h"
#include "gui/crop/croppanel.h"
#include "gui/panels/mainpanel/mainpanel.h"
#include "gui/viewers/imageviewerv2.h"
#include "settings.h"
#include "testhelpers.h"
#include "view_thumbnail_test_helpers.h"

import impulse.titles;
import impulse.commands;
import impulse.theme;

// FloatingWidget::setContainerSize is protected; a pin reaches it the way the
// widget hierarchy does — through a subclass.
class ProbeWidget : public FloatingWidget {
  public:
    explicit ProbeWidget(FloatingWidgetContainer *parent) : FloatingWidget(parent) {
    }
    void pokeContainerSize(QSize size) {
        setContainerSize(size);
    }
};

class TestableContextMenu : public ContextMenu {
  public:
    using ContextMenu::keyPressEvent;
    using ContextMenu::showAt;
    void pressKey(Qt::Key k) {
        QKeyEvent press(QEvent::KeyPress, k, Qt::NoModifier);
        keyPressEvent(&press);
    }
};

;

// The widgets in the grid's own visual order, which is the order an
// IDirectoryView index means.

// The overlay-proxy lifetime helper: a mechanism, not a test case.
template <typename Proxy> void proxyOutlivesItsContainer() {
    auto *container = new FloatingWidgetContainer();
    auto proxy = std::make_unique<Proxy>(container);
    proxy->init();    // materializes the overlay as the container's child
    delete container; // the tree frees the overlay right here
    proxy.reset();    // the proxy destructor must not touch it now
}

class TestGuiWidgets : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons; // the app's process-wide state, by construction

    // a directory of this test's own, never shared with a sibling
    QString uniqueDir(const QString &tag) {
        const QString dir =
            QDir(m_home.path()).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
    }
};

TEST_F(TestGuiWidgets, fixturesRestoreTheProcessStateTheyChange) {
    const QByteArray homeBefore = qgetenv("HOME");
    const QByteArray cacheBefore = qgetenv("XDG_CACHE_HOME");
    const QByteArray configBefore = qgetenv("XDG_CONFIG_HOME");
    const QString appBefore = QCoreApplication::applicationName();
    const QString orgBefore = QCoreApplication::organizationName();
    {
        IsolatedHome scoped;
        EXPECT_TRUE(scoped.path() != homeBefore) << "the fixture did not redirect HOME";
    }
    EXPECT_EQ(qgetenv("HOME"), homeBefore);
    EXPECT_EQ(qgetenv("XDG_CACHE_HOME"), cacheBefore);
    EXPECT_EQ(qgetenv("XDG_CONFIG_HOME"), configBefore);
    EXPECT_EQ(QCoreApplication::applicationName(), appBefore);
    EXPECT_EQ(QCoreApplication::organizationName(), orgBefore);

    {
        FreshSettings scoped;
        EXPECT_TRUE(QCoreApplication::applicationName() != appBefore)
            << "the fixture did not swap the application identity";
    }
    EXPECT_EQ(QCoreApplication::applicationName(), appBefore);
    EXPECT_TRUE(::settings != nullptr) << "the fixture did not restore the settings pointer";

    IsolatedHome restoreCaller;
    const char *portablePaths[] = {"QIMGV_CONF_DIR", "QIMGV_CACHE_DIR", "QIMGV_DRAFT_DIR"};
    const std::optional<QByteArray> callerValues[] = {std::nullopt, QByteArray(""), QByteArray("caller-path")};
    for(const auto &value : callerValues) {
        for(const char *name : portablePaths) {
            if(value)
                qputenv(name, *value);
            else
                qunsetenv(name);
        }
        // On Windows setting an empty value unsets the variable. Preserve
        // the platform's actual state rather than assuming POSIX semantics.
        const bool wasSet = qEnvironmentVariableIsSet(portablePaths[0]);
        const QByteArray previous = qgetenv(portablePaths[0]);
        {
            IsolatedHome scoped;
            const QDir root(scoped.path());
            EXPECT_EQ(qgetenv("QIMGV_CONF_DIR"), root.filePath("conf").toUtf8());
            EXPECT_EQ(qgetenv("QIMGV_CACHE_DIR"), root.filePath("cache").toUtf8());
            EXPECT_EQ(qgetenv("QIMGV_DRAFT_DIR"), root.filePath("edit-drafts").toUtf8());
        }
        for(const char *name : portablePaths) {
            EXPECT_EQ(qEnvironmentVariableIsSet(name), wasSet) << name;
            EXPECT_EQ(qgetenv(name), previous) << name;
        }
    }
}

TEST_F(TestGuiWidgets, connectsToTheAppLifetimeSenderDieWithTheWidget) {
    QSignalSpy survivor(settings, &Settings::settingsChanged);

    {
        StyledComboBox box;
        FileSystemModelCustom model;
        FolderGridView grid;
    }

    emit settings->settingsChanged();

    EXPECT_EQ(survivor.count(), 1);
}

// A start in the document view never shows the folder view, so its
// directory tree must not read the disk until the view is first shown. The
// path set before that is applied once the tree is attached.
TEST_F(TestGuiWidgets, theFolderViewTreeReadsNothingUntilTheViewIsShown) {
    FolderView folderView;
    auto *tree = folderView.findChild<QTreeView *>(QStringLiteral("dirTreeView"));
    ASSERT_NE(tree, nullptr) << "the tree widget is no longer named dirTreeView";
    const QString home = QDir::homePath();
    folderView.setDirectoryPath(home);
    EXPECT_EQ(tree->model(), nullptr) << "the tree has a model before the folder view was shown";

    folderView.show();
    auto *model = qobject_cast<QFileSystemModel *>(tree->model());
    ASSERT_NE(model, nullptr) << "showing the folder view attached no tree model";
    EXPECT_EQ(QDir(model->filePath(tree->currentIndex())), QDir(home))
        << "the path set before the first show was not applied to the tree";
}

TEST_F(TestGuiWidgets, contextMenuKeyboardNavigationMovesAndWraps) {
    TestableContextMenu menu;
    menu.showAt(QPoint(40, 40));
    EXPECT_EQ(menu.navigationIndex(), -1);

    menu.pressKey(Qt::Key_Down); // from nothing: the first item
    EXPECT_EQ(menu.navigationIndex(), 0);
    menu.pressKey(Qt::Key_Up); // wrap backwards: the last item
    EXPECT_TRUE(menu.navigationIndex() > 0);
    menu.pressKey(Qt::Key_Down); // wrap forwards: back to the first
    EXPECT_EQ(menu.navigationIndex(), 0);
    menu.pressKey(Qt::Key_Down);
    EXPECT_EQ(menu.navigationIndex(), 1);
}

TEST_F(TestGuiWidgets, destroyingAWidgetFreesEveryWidgetItCreated) {
    const QMap<QString, int> before = coretest::widgetClasses();
    const int beforeTotal = QApplication::allWidgets().size();
    {
        ImageViewerV2 viewer;
        FolderView folderView;
        FloatingWidgetContainer container;
        ClickZoneOverlay zones(&container);
        ZoomIndicatorOverlay zoom(&container);
        MainPanel panel(&container);
        IconWidget icon;
        SettingsSidebarItem sidebarItem("icon", "label");
        SettingsSidebar sidebar;
        EntryInfoItem info;
        folderView.populate(1);
        sidebar.show();
        info.show();
        folderView.show();
        // the probe only means something if these really are live widgets
        EXPECT_TRUE(QApplication::allWidgets().size() > beforeTotal);
    }
    const QMap<QString, int> after = coretest::widgetClasses();
    QStringList surplus;
    for(auto it = after.constBegin(); it != after.constEnd(); ++it) {
        const int left = it.value() - before.value(it.key(), 0);
        if(left > 0)
            surplus << QStringLiteral("%1 x%2").arg(it.key()).arg(left);
    }
    EXPECT_TRUE(surplus.isEmpty()) << qPrintable(QStringLiteral("widgets outliving their parent: ") +
                                                 surplus.join(", "));
}

TEST_F(TestGuiWidgets, pendingRegistryHoldsOnlyTypedButUnsubmittedInput) {
    const QString dir = uniqueDir("pendingmembers");
    const QString img = QDir(dir).filePath("a.png");
    EXPECT_TRUE(makeImageFile(img, QSize(8, 8)));
    Core core;
    EXPECT_TRUE(core.loadPath(img));
    EXPECT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    auto *overlays = core.mainWindow()->overlays();
    ASSERT_TRUE(overlays);

    // nothing is open yet
    EXPECT_TRUE(!overlays->hasPendingSurface());

    // the save prompt: visible, but NOT a pending surface — it reports an
    // edit the state leg already covers
    overlays->showSaveOverlay();
    auto *saveOverlay = core.mainWindow()->findChild<SaveConfirmOverlay *>();
    ASSERT_TRUE(saveOverlay && saveOverlay->isVisible());
    EXPECT_TRUE(!overlays->hasPendingSurface())
        << "the save prompt registered as pending: it would answer the "
           "isEdited() question twice, and a stale entry would outlive the edit";
    overlays->hideSaveOverlay();

    // the copy menu: typed-but-unsubmitted target — pending while open
    overlays->triggerCopyOverlay();
    auto *copyOverlay = core.mainWindow()->findChild<CopyOverlay *>();
    ASSERT_TRUE(copyOverlay && copyOverlay->isVisible());
    EXPECT_TRUE(overlays->hasPendingSurface()) << "the copy menu did not register: navigation would walk "
                                                  "away from a target the user has not chosen";
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(copyOverlay, &esc);
    // the gtest vocabulary's wait, not QTest::Internal::defaultTryTimeout: the
    // latter is private QTest API and does not exist in every 6.x
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return !copyOverlay->isVisible();
        },
        5000))
        << "the copy overlay stayed visible past the deadline";
    EXPECT_TRUE(!overlays->hasPendingSurface());

    // the rename field: same class, same answer
    overlays->toggleRenameOverlay(QStringLiteral("a.png"));
    auto *renameOverlay = core.mainWindow()->findChild<RenameOverlay *>();
    ASSERT_TRUE(renameOverlay && renameOverlay->isVisible());
    EXPECT_TRUE(overlays->hasPendingSurface()) << "the rename field did not register: a half-typed name "
                                                  "would be dropped by a walk";
    QApplication::sendEvent(renameOverlay, &esc);
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return !renameOverlay->isVisible();
        },
        5000))
        << "the rename overlay stayed visible past the deadline";
    EXPECT_TRUE(!overlays->hasPendingSurface());

    // the crop surface: pending only once the crop is APPLIED, and then
    // through isEdited(), not through the registry
    core.editing().toggleCropPanel();
    EXPECT_TRUE(core.mainWindow()->crop()->isActive());
    EXPECT_TRUE(!overlays->hasPendingSurface()) << "the crop surface registered as pending: an unapplied "
                                                   "selection loses nothing when the walk moves on";
    auto *cropOverlay = core.mainWindow()->findChild<CropOverlay *>();
    ASSERT_TRUE(cropOverlay);
    cropOverlay->selectAll();
    EXPECT_TRUE(!overlays->hasPendingSurface())
        << "a selection alone changed the registry: nothing is applied yet, so nothing can be lost";
}

static FileReplaceDialog *activeFileReplacement(MW &window) {
    const auto dialogs = window.findChildren<FileReplaceDialog *>();
    for(auto *dialog : dialogs) {
        if(dialog->isVisible())
            return dialog;
    }
    return nullptr;
}

TEST_F(TestGuiWidgets, fileReplacementRequestIsNonModalAndDoesNotPumpEvents) {
    State state;
    MW window(&state);
    int queued = 0;
    int replies = 0;
    DialogResult result;
    QMetaObject::invokeMethod(
        &window,
        [&] {
            ++queued;
        },
        Qt::QueuedConnection);

    window.requestFileReplacement(QStringLiteral("/from/item.png"), QStringLiteral("/to/item.png"), FILE_TO_FILE, true,
                                  [&](const DialogResult &answer) {
                                      ++replies;
                                      result = std::move(answer);
                                  });
    auto *dialog = activeFileReplacement(window);
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(dialog->windowModality(), Qt::NonModal);
    EXPECT_FALSE(dialog->isModal());
    EXPECT_EQ(queued, 0) << "opening the conflict dialog ran queued work inside itself";
    EXPECT_EQ(replies, 0);

    auto *overwrite = dialog->findChild<QPushButton *>(QStringLiteral("yesButton"));
    auto *skip = dialog->findChild<QPushButton *>(QStringLiteral("noButton"));
    auto *all = dialog->findChild<QCheckBox *>(QStringLiteral("applyAllCheckBox"));
    ASSERT_NE(overwrite, nullptr);
    ASSERT_NE(skip, nullptr);
    ASSERT_NE(all, nullptr);
    EXPECT_TRUE(all->text().contains(QStringLiteral("Overwrite")));
    EXPECT_TRUE(all->text().contains(QStringLiteral("Skip")));
    all->setChecked(true);
    overwrite->click();
    EXPECT_EQ(replies, 1);
    EXPECT_TRUE(result.yes);
    EXPECT_TRUE(result.all);
    EXPECT_EQ(queued, 0) << "answering the conflict pumped queued work";

    window.requestFileReplacement(QStringLiteral("/from/folder"), QStringLiteral("/to/folder"), DIR_TO_DIR, true,
                                  [&](const DialogResult &answer) {
                                      ++replies;
                                      result = std::move(answer);
                                  });
    dialog = activeFileReplacement(window);
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(
        dialog->findChild<QPushButton *>(QStringLiteral("yesButton"))->text().contains(QStringLiteral("Merge")));
    dialog->findChild<QPushButton *>(QStringLiteral("noButton"))->click();
    EXPECT_EQ(replies, 2);
    EXPECT_FALSE(result.yes);
    EXPECT_FALSE(result.all);
    EXPECT_FALSE(queued);

    window.requestFileReplacement(QStringLiteral("/from/item"), QStringLiteral("/to/dir"), FILE_TO_DIR, true,
                                  [&](const DialogResult &answer) {
                                      ++replies;
                                      result = std::move(answer);
                                  });
    dialog = activeFileReplacement(window);
    ASSERT_NE(dialog, nullptr);
    EXPECT_FALSE(dialog->findChild<QPushButton *>(QStringLiteral("yesButton"))->isEnabled());
    auto *renameEdit = dialog->findChild<QLineEdit *>(QStringLiteral("renameEdit"));
    auto *rename = dialog->findChild<QPushButton *>(QStringLiteral("renameButton"));
    ASSERT_NE(renameEdit, nullptr);
    ASSERT_NE(rename, nullptr);
    EXPECT_TRUE(renameEdit->text().isEmpty());
    EXPECT_FALSE(rename->isEnabled());
    renameEdit->setText(QStringLiteral("../bad"));
    EXPECT_FALSE(rename->isEnabled());
    renameEdit->setText(QStringLiteral("renamed.png"));
    EXPECT_TRUE(rename->isEnabled());
    dialog->findChild<QCheckBox *>(QStringLiteral("applyAllCheckBox"))->setChecked(true);
    rename->click();
    EXPECT_EQ(replies, 3);
    EXPECT_EQ(result.newName, QStringLiteral("renamed.png"));
    EXPECT_FALSE(result.all) << "Rename must never apply to all";
}

TEST_F(TestGuiWidgets, dismissingFileReplacementDropsStaleReplyAndDestroyCancelsOnce) {
    State state;
    int replies = 0;
    QPointer<FileReplaceDialog> dialog;
    auto window = std::make_unique<MW>(&state);
    window->requestFileReplacement(QStringLiteral("/from/item"), QStringLiteral("/to/item"), FILE_TO_FILE, false,
                                   [&](DialogResult) {
                                       ++replies;
                                   });
    dialog = activeFileReplacement(*window);
    ASSERT_TRUE(dialog);
    window->dismissFileReplacement();
    EXPECT_EQ(replies, 0);
    ASSERT_TRUE(dialog);
    EXPECT_FALSE(dialog->isVisible());
    dialog->reject();
    EXPECT_EQ(replies, 0) << "dismiss left a stale callback connected";

    window->requestFileReplacement(QStringLiteral("/from/again"), QStringLiteral("/to/again"), FILE_TO_FILE, false,
                                   [&](const DialogResult &answer) {
                                       ++replies;
                                       EXPECT_TRUE(answer.cancel);
                                   });
    dialog = activeFileReplacement(*window);
    ASSERT_TRUE(dialog);
    dialog->reject();
    EXPECT_EQ(replies, 1);
    dialog->deleteLater();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_TRUE(dialog.isNull());

    window->requestFileReplacement(QStringLiteral("/from/last"), QStringLiteral("/to/last"), FILE_TO_FILE, false,
                                   [&](DialogResult) {
                                       ++replies;
                                   });
    dialog = activeFileReplacement(*window);
    ASSERT_TRUE(dialog);
    window.reset();
    EXPECT_TRUE(dialog.isNull());
    EXPECT_EQ(replies, 1) << "destroying the owner delivered a callback to a stale operation";
}

TEST_F(TestGuiWidgets, fileReplacementRepliesMayReenterHideAndDestroyTheirOwner) {
    State state;
    auto window = std::make_unique<MW>(&state);
    int firstReplies = 0;
    int secondReplies = 0;
    window->requestFileReplacement(QStringLiteral("/from/first"), QStringLiteral("/to/first"), FILE_TO_FILE, false,
                                   [&](const DialogResult &answer) {
                                       ++firstReplies;
                                       EXPECT_TRUE(answer.yes);
                                       window->dismissFileReplacement();
                                       window->requestFileReplacement(QStringLiteral("/from/second"),
                                                                      QStringLiteral("/to/second"), FILE_TO_FILE, false,
                                                                      [&](const DialogResult &next) {
                                                                          ++secondReplies;
                                                                          EXPECT_TRUE(next.cancel);
                                                                          window.reset();
                                                                      });
                                   });
    QPointer<FileReplaceDialog> first = activeFileReplacement(*window);
    ASSERT_TRUE(first);
    first->findChild<QPushButton *>(QStringLiteral("yesButton"))->click();
    EXPECT_EQ(firstReplies, 1);
    EXPECT_EQ(secondReplies, 0);
    ASSERT_NE(window, nullptr);
    QPointer<FileReplaceDialog> second = activeFileReplacement(*window);
    ASSERT_TRUE(second);
    ASSERT_NE(first, second);
    first->reject();
    EXPECT_EQ(firstReplies, 1);
    EXPECT_EQ(secondReplies, 0) << "the stale dialog delivered the next question's reply";
    second->close();
    EXPECT_EQ(secondReplies, 1);
    EXPECT_EQ(window, nullptr);
    EXPECT_TRUE(first.isNull());
    EXPECT_TRUE(second.isNull());
}

TEST_F(TestGuiWidgets, fileReplacementCloseEscapeAndExternalDestructionCancel) {
    State state;
    MW window(&state);
    int replies = 0;
    const auto reply = [&](const DialogResult &result) {
        ++replies;
        EXPECT_TRUE(result.cancel);
        EXPECT_FALSE(result.all);
        EXPECT_TRUE(result.newName.isEmpty());
    };
    for(int gesture = 0; gesture != 3; ++gesture) {
        window.requestFileReplacement(QStringLiteral("/from/item"), QStringLiteral("/to/item"), FILE_TO_FILE, true,
                                      reply);
        QPointer<FileReplaceDialog> dialog = activeFileReplacement(window);
        ASSERT_TRUE(dialog);
        dialog->findChild<QCheckBox *>(QStringLiteral("applyAllCheckBox"))->setChecked(true);
        if(gesture == 0) {
            dialog->close();
        } else if(gesture == 1) {
            QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(dialog, &escape);
        } else {
            delete dialog.data();
        }
        EXPECT_EQ(replies, gesture + 1);
    }
}

TEST_F(TestGuiWidgets, fileReplacementRenameOnlyAcceptsBasenamesAndIsOptional) {
    FileReplaceDialog dialog;
    auto *edit = dialog.findChild<QLineEdit *>(QStringLiteral("renameEdit"));
    auto *rename = dialog.findChild<QPushButton *>(QStringLiteral("renameButton"));
    ASSERT_NE(edit, nullptr);
    ASSERT_NE(rename, nullptr);
    EXPECT_TRUE(rename->isHidden() || rename->parentWidget()->isHidden());
    dialog.setAllowRename(true);
    const QStringList invalid{QString(),
                              QStringLiteral("."),
                              QStringLiteral(".."),
                              QStringLiteral("a/b"),
                              QStringLiteral("a\\b"),
                              QStringLiteral("a:b"),
                              QStringLiteral("C:relative.png"),
                              QStringLiteral("a\0b")};
    for(const QString &name : invalid) {
        edit->setText(name);
        EXPECT_FALSE(rename->isEnabled()) << name.toStdString();
    }
    edit->setText(QStringLiteral("<name>.png"));
    EXPECT_TRUE(rename->isEnabled());
    dialog.setAllowRename(false);
    EXPECT_FALSE(rename->isEnabled());
    EXPECT_TRUE(dialog.getResult().cancel) << "an unanswered dialog must cancel by default";
}

TEST_F(TestGuiWidgets, fileReplacementInvalidRenameKeepsTheRequestOpen) {
    State state;
    MW window(&state);
    int replies = 0;
    DialogResult result;
    window.requestFileReplacement(QStringLiteral("/from/item"), QStringLiteral("/to/dir"), FILE_TO_DIR, false,
                                  [&](const DialogResult &answer) {
                                      ++replies;
                                      result = std::move(answer);
                                  });
    auto *dialog = activeFileReplacement(window);
    ASSERT_NE(dialog, nullptr);
    auto *edit = dialog->findChild<QLineEdit *>(QStringLiteral("renameEdit"));
    auto *rename = dialog->findChild<QPushButton *>(QStringLiteral("renameButton"));
    ASSERT_NE(edit, nullptr);
    ASSERT_NE(rename, nullptr);
    const QStringList invalid{QStringLiteral("a:b.png"), QStringLiteral("a\0b.png")};
    for(const QString &name : invalid) {
        edit->setText(name);
        EXPECT_EQ(edit->text(), name);
        EXPECT_FALSE(rename->isEnabled());
        rename->click();
        EXPECT_TRUE(QMetaObject::invokeMethod(dialog, "onRenameClicked", Qt::DirectConnection));
        EXPECT_EQ(replies, 0) << "invalid rename closed the only pending conflict request";
        EXPECT_TRUE(dialog->isVisible());
    }
    edit->setText(QStringLiteral("renamed.png"));
    ASSERT_TRUE(rename->isEnabled());
    rename->click();
    EXPECT_EQ(replies, 1);
    EXPECT_EQ(result.newName, QStringLiteral("renamed.png"));
    EXPECT_FALSE(result.cancel);
}

TEST_F(TestGuiWidgets, fileOperationReportIsPlainTextAndNonModal) {
    State state;
    MW window(&state);
    int queued = 0;
    QMetaObject::invokeMethod(
        &window,
        [&] {
            ++queued;
        },
        Qt::QueuedConnection);
    window.showFileOperationReport(QStringLiteral("2 failures"), {QStringLiteral("/from/a.png → /to/a.png: denied"),
                                                                  QStringLiteral("<b>not markup</b>")});
    auto *dialog = window.findChild<QDialog *>(QStringLiteral("fileOperationReport"));
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(dialog->windowModality(), Qt::NonModal);
    auto *text = dialog->findChild<QPlainTextEdit *>();
    ASSERT_NE(text, nullptr);
    EXPECT_TRUE(text->isReadOnly());
    EXPECT_TRUE(text->toPlainText().contains(QStringLiteral("2 failures")));
    EXPECT_TRUE(text->toPlainText().contains(QStringLiteral("/from/a.png → /to/a.png: denied")));
    EXPECT_TRUE(text->toPlainText().contains(QStringLiteral("<b>not markup</b>")));
    EXPECT_EQ(queued, 0) << "showing the report pumped queued work";
}

TEST_F(TestGuiWidgets, fileOperationProgressIsNonModalAndUpdatesWithoutRunningTheEventLoop) {
    State state;
    MW window(&state);
    int queued = 0;
    QMetaObject::invokeMethod(
        &window,
        [&] {
            ++queued;
        },
        Qt::QueuedConnection);

    window.showFileOperationProgress(QStringLiteral("Copying"), QStringLiteral("/source"), 0, 0, false, {});
    auto *dialog = window.findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress"));
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(dialog->windowModality(), Qt::NonModal);
    EXPECT_EQ(dialog->minimum(), 0);
    EXPECT_EQ(dialog->maximum(), 0);
    EXPECT_TRUE(dialog->labelText().contains(QStringLiteral("Scanning")));
    EXPECT_EQ(queued, 0) << "showing progress ran queued work inside itself";

    const QString path = QStringLiteral("/source/<second>.png");
    window.showFileOperationProgress(QStringLiteral("Copying"), path, 2, 4, false, {});
    EXPECT_EQ(window.findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress")), dialog);
    EXPECT_EQ(dialog->windowTitle(), QStringLiteral("Copying"));
    EXPECT_EQ(dialog->maximum(), 4);
    EXPECT_EQ(dialog->value(), 2);
    EXPECT_TRUE(dialog->labelText().contains(path));
    EXPECT_TRUE(dialog->labelText().contains(QStringLiteral("2 / 4")));
    window.showFileOperationProgress(QStringLiteral("Copying"), path, 4, 4, false, {});
    EXPECT_EQ(dialog->value(), 4);
    EXPECT_TRUE(dialog->isVisible()) << "reaching the item total hid progress before the completion callback";
    EXPECT_EQ(queued, 0) << "updating progress ran queued work inside itself";
    QCoreApplication::processEvents();
    EXPECT_EQ(queued, 1) << "the queued probe never ran";
    window.hideFileOperationProgress();
    EXPECT_FALSE(dialog->isVisible());
}

TEST_F(TestGuiWidgets, fileOperationCancelAndCloseRequestCancellationOnceAndReuseTheDialog) {
    State state;
    MW window(&state);
    int cancelled = 0;
    const auto cancel = [&] {
        ++cancelled;
    };
    window.showFileOperationProgress(QStringLiteral("Copying"), QStringLiteral("/source/first"), 1, 3, false, cancel);
    auto *dialog = window.findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress"));
    ASSERT_NE(dialog, nullptr);
    auto *button = dialog->findChild<QPushButton *>();
    ASSERT_NE(button, nullptr);
    ASSERT_TRUE(button->isEnabled());

    button->click();
    EXPECT_EQ(cancelled, 1);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_FALSE(button->isEnabled());
    EXPECT_TRUE(dialog->labelText().contains(QStringLiteral("Finishing current item…")));
    dialog->close();
    dialog->reject();
    EXPECT_EQ(cancelled, 1);
    EXPECT_TRUE(dialog->isVisible()) << "closing cancelled progress skipped the current-item finish";

    // A delivery queued before Cancel must preserve the local cancel state.
    window.showFileOperationProgress(QStringLiteral("Copying"), QStringLiteral("/source/second"), 2, 3, false, cancel);
    EXPECT_FALSE(button->isEnabled());
    EXPECT_TRUE(dialog->labelText().contains(QStringLiteral("Finishing current item…")));
    EXPECT_TRUE(dialog->labelText().contains(QStringLiteral("/source/second")));
    window.hideFileOperationProgress();
    EXPECT_FALSE(dialog->isVisible());
    dialog->close();
    EXPECT_EQ(cancelled, 1);

    window.showFileOperationProgress(QStringLiteral("Copying"), QStringLiteral("/another"), 0, 0, false, cancel);
    EXPECT_EQ(window.findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress")), dialog);
    EXPECT_TRUE(button->isEnabled());
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_FALSE(dialog->labelText().contains(QStringLiteral("Finishing current item…")));
    dialog->close();
    dialog->close();
    EXPECT_EQ(cancelled, 2) << "the reused operation lost or repeated the close cancellation";
    EXPECT_TRUE(dialog->isVisible());
    window.hideFileOperationProgress();
    EXPECT_FALSE(dialog->isVisible());
}

TEST_F(TestGuiWidgets, fileOperationCancellationMaySynchronouslyHideAndReuseTheDialog) {
    State state;
    MW window(&state);
    int cancelled = 0;
    const auto cancel = [&] {
        ++cancelled;
        window.hideFileOperationProgress();
    };
    window.showFileOperationProgress(QStringLiteral("Moving"), QStringLiteral("/source"), 1, 2, false, cancel);
    QPointer<QProgressDialog> dialog = window.findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress"));
    ASSERT_TRUE(dialog);
    auto *button = dialog->findChild<QPushButton *>();
    ASSERT_NE(button, nullptr);
    button->click();
    EXPECT_EQ(cancelled, 1);
    ASSERT_TRUE(dialog);
    EXPECT_FALSE(dialog->isVisible()) << "the cancel handler re-showed synchronously finished progress";
    window.showFileOperationProgress(QStringLiteral("Moving"), QStringLiteral("/next"), 0, 0, false, cancel);
    EXPECT_EQ(window.findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress")), dialog.data());
    EXPECT_TRUE(button->isEnabled());
    dialog->close();
    EXPECT_EQ(cancelled, 2);
    EXPECT_FALSE(dialog->isVisible());
}

TEST_F(TestGuiWidgets, fileOperationCallbacksDoNotOutliveTheWindow) {
    State state;
    int cancelled = 0;
    QPointer<QProgressDialog> dialog;
    {
        MW window(&state);
        window.showFileOperationProgress(QStringLiteral("Copying"), QStringLiteral("/source"), 0, 0, false, [&] {
            ++cancelled;
        });
        dialog = window.findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress"));
        ASSERT_TRUE(dialog);
    }
    EXPECT_TRUE(dialog.isNull());
    EXPECT_EQ(cancelled, 0) << "window destruction called a controller that may already be destroyed";

    auto window = std::make_unique<MW>(&state);
    window->showFileOperationProgress(QStringLiteral("Moving"), QStringLiteral("/source"), 0, 0, false, [&] {
        ++cancelled;
        window.reset();
    });
    dialog = window->findChild<QProgressDialog *>(QStringLiteral("fileOperationProgress"));
    ASSERT_TRUE(dialog);
    auto *button = dialog->findChild<QPushButton *>();
    ASSERT_NE(button, nullptr);
    button->click();
    EXPECT_TRUE(dialog.isNull());
    EXPECT_EQ(window, nullptr);
    EXPECT_EQ(cancelled, 1);
}

TEST_F(TestGuiWidgets, dialogCheckboxBindingsAreSymmetric) {
    FreshSettings fresh;
    settings->setTrackpadDetection(true);

    SettingsDialog dlg;
    auto *cb = dlg.findChild<QCheckBox *>("trackpadDetectionCheckBox");
    ASSERT_TRUE(cb != nullptr);
    // read half: the widget reflects the setting
    EXPECT_EQ(cb->isChecked(), true);
    // save half: the widget's state lands in the setting
    cb->setChecked(false);
    dlg.saveSettings();
    EXPECT_EQ(settings->trackpadDetection(), false);
    // and an untouched binding round-trips without drift
    dlg.readSettings();
    EXPECT_EQ(dlg.findChild<QCheckBox *>("trackpadDetectionCheckBox")->isChecked(), false);
    dlg.saveSettings();
    EXPECT_EQ(settings->trackpadDetection(), false);
    // permanent delete is confirm-gated unconditionally now: no checkbox
    // exists for it, and the behavior pin lives in
    // removePermanentDeletesAfterScriptedConfirmation
    EXPECT_TRUE(dlg.findChild<QCheckBox *>("confirmDeleteCheckBox") == nullptr);
}

TEST_F(TestGuiWidgets, themeSelectionReflectsActualColorsAndWaitsForApply) {
    FreshSettings fresh;
    settings->loadTheme();
    const auto original = settings->colorScheme();
    SettingsDialog dialog;
    auto *theme = dialog.findChild<QComboBox *>("themeSelectorComboBox");
    auto *system = dialog.findChild<QCheckBox *>("useSystemColorsCheckBox");
    ASSERT_TRUE(theme && system);
    EXPECT_EQ(theme->currentData().toInt(), COLORS_DARK);
    const auto light = theme->findData(COLORS_LIGHT);
    ASSERT_GE(light, 0);
    theme->setCurrentIndex(light);
    emit theme->activated(light);
    system->setChecked(true);
    EXPECT_TRUE(theme->isHidden());
    system->setChecked(false);
    EXPECT_EQ(theme->currentData().toInt(), COLORS_LIGHT);
    EXPECT_EQ(settings->colorScheme().tid, original.tid);
    EXPECT_EQ(settings->colorScheme().widget, original.widget);
    dialog.saveSettings();
    EXPECT_EQ(settings->colorScheme().widget, ThemeStore::colorScheme(COLORS_LIGHT).widget);

    auto custom = settings->colorScheme();
    custom.accent = Qt::magenta; // legacy settings may still carry a preset ID
    settings->setColorScheme(custom);
    dialog.readSettings();
    EXPECT_EQ(theme->currentIndex(), -1);
    EXPECT_FALSE(theme->placeholderText().isEmpty());
    dialog.saveSettings();
    EXPECT_EQ(settings->colorScheme().tid, COLORS_CUSTOMIZED);
    EXPECT_EQ(settings->colorScheme().accent, QColor(Qt::magenta));
}

TEST_F(TestGuiWidgets, optionalPathsRemainIndependentAndClearingMpvRestoresDiscovery) {
    FreshSettings fresh;
    const auto automatic = settings->mpvBinary();
    SettingsDialog dialog;
    auto *mpv = dialog.findChild<QLineEdit *>("mpvLineEdit");
    auto *copy = dialog.findChild<QLineEdit *>("quickCopyLineEdit");
    ASSERT_TRUE(mpv && copy);
    EXPECT_TRUE(mpv->text().isEmpty() && copy->text().isEmpty());
    const auto pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    EXPECT_EQ(settings->quickCopyDirectory(), pictures);
    EXPECT_FALSE(mpv->placeholderText().isEmpty());
    EXPECT_FALSE(copy->placeholderText().isEmpty());
    const auto folder = uniqueDir("quick-copy");
    const auto binary = QDir(folder).filePath(QStringLiteral("mpv"));
    QFile executable(binary);
    ASSERT_TRUE(executable.open(QIODevice::WriteOnly));
    executable.close();
    mpv->setText(binary);
    copy->setText(folder);
    dialog.saveSettings();
    EXPECT_EQ(settings->mpvBinary(), binary);
    mpv->clear();
    dialog.saveSettings();
    dialog.readSettings();
    EXPECT_TRUE(mpv->text().isEmpty());
    EXPECT_EQ(settings->mpvBinary(), automatic);
    EXPECT_EQ(copy->text(), folder);
    EXPECT_EQ(settings->quickCopyDirectory(), folder);
    copy->clear();
    dialog.saveSettings();
    EXPECT_EQ(settings->quickCopyDirectory(), pictures);
}

TEST_F(TestGuiWidgets, hidingOptionalSettingsPreservesTheirValuesAndEmptyZoomLevelsUseDefaults) {
    FreshSettings fresh;
    SettingsDialog dialog;
    auto *fixed = dialog.findChild<QCheckBox *>("useFixedZoomLevelsCheckBox");
    auto *levels = dialog.findChild<QLineEdit *>("zoomLevels");
    ASSERT_TRUE(fixed && levels);
    EXPECT_FALSE(levels->isVisibleTo(dialog.findChild<QWidget *>("View")));
    fixed->setChecked(true);
    EXPECT_TRUE(levels->isVisibleTo(dialog.findChild<QWidget *>("View")));
    levels->setText(QStringLiteral("0.5,1,2"));
    fixed->setChecked(false);
    dialog.saveSettings();
    dialog.readSettings();
    fixed->setChecked(true);
    EXPECT_EQ(levels->text(), QStringLiteral("0.5,1,2"));
    levels->clear();
    dialog.saveSettings();
    dialog.readSettings();
    EXPECT_EQ(levels->text(), settings->defaultZoomLevels());
}

TEST_F(TestGuiWidgets, scalingFilterDefaultsToSharpeningAndPreservesSavedIds) {
    FreshSettings fresh;
    EXPECT_EQ(settings->scalingFilter(), QI_FILTER_HIGH_QUALITY_SHARPEN);
    SettingsDialog dlg;
    auto *combo = dlg.findChild<QComboBox *>("scalingQualityComboBox");
    ASSERT_NE(combo, nullptr);
    EXPECT_EQ(combo->currentData().toInt(), 4);
    for(int id : {0, 1, 2, 3, 4}) {
        settings->setScalingFilter(static_cast<ScalingFilter>(id));
        dlg.readSettings();
        ASSERT_EQ(combo->currentData().toInt(), id);
        dlg.saveSettings();
        EXPECT_EQ(int(settings->scalingFilter()), id);
    }
}

TEST_F(TestGuiWidgets, dialogComboBindingFollowsTheSetting) {
    FreshSettings fresh;
    settings->setLanguage("ja_JP");

    SettingsDialog dlg;
    auto *combo = dlg.findChild<QComboBox *>("langComboBox");
    ASSERT_TRUE(combo != nullptr);
    // read half: the stored locale maps through the display-name list
    EXPECT_EQ(combo->currentText(), QStringLiteral("日本語"));
    // save half: a user pick lands as the stored locale
    combo->setCurrentIndex(combo->findText(QStringLiteral("简体中文")));
    dlg.saveSettings();
    EXPECT_EQ(settings->language(), QStringLiteral("zh_CN"));
    // an unknown stored value falls back to en_US — the old fallback line
    // ("setCurrentText("en_US")") never matched any item and silently
    // kept the previous selection
    settings->setLanguage("xx_XX");
    dlg.readSettings();
    EXPECT_EQ(combo->currentText(), QStringLiteral("English"));
    dlg.saveSettings();
    EXPECT_EQ(settings->language(), QStringLiteral("en_US"));
}

TEST_F(TestGuiWidgets, parentedOptionsPopupStillFloatsWhereItIsTold) {
    QWidget owner;
    owner.resize(200, 100);
    owner.show();
    FVOptionsPopup popup(&owner);
    const QPoint where(120, 90);
    popup.showAt(where);
    EXPECT_TRUE(popup.isWindow()) << "parenting turned the popup into an embedded child widget";
    EXPECT_TRUE(popup.windowFlags().testFlag(Qt::Popup)) << "the popup lost its Popup window flag";
    EXPECT_TRUE(popup.isVisible());
    EXPECT_EQ(popup.pos(), where);
    popup.hide();
    owner.hide();
}

TEST_F(TestGuiWidgets, proxyDestroyedAfterItsContainerDoesNotTouchTheOverlay) {
    const int baseline = QApplication::allWidgets().size();
    proxyOutlivesItsContainer<ZoomIndicatorOverlayProxy>();
    proxyOutlivesItsContainer<ImageInfoOverlayProxy>();
    proxyOutlivesItsContainer<FullscreenInfoOverlayProxy>();
    proxyOutlivesItsContainer<FloatingMessageProxy>();
    proxyOutlivesItsContainer<VideoControlsProxyWrapper>();
    // Overlays removed with deleteLater land only after the loop runs. A
    // fixed 100 ms was the old answer; this waits for the count itself, so a
    // deletion that never happens fails here instead of being outrun by a
    // slow machine. The round cap keeps it from hanging if the count is
    // stuck above the baseline for some other reason -- the QCOMPARE below
    // then reports the difference.
    for(int i = 0; i < 100 && QApplication::allWidgets().size() != baseline; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    EXPECT_EQ(QApplication::allWidgets().size(), baseline);
}

TEST_F(TestGuiWidgets, resizeDialogSeedsItsFieldsFromTheArgument) {
    ResizeDialog dialog(QSize(800, 600));
    EXPECT_EQ(dialog.newSize(), QSize(800, 600));
}

TEST_F(TestGuiWidgets, themeColorRowsSurviveJunk) {
    FreshSettings fresh;
    // the conf backend is production's decision (see confStoreHandle): the
    // theme handle must open the SAME store loadTheme reads, or the junk
    // lands where nothing reads it back
    QSettings theme = confStoreHandle(QStringLiteral("theme"));
    theme.beginGroup("Colors");
    theme.setValue("background", "banana"); // junk -> default
    theme.setValue("accent", "#ff0000");    // valid -> passes through
    theme.endGroup();
    theme.sync();
    settings->loadTheme();
    // Hex ints: the theme model stores the same value and the ctor is the
    // cheaper of the two. The string form also made clazy's
    // qcolor-from-literal abort on this file (KDE bug 528747).
    EXPECT_EQ(settings->colorScheme().background, QColor(0x1a1a1a));
    EXPECT_EQ(settings->colorScheme().accent, QColor(0xff0000));
}

TEST(GuiTextAssembly, userVisibleTextAssemblySweepsTheStates) {
    CurrentInfo info{};
    info.index = 1;
    info.fileCount = 3;
    info.fileName = "shot.png";
    info.imageSize = QSize(1920, 1080);
    info.fileSize = 3200000;
    QString size = QLocale().formattedDataSize(3200000, 1);

    // full house: extended info on, nothing toggled
    EXPECT_EQ(assembleWindowTitle(false, info, false, false, true, false, QStringLiteral("ImPulse"),
                                  QStringLiteral("Folder view")),
              QStringLiteral("[ 2/3 ]  shot.png  -  1920 x 1080  -  ") + size);
    // missing dimensions and size: the segments drop out whole
    info.imageSize = QSize(0, 0);
    info.fileSize = 0;
    EXPECT_EQ(assembleWindowTitle(false, info, false, false, true, false, QStringLiteral("ImPulse"),
                                  QStringLiteral("Folder view")),
              QStringLiteral("[ 2/3 ]  shot.png"));
    // extended info off: bare name — the position prefix lives in the same gate
    info.imageSize = QSize(1920, 1080);
    info.fileSize = 3200000;
    EXPECT_EQ(assembleWindowTitle(false, info, false, false, false, false, QStringLiteral("ImPulse"),
                                  QStringLiteral("Folder view")),
              QStringLiteral("shot.png"));
    // toggle states ride only when the info bar is not already showing them
    info.slideshow = info.shuffle = true;
    EXPECT_EQ(assembleWindowTitle(false, info, true, true, false, true, QStringLiteral("ImPulse"),
                                  QStringLiteral("Folder view")),
              QStringLiteral("shot.png - [slideshow] [shuffle] [zoom lock] [view lock]"));
    // edited marks the front of the assembled line
    info.slideshow = info.shuffle = false;
    info.edited = true;
    EXPECT_EQ(assembleWindowTitle(false, info, false, false, true, false, QStringLiteral("ImPulse"),
                                  QStringLiteral("Folder view")),
              QStringLiteral("* [ 2/3 ]  shot.png  -  1920 x 1080  -  ") + size);
    // the two degenerate surfaces
    EXPECT_EQ(assembleWindowTitle(true, info, false, false, true, false, QStringLiteral("ImPulse"),
                                  QStringLiteral("Folder view")),
              QStringLiteral("Folder view"));
    info.fileName.clear();
    info.edited = false;
    EXPECT_EQ(assembleWindowTitle(false, info, false, false, true, false, QStringLiteral("ImPulse"),
                                  QStringLiteral("Folder view")),
              QStringLiteral("ImPulse"));
}

TEST(WallpaperCommand, wallpaperCommandDispatchesBySession) {
    // plasma
    auto [p, a] = Commands::wallpaperCommand("plasma", "/pics/a b.png");
    EXPECT_EQ(p, QStringLiteral("plasma-apply-wallpaperimage"));
    EXPECT_EQ(a, QStringList{QStringLiteral("/pics/a b.png")}); // spaces verbatim
    // a quote in the filename cannot escape: there is no shell to escape into
    auto [p2, a2] = Commands::wallpaperCommand("plasma", QStringLiteral("/pics/x\";y.png"));
    EXPECT_EQ(a2, QStringList{QStringLiteral("/pics/x\";y.png")});
    // gnome
    auto [p3, a3] = Commands::wallpaperCommand("gnome", "/pics/a.png");
    EXPECT_EQ(p3, QStringLiteral("gsettings"));
    QStringList gnomeArgs{"set", "org.gnome.desktop.background", "picture-uri", "/pics/a.png"};
    EXPECT_EQ(a3, gnomeArgs);
    // unsupported session: empty program, the caller reports and bails
    auto [p4, a4] = Commands::wallpaperCommand("twm", "/pics/a.png");
    EXPECT_TRUE(p4.isEmpty());
    EXPECT_TRUE(a4.isEmpty());
}

TEST_F(TestGuiWidgets, wallpaperMenuIconIsCompiledIntoResources) {
    EXPECT_TRUE(QFile::exists(":/res/icons/common/menuitem/wallpaper16.png"));
    EXPECT_TRUE(QFile::exists(":/res/icons/common/menuitem/wallpaper16@2x.png"));
}

// The viewer's smooth-scroll frame (scrollToX/scrollToY, on QTimeLine::
// frameChanged) used to repaint by running the whole event loop from inside
// the frame, the way ThumbnailView's did before c3768482: any queued or input
// event ran nested in a half-finished frame, including a wheel event that
// restarts the very timeline whose handler is still on the stack. A frame
// paints and returns. The probe posts one queued call from inside each frame
// (the scrollbar's valueChanged fires inside scrollToY) and records whether it
// ran before that frame's handler returned.
TEST_F(TestGuiWidgets, aViewerSmoothScrollFrameRunsNoQueuedWorkInsideItself) {
    // resizeEvent reads parentWidget(); the host is also every connection's
    // context, so no lambda below outlives the locals it captures
    QWidget host;
    host.resize(400, 300);
    auto *viewer = new ImageViewerV2(&host);
    viewer->resize(400, 300);
    host.show();
    viewer->show();
    auto pixmap = std::make_unique<QPixmap>(3000, 3000);
    pixmap->fill(Qt::darkGray);
    viewer->showImage(std::move(pixmap));
    viewer->setFitOriginal();
    QCoreApplication::processEvents();

    QTimeLine *timeline = nullptr;
    bool inFrame = false;
    int posted = 0, ran = 0, ranInsideAFrame = 0;
    QObject::connect(viewer->verticalScrollBar(), &QScrollBar::valueChanged, &host, [&] {
        if(!timeline)
            return;
        inFrame = true;
        ++posted;
        QMetaObject::invokeMethod(
            viewer,
            [&] {
                ++ran;
                if(inFrame)
                    ++ranInsideAFrame;
            },
            Qt::QueuedConnection);
    });

    viewer->scrollDown();
    const QList<QTimeLine *> timelines = viewer->findChildren<QTimeLine *>();
    for(QTimeLine *candidate : timelines)
        if(candidate->state() == QTimeLine::Running)
            timeline = candidate;
    ASSERT_NE(timeline, nullptr) << "scrollDown started no timeline";
    // connected after the viewer's own handler, so this runs when that returns
    QObject::connect(timeline, &QTimeLine::frameChanged, &host, [&] {
        inFrame = false;
    });

    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return timeline->state() == QTimeLine::NotRunning;
        },
        5000));
    QCoreApplication::processEvents(); // drain the last frame's post
    ASSERT_GT(posted, 0) << "no frame moved the scrollbar - this pin would pass vacuously";
    EXPECT_EQ(ran, posted);
    EXPECT_EQ(ranInsideAFrame, 0) << "queued work ran nested inside a viewer scroll frame";
}

// SlidePanel's hide animation (animationUpdate, on QTimeLine::frameChanged)
// ended every frame with qApp->processEvents(): any queued or input event ran
// nested in a half-finished frame, including a show() or hide() that stops
// the very timeline whose handler is still on the stack. A frame moves the
// panel and returns; the move's repaint is scheduled like any other. The
// probe posts one queued call from inside each frame (the panel's move event
// is delivered synchronously inside animationUpdate) and records whether it
// ran before that frame's handler returned.
namespace {
class ProbePanel : public SlidePanel {
  public:
    using SlidePanel::SlidePanel;
    QTimeLine &timeline() {
        return m_timeline;
    }
    std::function<void()> onMove;

  protected:
    void moveEvent(QMoveEvent *event) override {
        SlidePanel::moveEvent(event);
        if(onMove)
            onMove();
    }
};
} // namespace

TEST_F(TestGuiWidgets, aSlidePanelHideFrameRunsNoQueuedWorkInsideItself) {
    // the container is also every connection's context, so no lambda below
    // outlives the locals it captures
    FloatingWidgetContainer container;
    container.resize(400, 300);
    container.show();
    bool inFrame = false, animating = false;
    int posted = 0, ran = 0, ranInsideAFrame = 0;
    ProbePanel panel(&container);
    panel.setWidget(new QWidget);
    QCoreApplication::processEvents();
    // the animation cancels itself while the cursor is over the panel
    QCursor::setPos(5000, 5000);
    panel.show();
    QCoreApplication::processEvents();

    panel.onMove = [&] {
        if(!animating)
            return;
        inFrame = true;
        ++posted;
        QMetaObject::invokeMethod(
            &container,
            [&] {
                ++ran;
                if(inFrame)
                    ++ranInsideAFrame;
            },
            Qt::QueuedConnection);
    };
    // connected after the panel's own handler, so this runs when that returns
    QObject::connect(&panel.timeline(), &QTimeLine::frameChanged, &container, [&] {
        inFrame = false;
    });

    animating = true;
    panel.hideAnimated();
    ASSERT_EQ(panel.timeline().state(), QTimeLine::Running) << "hideAnimated started no animation";
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return panel.timeline().state() == QTimeLine::NotRunning;
        },
        5000));
    animating = false;
    QCoreApplication::processEvents(); // drain the last frame's post
    ASSERT_GT(posted, 0) << "no frame moved the panel - this pin would pass vacuously";
    EXPECT_EQ(ran, posted);
    EXPECT_EQ(ranInsideAFrame, 0) << "queued work ran nested inside a slide-panel frame";
    EXPECT_TRUE(panel.isHidden()) << "the animation finished without hiding the panel";
}

// ImageInfoOverlay::setExifInfo refits the overlay when the tag count
// changes. It used to "wait for layout change" by running the whole event
// loop from inside itself: a row added to the layout of a visible widget is
// shown by a queued call (QLayout::addChildWidget) and a hidden row takes no
// space, so the size came out right only once those calls had landed, along
// with every other queued and input event, nested inside the update. The
// probe pins both halves: no queued call runs inside setExifInfo, and the
// geometry already fits the new rows when it returns, growing, shrinking and
// down to the no-metadata stub.
TEST_F(TestGuiWidgets, anInfoOverlayFitsItsNewRowsWithoutRunningTheEventLoop) {
    // the container is also the probe's context, so no queued lambda outlives
    // the locals it captures
    FloatingWidgetContainer container;
    container.resize(800, 600);
    container.show();
    const auto tags = [](int n) {
        QMap<QString, QString> info;
        for(int i = 0; i < n; ++i)
            info.insert(QStringLiteral("tag%1").arg(i), QStringLiteral("value"));
        return info;
    };
    auto *overlay = new ImageInfoOverlay(&container); // owned by the container
    overlay->setExifInfo(tags(2));
    overlay->show();
    QCoreApplication::processEvents();
    const int row = 30;                            // EntryInfoItem's fixed height
    const int stub = 48;                           // the no-metadata label's fixed height
    const int frame = overlay->height() - 2 * row; // header and margins
    ASSERT_GT(frame, 0);
    const auto placedRight = [&] {
        // FloatingWidgetPosition::RIGHT with the default 20 px margin
        return overlay->geometry() == QRect(container.width() - overlay->width() - 20,
                                            (container.height() - overlay->height()) / 2, overlay->width(),
                                            overlay->height());
    };
    ASSERT_TRUE(placedRight()) << "the overlay was misplaced before the probe began";

    int ran = 0;
    for(const int count : {5, 1, 0, 3}) {
        const int expected = frame + (count ? count * row : stub);
        const int before = ran;
        QMetaObject::invokeMethod(
            &container,
            [&] {
                ++ran;
            },
            Qt::QueuedConnection);
        overlay->setExifInfo(tags(count));
        EXPECT_EQ(ran, before) << "setExifInfo ran queued work nested inside itself (" << count << " rows)";
        EXPECT_EQ(overlay->height(), expected) << "not refitted on return (" << count << " rows)";
        EXPECT_TRUE(placedRight()) << "not repositioned on return (" << count << " rows)";
        QCoreApplication::processEvents();
        EXPECT_EQ(ran, before + 1) << "the probe's queued call never ran - this pin would pass vacuously";
        EXPECT_EQ(overlay->height(), expected) << "the event loop changed the fit afterwards (" << count << " rows)";
    }
}

// A showEvent used to "ensure we are properly resized" by running the whole
// event loop from inside itself, in both the viewer and the thumbnail views.
// Measured on offscreen, xcb and wayland (Qt 6.10): a widget already has its
// final size when its showEvent runs, because show() activates the visible
// parent's layout synchronously first; and where it does not yet (a window
// maximized on first show), that nested loop never delivered the window
// manager's size either - the resizeEvent after it does. The loop bought no
// size, only every queued and input event nested inside a show. These pins
// hold both halves: no queued call runs inside show(), and what showEvent is
// for has happened by the time show() returns.
TEST_F(TestGuiWidgets, aViewerShowSettlesItsViewWithoutRunningTheEventLoop) {
    // resizeEvent reads parentWidget(); the host is also the probe's context
    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *viewer = new ImageViewerV2(&host);
    layout->addWidget(viewer);
    host.resize(400, 300);
    host.show();
    auto pixmap = std::make_unique<QPixmap>(3000, 3000);
    pixmap->fill(Qt::darkGray);
    viewer->showImage(std::move(pixmap));
    viewer->setFitOriginal();
    QCoreApplication::processEvents();
    // inspect somewhere off the start position, the way a user does in fit original
    const int start = viewer->verticalScrollBar()->value();
    for(int i = 0; i < 4; ++i) {
        viewer->scrollDown();
        ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                const QList<QTimeLine *> timelines = viewer->findChildren<QTimeLine *>();
                for(const QTimeLine *timeline : timelines)
                    if(timeline->state() == QTimeLine::Running)
                        return false;
                return true;
            },
            5000));
    }
    ASSERT_NE(viewer->verticalScrollBar()->value(), start) << "the scrolls moved nothing";

    viewer->hide();
    host.resize(600, 500); // the window changes while the viewer is away
    QCoreApplication::processEvents();

    int ran = 0;
    QMetaObject::invokeMethod(
        &host,
        [&] {
            ++ran;
        },
        Qt::QueuedConnection);
    viewer->show();
    EXPECT_EQ(ran, 0) << "the viewer's show ran queued work nested inside itself";
    EXPECT_EQ(viewer->size(), QSize(600, 500)) << "not at its final size inside show()";
    const int h = viewer->horizontalScrollBar()->value();
    const int v = viewer->verticalScrollBar()->value();
    QCoreApplication::processEvents();
    EXPECT_EQ(ran, 1) << "the probe's queued call never ran - this pin would pass vacuously";
    EXPECT_EQ(viewer->horizontalScrollBar()->value(), h) << "the event loop moved the view afterwards";
    EXPECT_EQ(viewer->verticalScrollBar()->value(), v) << "the event loop moved the view afterwards";
}

TEST_F(TestGuiWidgets, aThumbnailStripShowRequestsItsVisibleThumbnailsWithoutRunningTheEventLoop) {
    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *strip = new ThumbnailStrip(&host);
    layout->addWidget(strip);
    strip->hide();
    host.resize(800, 160);
    host.show();
    const int rows = 200;
    strip->populate(rows);
    QCoreApplication::processEvents();
    QSignalSpy requested(strip, &ThumbnailStrip::thumbnailsRequested);
    ASSERT_TRUE(requested.isValid());
    ASSERT_EQ(requested.count(), 0) << "a hidden strip requested thumbnails";

    int ran = 0;
    QMetaObject::invokeMethod(
        &host,
        [&] {
            ++ran;
        },
        Qt::QueuedConnection);
    strip->show();
    EXPECT_EQ(ran, 0) << "the strip's show ran queued work nested inside itself";
    EXPECT_EQ(strip->size(), QSize(800, 160)) << "not at its final size inside show()";
    ASSERT_GE(requested.count(), 1) << "show() returned before asking for the visible thumbnails";
    const QList<int> indices = requested.constFirst().constFirst().value<QList<int>>();
    EXPECT_FALSE(indices.isEmpty());
    EXPECT_LT(indices.size(), rows) << "the request was not limited to what fits the shown strip";
    for(const int index : indices)
        EXPECT_TRUE(index >= 0 && index < rows) << index;
    QCoreApplication::processEvents();
    EXPECT_EQ(ran, 1) << "the probe's queued call never ran - this pin would pass vacuously";
}

namespace {
void sendWheel(QWidget *target, QPoint angle, QPoint pixel = {}, Qt::ScrollPhase phase = Qt::NoScrollPhase) {
    const QPointF pos = target->rect().center();
    QWheelEvent wheel(pos, target->mapToGlobal(pos), pixel, angle, Qt::NoButton, Qt::NoModifier, phase, false);
    QApplication::sendEvent(target, &wheel);
}
} // namespace

// The view keeps a thumbnail delivered for a row it is not showing: once the
// row is scrolled to, it is drawn from the model and never asked for again.
TEST_F(TestGuiWidgets, aStripKeepsAFarDeliveryAndDoesNotAskForItAgain) {
    ThumbnailStrip strip;
    strip.resize(800, 160);
    viewtest::expectFarDeliveryKept(strip, 2000, 1900);
}

// Whole notches without a scroll phase animate, including events that also
// carry a pixel delta. Fractional angles and phased events move at once.
TEST_F(TestGuiWidgets, aStripAnimatesWheelNotchesAndFollowsTouchpadDeltasAtOnce) {
    settings->setTrackpadDetection(true);
    settings->setEnableSmoothScroll(true);
    settings->setMouseScrollingSpeed(1.0f);
    ThumbnailStrip strip;
    strip.resize(800, 160);
    strip.populate(2000);
    strip.show();
    QScrollBar *bar = strip.horizontalScrollBar();
    ASSERT_GT(bar->maximum(), 1000) << "the strip does not scroll far enough for this pin";
    ASSERT_EQ(bar->value(), 0);

    for(const QPoint pixels : {QPoint(), QPoint(0, -120)}) {
        const int start = bar->value();
        sendWheel(strip.viewport(), QPoint(0, -120), pixels);
        EXPECT_EQ(bar->value(), start) << "a wheel notch jumped instead of animating";
        EXPECT_TRUE(QTest::qWaitFor(
            [&] {
                return bar->value() == start + 300;
            },
            2000))
            << "the notch's animation did not land; value " << bar->value();
    }

    const int before = bar->value();
    sendWheel(strip.viewport(), QPoint(0, -37));
    EXPECT_EQ(bar->value(), before + 37) << "a fractional angle was not followed at once";
    sendWheel(strip.viewport(), QPoint(0, -120), QPoint(0, -50), Qt::ScrollUpdate);
    EXPECT_EQ(bar->value(), before + 37 + 120) << "a phased event was animated instead of followed";
}

// The image viewer reads the same classifier: a touchpad delta pans at once,
// and a wheel notch right after it is still a wheel and animates. The viewer
// used to guess on X11 that any notch within 250 ms of a touchpad event was
// the touchpad too, and pan it.
TEST_F(TestGuiWidgets, theViewerPansATouchpadDeltaAndAnimatesTheNotchAfterIt) {
    settings->setTrackpadDetection(true);
    settings->setImageScrolling(ImageScrolling::SCROLL_BY_TRACKPAD_AND_WHEEL);
    QWidget host;
    host.resize(400, 300);
    auto *viewer = new ImageViewerV2(&host);
    viewer->readSettings();
    viewer->resize(400, 300);
    host.show();
    viewer->show();
    auto pixmap = std::make_unique<QPixmap>(3000, 3000);
    pixmap->fill(Qt::darkGray);
    viewer->showImage(std::move(pixmap));
    viewer->setFitOriginal();
    QCoreApplication::processEvents();
    QScrollBar *bar = viewer->verticalScrollBar();
    const int before = bar->value();
    ASSERT_LT(before + 100, bar->maximum()) << "the viewer cannot scroll down; the pin would pass vacuously";

    sendWheel(viewer->viewport(), QPoint(0, -100));
    ASSERT_EQ(bar->value(), before + 70) << "a fractional angle was not panned at once (0.7 x 100)";
    sendWheel(viewer->viewport(), QPoint(0, -120));
    EXPECT_EQ(bar->value(), before + 70) << "a notch right after a touchpad delta was panned as the touchpad";
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return bar->value() > before + 70;
        },
        2000))
        << "the notch's animation never moved the viewer";
}
