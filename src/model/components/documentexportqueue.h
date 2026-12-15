#pragma once

#include <QObject>
#include <QSet>
#include <QString>
#include <QUuid>
#include <functional>
#include <memory>
#include "components/imageexportjob.h"
#include "components/workerpool/workerpool.h"

// Explicit image outputs queued on the shared pool. The queue owns job lifetime
// and in-flight accounting; recovered-draft lookup and retirement stay with the
// document model through callbacks, so draft storage has one owner.
class DocumentExportQueue {
  public:
    using Completion = std::function<void(ImageExportJob::Artifact)>;

    struct RecoveredDraft {
        QString recoveryPath;
        std::shared_ptr<const QImage> pixels;
        bool present = false;
        bool boundToLiveDocument = false;
    };
    using DraftLookup = std::function<RecoveredDraft(const QUuid &)>;
    using DraftRetire = std::function<bool(const QUuid &, const std::shared_ptr<const QImage> &)>;

    DocumentExportQueue(WorkerPool &pool, QObject *context, DraftLookup lookup, DraftRetire retire);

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
    QObject *m_context;
    DraftLookup m_lookup;
    DraftRetire m_retire;
    int m_inFlight = 0;
    QSet<QUuid> m_exportingDrafts;
};
