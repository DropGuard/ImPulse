#pragma once

#include <QObject>
#include <future>
#include "components/workerpool/workerpool.h"
#include <QImage>
#include "scalingfilter.h"

// one-shot: a fresh runnable per request, owned by the pool from submit() to
// the moment run() returns
class ScalerRunnable : public QObject, public PoolJob {
    Q_OBJECT
  public:
    ScalerRunnable(std::shared_ptr<const QImage> source, QSize size, ScalingFilter filter, bool smoothUpscaling);
    void run() override;
    std::future<std::shared_ptr<const QImage>> result() {
        return m_result.get_future();
    }
  signals:
    void finished();

  private:
    std::shared_ptr<const QImage> m_source;
    QSize m_size;
    ScalingFilter m_filter;
    bool m_smoothUpscaling;
    std::promise<std::shared_ptr<const QImage>> m_result;
};
