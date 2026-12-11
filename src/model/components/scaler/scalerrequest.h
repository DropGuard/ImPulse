#ifndef SCALERREQUEST_H
#define SCALERREQUEST_H

#include <QSize>
#include <utility>
#include "sourcecontainers/image.h"
#include "scalingfilter.h"

class ScalerRequest {
  public:
    ScalerRequest() : image(nullptr), size(QSize(0, 0)), filter(QI_FILTER_BILINEAR) {
    }
    ScalerRequest(std::shared_ptr<Image> _image, QSize _size, QString _path, ScalingFilter _filter,
                  bool _smoothUpscaling)
        : image(std::move(_image)), size(_size), path(std::move(_path)), filter(_filter),
          smoothUpscaling(_smoothUpscaling) {
    }
    std::shared_ptr<Image> image;
    QSize size;
    QString path;
    ScalingFilter filter;
    // Captured on the UI thread and carried by value so workers do not read
    // QSettings and each request uses the setting from dispatch time.
    bool smoothUpscaling = true;

    // Equality means the requests produce the same pixels. Include every
    // worker input; path identifies the result for delivery, not scaling.
    bool operator==(const ScalerRequest &another) const {
        return another.image == image && another.size == size && another.filter == filter &&
               another.smoothUpscaling == smoothUpscaling;
    }
};

#endif // SCALERREQUEST_H
