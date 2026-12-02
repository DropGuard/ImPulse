#pragma once
#include <QDialog>
#include "gui/dialogs/dialogresult.h"

namespace Ui {
class FileReplaceDialog;
}

class FileReplaceDialog : public QDialog {
    Q_OBJECT

  public:
    explicit FileReplaceDialog(QWidget *parent = nullptr);
    ~FileReplaceDialog() override;

    void setMode(FileReplaceMode mode);
    void setMulti(bool);
    void setAllowRename(bool allow);
    const DialogResult &getResult() const;

    void setSource(const QString &src);
    void setDestination(const QString &dst);

  public slots:
    void reject() override;

  private slots:
    void onYesClicked();
    void onNoClicked();
    void onCancelClicked();
    void onRenameClicked();
    void updateRenameButton();

  private:
    Ui::FileReplaceDialog *m_ui;
    FileReplaceMode m_mode = FILE_TO_FILE;
    bool m_multi = false;
    bool m_allowRename = false;
    DialogResult m_result{false, false, true};
};
