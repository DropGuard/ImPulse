#pragma once

#include <QPointer>
#include "gui/overlays/zoomindicatoroverlay.h"

class ZoomIndicatorOverlayProxy {
  public:
    explicit ZoomIndicatorOverlayProxy(FloatingWidgetContainer *parent = nullptr);
    ~ZoomIndicatorOverlayProxy();
    void init();
    void show();
    void show(int duration);
    void hide();
    void setScale(qreal scale);

  private:
    FloatingWidgetContainer *m_container;
    // QPointer rather than a raw handle: the tree owns the overlay, so it can
    // die first and the proxy has to see that instead of dereferencing it
    QPointer<ZoomIndicatorOverlay> m_overlay;
    qreal m_scale = 1.0;
};
