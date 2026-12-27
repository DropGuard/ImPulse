#include "sourcecontainers/image.h"
#include "fullpixelsjob.h"

#include <utility>

import impulse.images;

FullPixelsJob::FullPixelsJob(quint64 ticket, QString path, LoadPolicy policy)
    : m_ticket(ticket), m_path(std::move(path)), m_policy(std::move(policy)) {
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

    auto decoded = ImageFactory::createImage(m_path, false, m_policy);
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
