#include "documentoperations.h"
#include "components/saveoutput.h"

#include "components/loadpolicycapture.h"
#include "components/workerpool/workerpool.h"
#include "editjob.h"
#include "directorymanager/directorymanager.h"
#include "settings.h"
#include "sourcecontainers/imagestatic.h"

#include <QFileInfo>
#include <QPointer>
#include <algorithm>
#include <utility>

import impulse.runtime;
import impulse.documents;

using DocumentInput::diskStampFor;

DocumentOperations::DocumentOperations(WorkerPool &pool, Deps deps)
    : m_pool(pool), m_deps(std::move(deps)), m_drafts(pool,
                                                      [this](const QString &path) {
                                                          return m_deps.mirrorAt(path).entry;
                                                      }),
      m_exports(pool, m_drafts),
      m_fullPixels(pool, m_drafts,
                   FullPixelsCoordinator::Deps{.mirrorAt = m_deps.mirrorAt, .cachedImage = m_deps.cachedImage}) {
    connect(&m_drafts, &DocumentDrafts::writeFailed, this, &DocumentOperations::draftWriteFailed);
}

DocumentOperations::~DocumentOperations() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    // No event loop is pumped here. Unstarted edits are discarded; submitted
    // edit/save jobs are joined before operation state is destroyed. Pixel and
    // export helpers join their own jobs; the host keeps refresh services alive.
    m_pool.drain(PoolOwner::Editor);
    m_pool.waitForOwner(PoolOwner::Editor);
    m_pool.waitForOwner(PoolOwner::Saver);
}

std::shared_ptr<ImageStatic> DocumentOperations::editedImageAt(const QString &path) const {
    return m_drafts.editedImageAt(path);
}

bool DocumentOperations::hasEdit(const QString &path) const {
    return m_drafts.hasEdit(path);
}

void DocumentOperations::undoEdit(const QString &path) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    const auto requested = m_deps.mirrorAt(path).entry;
    if(requested.entryId != 0)
        enqueue(path, {requested, UndoStep{}});
}

void DocumentOperations::applyUndo(const QString &path, EntryRef requested) {
    if(m_deps.mirrorAt(path).entry != requested)
        return;
    const auto id = m_drafts.editAt(path);
    if(id.isNull())
        return;
    switch(m_drafts.undo(id)) {
    case DocumentDrafts::UndoResult::Restored: emit imageUpdated(path); break;
    case DocumentDrafts::UndoResult::Original: discardEdit(path); break;
    case DocumentDrafts::UndoResult::HistoryLimit: emit undoLimitReached(path); break;
    }
}

void DocumentOperations::discardEdit(const QString &path) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    const auto id = m_drafts.editAt(path);
    if(id.isNull())
        return;
    m_drafts.finish(id);
    m_deps.evictCachedImage(path);
    emit imageUpdated(path);
}

QList<RecoverableEdit> DocumentOperations::recoverableEdits() const {
    return m_drafts.recoverableEdits();
}

void DocumentOperations::onListingOpened() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(m_drafts.detachUnbound())
        emit draftDetached();
}

void DocumentOperations::onFilesChanged(const ListingFileChanges &changes) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    const auto affected = [&changes](const QString &path) {
        return changes.hasAdditions || changes.contentChanged.contains(path) ||
               std::any_of(changes.displaced.cbegin(), changes.displaced.cend(), [&path](const auto &file) {
                   return file.oldPath == path;
               });
    };
    m_fullPixels.observeRunningFlights(affected);
    observeListingChanges(affected);
    bool detached = false;
    for(const auto &file : changes.displaced)
        detached = m_drafts.applyDisplacement(file.id, file.newPath) || detached;
    if(detached)
        emit draftDetached();
}

bool DocumentOperations::pixelsBusy() const {
    return m_fullPixels.pixelsBusy();
}

bool DocumentOperations::exportBusy() const {
    return m_exports.busy();
}

void DocumentOperations::exportTemporaryPng(std::shared_ptr<const QImage> pixels, const QString &directory, int quality,
                                            QObject *receiver, ExportCompletion completion) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    m_exports.exportTemporaryPng(std::move(pixels), directory, quality, receiver, std::move(completion));
}

