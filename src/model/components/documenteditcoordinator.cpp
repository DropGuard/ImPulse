#include "documenteditcoordinator.h"

#include "components/loadpolicycapture.h"
#include "components/workerpool/workerpool.h"
#include "editjob.h"
#include "settings.h"
#include "sourcecontainers/imagestatic.h"
#include "sourcecontainers/image.h"

#include <QFileInfo>
#include <QPointer>
#include <algorithm>
#include <utility>

using DocumentInput::diskStampFor;

DocumentEditCoordinator::DocumentEditCoordinator(WorkerPool &pool, DocumentDrafts &drafts, Deps deps)
    : m_pool(pool), m_drafts(drafts), m_deps(std::move(deps)) {
}

bool DocumentEditCoordinator::editImage(const QString &filePath, const EditTransform &transform) {
    const auto requested = m_deps.entryRefAt(filePath);
    if(requested.entryId == 0)
        return false;
    enqueueEditStep(filePath, {requested, EditKeystroke{transform}});
    return true;
}

void DocumentEditCoordinator::afterEdits(const QString &filePath, std::function<void()> command) {
    enqueueEditStep(filePath, {m_deps.entryRefAt(filePath), Continuation{std::move(command)}});
}

bool DocumentEditCoordinator::editPending(const QString &filePath) const {
    const auto pipeline = m_pipelines.value(filePath);
    return pipeline && (pipeline->hasActiveStep() || !pipeline->queued.empty() || !pipeline->reentrant.empty());
}

bool DocumentEditCoordinator::editBusy() const {
    return m_deliveries != 0 || !m_pipelines.isEmpty();
}

bool DocumentEditCoordinator::savePending(const QString &filePath) const {
    const auto pipeline = m_pipelines.value(filePath);
    return pipeline && std::holds_alternative<SaveFlight>(pipeline->active);
}

bool DocumentEditCoordinator::saveBusy() const {
    return std::any_of(m_pipelines.cbegin(), m_pipelines.cend(), [](const auto &pipeline) {
        return std::holds_alternative<SaveFlight>(pipeline->active);
    });
}

void DocumentEditCoordinator::saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion) {
    enqueueEditStep(filePath, {m_deps.entryRefAt(filePath), SaveStep{destPath, std::move(completion)}});
}

void DocumentEditCoordinator::requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion) {
    // Row-bound like editImage and saveFile: while the named open's row has
    // not landed there is no identity to name, and the FIFO would carry id 0
    // through guards that only ever see two equal bogus references.
    const auto requested = m_deps.entryRefAt(path);
    if(requested.entryId == 0)
        return;
    const auto ticket = m_deps.createFullPixelsFlight(path, receiver, std::move(completion), requested);
    enqueueEditStep(path, {requested, FullPixelsStep{ticket}});
}

bool DocumentEditCoordinator::saveRefreshPending(const QString &path) const {
    return std::any_of(m_pipelines.cbegin(), m_pipelines.cend(), [&path](const auto &pipeline) {
        const auto *flight = std::get_if<SaveFlight>(&pipeline->active);
        const auto *refresh = flight ? std::get_if<SaveRefreshing>(&flight->phase) : nullptr;
        return refresh && refresh->paths.contains(path);
    });
}

bool DocumentEditCoordinator::deferSaveRefresh(const QString &path) {
    for(auto it = m_pipelines.cbegin(); it != m_pipelines.cend(); ++it) {
        auto *flight = std::get_if<SaveFlight>(&it.value()->active);
        if(flight && (it.key() == path || flight->destination == path)) {
            if(auto *writing = std::get_if<SaveWriting>(&flight->phase))
                writing->changedPaths.insert(path);
            return true;
        }
    }
    return false;
}

void DocumentEditCoordinator::observeListingChanges(const std::function<bool(const QString &)> &affected) {
    for(auto pipeline = m_pipelines.cbegin(); pipeline != m_pipelines.cend(); ++pipeline) {
        // The next save supplies its own output. Its watcher publication can
        // precede the receipt and must not retire the preceding saved source.
        if(std::holds_alternative<SaveFlight>(pipeline.value()->active))
            continue;
        auto &source = pipeline.value()->context.source;
        if(source.state() != DocumentInput::BindingState::Uncaptured && affected(pipeline.key()))
            source.observe(m_deps.mirrorAt(pipeline.key()), diskStampFor(pipeline.key()));
    }
}

