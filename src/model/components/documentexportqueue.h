#pragma once

#include <QObject>
#include <QSet>
#include <QString>
#include <QUuid>
#include <functional>
#include <memory>
#include "components/imageexportjob.h"
#include "components/workerpool/workerpool.h"

class DocumentDrafts;

// Internal explicit-output queue for DocumentOperations. Draft storage is
// borrowed from its owner. Submitted outputs finish before this queue dies;
// only notification depends on the caller's receiver remaining alive.
class DocumentExportQueue : public QObject {
  public:
    using Completion = std::function<void(ImageExportJob::Artifact)>;

    DocumentExportQueue(WorkerPool &pool, DocumentDrafts &drafts);
    ~DocumentExportQueue() override;

    bool busy() const {
        return m_inFlight != 0;
    }
    // Output stays pending until its queued result is applied. Explicit
    // exports finish even when the receiver disappears; only notification
    // depends on the receiver. Temporary artifacts own their file's cleanup.
    void exportTemporaryPng(std::shared_ptr<const QImage> pixels, const QString &directory, int quality,
                            QObject *receiver, Completion completion);
    void exportRecoveredEdit(const QUuid &id, const QString &destPath, QObject *receiver,
                             std::function<void(bool)> completion);

  private:
    void submit(ImageExportJob::Request request, Completion completion);

    WorkerPool &m_pool;
    DocumentDrafts &m_drafts;
    int m_inFlight = 0;
    QSet<QUuid> m_exportingDrafts;
};
