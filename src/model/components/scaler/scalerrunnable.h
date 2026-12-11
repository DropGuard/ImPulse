#pragma once

#include <QObject>
#include <future>
#include "components/workerpool/workerpool.h"
#include "scalerrequest.h"

// one-shot: a fresh runnable per request, owned by the pool from submit() to
// the moment run() returns
class ScalerRunnable : public QObject, public PoolJob {
    Q_OBJECT
  public:
    explicit ScalerRunnable(ScalerRequest r);
    void run() override;
    std::future<std::shared_ptr<const QImage>> result() {
        return m_result.get_future();
    }
  signals:
    void finished();

  private:
    ScalerRequest m_req;
    std::promise<std::shared_ptr<const QImage>> m_result;
};
