#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QObject>
#include <QString>
#include <future>
#include <memory>
#include "components/workerpool/workerpool.h"

// One save request, run on the pool. The calling thread hands over immutable
// pixels and value configuration: the worker touches neither settings nor the
// model. A save has disk side effects, so it runs to completion, not cancellation.
//
// It always reports, exactly once, failure and source conflicts included.
class SaveJob : public QObject, public PoolJob {
    Q_OBJECT
  public:
    enum class Result {
        Saved,
        Failed,
        SourceChanged
    };
    Q_ENUM(Result)

    // An observed post-save stamp. Not an atomic filesystem identity: a
    // consumer reads the disk like any other read, and stamps and rows decide.
    struct Receipt {
        QString path;
        QDateTime modified;
        qint64 size = -1;
    };

    struct Request {
        QString sourcePath;
        QString destination;
        std::shared_ptr<const QImage> pixels;
        QByteArray sourceDigest;
        int jpegQuality = 95;
        bool edited = false;
        bool replacingSource = false;
        bool copyFile = false;
    };

    struct Completion {
        Result result = Result::Failed;
        Receipt receipt;
    };

    explicit SaveJob(Request request);
    void run() override;
    std::future<Completion> result() {
        return m_result.get_future();
    }

  signals:
    void finished();

  private:
    Request m_request;
    std::promise<Completion> m_result;
};
