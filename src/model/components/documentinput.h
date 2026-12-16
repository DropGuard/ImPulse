#pragma once

#include <QDateTime>
#include <QImage>
#include <QString>
#include <QUuid>
#include <memory>
#include <optional>
#include "savejob.h"

class ImageStatic;

// UI-side document identity and its pure transitions. No reads, hashing, jobs or
// selection live here: callers supply observations and workers receive copies.
namespace DocumentInput {

struct TaskTicket {
    quint64 value = 0;
    bool operator==(const TaskTicket &other) const {
        return value == other.value;
    }
    bool operator!=(const TaskTicket &other) const {
        return !(*this == other);
    }
};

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

struct DraftSnapshot {
    quint64 revision = 0;
    QUuid id;
    std::shared_ptr<ImageStatic> image;
    std::shared_ptr<const QImage> pixels;
    bool operator==(const DraftSnapshot &other) const {
        return revision == other.revision && id == other.id && image == other.image && pixels == other.pixels;
    }
};

struct InputVersion {
    EntryRef entry;
    QString path;
    quint64 contentRevision = 0;
    DiskStamp stamp;
    DraftSnapshot draft;
};

// The receipt describes the observed encoded source, NOT every later draft's
// pixels and NOT an atomic filesystem commit. input identifies the saved draft.
struct SaveOutput {
    InputVersion input;
    QString destination;
    SaveJob::Result result = SaveJob::Result::Failed;
    bool replacingSource = false;
    SaveJob::Receipt receipt;
};

enum class ExecutionPhase {
    Queued,
    Running,
    Delivering,
    Finished
};
enum class BindingState {
    Uncaptured,
    Bound,
    CatchingUp,
    AwaitingOwnSave,
    Retired
};

bool mirrorMatchesStamp(const MirrorSnapshot &mirror, const DiskStamp &stamp);
// one stat of the disk as it stands now: the stamp a binding captures, and
// the one a delivery's freshness check re-takes
DiskStamp diskStampFor(const QString &path);

class SourceBinding {
  public:
    SourceBinding() = default;
    SourceBinding(EntryRef requested, QString path);

    BindingState state() const;
    EntryRef entry() const;
    const QString &path() const;
    const DiskStamp &stamp() const;
    quint64 contentRevision() const;
    const std::optional<SaveJob::Receipt> &receipt() const;
    InputVersion version(DraftSnapshot draft = {}) const;
    // Row lineage outlives one input version: a retired pixel snapshot does
    // not stop editing its still-live draft or reporting a save conflict.
    bool recognizes(EntryRef requested) const;
    bool accepts(EntryRef requested) const;
    // A new successful source save creates a new version, never revives this
    // one. Invalid outputs return no successor; an already-obsolete observed
    // receipt produces a retired successor so it cannot become a fresh read.
    std::optional<SourceBinding> savedSuccessor(const SaveOutput &output, ExecutionPhase phase,
                                                const MirrorSnapshot &mirror, const DiskStamp &disk) const;

    // Capture ordinary input once. A saved source retains its receipt/stamp;
    // capture then only checks the latest observation, never silently rebinds.
    bool capture(const MirrorSnapshot &mirror, const DiskStamp &disk);
    // Only a queued successor of this exact successful source save may call
    // this transition. Running/delivering requests can never gain authority.
    bool acceptSave(const SaveOutput &output, ExecutionPhase phase, const MirrorSnapshot &mirror,
                    const DiskStamp &disk);
    // Exact catch-up on the same row consumes own-save authority. The engine
    // keeps a row's ID across an in-place replace on both platforms, so a new
    // row is never this save: it, disk changes and later revisions are terminal.
    bool observe(const MirrorSnapshot &mirror, const DiskStamp &disk);
    void retire();

  private:
    EntryRef m_entry;
    QString m_path;
    BindingState m_state = BindingState::Uncaptured;
    quint64 m_contentRevision = 0;
    DiskStamp m_stamp;
    std::optional<SaveJob::Receipt> m_receipt;
};

// One short-lived per-file FIFO's lineage. The model owns it, including during
// completion delivery/reentry. Steps consume the preceding output explicitly;
// there is no process-global identity and no worker sees this mutable context.
struct OperationContext {
    OperationContext(EntryRef requested, QString sourcePath);
    EntryRef origin;
    QString path;
    SourceBinding source;
    std::optional<SaveOutput> output;

    void applySave(SaveOutput saved, const MirrorSnapshot &mirror, const DiskStamp &disk);
};

} // namespace DocumentInput
