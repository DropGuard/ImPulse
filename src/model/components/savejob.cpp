#include "savejob.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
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
        Receipt receipt;
        if(result == Result::Saved && m_request.replacingSource) {
            // An observed post-save stamp: the only fact the saver adds is
            // that its own output was on disk at this stat. A consumer trusts
            // it like every other read — stamps and rows decide, not bytes.
            const QFileInfo after(m_request.destination);
            if(after.isFile()) {
                receipt.path = m_request.destination;
                receipt.modified = after.lastModified();
                receipt.size = after.size();
            }
        }
        emit finished(m_ticket, result, std::move(receipt));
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

    // Hash and metadata must describe the same captured input, not two
    // independent opens around encoding. No source handle spans preparation.
    FileOpResult readResult;
    const auto source = FileOperations::readShared(m_request.sourcePath, readResult);
    const bool sourceMatches =
        source && QCryptographicHash::hash(*source, QCryptographicHash::Sha256) == m_request.sourceDigest;
    const auto sourceUnchanged = [&] {
        return EditJob::sourceDigest(m_request.sourcePath) == m_request.sourceDigest;
    };
    bool saved = false;
    if(m_request.replacingSource) {
        if(!sourceMatches)
            return report(Result::SourceChanged);
        bool conflict = false;
        // Recheck after encoding and metadata assembly, immediately before
        // commit: an external rewrite must not be overwritten by older pixels.
        saved = FileOperations::saveWithBackup(*m_request.pixels, m_request.destination, m_request.jpegQuality, *source,
                                               [&] {
                                                   conflict = !sourceUnchanged();
                                                   return !conflict;
                                               });
        if(conflict)
            return report(Result::SourceChanged);
    } else if(sourceMatches) {
        saved =
            FileOperations::saveWithBackup(*m_request.pixels, m_request.destination, m_request.jpegQuality, *source);
    } else {
        // Detached pixels may only become a new PNG, never replace a file
        // or carry metadata from bytes they no longer describe.
        saved = EditDraftStore::exportNew(*m_request.pixels, m_request.destination);
        if(!saved)
            return report(Result::SourceChanged);
    }
    report(saved ? Result::Saved : Result::Failed);
}
