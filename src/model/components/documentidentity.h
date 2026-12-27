#pragma once
#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <optional>

namespace DocumentInput {
struct EntryRef {
    quint64 directoryEpoch = 0;
    quint64 entryId = 0;
    bool operator==(const EntryRef &other) const {
        return directoryEpoch == other.directoryEpoch && entryId == other.entryId;
    }
    bool operator!=(const EntryRef &other) const {
        return !(*this == other);
    }
};

struct DiskStamp {
    bool isFile = false;
    QDateTime modified;
    qint64 size = -1;
    bool operator==(const DiskStamp &other) const {
        return isFile == other.isFile && modified == other.modified && size == other.size;
    }
    bool operator!=(const DiskStamp &other) const {
        return !(*this == other);
    }
};

struct MirrorMetadata {
    qint64 modifiedMs = 0;
    qint64 size = 0;
};

struct MirrorSnapshot {
    EntryRef entry;
    quint64 contentRevision = 0;
    // Absent when the listing deferred file attributes.
    std::optional<MirrorMetadata> metadata;
};

struct InputVersion {
    EntryRef entry;
    QString path;
    quint64 contentRevision = 0;
    DiskStamp stamp;
};

// Ordinary pixel reads use the observed post-save stamp. Queued edits and
// overwrites additionally require the exact bytes produced by our encoder.
struct SaveReceipt {
    QString path;
    QDateTime modified;
    qint64 size = -1;
    QByteArray committedDigest = {};
};
} // namespace DocumentInput
