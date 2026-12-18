#pragma once

// Internal full-resolution reader for DocumentOperations. The operation FIFO
// creates and starts requests; this helper owns their workers, queued delivery
// and freshness checks. Draft snapshots and versions belong to DocumentDrafts.
// Destruction discards unstarted reads and joins running reads before releasing
// the request table. No pixel result is delivered during teardown.

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <functional>
#include <utility>

#include "documentinput.h"
#include "fullpixelsjob.h"
#include "components/workerpool/workerpool.h"

class Image;
class DocumentDrafts;

class FullPixelsCoordinator : public QObject {
    Q_OBJECT
  public:
    using PixelResult = FullPixelsJob::Result;
    using PixelCompletion = std::function<void(PixelResult)>;

    struct Deps {
        std::function<DocumentInput::MirrorSnapshot(const QString &)> mirrorAt;
        std::function<std::shared_ptr<Image>(const QString &)> cachedImage;
    };

    FullPixelsCoordinator(WorkerPool &pool, DocumentDrafts &drafts, Deps deps);
    ~FullPixelsCoordinator() override;

    // names the request; the caller queues the step that will start it
    DocumentInput::TaskTicket createFlight(const QString &path, QObject *receiver, PixelCompletion completion,
                                           DocumentInput::EntryRef requested);
    // Copies the FIFO's source binding; later saves cannot rebind this read.
    void startFullPixels(quint64 ticket, const DocumentInput::SourceBinding &source);
    bool pixelsBusy() const;

    // the listing moved under the running requests: each re-observes what the
    // mirror now holds, so a later delivery is judged against the new fact
    void observeRunningFlights(const std::function<bool(const QString &)> &affected);

  private:
    struct FullPixelsFlight {
        DocumentInput::TaskTicket ticket;
        DocumentInput::EntryRef requested;
        QString path;
        QPointer<QObject> receiver;
        PixelCompletion completion;
        DocumentInput::ExecutionPhase phase = DocumentInput::ExecutionPhase::Queued;
        DocumentInput::SourceBinding source;
        DocumentInput::DraftSnapshot draft;
    };

    void submitFullPixels(quint64 ticket);
    void queueFullPixelsResult(quint64 ticket, PixelResult result);
    void finishFullPixels(quint64 ticket, PixelResult result);
    bool fullPixelsStillCurrent(const FullPixelsFlight &flight) const;
    void retireFullPixels(quint64 ticket);

    WorkerPool &m_pool;
    DocumentDrafts &m_drafts;
    const Deps m_deps;
    QHash<quint64, FullPixelsFlight> m_flights;
    quint64 m_nextTicket = 0;
};
