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
//
// The job reads the disk like any other read: a receipt-bound request reaches
// it only after the binding's stamp-and-row guards accepted the save's
// observation, and what the file holds at read time is what is delivered.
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

    FullPixelsJob(quint64 ticket, QString path, LoadPolicy policy);
    void run() override;

  signals:
    void finished(quint64 ticket, FullPixelsJob::Result result);

  private:
    const quint64 m_ticket;
    const QString m_path;
    const LoadPolicy m_policy;
};

Q_DECLARE_METATYPE(FullPixelsJob::Result)