void DocumentOperations::exportRecoveredEdit(const QUuid &id, const QString &destPath, QObject *receiver,
                                             std::function<void(bool)> completion) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    m_exports.exportRecoveredEdit(id, destPath, receiver, std::move(completion));
}

bool DocumentOperations::editImage(const QString &filePath, EditTransform transform) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    const auto requested = m_deps.mirrorAt(filePath).entry;
    if(requested.entryId == 0)
        return false;
    enqueue(filePath, {requested, EditKeystroke{std::move(transform)}});
    return true;
}

void DocumentOperations::afterEdits(const QString &filePath, std::function<void()> command) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    enqueue(filePath, {m_deps.mirrorAt(filePath).entry, Continuation{std::move(command)}});
}

bool DocumentOperations::editPending(const QString &filePath) const {
    const auto pipeline = m_pipelines.value(filePath);
    return pipeline && (pipeline->hasActiveStep() || !pipeline->queued.empty() || !pipeline->reentrant.empty());
}

bool DocumentOperations::editBusy() const {
    return m_deliveries != 0 || !m_pipelines.isEmpty();
}

bool DocumentOperations::savePending(const QString &filePath) const {
    const auto pipeline = m_pipelines.value(filePath);
    return pipeline && std::holds_alternative<SaveFlight>(pipeline->active);
}

bool DocumentOperations::saveBusy() const {
    return std::any_of(m_pipelines.cbegin(), m_pipelines.cend(), [](const auto &pipeline) {
        return std::holds_alternative<SaveFlight>(pipeline->active);
    });
}

void DocumentOperations::saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    enqueue(filePath, {m_deps.mirrorAt(filePath).entry, SaveStep{destPath, std::move(completion)}});
}

bool DocumentOperations::requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    // Row-bound like editImage and saveFile: while the named open's row has
    // not landed there is no identity to name, and the FIFO would carry id 0
    // through guards that only ever see two equal bogus references.
    const auto requested = m_deps.mirrorAt(path).entry;
    if(requested.entryId == 0 || !receiver || !completion)
        return false;
    const auto ticket = m_fullPixels.createFlight(path, receiver, std::move(completion), requested);
    enqueue(path, {requested, FullPixelsStep{ticket}});
    return true;
}

bool DocumentOperations::deferSaveRefresh(const QString &path) {
    // While writing, collect watcher and F5 requests for the save report.
    // Once loading starts the model decides which row owns redisplay.
    bool deferred = false;
    for(auto it = m_pipelines.cbegin(); it != m_pipelines.cend(); ++it) {
        auto *flight = std::get_if<SaveFlight>(&it.value()->active);
        if(!flight || (it.key() != path && flight->destination != path))
            continue;
        if(auto *writing = std::get_if<SaveWriting>(&flight->phase)) {
            writing->changedPaths.insert(path);
            deferred = true;
        }
    }
    return deferred;
}

void DocumentOperations::observeListingChanges(const std::function<bool(const QString &)> &affected) {
    for(auto pipeline = m_pipelines.cbegin(); pipeline != m_pipelines.cend(); ++pipeline) {
        // The next save supplies its own output. Its watcher publication can
        // precede the receipt and must not retire the preceding saved source.
        if(std::holds_alternative<SaveFlight>(pipeline.value()->active))
            continue;
        auto &source = pipeline.value()->source;
        if(source.state() != DocumentInput::BindingState::Uncaptured && affected(pipeline.key()))
            source.observe(m_deps.mirrorAt(pipeline.key()), diskStampFor(pipeline.key()));
    }
}

void DocumentOperations::enqueue(const QString &path, OperationStep step) {
    auto pipeline = m_pipelines.value(path);
    // Completion delivery stays busy, but a new call after the FIFO emptied
    // is a new operation, not a queued beneficiary of the previous save.
    if(!pipeline || (!pipeline->dispatching && pipeline->deliveries != 0 && pipeline->queued.empty() &&
                     pipeline->reentrant.empty() && !pipeline->hasActiveStep())) {
        pipeline = std::make_shared<Pipeline>(step.requested, path);
        m_pipelines.insert(path, pipeline);
    }
    if(pipeline->inContinuation)
        pipeline->reentrant.push_back(std::move(step));
    else
        pipeline->queued.push_back(std::move(step));
    dispatch(path);
}