void DocumentEditCoordinator::enqueueEditStep(const QString &path, EditStep step) {
    auto pipeline = m_pipelines.value(path);
    // Completion delivery stays busy, but a new call after the FIFO emptied
    // is a new operation, not a queued beneficiary of the previous save.
    if(!pipeline || (!pipeline->dispatching && pipeline->deliveries != 0 && pipeline->queued.empty() &&
                     pipeline->reentrant.empty() && !pipeline->hasActiveStep())) {
        pipeline = std::make_shared<EditPipeline>(step.requested, path);
        m_pipelines.insert(path, pipeline);
    }
    if(pipeline->inContinuation)
        pipeline->reentrant.push_back(std::move(step));
    else
        pipeline->queued.push_back(std::move(step));
    dispatchEditSteps(path);
}

void DocumentEditCoordinator::dispatchEditSteps(const QString &path) {
    const auto pipeline = m_pipelines.value(path);
    if(!pipeline || pipeline->dispatching)
        return;
    pipeline->dispatching = true;
    QPointer<DocumentEditCoordinator> self(this);
    while(!pipeline->queued.empty() && !pipeline->hasActiveStep()) {
        auto step = std::move(pipeline->queued.front());
        pipeline->queued.pop_front();
        if(auto *edit = std::get_if<EditKeystroke>(&step.action)) {
            if(!startEdit(path, std::move(edit->transform), *pipeline, step.requested)) {
                pipeline->queued.erase(std::remove_if(pipeline->queued.begin(), pipeline->queued.end(),
                                                      [](const EditStep &queued) {
                                                          return std::holds_alternative<EditKeystroke>(queued.action);
                                                      }),
                                       pipeline->queued.end());
                emit editFailed(path);
            }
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
            m_deps.startFullPixels(std::get<FullPixelsStep>(step.action).ticket.value, pipeline->context);
        }
        if(!self)
            return;
    }
    pipeline->dispatching = false;
    retireEditPipeline(path, pipeline);
}

void DocumentEditCoordinator::retireEditPipeline(const QString &path, const std::shared_ptr<EditPipeline> &pipeline) {
    if(!pipeline->dispatching && pipeline->deliveries == 0 && pipeline->queued.empty() && pipeline->reentrant.empty() &&
       !pipeline->hasActiveStep() && m_pipelines.value(path) == pipeline)
        m_pipelines.remove(path);
}

std::optional<DocumentInput::InputVersion>
DocumentEditCoordinator::boundInput(const QString &path, OperationContext &context, EntryRef requested) const {
    const auto mirror = m_deps.mirrorAt(path);
    if(context.source.state() != DocumentInput::BindingState::Uncaptured)
        context.source.observe(mirror, diskStampFor(path));
    if(!context.source.recognizes(requested) || context.source.entry() != mirror.entry)
        return std::nullopt;
    return DocumentInput::InputVersion{mirror.entry, path, mirror.contentRevision, diskStampFor(path),
                                       m_drafts.snapshotAt(path)};
}

// Hands one keystroke to the pool. What it applies to: the draft when one
// exists, else the full-resolution original when the cache holds one decoded
// from the bytes the listing describes (a tier-1 frame is not the image), else
// nothing - and the job decodes the original itself, off this thread.
bool DocumentEditCoordinator::startEdit(const QString &path, EditTransform transform, EditPipeline &pipeline,
                                        EntryRef requested) {
    const auto input = boundInput(path, pipeline.context, requested);
    if(!input)
        return false;
    std::shared_ptr<ImageStatic> source = m_drafts.editedImageAt(path);
    const bool firstEdit = !source;
    QDateTime sourceStamp;
    if(firstEdit) {
        auto cached = std::dynamic_pointer_cast<ImageStatic>(m_deps.cachedImage(path));
        if(cached && !cached->isScaledResult() && cached->lastModified() == m_deps.listingLastModified(path)) {
            sourceStamp = cached->lastModified();
            source = std::move(cached);
        }
    }
    EditFlight flight{{++m_nextTicket}, *input, firstEdit};
    auto job = std::make_unique<EditJob>(flight.ticket.value, path, firstEdit, std::move(source), sourceStamp,
                                         captureLoadPolicy(), std::move(transform));
    connect(job.get(), &EditJob::finished, this, &DocumentEditCoordinator::onEditFinished);
    pipeline.active = std::move(flight);
    m_pool.submit(PoolOwner::Editor, 2, std::move(job));
    return true;
}

void DocumentEditCoordinator::startSave(const QString &path, const QString &destination, SaveCompletion completion,
                                        EditPipeline &pipeline, EntryRef requested) {
    const auto input = boundInput(path, pipeline.context, requested);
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
        const auto cached = m_deps.listingContains(path) ? m_deps.cachedImage(path) : nullptr;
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
    connect(job.get(), &SaveJob::finished, this,
            [this, path, ticket = flight.ticket.value, result = job->result()]() mutable {
                auto completed = result.get();
                onSaveFinished(ticket, path, completed.result, std::move(completed.receipt));
            });
    pipeline.active = std::move(flight);
    m_pool.submit(PoolOwner::Saver, 2, std::move(job));
    emit saveStateChanged();
}

