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
    : m_pool(pool), m_deps(std::move(deps)), m_drafts([this](const QString &path) {
          return m_deps.mirrorAt(path).entry;
      }),
      m_exports(pool, m_drafts),
      m_fullPixels(pool, m_drafts,
                   FullPixelsCoordinator::Deps{.mirrorAt = m_deps.mirrorAt, .cachedImage = m_deps.cachedImage}) {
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

QList<DetachedEdit> DocumentOperations::detachedEdits() const {
    return m_drafts.detachedEdits();
}

bool DocumentOperations::discardDetachedEdit(const QUuid &id) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    return m_drafts.discardDetachedEdit(id);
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

void DocumentOperations::exportDetachedEdit(const QUuid &id, const QString &destPath, QObject *receiver,
                                            std::function<void(bool)> completion) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    m_exports.exportDetachedEdit(id, destPath, receiver, std::move(completion));
}

bool DocumentOperations::editImage(const QString &filePath, EditTransform transform) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    return enqueueEdit(filePath, std::move(transform), m_deps.cachedImage(filePath));
}

bool DocumentOperations::editImage(const QString &filePath, EditTransform transform, std::shared_ptr<Image> displayed) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    return displayed && displayed->filePath() == filePath &&
           enqueueEdit(filePath, std::move(transform), std::move(displayed));
}

bool DocumentOperations::enqueueEdit(const QString &path, EditTransform transform, std::shared_ptr<Image> original) {
    const auto requested = m_deps.mirrorAt(path).entry;
    auto still = std::dynamic_pointer_cast<ImageStatic>(original);
    if(requested.entryId == 0 || (original && !still))
        return false;
    enqueue(path, {requested, EditKeystroke{std::move(transform), std::move(still)}});
    return true;
}

void DocumentOperations::afterEdits(const QString &filePath, std::function<void()> command) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    enqueue(filePath, {m_deps.mirrorAt(filePath).entry, Continuation{std::move(command)}});
}

bool DocumentOperations::editPending(const QString &filePath) const {
    const auto pipeline = m_pipelines.value(filePath);
    return pipeline && pipeline->pending();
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
    enqueue(filePath,
            {m_deps.mirrorAt(filePath).entry, SaveStep{destPath, std::move(completion), m_deps.cachedImage(filePath)}});
}

void DocumentOperations::saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion,
                                  std::shared_ptr<Image> displayed) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(!displayed || displayed->filePath() != filePath) {
        if(completion)
            completion(SaveResult::Failed);
        return;
    }
    enqueue(filePath,
            {m_deps.mirrorAt(filePath).entry, SaveStep{destPath, std::move(completion), std::move(displayed)}});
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
    if(!pipeline || (!pipeline->dispatching && pipeline->deliveries != 0 && !pipeline->pending())) {
        pipeline = std::make_shared<Pipeline>(step.requested, path);
        m_pipelines.insert(path, pipeline);
    }
    const bool wasPending = pipeline->pending();
    if(pipeline->inContinuation)
        pipeline->reentrant.push_back(std::move(step));
    else
        pipeline->queued.push_back(std::move(step));
    dispatch(path, wasPending);
}

void DocumentOperations::dispatch(const QString &path, bool wasPending) {
    const auto pipeline = m_pipelines.value(path);
    if(!pipeline)
        return;
    if(pipeline->dispatching) {
        // This call returns to a callback before the outer dispatcher can
        // run the queued operation. Its caller can already try to navigate.
        if(!wasPending)
            emit editPendingChanged(path);
        return;
    }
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
            startSave(path, std::move(*save), *pipeline, step.requested);
        } else {
            m_fullPixels.startFullPixels(std::get<FullPixelsStep>(step.action).ticket.value, pipeline->source);
        }
        if(!self)
            return;
        // Nested enqueues publish the non-empty queue above. Pair that
        // notification even if the remaining steps all finish synchronously.
        if(!pipeline->queued.empty())
            wasPending = true;
    }
    pipeline->dispatching = false;
    retirePipeline(path, pipeline);
    if(wasPending != pipeline->pending())
        emit editPendingChanged(path);
}

void DocumentOperations::retirePipeline(const QString &path, const std::shared_ptr<Pipeline> &pipeline) {
    if(!pipeline->dispatching && pipeline->deliveries == 0 && !pipeline->pending() &&
       m_pipelines.value(path) == pipeline)
        m_pipelines.remove(path);
}

std::optional<DocumentInput::InputVersion> DocumentOperations::saveInput(const QString &path, SourceBinding &source,
                                                                         EntryRef requested) const {
    const auto mirror = m_deps.mirrorAt(path);
    const auto disk = diskStampFor(path);
    if(source.state() != DocumentInput::BindingState::Uncaptured)
        source.observe(mirror, disk);
    if(!source.recognizes(requested) || source.entry() != mirror.entry)
        return std::nullopt;
    return DocumentInput::InputVersion{mirror.entry, path, mirror.contentRevision, disk};
}