void DocumentOperations::dispatch(const QString &path) {
    const auto pipeline = m_pipelines.value(path);
    if(!pipeline || pipeline->dispatching)
        return;
    pipeline->dispatching = true;
    QPointer<DocumentOperations> self(this);
    while(!pipeline->queued.empty() && !pipeline->hasActiveStep()) {
        auto step = std::move(pipeline->queued.front());
        pipeline->queued.pop_front();
        if(auto *edit = std::get_if<EditKeystroke>(&step.action)) {
            if(!startEdit(path, std::move(*edit), *pipeline, step.requested))
                rejectEdit(path, *pipeline);
        } else if(std::holds_alternative<UndoStep>(step.action)) {
            applyUndo(path, step.requested);
        } else if(auto *continuation = std::get_if<Continuation>(&step.action)) {
            pipeline->inContinuation = true;
            if(continuation->command)
                continuation->command();
            pipeline->inContinuation = false;
            // Calls made by a continuation belong at that point in the FIFO,
            // not after the commands that were already behind it.
            while(!pipeline->reentrant.empty()) {
                pipeline->queued.push_front(std::move(pipeline->reentrant.back()));
                pipeline->reentrant.pop_back();
            }
        } else if(auto *save = std::get_if<SaveStep>(&step.action)) {
            startSave(path, save->destination, std::move(save->completion), *pipeline, step.requested);
        } else {
            m_fullPixels.startFullPixels(std::get<FullPixelsStep>(step.action).ticket.value, pipeline->source);
        }
        if(!self)
            return;
    }
    pipeline->dispatching = false;
    retirePipeline(path, pipeline);
}

void DocumentOperations::retirePipeline(const QString &path, const std::shared_ptr<Pipeline> &pipeline) {
    if(!pipeline->dispatching && pipeline->deliveries == 0 && pipeline->queued.empty() && pipeline->reentrant.empty() &&
       !pipeline->hasActiveStep() && m_pipelines.value(path) == pipeline)
        m_pipelines.remove(path);
}

std::optional<DocumentInput::InputVersion> DocumentOperations::boundInput(const QString &path, SourceBinding &source,
                                                                          EntryRef requested) const {
    const auto mirror = m_deps.mirrorAt(path);
    if(source.state() != DocumentInput::BindingState::Uncaptured)
        source.observe(mirror, diskStampFor(path));
    if(!source.recognizes(requested) || source.entry() != mirror.entry)
        return std::nullopt;
    return DocumentInput::InputVersion{mirror.entry, path, mirror.contentRevision, diskStampFor(path)};
}

void DocumentOperations::rejectEdit(const QString &path, Pipeline &pipeline) {
    // A queued undo targets the failed transform, never an earlier edit.
    // Independent commands (including saves and pixel reads) still get their turn.
    std::erase_if(pipeline.queued, [](const OperationStep &step) {
        return std::holds_alternative<EditKeystroke>(step.action) || std::holds_alternative<UndoStep>(step.action);
    });
    emit editFailed(path);
}

// Hands one keystroke to the pool. What it applies to: the draft when one
// exists, else the full-resolution original when the cache holds one decoded
// from the bytes the listing describes (a tier-1 frame is not the image), else
// nothing - and the job decodes the original itself, off this thread.
bool DocumentOperations::startEdit(const QString &path, EditKeystroke edit, Pipeline &pipeline, EntryRef requested) {
    const auto input = boundInput(path, pipeline.source, requested);
    if(!input)
        return false;
    std::shared_ptr<ImageStatic> source = m_drafts.editedImageAt(path);
    const bool firstEdit = !source;
    QDateTime sourceStamp;
    if(firstEdit) {
        auto cached = std::dynamic_pointer_cast<ImageStatic>(m_deps.cachedImage(path));
        if(cached && !cached->isScaledResult() && cached->lastModified() == input->stamp.modified) {
            sourceStamp = cached->lastModified();
            source = std::move(cached);
        }
    }
    EditFlight flight{{++m_nextTicket}, *input, firstEdit};
    auto job = std::make_unique<EditJob>(flight.ticket.value, path, firstEdit, std::move(source), sourceStamp,
                                         captureLoadPolicy(), std::move(edit.transform));
    connect(job.get(), &EditJob::finished, this, &DocumentOperations::onEditFinished, Qt::QueuedConnection);
    pipeline.active = std::move(flight);
    m_pool.submit(PoolOwner::Editor, 2, std::move(job));
    return true;
}

