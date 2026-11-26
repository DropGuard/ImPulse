#include "fullpixelsjob.h"

#include <QCryptographicHash>
#include <utility>
#include "utils/imagefactory.h"

FullPixelsJob::FullPixelsJob(quint64 ticket, QString path, LoadPolicy policy)
    : FullPixelsJob(ticket, std::move(path), std::move(policy), {}, {}) {
}

FullPixelsJob::FullPixelsJob(quint64 ticket, QString path, LoadPolicy policy, QByteArray expectedDigest, Result held)
    : m_ticket(ticket), m_path(std::move(path)), m_policy(std::move(policy)),
      m_expectedDigest(std::move(expectedDigest)), m_held(std::move(held)) {
}

void FullPixelsJob::run() {
    Result result;
    result.path = m_path;
    const auto report = [&](State state) {
        result.state = state;
        if(state != State::Ready)
            result.pixels.reset();
        emit finished(m_ticket, std::move(result));
    };
    if(cancelRequested())
        return report(State::Cancelled);

    std::optional<DocumentInfo::Source> source;
    if(!m_expectedDigest.isEmpty()) {
        source = DocumentInfo::capture(m_path, m_policy);
        if(!source || QCryptographicHash::hash(source->bytes, QCryptographicHash::Sha256) != m_expectedDigest)
            return report(State::Cancelled);
        if(cancelRequested())
            return report(State::Cancelled);
        if(m_held.state == State::Ready && m_held.pixels && !m_held.pixels->isNull()) {
            result = std::move(m_held);
            result.path = m_path;
            return report(State::Ready);
        }
    }
    // A receipt-checked decode consumes exactly the bytes just hashed, rather
    // than reopening a path between verification and decode.
    auto decoded = source ? ImageFactory::createImage(std::move(*source), false, m_policy)
                          : ImageFactory::createImage(m_path, false, m_policy);
    if(cancelRequested())
        return report(State::Cancelled);
    if(!decoded)
        return report(State::Failed);

    result.type = (*decoded)->type();
    result.edited = (*decoded)->isEdited();
    if(result.type != DocumentType::VIDEO)
        result.pixels = (*decoded)->getImage();
    decoded.reset();

    if(cancelRequested())
        return report(State::Cancelled);
    report(result.type == DocumentType::VIDEO || (result.pixels && !result.pixels->isNull()) ? State::Ready
                                                                                             : State::Failed);
}
