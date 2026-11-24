#include "editjob.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <utility>
#include "utils/imagefactory.h"

EditJob::EditJob(quint64 ticket, QString path, bool firstEdit, std::shared_ptr<ImageStatic> source,
                 QDateTime sourceStamp, const LoadPolicy &policy, Transform transform)
    : m_ticket(ticket), m_path(std::move(path)), m_firstEdit(firstEdit), m_source(std::move(source)),
      m_sourceStamp(std::move(sourceStamp)), m_policy(policy), m_transform(std::move(transform)) {
}

QByteArray EditJob::sourceDigest(const QString &path) {
    if(!QFileInfo(path).isFile())
        return {};
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && hash.addData(&file) ? hash.result() : QByteArray();
}

void EditJob::run() {
    std::shared_ptr<ImageStatic> base = m_source;
    QByteArray digest;
    std::shared_ptr<const QImage> pixels;
    // the one exit: every path below reports, failure included, because this
    // report is what frees the file for its next queued edit
    const auto report = [&] {
        emit finished(m_ticket, m_path, base, digest, pixels);
    };
    if(m_firstEdit) {
        digest = sourceDigest(m_path);
        if(digest.isEmpty()) {
            base.reset();
            return report();
        }
        // A cached original arrives when the model saw its stamp match the
        // disk at the keystroke, but the digest above is taken later, here.
        // It is the bytes just digested only if the disk still carries that
        // stamp after the digest: a rewrite in between moves it, and the
        // cached frame is dropped for a decode of what the disk holds now -
        // a draft of the old pixels pinned to the new bytes would pass the
        // save's unchanged-source check and write over the rewrite. Without
        // a cached original the decode is bracketed by a second digest: a
        // file rewritten during it yields no draft rather than a draft
        // pinned to bytes it was not cut from.
        if(base && QFileInfo(m_path).lastModified() != m_sourceStamp)
            base.reset();
        if(!base) {
            auto decoded = ImageFactory::createImage(m_path, false, m_policy);
            base = decoded ? std::dynamic_pointer_cast<ImageStatic>(*decoded) : nullptr;
            if(!base || sourceDigest(m_path) != digest) {
                base.reset();
                digest.clear();
                return report();
            }
        }
    }
    if(!base)
        return report();
    const auto input = base->getImage();
    if(!input || input->isNull())
        return report();
    pixels = m_transform(input);
    if(pixels && pixels->isNull())
        pixels.reset();
    report();
}
