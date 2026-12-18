#include "documentexportqueue.h"
#include "documentdrafts.h"
#include "sourcecontainers/imagestatic.h"

#include <QMetaObject>
#include <QPointer>
#include <utility>

DocumentExportQueue::DocumentExportQueue(WorkerPool &pool, DocumentDrafts &drafts) : m_pool(pool), m_drafts(drafts) {
    qRegisterMetaType<ImageExportJob::Artifact>("ImageExportJob::Artifact");
}

DocumentExportQueue::~DocumentExportQueue() {
    m_pool.waitForOwner(PoolOwner::Export);
}

void DocumentExportQueue::submit(ImageExportJob::Request request, Completion completion) {
    auto job = std::make_unique<ImageExportJob>(std::move(request));
    ++m_inFlight;
    QObject::connect(
        job.get(), &ImageExportJob::finished, this,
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
    const auto draft = m_drafts.find(id);
    if(m_exportingDrafts.contains(id) || (draft && draft->entryId != 0)) {
        QMetaObject::invokeMethod(
            this,
            [report] {
                report(false);
            },
            Qt::QueuedConnection);
        return;
    }
    ImageExportJob::Request request;
    request.output = ImageExportJob::Output::NewPng;
    request.destination = destPath;
    request.recoveryPath = m_drafts.recoveryPath(id);
    if(draft)
        request.pixels = draft->image->getImage();
    const auto exportedPixels = request.pixels;
    m_exportingDrafts.insert(id);
    submit(std::move(request), [this, id, exportedPixels, report](ImageExportJob::Artifact artifact) {
        m_exportingDrafts.remove(id);
        // An old snapshot must not consume a later edit, or a recovered draft
        // which has since become a live document again.
        if(artifact)
            m_drafts.finishIfCurrent(id, exportedPixels);
        report(bool(artifact));
    });
}
