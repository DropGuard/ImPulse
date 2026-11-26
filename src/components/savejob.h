#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QMetaType>
#include <QImage>
#include <QObject>
#include <QString>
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

    // An observed post-save input, after metadata writes. Not an atomic
    // filesystem identity: a consumer must verify the bytes on its worker.
    struct Receipt {
        QString path;
        QDateTime modified;
        qint64 size = -1;
        QByteArray digest;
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

    SaveJob(quint64 ticket, Request request);
    void run() override;

  signals:
    void finished(quint64 ticket, SaveJob::Result result, SaveJob::Receipt receipt);

  private:
    quint64 m_ticket;
    Request m_request;
};

Q_DECLARE_METATYPE(SaveJob::Receipt)
