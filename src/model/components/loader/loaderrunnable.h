#pragma once

#include <QObject>
#include <QElapsedTimer>
#include <future>
#include <optional>
#include "components/workerpool/workerpool.h"
#include "sourcecontainers/image.h"
#include "sourcecontainers/loadpolicy.h"

class LoaderRunnable : public QObject, public PoolJob {
    Q_OBJECT
  public:
    struct Result {
        std::optional<std::shared_ptr<Image>> image;
        bool scaled = false;
        qint64 completedUs = 0;
    };
    LoaderRunnable(QString _path, bool _scaled, const LoadPolicy &policy, quint64 generation = 0);
    std::future<Result> result() {
        return m_result.get_future();
    }
    // the key the owner tracks this job by in its task table
    const QString &loadPath() const {
        return m_path;
    }
    quint64 generation() const {
        return m_generation;
    }
    void run() override;

  private:
    QString m_path;
    bool m_scaled;
    const LoadPolicy m_policy;
    const quint64 m_generation;
    std::promise<Result> m_result;
    QElapsedTimer m_queued;
  signals:
    void finished();
};
