#pragma once

#include <QPointer>
#include "gui/infotext.h"
#include "gui/panels/infobar/infobar.h"
#include <QVBoxLayout>

class InfoBarProxy : public QWidget {
    Q_OBJECT
  public:
    explicit InfoBarProxy(QWidget *parent = nullptr);
    ~InfoBarProxy() override;

    void init();
  public slots:
    void setInfo(const QString &position, const QString &fileName, const QString &info);

  protected:
    void paintEvent(QPaintEvent *event) override;

  private:
    InfoText m_stateBuf;
    QPointer<InfoBar> m_infoBar;
    QVBoxLayout m_layout;
};
