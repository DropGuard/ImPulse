#pragma once

// Modal dialogs, extracted from MW (the strangler rewrite of mainwindow.cpp):
// open, save-as, resize, settings, the file-replace dialog
// and the confirmation box. The host owns no state — dialogs are
// created per invocation; it only parents them to the window and
// re-emits the user's intent (opened / resizeRequested)
// for Core to connect to.

#include <QObject>
#include <functional>

#include "gui/dialogs/dialogresult.h"

class MW;
class DocumentWidget;

class DialogHost : public QObject {
    Q_OBJECT
  public:
    explicit DialogHost(MW *window, DocumentWidget *docWidget);

    void showOpenDialog(const QString &path);
    QString getSaveFileName(const QString &filePath);
    enum class DetachedAction {
        Save,
        Discard,
        Cancel
    };
    void askAboutDetachedEdit(const QString &sourcePath, bool retry,
                              std::function<void(DetachedAction, QString)> answer);
    void showResizeDialog(QSize initialSize);
    void showSettings();
    bool showConfirmation(const QString &title, const QString &msg);
    DialogResult fileReplaceDialog(const QString &source, const QString &target, FileReplaceMode mode, bool multiple);

  signals:
    void opened(QString);
    void resizeRequested(QSize);

  private:
    MW *m_window;
    DocumentWidget *m_docWidget;
};
