#include "savejob.h"

#include <QFile>
#include <utility>
#include "editdraftstore.h"
#include "editjob.h"
#include "utils/fileoperations.h"

SaveJob::SaveJob(quint64 ticket, Request request) : m_ticket(ticket), m_request(std::move(request)) {
}

void SaveJob::run() {
    // the one exit: every path reports, including a refused overwrite or a
    // source changed since the edit's pixels were cut from it
    const auto report = [&](Result result) {
        emit finished(m_ticket, result);
    };
    // An animation is its file: keep every frame, and keep QFile::copy's
    // refusal to overwrite an existing destination (including the source).
    if(m_request.copyFile)
        return report(QFile::copy(m_request.sourcePath, m_request.destination) ? Result::Saved : Result::Failed);
    if(!m_request.pixels || m_request.pixels->isNull())
        return report(Result::Failed);
    if(!m_request.edited)
        return report(FileOperations::saveWithBackup(*m_request.pixels, m_request.destination, m_request.jpegQuality)
                          ? Result::Saved
                          : Result::Failed);

    const auto sourceUnchanged = [&] {
        return EditJob::sourceDigest(m_request.sourcePath) == m_request.sourceDigest;
    };
    bool saved = false;
    if(m_request.replacingSource) {
        bool conflict = false;
        // Recheck after encoding, immediately before commit: an external
        // rewrite must not be overwritten by the draft's older pixels.
        saved = FileOperations::saveWithBackup(*m_request.pixels, m_request.destination, m_request.jpegQuality,
                                               m_request.sourcePath, [&] {
                                                   conflict = !sourceUnchanged();
                                                   return !conflict;
                                               });
        if(conflict)
            return report(Result::SourceChanged);
    } else if(sourceUnchanged()) {
        saved = FileOperations::saveWithBackup(*m_request.pixels, m_request.destination, m_request.jpegQuality,
                                               m_request.sourcePath);
    } else {
        // Detached pixels may only become a new PNG, never replace a file
        // or carry metadata from bytes they no longer describe.
        saved = EditDraftStore::exportNew(*m_request.pixels, m_request.destination);
        if(!saved)
            return report(Result::SourceChanged);
    }
    report(saved ? Result::Saved : Result::Failed);
}
