#include "renameoverlay.h"
#include "ui_renameoverlay.h"

#include "shortcutbuilder.h"

RenameOverlay::RenameOverlay(FloatingWidgetContainer *parent) : OverlayWidget(parent), m_ui(new Ui::RenameOverlay) {
    m_ui->setupUi(this);
    // the keyboard veto rides the focused editor — see eventFilter below
    m_ui->fileName->installEventFilter(this);
    installEventFilter(this);
    connect(m_ui->cancelButton, &QPushButton::clicked, this, &RenameOverlay::onCancel);
    connect(m_ui->closeButton, &IconButton::clicked, this, &RenameOverlay::hide);
    connect(m_ui->okButton, &QPushButton::clicked, this, &RenameOverlay::rename);
    m_ui->okButton->setHighlighted(true);
    m_ui->closeButton->setIconPath(":res/icons/common/overlay/close-dim16.png");
    m_ui->headerIcon->setIconPath(":res/icons/common/overlay/edit16.png");
    setPosition(FloatingWidgetPosition::CENTER);
    setAcceptKeyboardFocus(true);

    hide();
    if(parent)
        setContainerSize(parent->size());
}

RenameOverlay::~RenameOverlay() {
    delete m_ui;
}

void RenameOverlay::show() {
    selectName();
    OverlayWidget::show();
    QTimer::singleShot(0, m_ui->fileName, SLOT(setFocus()));
}

void RenameOverlay::hide() {
    OverlayWidget::hide();
}

void RenameOverlay::setName(const QString &name) {
    m_ui->fileName->setText(name);
    m_origName = name;
    selectName();
}

void RenameOverlay::setBackdropEnabled(bool mode) {
    if(m_backdrop == mode)
        return;
    m_backdrop = mode;
    recalculateGeometry();
}

void RenameOverlay::recalculateGeometry() {
    if(!m_backdrop)
        OverlayWidget::recalculateGeometry();
    else // expand
        setGeometry(0, 0, containerSize().width(), containerSize().height());
}

void RenameOverlay::selectName() {
    int end = m_ui->fileName->text().lastIndexOf(".");
    if(end < 0)
        end = m_ui->fileName->text().length();
    m_ui->fileName->setSelection(0, end);
}

void RenameOverlay::rename() {
    if(m_ui->fileName->text().isEmpty())
        return;
    hide();
    emit renameRequested(m_ui->fileName->text());
}

void RenameOverlay::onCancel() {
    hide();
    m_ui->fileName->setText(m_origName);
}

// Read the current bindings each time. Only the explicit quit and rename
// shortcuts may pass through the editor, and answer keys always stay local.
bool RenameOverlay::eventFilter(QObject *watched, QEvent *event) {
    if(event->type() == QEvent::ShortcutOverride) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const auto action = actionManager->actionForKeySequence(QKeySequence(key->keyCombination()));
        if(dialogKey(key) != DialogKey::Other || (action != "exit" && action != "renameFile")) {
            event->accept();
            return true;
        }
    }
    return OverlayWidget::eventFilter(watched, event);
}

void RenameOverlay::keyPressEvent(QKeyEvent *event) {
    event->accept();
    const auto answer = dialogKey(event);
    if(answer == DialogKey::Cancel)
        onCancel();
    else if(answer == DialogKey::Confirm)
        rename();
}

void RenameOverlay::mousePressEvent(QMouseEvent *event) {
    event->accept();
    if(qApp->widgetAt(mapToGlobal(event->pos())) == this)
        this->onCancel();
}
