#include <QKeyEvent>
#include "contextmenu.h"
#include "ui_contextmenu.h"

#include <QStyle>

#include "components/actionmanager/actionmanager.h"

import impulse.input;

ContextMenu::ContextMenu(QWidget *parent) : QWidget(parent), m_ui(new Ui::ContextMenu) {
    m_ui->setupUi(this);
    setWindowFlags(Qt::Popup);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoMousePropagation, true);
    this->hide();

    // -------------------------------------------------------------------------
    // setup actions
    // top zoom buttons
    m_ui->zoomIn->setAction("zoomIn");
    m_ui->zoomIn->setIconPath(":/res/icons/common/buttons/contextmenu/zoom-in18.png");
    m_ui->zoomIn->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->zoomOut->setAction("zoomOut");
    m_ui->zoomOut->setIconPath(":/res/icons/common/buttons/contextmenu/zoom-out18.png");
    m_ui->zoomOut->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->zoomOriginal->setAction("fitNormal");
    m_ui->zoomOriginal->setIconPath(":/res/icons/common/buttons/contextmenu/zoom-original18.png");
    m_ui->zoomOriginal->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->fitWidth->setAction("fitWidth");
    m_ui->fitWidth->setIconPath(":/res/icons/common/buttons/contextmenu/fit-width18.png");
    m_ui->fitWidth->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->fitWindow->setAction("fitWindow");
    m_ui->fitWindow->setIconPath(":/res/icons/common/buttons/contextmenu/fit-window18.png");
    m_ui->fitWindow->setTriggerMode(TriggerMode::PressTrigger);
    // -------------------------------------------------------------------------
    // transform buttons
    m_ui->rotateLeft->setAction("rotateLeft");
    m_ui->rotateLeft->setIconPath(":/res/icons/common/menuitem/rotate-left16.png");
    m_ui->rotateLeft->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->rotateRight->setAction("rotateRight");
    m_ui->rotateRight->setIconPath(":/res/icons/common/menuitem/rotate-right16.png");
    m_ui->rotateRight->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->flipH->setAction("flipH");
    m_ui->flipH->setIconPath(":/res/icons/common/menuitem/flip-h16.png");
    m_ui->flipH->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->flipV->setAction("flipV");
    m_ui->flipV->setIconPath(":/res/icons/common/menuitem/flip-v16.png");
    m_ui->flipV->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->crop->setAction("crop");
    m_ui->crop->setIconPath(":/res/icons/common/menuitem/image-crop16.png");
    m_ui->crop->setTriggerMode(TriggerMode::PressTrigger);
    m_ui->resize->setAction("resize");
    m_ui->resize->setIconPath(":/res/icons/common/menuitem/resize16.png");
    m_ui->resize->setTriggerMode(TriggerMode::PressTrigger);
    // -------------------------------------------------------------------------
    //  entries
    m_ui->print->setAction("print");
    m_ui->print->setText(tr("Print"));
    m_ui->print->setIconPath(":/res/icons/common/menuitem/print16.png");
    m_ui->setWallpaper->setAction("setWallpaper");
    m_ui->setWallpaper->setText(tr("Set as wallpaper"));
    m_ui->setWallpaper->setIconPath(":/res/icons/common/menuitem/wallpaper16.png");

    m_ui->copy->setAction("copyFile");
    m_ui->copy->setText(tr("Copy to folder"));
    m_ui->copy->setIconPath(":/res/icons/common/menuitem/copy16.png");

    m_ui->move->setAction("moveFile");
    m_ui->move->setText(tr("Move to folder"));
    m_ui->move->setIconPath(":/res/icons/common/menuitem/move16.png");

    m_ui->trash->setAction("moveToTrash");
    m_ui->trash->setText(tr("Move to trash"));
    m_ui->trash->setIconPath(":/res/icons/common/menuitem/trash16.png");
    // -------------------------------------------------------------------------
    m_ui->open->setAction("open");
    m_ui->open->setText(tr("Open"));
    m_ui->open->setIconPath(":/res/icons/common/menuitem/open16.png");

    m_ui->folderView->setAction("toggleFolderView");
    m_ui->folderView->setText(tr("Folder View"));
    m_ui->folderView->setIconPath(":/res/icons/common/menuitem/folderview16.png");

    m_ui->slideshow->setAction("toggleSlideshow");
    m_ui->slideshow->setText(tr("Slideshow"));
    m_ui->slideshow->setIconPath(":/res/icons/common/menuitem/slideshow16.png");

    m_ui->settings->setAction("openSettings");
    m_ui->settings->setText(tr("Settings"));
    m_ui->settings->setIconPath(":/res/icons/common/menuitem/settings16.png");
    // -------------------------------------------------------------------------
    m_ui->showLocation->setAction("showInDirectory");
    m_ui->showLocation->setText(tr("Show in folder"));
    m_ui->showLocation->setIconPath(":/res/icons/common/menuitem/folder16.png");

    // The keyboard index addresses enabled rows. A changed set of rows
    // must not silently move Enter to a different command.
    const auto syncNavigation = [this] {
        clearSelection();
        m_ui->open->setEnabled(actionManager->action("open")->isEnabled());
        m_ui->folderView->setEnabled(actionManager->action("toggleFolderView")->isEnabled());
        m_ui->slideshow->setEnabled(actionManager->action("toggleSlideshow")->isEnabled());
    };
    connect(actionManager, &ActionManager::navigationAvailabilityChanged, this, syncNavigation);
    syncNavigation();
}

