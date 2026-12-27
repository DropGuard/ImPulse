#include "editjob.h"

#include <utility>

import impulse.documents;
import impulse.images;

EditJob::EditJob(quint64 ticket, QString path, bool firstEdit, std::shared_ptr<ImageStatic> source,
                 const LoadPolicy &policy, Transform transform)
    : m_ticket(ticket), m_path(std::move(path)), m_firstEdit(firstEdit), m_source(std::move(source)), m_policy(policy),
      m_transform(std::move(transform)) {
}

std::shared_ptr<ImageStatic> EditJob::fullImage() const {
    if(m_source && !m_source->isScaledResult())
        return m_source;
    // A preview owns the same encoded input it showed. Only a model request
    // with no displayed or cached frame can start from a fresh path read.
    const auto decoded = m_source ? ImageFactory::createImage(m_source->previewSource(), false, m_policy)
                                  : ImageFactory::createImage(m_path, false, m_policy);
    auto image = decoded ? std::dynamic_pointer_cast<ImageStatic>(*decoded) : nullptr;
    if(!image || image->isScaledResult())
        return {};
    const auto expected = m_source ? m_source->sourceDigest() : DocumentInput::sourceDigest(m_path);
    if(image->sourceDigest() != expected)
        return {};
    return image;
}

void EditJob::run() {
    auto base = fullImage();
    std::shared_ptr<const QImage> pixels;
    if(base && !base->sourceDigest().isEmpty()) {
        // If an earlier undo or discard removed the draft, the displayed
        // copy still owns its original pixels. Never resurrect a discarded edit.
        const auto input = m_firstEdit ? base->getSourceImage() : base->getImage();
        if(input && !input->isNull())
            pixels = m_transform(input);
        if(pixels && pixels->isNull())
            pixels.reset();
    }
    // Failure must also release the file's queue.
    emit finished(m_ticket, m_path, std::move(base), std::move(pixels));
}
