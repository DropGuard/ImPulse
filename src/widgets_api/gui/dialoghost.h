#pragma once

// Create dialogs on demand and relay open and resize requests to Core.

#include <QObject>
#include <functional>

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

  signals:
    void opened(QString);
    void resizeRequested(QSize);

  private:
    MW *m_window;
    DocumentWidget *m_docWidget;
};
