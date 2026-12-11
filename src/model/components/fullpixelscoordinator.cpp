#include "components/loadpolicycapture.h"
#include "fullpixelscoordinator.h"

#include "sourcecontainers/imagestatic.h"

#include <QMetaObject>
#include <utility>

using DocumentInput::diskStampFor;

FullPixelsCoordinator::FullPixelsCoordinator(Deps deps) : m_deps(std::move(deps)) {
    qRegisterMetaType<PixelResult>("FullPixelsJob::Result");
}

FullPixelsCoordinator::~FullPixelsCoordinator() {
    // everything submitted under this owner retires with the flights: the
    // unstarted come back from the drain and die, the running are waited out,
    // and no delivery outlives the object that would have judged it
    m_deps.pool.drain(PoolOwner::FullPixels);
    m_deps.pool.cancel(PoolOwner::FullPixels);
    m_deps.pool.waitForOwner(PoolOwner::FullPixels);
}

DocumentInput::TaskTicket FullPixelsCoordinator::createFlight(const QString &path, QObject *receiver,
                                                              PixelCompletion completion,
                                                              DocumentInput::EntryRef requested) {
    FullPixelsFlight flight;
    flight.ticket = {++m_nextTicket};
    flight.requested = requested;
    flight.path = path;
    flight.receiver = receiver;
    flight.completion = std::move(completion);
    const auto ticket = flight.ticket;
    m_flights.insert(ticket.value, std::move(flight));
    return ticket;
}

