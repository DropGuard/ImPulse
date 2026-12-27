#pragma once

#include <QPointer>
#include "gui/overlays/imageinfooverlay.h"

class ImageInfoOverlayProxy {
  public:
    explicit ImageInfoOverlayProxy(FloatingWidgetContainer *parent = nullptr);
    ~ImageInfoOverlayProxy();
    void init();
    void show();
    void hide();

    void setExifInfo(const QMap<QString, QString> &info);
    bool isHidden();

  private:
    FloatingWidgetContainer *m_container;
    QPointer<ImageInfoOverlay> m_overlay;
    QMap<QString, QString> m_info;
};