DocumentEditCoordinator::SaveFlight *DocumentEditCoordinator::saveFor(const QString &path, quint64 ticket) {
    const auto pipeline = m_pipelines.value(path);
    auto *flight = pipeline ? std::get_if<SaveFlight>(&pipeline->active) : nullptr;
    return flight && flight->ticket.value == ticket ? flight : nullptr;
}

void DocumentEditCoordinator::onSaveFinished(quint64 ticket, const QString &path, SaveResult result,
                                             SaveJob::Receipt receipt) {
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
        if(!writing->draftId.isNull() || !m_deps.listingContains(path))
            writing->changedPaths.insert(path);
    }
    // The watch may see our commit before this report. It defers those paths
    // rather than synchronously decoding them or announcing our own save as a
    // divergence. Redisplay is full quality, but never on this thread.
    SaveRefreshing refresh{result, std::move(receipt), {}};
    for(const auto &changed : std::as_const(writing->changedPaths)) {
        if(m_deps.listingContains(changed) && !m_drafts.hasEdit(changed))
            refresh.paths.insert(changed);
    }
    const auto refreshing = refresh.paths;
    const QString destination = flight->destination;
    flight->phase = std::move(refresh);
    QPointer<DocumentEditCoordinator> self(this);
    for(const auto &changed : refreshing) {
        m_deps.clearForSaveRefresh(changed);
        reloadSaveImage(ticket, path, changed);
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

void DocumentEditCoordinator::reloadSaveImage(quint64 ticket, const QString &path, const QString &changed) {
    // The save owns redisplay now; a preceding F5 cannot publish over it.
    QPointer<DocumentEditCoordinator> weak(this);
    m_deps.reloadAfterSave(changed, [weak, ticket, path, changed](std::shared_ptr<Image> image) {
        if(!weak)
            return;
        auto *self = weak.data();
        SaveFlight *flight = self->saveFor(path, ticket);
        const auto *refresh = flight ? std::get_if<SaveRefreshing>(&flight->phase) : nullptr;
        if(!refresh || !refresh->paths.contains(changed))
            return;
        const bool published = self->m_deps.publishImage(image, changed, false);
        if(!weak)
            return;
        if(!published) {
            self->reloadSaveImage(ticket, path, changed);
            return;
        }
        self->finishSaveRefresh(ticket, path, changed);
    });
}

void DocumentEditCoordinator::finishSaveRefresh(quint64 ticket, const QString &path, const QString &changed) {
    SaveFlight *flight = saveFor(path, ticket);
    auto *refresh = flight ? std::get_if<SaveRefreshing>(&flight->phase) : nullptr;
    if(refresh && refresh->paths.remove(changed) && refresh->paths.isEmpty())
        completeSave(ticket, path);
}

void DocumentEditCoordinator::completeSave(quint64 ticket, const QString &path) {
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
    pipeline->context.applySave({flight.input, flight.destination, result, flight.replacingSource, refresh.receipt},
                                m_deps.mirrorAt(path), diskStampFor(path));
    QPointer<DocumentEditCoordinator> self(this);
    // Register all later work before callbacks may try to navigate. An empty
    // delivery alone is not a navigation lock (Save As may switch its view).
    dispatchEditSteps(path);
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
    retireEditPipeline(path, pipeline);
}

void DocumentEditCoordinator::onEditFinished(quint64 ticket, const QString &path,
                                             const std::shared_ptr<ImageStatic> &base, const QByteArray &digest,
                                             const std::shared_ptr<const QImage> &pixels) {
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
    QPointer<DocumentEditCoordinator> self(this);
    const bool landed = pixels && base && landEdit(flight, path, base, digest, pixels);
    if(!self)
        return;
    if(!landed) {
        // Later keystrokes targeted this failed result; commands (including
        // saves and full-pixels requests) still get their turn.
        pipeline->queued.erase(std::remove_if(pipeline->queued.begin(), pipeline->queued.end(),
                                              [](const EditStep &queued) {
                                                  return std::holds_alternative<EditKeystroke>(queued.action);
                                              }),
                               pipeline->queued.end());
        emit editFailed(path);
        if(!self)
            return;
    }
    pipeline->dispatching = false;
    dispatchEditSteps(path);
    if(!self)
        return;
    --pipeline->deliveries;
    --m_deliveries;
    retireEditPipeline(path, pipeline);
}

bool DocumentEditCoordinator::landEdit(const EditFlight &flight, const QString &path,
                                       const std::shared_ptr<ImageStatic> &base, const QByteArray &digest,
                                       const std::shared_ptr<const QImage> &pixels) {
    if(!m_drafts.land(flight.input.entry, path, base, digest, pixels, flight.firstEdit))
        return false;
    emit imageUpdated(path);
    return true;
}
