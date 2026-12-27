#include "imageexportjob.h"
#include "utils/pngoutput.h"

#include <utility>

ImageExportJob::ImageExportJob(Request request) : m_request(std::move(request)) {
}

void ImageExportJob::run() {
    Artifact artifact;
    if(m_request.pixels && !m_request.pixels->isNull()) {
        if(m_request.output == Output::TemporaryPng)
            artifact = PngOutput::temporaryPng(*m_request.pixels, m_request.destination, m_request.pngQuality);
        else
            artifact = PngOutput::newPng(*m_request.pixels, m_request.destination);
    }
    emit finished(std::move(artifact));
}
