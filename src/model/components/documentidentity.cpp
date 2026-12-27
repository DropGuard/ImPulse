module;
#include "documentidentity.h"
#include "utils/fileopresult.h"
#include <QCryptographicHash>
#include <QFileInfo>

module impulse.documents;
import impulse.files;

namespace DocumentInput {
QByteArray digestOf(const QByteArray &bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

QByteArray sourceDigest(const QString &path) {
    if(!QFileInfo(path).isFile())
        return {};
    FileOpResult result;
    const auto bytes = FileOperations::readShared(path, result);
    return bytes ? digestOf(*bytes) : QByteArray();
}

DiskStamp diskStampFor(const QString &path) {
    QFileInfo info(path);
    info.refresh();
    return {info.isFile(), info.lastModified(), info.isFile() ? info.size() : -1};
}

bool matchesDestination(const SaveReceipt &receipt, const QString &destination) {
    return receipt.path == destination && receipt.modified.isValid() && receipt.size >= 0;
}

bool mirrorMatchesStamp(const MirrorSnapshot &mirror, const DiskStamp &stamp) {
    return mirror.entry.entryId != 0 && stamp.isFile && stamp.modified.isValid() && stamp.size >= 0 &&
           mirror.metadata && mirror.metadata->size == stamp.size &&
           mirror.metadata->modifiedMs == stamp.modified.toMSecsSinceEpoch();
}
} // namespace DocumentInput
