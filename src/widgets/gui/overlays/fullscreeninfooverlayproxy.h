#pragma once

#include <QPointer>
#include "gui/infotext.h"
#include "gui/overlays/fullscreeninfooverlay.h"

class FullscreenInfoOverlayProxy {
  public:
    explicit FullscreenInfoOverlayProxy(FloatingWidgetContainer *parent = nullptr);
    ~FullscreenInfoOverlayProxy();
    void init();
    void show();
    void showWhenReady();
    void hide();
    void setInfo(const QString &position, const QString &fileName, const QString &info);

  private:
    FloatingWidgetContainer *m_container;
    QPointer<FullscreenInfoOverlay> m_infoOverlay;
    InfoText m_stateBuf;
    bool m_showImmediately = false;
};