void DocumentOperations::startSave(const QString &path, const QString &destination, SaveCompletion completion,
                                   Pipeline &pipeline, EntryRef requested) {
    const auto input = boundInput(path, pipeline.source, requested);
    if(!input) {
        if(completion)
            completion(SaveResult::Failed);
        return;
    }
    const QUuid id = m_drafts.editAt(path);
    SaveJob::Request request;
    request.sourcePath = path;
    request.destination = destination;
    request.jpegQuality = settings->JPEGSaveQuality();
    request.replacingSource = QFileInfo(path) == QFileInfo(destination);
    if(!id.isNull()) {
        const auto draft = m_drafts.find(id);
        if(!draft) {
            if(completion)
                completion(SaveResult::Failed);
            return;
        }
        request.edited = true;
        request.pixels = draft->image->getImage();
        request.sourceDigest = draft->sourceDigest;
    } else {
        const auto cached = m_deps.cachedImage(path);
        if(cached && cached->type() == DocumentType::ANIMATED) {
            request.copyFile = true;
        } else if(const auto image = std::dynamic_pointer_cast<ImageStatic>(cached)) {
            request.pixels = image->getImage();
        } else {
            if(completion)
                completion(SaveResult::Failed);
            return;
        }
    }
    SaveFlight flight{{++m_nextTicket},        *input,
                      request.replacingSource, destination,
                      std::move(completion),   SaveWriting{id, request.pixels, {}}};
    auto job = std::make_unique<SaveJob>(std::move(request));
    connect(
        job.get(), &SaveJob::finished, this,
        [this, path, ticket = flight.ticket.value, result = job->result()]() mutable {
            auto completed = result.get();
            onSaveFinished(ticket, path, completed.result, std::move(completed.receipt));
        },
        Qt::QueuedConnection);
    pipeline.active = std::move(flight);
    m_pool.submit(PoolOwner::Saver, 2, std::move(job));
    emit saveStateChanged();
}

DocumentOperations::SaveFlight *DocumentOperations::saveFor(const QString &path, quint64 ticket) {
    const auto pipeline = m_pipelines.value(path);
    auto *flight = pipeline ? std::get_if<SaveFlight>(&pipeline->active) : nullptr;
    return flight && flight->ticket.value == ticket ? flight : nullptr;
}

void DocumentOperations::onSaveFinished(quint64 ticket, const QString &path, SaveResult result,
                                        SaveJob::Receipt receipt) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    SaveFlight *flight = saveFor(path, ticket);
    auto *writing = flight ? std::get_if<SaveWriting>(&flight->phase) : nullptr;
    if(!writing)
        return;
    if(result == SaveResult::Saved) {
        if(const auto draft = m_drafts.find(writing->draftId); draft && draft->image->getImage() == writing->pixels)
            m_drafts.finish(writing->draftId);
        writing->changedPaths.insert(flight->destination);
        // A first edit may have decoded its own original without caching it.
        // Later saves must wait for that original too, not fail on a cache gap.
        if(!writing->draftId.isNull() || m_deps.mirrorAt(path).entry.entryId == 0)
            writing->changedPaths.insert(path);
    }
    // The watch may see our commit before this report. It defers those paths
    // rather than synchronously decoding them or announcing our own save as a
    // divergence. Redisplay is full quality, but never on this thread.
    SaveRefreshing refresh{result, std::move(receipt), {}};
    for(const auto &changed : std::as_const(writing->changedPaths)) {
        if(m_deps.mirrorAt(changed).entry.entryId != 0 && !m_drafts.hasEdit(changed))
            refresh.paths.insert(changed);
    }
    const auto refreshing = refresh.paths;
    const QString destination = flight->destination;
    flight->phase = std::move(refresh);
    QPointer<DocumentOperations> self(this);
    // Register every refresh before notifying listeners, so reentrant loads
    // see the model's ownership for all paths affected by this save.
    for(const auto &changed : refreshing) {
        m_deps.requestSaveRefresh(changed, [self, ticket, path, changed] {
            if(self)
                self->finishSaveRefresh(ticket, path, changed);
        });
    }
    for(const auto &changed : refreshing) {
        emit imageUpdated(changed);
        if(!self)
            return;
    }
    if(result == SaveResult::Saved && destination != path && !refreshing.contains(path))
        emit imageUpdated(path);
    if(!self)
        return;
    if(refreshing.isEmpty())
        completeSave(ticket, path);
}

