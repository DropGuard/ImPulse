#include <QKeyEvent>
#include "saveconfirmoverlay.h"
#include "ui_saveconfirmoverlay.h"
#include "components/actionmanager/actionmanager.h"

import impulse.input;

SaveConfirmOverlay::SaveConfirmOverlay(FloatingWidgetContainer *parent)
    : OverlayWidget(parent), m_ui(new Ui::SaveConfirmOverlay) {
    m_ui->setupUi(this);
    setAcceptKeyboardFocus(true);
    connect(m_ui->saveButton, &QPushButton::clicked, this, &SaveConfirmOverlay::saveClicked);
    connect(m_ui->saveAsButton, &QPushButton::clicked, this, &SaveConfirmOverlay::saveAsClicked);
    connect(m_ui->discardButton, &QPushButton::clicked, this, &SaveConfirmOverlay::discardClicked);
    m_ui->headerIcon->setIconPath(":res/icons/common/overlay/edit16.png");
    m_ui->saveButton->setText(m_ui->saveButton->text() + QStringLiteral("  [Ctrl+S]"));
    m_ui->saveAsButton->setText(m_ui->saveAsButton->text() + QStringLiteral("  [Ctrl+Shift+S]"));
    m_ui->discardButton->setText(m_ui->discardButton->text() + QStringLiteral("  [Esc]"));
    readSettings();
    connect(settings, &Settings::settingsChanged, this, &SaveConfirmOverlay::readSettings);

    if(parent)
        setContainerSize(parent->size());

    this->hide();
}

void SaveConfirmOverlay::setSaving(bool saving) {
    m_ui->label->setText(saving ? tr("Saving…") : tr("Unsaved edits"));
    m_ui->saveButton->setEnabled(!saving);
    m_ui->saveAsButton->setEnabled(!saving);
    m_ui->discardButton->setEnabled(!saving);
    recalculateGeometry();
}

QPushButton *SaveConfirmOverlay::answerButton(const QKeyEvent *event) const {
    if(event->keyCombination() == (Qt::CTRL | Qt::Key_S))
        return m_ui->saveButton;
    if(event->keyCombination() == (Qt::CTRL | Qt::SHIFT | Qt::Key_S))
        return m_ui->saveAsButton;
    if(dialogKey(event) == DialogKey::Cancel)
        return m_ui->discardButton;
    return nullptr;
}

bool SaveConfirmOverlay::event(QEvent *event) {
    if(event->type() == QEvent::ShortcutOverride) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if(answerButton(ke) || actionManager->panelOwnsKey(ke)) {
            event->accept();
            return true; // the claim dies if the base re-ignores the override
        }
    }
    return OverlayWidget::event(event);
}

void SaveConfirmOverlay::keyPressEvent(QKeyEvent *event) {
    event->accept();
    if(auto *button = answerButton(event); button && button->isVisible())
        button->click();
}

void SaveConfirmOverlay::readSettings() {
    // don't interfere with the main panel
    if(settings->panelEnabled() && settings->panelPosition() == PanelPosition::PANEL_BOTTOM) {
        setPosition(FloatingWidgetPosition::TOPRIGHT);
    } else {
        setPosition(FloatingWidgetPosition::BOTTOMRIGHT);
    }
    update();
}

SaveConfirmOverlay::~SaveConfirmOverlay() {
    delete m_ui;
}
