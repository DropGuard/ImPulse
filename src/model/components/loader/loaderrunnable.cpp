#include "loaderrunnable.h"

#include <QLoggingCategory>
Q_LOGGING_CATEGORY(lcLoaderPerf, "qimgv.perf.loader", QtInfoMsg)

#include <QElapsedTimer>
#include <utility>

LoaderRunnable::LoaderRunnable(QString _path, bool _scaled, const LoadPolicy &_policy, quint64 _generation)
    : m_path(_path), m_scaled(_scaled), m_policy(_policy), m_generation(_generation) {
}

void LoaderRunnable::run() {
    // The mark is evaluated by the pool at the pop: a job marked while queued
    // never reaches run() at all, and past the pop a decode runs to completion —
    // there is no entry checkpoint here to re-check a mark that landed mid-pop.
    // Reporting a *failure* for a file the user already left would turn "no
    // longer wanted" into "this file is broken" on screen; failures are only
    // ever real decode failures.
    QElapsedTimer t;
    t.start();
    auto image = ImageFactory::createImage(m_path, m_scaled, m_policy);
    // the metadata rides with the pixels: an Exiv2 open and parse of the file
    // is disk work like the decode, and read lazily it ran on the UI thread
    // the first time the info overlay asked (every image shown). The future
    // publishes the pixels and metadata before the UI thread reads them.
    if(image && (*image)->type() != DocumentType::VIDEO)
        (*image)->getExifTags();
    // the RESULT decides the tier: only formats with native scaled decode
    // (JPEG) produce a tier-1 image; everything else decodes full here
    bool resultScaled = m_scaled && image.has_value() && (*image)->isScaledResult();
    qCDebug(lcLoaderPerf) << "L:" << t.elapsed() << "ms" << (resultScaled ? "[scaled]" : "[full]");
    m_result.set_value({std::move(image), resultScaled});
    emit finished();
}