void DocumentOperations::rejectEdit(const QString &path, Pipeline &pipeline) {
    // A queued undo targets the failed transform, never an earlier edit.
    // A pending save still gets its callback, but cannot write stale pixels.
    // A continuation may insert a successful replacement edit before it.
    pipeline.editFailed = true;
    std::erase_if(pipeline.queued, [](const OperationStep &step) {
        return std::holds_alternative<EditKeystroke>(step.action) || std::holds_alternative<UndoStep>(step.action);
    });
    emit editFailed(path);
}

// Prefer earlier work in this FIFO. Otherwise edit exactly the frame that
// was displayed when the command arrived, even if the path has changed.
bool DocumentOperations::startEdit(const QString &path, EditKeystroke edit, Pipeline &pipeline, EntryRef requested) {
    if(!pipeline.source.recognizes(requested) || m_deps.mirrorAt(path).entry != requested)
        return false;
    std::shared_ptr<ImageStatic> source = m_drafts.editedImageAt(path);
    const bool firstEdit = !source;
    if(firstEdit) {
        source = pipeline.savedOriginal.value_or(std::move(edit.original));
        if(pipeline.savedOriginal && !source)
            return false;
    }
    EditFlight flight{{++m_nextTicket}, requested, firstEdit};
    auto job = std::make_unique<EditJob>(flight.ticket.value, path, firstEdit, std::move(source), captureLoadPolicy(),
                                         std::move(edit.transform));
    connect(job.get(), &EditJob::finished, this, &DocumentOperations::onEditFinished, Qt::QueuedConnection);
    pipeline.active = std::move(flight);
    m_pool.submit(PoolOwner::Editor, 2, std::move(job));
    return true;
}

void DocumentOperations::startSave(const QString &path, SaveStep save, Pipeline &pipeline, EntryRef requested) {
    const auto reject = [&save](SaveResult result) {
        if(save.completion)
            save.completion(result);
    };
    const auto input = saveInput(path, pipeline.source, requested);
    if(!input || pipeline.editFailed)
        return reject(SaveResult::Failed);
    const auto draft = m_drafts.snapshotAt(path);
    if(!draft.image && pipeline.savedOriginal && !*pipeline.savedOriginal)
        return reject(SaveResult::SourceChanged);
    auto source = std::move(save.original);
    if(draft.image)
        source = draft.image;
    else if(pipeline.savedOriginal)
        source = *pipeline.savedOriginal;

    SaveJob::Request request;
    request.sourcePath = path;
    request.destination = save.destination;
    request.jpegQuality = settings->JPEGSaveQuality();
    request.replacingSource = QFileInfo(path) == QFileInfo(save.destination);
    if(source && source->type() == DocumentType::ANIMATED) {
        request.copyFile = true;
    } else {
        const auto image = std::dynamic_pointer_cast<ImageStatic>(source);
        if(!image || image->isScaledResult() || image->sourceDigest().isEmpty())
            return reject(SaveResult::Failed);
        request.edited = !draft.id.isNull();
        request.pixels = request.edited ? draft.pixels : image->getSourceImage();
        request.sourceDigest = image->sourceDigest();
    }
    SaveFlight flight{{++m_nextTicket},           *input,
                      request.replacingSource,    std::move(save.destination),
                      std::move(save.completion), SaveWriting{draft.id, request.pixels, {}}};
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
        if(!writing->draftId.isNull())
            m_drafts.finishSaved(writing->draftId, writing->pixels);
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
    if(result == SaveResult::Saved && flight.replacingSource) {
        // A concurrent writer may have replaced our output before redisplay.
        // Let the view show it, but never apply already queued edits to it.
        auto saved = std::dynamic_pointer_cast<ImageStatic>(m_deps.cachedImage(path));
        if(saved && (saved->isScaledResult() || saved->sourceDigest() != refresh.receipt.committedDigest))
            saved.reset();
        pipeline->savedOriginal = std::move(saved);
    }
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
    dispatch(path, true);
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
                                        const std::shared_ptr<const QImage> &pixels) {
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
    const bool landed = pixels && base && m_drafts.land(flight.entry, path, base, pixels, flight.firstEdit);
    if(landed) {
        pipeline->editFailed = false;
        emit imageUpdated(path);
    } else {
        rejectEdit(path, *pipeline);
    }
    if(!self)
        return;
    pipeline->dispatching = false;
    dispatch(path, true);
    if(!self)
        return;
    --pipeline->deliveries;
    --m_deliveries;
    retirePipeline(path, pipeline);
}
