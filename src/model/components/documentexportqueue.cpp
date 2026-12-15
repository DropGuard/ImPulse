#include "documentexportqueue.h"

#include <QMetaObject>
#include <QPointer>
#include <utility>

DocumentExportQueue::DocumentExportQueue(WorkerPool &pool, QObject *context, DraftLookup lookup, DraftRetire retire)
    : m_pool(pool), m_context(context), m_lookup(std::move(lookup)), m_retire(std::move(retire)) {
}

void DocumentExportQueue::submit(ImageExportJob::Request request, Completion completion) {
    auto job = std::make_unique<ImageExportJob>(std::move(request));
    ++m_inFlight;
    QObject::connect(
        job.get(), &ImageExportJob::finished, m_context,
        [this, completion = std::move(completion)](ImageExportJob::Artifact artifact) mutable {
            --m_inFlight;
            completion(std::move(artifact));
        },
        Qt::QueuedConnection);
    m_pool.submit(PoolOwner::Export, 2, std::move(job));
}

void DocumentExportQueue::exportTemporaryPng(std::shared_ptr<const QImage> pixels, const QString &directory,
                                             int quality, QObject *receiver, Completion completion) {
    ImageExportJob::Request request;
    request.pixels = std::move(pixels);
    request.destination = directory;
    request.pngQuality = quality;
    const QPointer<QObject> guard(receiver);
    submit(std::move(request), [guard, completion = std::move(completion)](ImageExportJob::Artifact artifact) {
        if(guard)
            completion(std::move(artifact));
    });
}

void DocumentExportQueue::exportRecoveredEdit(const QUuid &id, const QString &destPath, QObject *receiver,
                                              std::function<void(bool)> completion) {
    const QPointer<QObject> guard(receiver);
    const auto report = [guard, completion = std::move(completion)](bool saved) {
        if(guard)
            completion(saved);
    };
    const RecoveredDraft draft = m_lookup(id);
    if(m_exportingDrafts.contains(id) || (draft.present && draft.boundToLiveDocument)) {
        QMetaObject::invokeMethod(
            m_context,
            [report] {
                report(false);
            },
            Qt::QueuedConnection);
        return;
    }
    ImageExportJob::Request request;
    request.output = ImageExportJob::Output::NewPng;
    request.destination = destPath;
    request.recoveryPath = draft.recoveryPath;
    if(draft.present)
        request.pixels = draft.pixels;
    const auto exportedPixels = request.pixels;
    m_exportingDrafts.insert(id);
    submit(std::move(request), [this, id, exportedPixels, report](ImageExportJob::Artifact artifact) {
        m_exportingDrafts.remove(id);
        // An old snapshot must not consume a later edit, or a recovered draft
        // which has since become a live document again.
        if(artifact)
            m_retire(id, exportedPixels);
        report(bool(artifact));
    });
}
