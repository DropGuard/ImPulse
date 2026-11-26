#include "editjob.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <utility>
#include "sourcecontainers/documentinfo.h"
#include "utils/fileoperations.h"
#include "utils/imagefactory.h"

EditJob::EditJob(quint64 ticket, QString path, bool firstEdit, std::shared_ptr<ImageStatic> source,
                 QDateTime sourceStamp, const LoadPolicy &policy, Transform transform)
    : m_ticket(ticket), m_path(std::move(path)), m_firstEdit(firstEdit), m_source(std::move(source)),
      m_sourceStamp(std::move(sourceStamp)), m_policy(policy), m_transform(std::move(transform)) {
}

QByteArray EditJob::sourceDigest(const QString &path) {
    if(!QFileInfo(path).isFile())
        return {};
    FileOpResult result;
    const auto bytes = FileOperations::readShared(path, result);
    return bytes ? QCryptographicHash::hash(*bytes, QCryptographicHash::Sha256) : QByteArray();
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
        auto source = DocumentInfo::capture(m_path, m_policy);
        if(!source) {
            base.reset();
            return report();
        }
        digest = QCryptographicHash::hash(source->bytes, QCryptographicHash::Sha256);
        // Preserve the cached-original stamp gate. A fresh decode consumes
        // exactly the bytes hashed above, not a second read of the path.
        if(base && QFileInfo(m_path).lastModified() != m_sourceStamp)
            base.reset();
        if(!base) {
            auto decoded = ImageFactory::createImage(std::move(*source), false, m_policy);
            base = decoded ? std::dynamic_pointer_cast<ImageStatic>(*decoded) : nullptr;
            // Same-input decoding does not mean the source stayed unchanged:
            // retain the existing cancellation when it changes during decode.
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
