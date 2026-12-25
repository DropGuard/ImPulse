#pragma once

#include <QDialog>
#include <QFileDialog>
#include <QColorDialog>
#include <QTableWidget>
#include <QTextBrowser>
#include <QStackedWidget>
#include <QButtonGroup>
#include <QApplication>
#include <QDebug>
#include <QMenu>
#include "gui/customwidgets/colorselectorbutton.h"
#include "gui/dialogs/shortcutcreatordialog.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"

namespace Ui {
class SettingsDialog;
}
class QCheckBox;

class SettingsDialog : public QDialog {
    Q_OBJECT

  public:
    explicit SettingsDialog(QWidget *parent = nullptr);
    ~SettingsDialog() override;

  public slots:
    void readSettings();
    void saveSettings();
    void saveShortcuts();

  private:
    void setColorScheme(ColorScheme colors);
    void saveColorScheme();
    Ui::SettingsDialog *m_ui;

    Keymap m_shortcuts;
    QMap<QString, Script> m_commands;
    bool m_showUnassigned = false;
    void renderShortcuts(const QString &focusAction = {});
    bool stageShortcuts(Keymap next);
    void changeShortcut(int row, bool adding);
    ShortcutBinding chooseShortcut(int row, bool removing = false);
    void updateCommand(const QString &previous, const QString &name, const QString &command);
    QString rowAction(int row) const;

    void adjustSizeToContents();
    QButtonGroup m_fitModeGrp, m_folderEndGrp, m_zoomIndGrp;

    struct CheckBinding {
        QCheckBox *box;
        bool (Settings::*get)();
        void (Settings::*set)(bool);
    };
    QVector<CheckBinding> m_checks;

  private slots:
    void saveSettingsAndClose();

    void addShortcut();
    void editShortcut();
    void editShortcut(int row);
    void removeShortcut();
    void resetShortcuts();
    void selectMpvPath();
    void onBgOpacitySliderChanged(int value);
    void onExpandLimitSliderChanged(int value);
    void onZoomStepSliderChanged(int value);
    void onJPEGQualitySliderChanged(int value);
    void onPanelSizeChanged(int value);
    void onAutoResizeLimitSliderChanged(int value);
    void onMouseScrollingSpeedSliderChanged(int value);

    void resetZoomLevels();
  signals:
    void settingsChanged();
};
