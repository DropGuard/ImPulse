#pragma once

#include <QDialog>
#include <QComboBox>
#include <QRadioButton>
#include "shortcutbuilder.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
namespace Ui {
class ShortcutCreatorDialog;
}

class ShortcutCreatorDialog : public QDialog {
    Q_OBJECT

  public:
    ShortcutCreatorDialog(const Keymap &bindings, const QMap<QString, Script> &commands, QWidget *parent,
                          ShortcutBinding original = {});
    ~ShortcutCreatorDialog() override;
    QString selectedAction();
    QString originalCommandName() const;
    QString command() const;
    QString selectedShortcut();
    ShortcutBinding selectedBinding();
    static QString situation(Scope scope);
    void setAction(const QString &);
    void setShortcut(const QString &);

  private slots:
    void onShortcutEdited();

  private:
    Ui::ShortcutCreatorDialog *m_ui;
    const Keymap &m_bindings;
    ShortcutBinding m_original;
    QString m_originalAction;
    const QMap<QString, Script> &m_commands;
};
