#include "imageexportjob.h"
#include "utils/pngoutput.h"

#include <utility>

ImageExportJob::ImageExportJob(Request request) : m_request(std::move(request)) {
}

void ImageExportJob::run() {
    const QImage pixels = m_request.pixels ? *m_request.pixels : QImage(m_request.recoveryPath, "png");
    Artifact artifact;
    if(!pixels.isNull()) {
        if(m_request.output == Output::TemporaryPng)
            artifact = PngOutput::temporaryPng(pixels, m_request.destination, m_request.pngQuality);
        else
            artifact = PngOutput::newPng(pixels, m_request.destination);
    }
    emit finished(std::move(artifact));
}