ContextMenu::~ContextMenu() {
    delete m_ui;
}

// child-add order matches the visual order closely enough for keyboard
// navigation; hidden and disabled entries are skipped so the selection
// never lands on a dead row
QList<ContextMenuItem *> ContextMenu::visibleItems() const {
    QList<ContextMenuItem *> items;
    const auto children = m_ui->menuPage->findChildren<ContextMenuItem *>(QString(), Qt::FindDirectChildrenOnly);
    for(auto *item : children)
        if(item->isVisible() && item->isEnabled())
            items.append(item);
    return items;
}

void ContextMenu::applySelection() {
    const auto items = visibleItems();
    for(int i = 0; i < items.size(); ++i) {
        bool selected = (i == m_selectedIndex);
        if(items[i]->property("selected").toBool() != selected) {
            items[i]->setProperty("selected", selected);
            items[i]->style()->unpolish(items[i]);
            items[i]->style()->polish(items[i]);
            items[i]->update();
        }
    }
}

void ContextMenu::clearSelection() {
    m_selectedIndex = -1;
    // every child, visible or not: a stale property from a previous open
    // must not resurrect as a phantom highlight
    const auto children = m_ui->menuPage->findChildren<ContextMenuItem *>(QString(), Qt::FindDirectChildrenOnly);
    for(auto *item : children) {
        if(item->property("selected").isValid()) {
            item->setProperty("selected", false);
            item->style()->unpolish(item);
            item->style()->polish(item);
            item->update();
        }
    }
}

void ContextMenu::moveSelection(int delta) {
    const auto items = visibleItems();
    if(items.isEmpty()) {
        m_selectedIndex = -1;
        return;
    }
    m_selectedIndex = m_selectedIndex < 0 ? (delta > 0 ? 0 : items.size() - 1)
                                          : (m_selectedIndex + delta + items.size()) % items.size();
    applySelection();
}

void ContextMenu::activateSelected() {
    const auto items = visibleItems();
    if(m_selectedIndex < 0 || m_selectedIndex >= items.size())
        return;
    hide();
    items[m_selectedIndex]->activate();
}

void ContextMenu::refreshCommands() {
    auto *layout = m_ui->commandsLayout;
    while(auto *item = layout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if(!m_imageEntriesEnabled)
        return;
    const auto &commands = scriptManager->allScripts();
    for(auto it = commands.cbegin(); it != commands.cend(); ++it) {
        auto *button = new ContextMenuItem(m_ui->menuPage);
        button->setAction(QStringLiteral("s:") + it.key());
        button->setIconPath(":/res/icons/common/menuitem/run16.png");
        button->setText(it.key());
        layout->addWidget(button);
    }
}

void ContextMenu::setImageEntriesEnabled(bool mode) {
    m_ui->rotateLeft->setEnabled(mode);
    m_ui->rotateRight->setEnabled(mode);
    m_ui->flipH->setEnabled(mode);
    m_ui->flipV->setEnabled(mode);
    m_ui->crop->setEnabled(mode);
    m_ui->resize->setEnabled(mode);

    m_ui->copy->setEnabled(mode);
    m_ui->move->setEnabled(mode);
    m_ui->trash->setEnabled(mode);
    m_imageEntriesEnabled = mode;
    m_ui->showLocation->setEnabled(mode);
}

void ContextMenu::showAt(QPoint pos) {
    refreshCommands();
    adjustSize();
    clearSelection();
    QRect geom = geometry();
    geom.moveTopLeft(pos);
    setGeometry(geom);
    show();
}

void ContextMenu::setGeometry(QRect geom) {
    auto screen = QGuiApplication::screenAt(cursor().pos());
    if(!screen) // fallback
        screen = QGuiApplication::primaryScreen();
    if(screen) {
        // fit inside the current screen
        if(geom.bottom() > screen->geometry().bottom())
            geom.moveBottom(cursor().pos().y());
        if(geom.right() > screen->geometry().right())
            geom.moveRight(screen->geometry().right());
    }
    QWidget::setGeometry(geom);
}

void ContextMenu::mousePressEvent(QMouseEvent *event) {
    QWidget::mousePressEvent(event);
    hide();
}

void ContextMenu::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event)
    QStyleOption opt;
    opt.initFrom(this);
    QPainter p(this);
    style()->drawPrimitive(QStyle::PE_Widget, &opt, &p, this);
}

// A popup owns its keyboard: while this menu is up, no application shortcut
// may fire behind it ("F used to toggle fullscreen with the menu up" — the
// old keyPressEvent comment). Qt delivers ShortcutOverride to the focused
// widget before the map fires anything; claiming every override keeps the
// navigation keys and Esc local, exactly what the swallow-everything handler
// below always did.
bool ContextMenu::event(QEvent *event) {
    if(event->type() == QEvent::ShortcutOverride)
        event->accept();
    return QWidget::event(event);
}

void ContextMenu::keyPressEvent(QKeyEvent *event) {
    // the popup owns the keyboard while open: navigation over its items,
    // Escape closes, and everything else is swallowed — an open menu must
    // not fire global actions behind itself (F used to toggle fullscreen
    // with the menu up, and Esc double-fired closeFullScreenOrExit)
    const auto answer = dialogKey(event);
    if(answer == DialogKey::Cancel)
        hide();
    else if(answer == DialogKey::Confirm)
        activateSelected();
    else if(event->key() == Qt::Key_Up)
        moveSelection(-1);
    else if(event->key() == Qt::Key_Down)
        moveSelection(1);
}
