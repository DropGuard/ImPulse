#include "scalerrunnable.h"

#include "utils/imagelib.h"

#include <utility>

ScalerRunnable::ScalerRunnable(std::shared_ptr<const QImage> source, QSize size, ScalingFilter filter,
                               bool smoothUpscaling)
    : m_source(std::move(source)), m_size(size), m_filter(filter), m_smoothUpscaling(smoothUpscaling) {
}

void ScalerRunnable::run() {
    //QElapsedTimer t;
    //t.start();
    std::shared_ptr<const QImage> scaled;
    if(!m_source) {
        m_result.set_value({});
        emit finished();
        return;
    }
    if(m_filter == 0 || (m_size.width() > m_source->width() && !m_smoothUpscaling)) {
        scaled = std::shared_ptr<const QImage>(ImageLib::scaled(m_source, m_size, QI_FILTER_NEAREST));
    } else {
        scaled = std::shared_ptr<const QImage>(ImageLib::scaled(m_source, m_size, m_filter));
    }
    //qDebug() << ">> " << req.size << ": " << t.elapsed();
    m_result.set_value(std::move(scaled));
    emit finished();
}