void DocumentOperations::finishSaveRefresh(quint64 ticket, const QString &path, const QString &changed) {
    SaveFlight *flight = saveFor(path, ticket);
    auto *refresh = flight ? std::get_if<SaveRefreshing>(&flight->phase) : nullptr;
    if(refresh && refresh->paths.remove(changed) && refresh->paths.isEmpty())
        completeSave(ticket, path);
}

void DocumentOperations::completeSave(quint64 ticket, const QString &path) {
    const auto pipeline = m_pipelines.value(path);
    SaveFlight *found = saveFor(path, ticket);
    const auto *pending = found ? std::get_if<SaveRefreshing>(&found->phase) : nullptr;
    if(!pending || !pending->paths.isEmpty())
        return;
    SaveFlight flight = std::move(*found);
    pipeline->active = std::monostate{};
    const auto &refresh = std::get<SaveRefreshing>(flight.phase);
    const SaveResult result = refresh.result;
    ++pipeline->deliveries;
    ++m_deliveries;
    // The saved input and observed encoded source are a predecessor output,
    // consumed by this FIFO, not labels retrofitted onto anonymous commands.
    pipeline->source.advanceAfterSave(
        {flight.input, flight.destination, result, flight.replacingSource, refresh.receipt}, m_deps.mirrorAt(path),
        diskStampFor(path));
    QPointer<DocumentOperations> self(this);
    // Register all later work before callbacks may try to navigate. An empty
    // delivery alone is not a navigation lock (Save As may switch its view).
    dispatch(path);
    if(!self)
        return;
    emit saveStateChanged();
    if(!self)
        return;
    if(flight.completed) {
        flight.completed(result);
        if(!self)
            return;
    }
    --pipeline->deliveries;
    --m_deliveries;
    retirePipeline(path, pipeline);
}

void DocumentOperations::onEditFinished(quint64 ticket, const QString &path, const std::shared_ptr<ImageStatic> &base,
                                        const QByteArray &digest, const std::shared_ptr<const QImage> &pixels) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    const auto pipeline = m_pipelines.value(path);
    auto *found = pipeline ? std::get_if<EditFlight>(&pipeline->active) : nullptr;
    if(!found || found->ticket.value != ticket)
        return;
    EditFlight flight = std::move(*found);
    pipeline->active = std::monostate{};
    ++pipeline->deliveries;
    ++m_deliveries;
    // Landing emits imageUpdated. Reentrant calls join the registered FIFO,
    // but cannot dispatch before the edit's success/failure has been applied.
    pipeline->dispatching = true;
    QPointer<DocumentOperations> self(this);
    const bool landed =
        pixels && base && m_drafts.land(flight.input.entry, path, base, digest, pixels, flight.firstEdit);
    if(landed)
        emit imageUpdated(path);
    else
        rejectEdit(path, *pipeline);
    if(!self)
        return;
    pipeline->dispatching = false;
    dispatch(path);
    if(!self)
        return;
    --pipeline->deliveries;
    --m_deliveries;
    retirePipeline(path, pipeline);
}
