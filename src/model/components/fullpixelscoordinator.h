#pragma once

// The full-pixels flights, as their own owner. A request is born in
// DirectoryModel's FIFO — createFlight there, then a FullPixelsStep queues
// behind whatever the file already owes — and lands here: the flight table,
// the start decision, the submit, the delivery and its freshness checks.
//
// The draft-revision counter lives here too, because its entries exist only
// while a flight for the path does. DirectoryModel reports "the draft state
// changed for this path" (noteDraftChanged); only an in-flight request turns
// that into a revision bump, and the bump retires with the last flight for
// the path. The delivery's draft-equality check reads it through
// draftRevisionAt, and the model's draftAt includes it in the snapshot the
// edit and save flights carry — which is why the counter must be reachable
// from both sides.
//
// What the flights read of the model arrives as Deps callables — the mirror,
// the draft state, the raw cache — and the live directory epoch by
// reference. The stamp is a free query (documentinput.h). The pool's
// FullPixels owner is this object's: the destructor drains, cancels and
// waits, so no job outlives the flights it serves.

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <algorithm>
#include <functional>
#include <utility>

#include "documentinput.h"
#include "fullpixelsjob.h"
#include "components/workerpool/workerpool.h"

class Image;
class ImageStatic;

class FullPixelsCoordinator : public QObject {
    Q_OBJECT
  public:
    using PixelResult = FullPixelsJob::Result;
    using PixelCompletion = std::function<void(PixelResult)>;

    struct Deps {
        Deps(WorkerPool &workerPool, quint64 &epoch,
             std::function<DocumentInput::MirrorSnapshot(const QString &)> mirror,
             std::function<DocumentInput::DraftSnapshot(const QString &)> draft,
             std::function<std::shared_ptr<Image>(const QString &)> cached)
            : pool(workerPool), directoryEpoch(epoch), mirrorAt(std::move(mirror)), draftAt(std::move(draft)),
              cachedImage(std::move(cached)) {
        }

        WorkerPool &pool;
        const quint64 &directoryEpoch;
        std::function<DocumentInput::MirrorSnapshot(const QString &)> mirrorAt;
        std::function<DocumentInput::DraftSnapshot(const QString &)> draftAt;
        std::function<std::shared_ptr<Image>(const QString &)> cachedImage;
    };

    explicit FullPixelsCoordinator(Deps deps);
    ~FullPixelsCoordinator() override;

    // names the request; the caller queues the step that will start it
    DocumentInput::TaskTicket createFlight(const QString &path, QObject *receiver, PixelCompletion completion,
                                           DocumentInput::EntryRef requested);
    // dispatched by the FIFO with the context its lineage built
    void startFullPixels(quint64 ticket, const DocumentInput::OperationContext &context);
    bool pixelsBusy() const;

    // the model's report that the draft state changed for a path
    void noteDraftChanged(const QString &path);
    quint64 draftRevisionAt(const QString &path) const;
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
        DocumentInput::InputVersion input;
    };

    void submitFullPixels(quint64 ticket);
    void queueFullPixelsResult(quint64 ticket, PixelResult result);
    void finishFullPixels(quint64 ticket, PixelResult result);
    bool fullPixelsStillCurrent(const FullPixelsFlight &flight) const;
    void retireFullPixels(quint64 ticket);

    const Deps m_deps;
    QHash<quint64, FullPixelsFlight> m_flights;
    quint64 m_nextTicket = 0;
    QHash<QString, quint64> m_draftRevisions;
    quint64 m_nextDraftRevision = 0;
};