void FullPixelsCoordinator::startFullPixels(quint64 ticket, const DocumentInput::OperationContext &context) {
    auto it = m_flights.find(ticket);
    if(it == m_flights.end())
        return;
    if(!it->receiver) {
        retireFullPixels(ticket);
        return;
    }

    PixelResult result;
    result.path = it->path;
    if(it->requested.directoryEpoch != m_deps.directoryEpoch) {
        result.state = FullPixelsJob::State::Cancelled;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    if(it->requested.entryId == 0) {
        result.state = FullPixelsJob::State::Failed;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    // This is a value copy. No later edit/save in the FIFO can grant this
    // already-started request a different input or replacement authorization.
    it->source = context.source;
    if(!it->source.accepts(it->requested) || !it->source.capture(m_deps.mirrorAt(it->path), diskStampFor(it->path))) {
        result.state = FullPixelsJob::State::Cancelled;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    it->phase = DocumentInput::ExecutionPhase::Running;
    it->input = it->source.version(m_deps.draftAt(it->path));
    const auto &draft = it->input.draft;
    // The draft is the model's own answer for this row — its pixels do not
    // depend on what the disk holds now, and the delivery's freshness checks
    // (binding state, mirror row, the disk stamp the request captured) still
    // apply. A receipt-bound request's read is for the no-draft case below.
    if(!draft.id.isNull()) {
        result.type = draft.image ? draft.image->type() : DocumentType::NONE;
        result.edited = true;
        result.pixels = draft.pixels;
        result.state =
            result.pixels && !result.pixels->isNull() ? FullPixelsJob::State::Ready : FullPixelsJob::State::Failed;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }

    const auto &stamp = it->input.stamp;
    if(draft.id.isNull() && stamp.isFile) {
        const auto cached = std::dynamic_pointer_cast<ImageStatic>(m_deps.cachedImage(it->path));
        if(cached && cached->type() == DocumentType::STATIC && !cached->isScaledResult() &&
           cached->lastModified() == stamp.modified && cached->fileSize() == stamp.size) {
            result.type = cached->type();
            result.edited = cached->isEdited();
            result.pixels = cached->getImage();
            if(result.pixels && !result.pixels->isNull()) {
                result.state = FullPixelsJob::State::Ready;
                if(!it->source.receipt()) {
                    queueFullPixelsResult(ticket, std::move(result));
                    return;
                }
                submitFullPixels(ticket);
                return;
            }
        }
    }

    submitFullPixels(ticket);
}

void FullPixelsCoordinator::submitFullPixels(quint64 ticket) {
    const auto it = m_flights.constFind(ticket);
    if(it == m_flights.cend())
        return;
    const auto input = it->source.version(it->input.draft);
    // The receipt-bound request decodes what the disk holds: the binding's
    // stamp-and-row guards accepted the save's observation on the UI thread,
    // and the read itself is the same one any load takes.
    auto job = std::make_unique<FullPixelsJob>(ticket, input.path, captureLoadPolicy());
    connect(
        job.get(), &FullPixelsJob::finished, this,
        [this](quint64 completedTicket, PixelResult completed) {
            finishFullPixels(completedTicket, std::move(completed));
        },
        Qt::QueuedConnection);
    m_deps.pool.submit(PoolOwner::FullPixels, 2, std::move(job));
}

void FullPixelsCoordinator::queueFullPixelsResult(quint64 ticket, PixelResult result) {
    QMetaObject::invokeMethod(
        this,
        [this, ticket, result = std::move(result)]() mutable {
            finishFullPixels(ticket, std::move(result));
        },
        Qt::QueuedConnection);
}

bool FullPixelsCoordinator::fullPixelsStillCurrent(const FullPixelsFlight &flight) const {
    const auto mirror = m_deps.mirrorAt(flight.path);
    return flight.source.state() != DocumentInput::BindingState::Retired && mirror.entry.entryId != 0 &&
           mirror.entry == flight.source.entry() && mirror.contentRevision == flight.source.contentRevision() &&
           diskStampFor(flight.path) == flight.source.stamp() && m_deps.draftAt(flight.path) == flight.input.draft;
}

void FullPixelsCoordinator::finishFullPixels(quint64 ticket, PixelResult result) {
    auto it = m_flights.find(ticket);
    if(it == m_flights.end() || it->phase == DocumentInput::ExecutionPhase::Delivering ||
       it->phase == DocumentInput::ExecutionPhase::Finished)
        return;
    if(result.path != it->path) {
        result = PixelResult{};
        result.path = it->path;
        result.state = FullPixelsJob::State::Failed;
    }
    if(result.state != FullPixelsJob::State::Cancelled && it->phase == DocumentInput::ExecutionPhase::Running &&
       !fullPixelsStillCurrent(*it)) {
        result.state = FullPixelsJob::State::Cancelled;
        result.pixels.reset();
    }

    it->phase = DocumentInput::ExecutionPhase::Delivering;
    const QPointer<QObject> receiver = it->receiver;
    const PixelCompletion completion = it->completion;
    QPointer<FullPixelsCoordinator> self(this);
    if(receiver && completion)
        completion(std::move(result));
    if(self)
        self->retireFullPixels(ticket);
}

void FullPixelsCoordinator::retireFullPixels(quint64 ticket) {
    const auto it = m_flights.find(ticket);
    if(it == m_flights.end())
        return;
    const QString path = it->path;
    it->phase = DocumentInput::ExecutionPhase::Finished;
    m_flights.erase(it);
    const bool anotherForPath =
        std::any_of(m_flights.cbegin(), m_flights.cend(), [&path](const FullPixelsFlight &flight) {
            return flight.path == path;
        });
    if(!anotherForPath)
        m_draftRevisions.remove(path);
}

void FullPixelsCoordinator::noteDraftChanged(const QString &path) {
    if(std::any_of(m_flights.cbegin(), m_flights.cend(), [&path](const FullPixelsFlight &flight) {
           return flight.path == path;
       }))
        m_draftRevisions.insert(path, ++m_nextDraftRevision);
}

quint64 FullPixelsCoordinator::draftRevisionAt(const QString &path) const {
    return m_draftRevisions.value(path);
}

void FullPixelsCoordinator::observeRunningFlights(const std::function<bool(const QString &)> &affected) {
    for(auto &flight : m_flights) {
        if(flight.phase == DocumentInput::ExecutionPhase::Running && affected(flight.path))
            flight.source.observe(m_deps.mirrorAt(flight.path), diskStampFor(flight.path));
    }
}

bool FullPixelsCoordinator::pixelsBusy() const {
    return !m_flights.isEmpty();
}
