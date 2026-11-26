#pragma once

#include <QImage>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <memory>
#include "components/workerpool/workerpool.h"
#include "sourcecontainers/documentinfo.h"
#include "sourcecontainers/loadpolicy.h"

// One full-resolution request, run on the pool with values captured by the UI.
// Image objects stay on the worker; only immutable pixels cross the signal.
// Every run() reports once, including failure and cancellation.
class FullPixelsJob : public QObject, public PoolJob {
    Q_OBJECT
  public:
    enum class State {
        Ready,
        Failed,
        Cancelled
    };
    Q_ENUM(State)

    struct Result {
        State state = State::Failed;
        QString path;
        DocumentType type = DocumentType::NONE;
        std::shared_ptr<const QImage> pixels;
        bool edited = false;
    };

    // A save continuation may reuse held pixels only after checking the encoded
    // input against that save's receipt. The read and hash stay on the worker.
    FullPixelsJob(quint64 ticket, QString path, LoadPolicy policy);
    FullPixelsJob(quint64 ticket, QString path, LoadPolicy policy, QByteArray expectedDigest, Result held);
    void run() override;

  signals:
    void finished(quint64 ticket, FullPixelsJob::Result result);

  private:
    const quint64 m_ticket;
    const QString m_path;
    const LoadPolicy m_policy;
    const QByteArray m_expectedDigest;
    Result m_held;
};

Q_DECLARE_METATYPE(FullPixelsJob::Result)
