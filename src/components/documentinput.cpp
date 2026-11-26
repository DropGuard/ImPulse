#include "documentinput.h"

#include <algorithm>
#include <utility>

namespace DocumentInput {

namespace {
bool isSourceSave(const SaveOutput &output, ExecutionPhase phase, EntryRef entry, const QString &path) {
    const auto &receipt = output.receipt;
    return phase == ExecutionPhase::Queued && entry.entryId != 0 && output.input.entry == entry &&
           output.input.path == path && output.result == SaveJob::Result::Saved && output.replacingSource &&
           receipt.path == output.destination && receipt.modified.isValid() && receipt.size >= 0 &&
           !receipt.digest.isEmpty();
}
} // namespace

bool mirrorMatchesStamp(const MirrorSnapshot &mirror, const DiskStamp &stamp) {
    return mirror.entry.entryId != 0 && stamp.isFile && stamp.modified.isValid() && stamp.size >= 0 &&
           mirror.size == stamp.size && mirror.modifiedMs == stamp.modified.toMSecsSinceEpoch();
}

SourceBinding::SourceBinding(EntryRef requested, QString path)
    : m_requested(requested), m_entry(requested), m_path(std::move(path)) {
}

BindingState SourceBinding::state() const {
    return m_state;
}

EntryRef SourceBinding::requestedEntry() const {
    return m_requested;
}

EntryRef SourceBinding::entry() const {
    return m_entry;
}

const QString &SourceBinding::path() const {
    return m_path;
}

const DiskStamp &SourceBinding::stamp() const {
    return m_stamp;
}

quint64 SourceBinding::contentRevision() const {
    return m_contentRevision;
}

const std::optional<SaveJob::Receipt> &SourceBinding::receipt() const {
    return m_receipt;
}

quint64 SourceBinding::verificationGeneration() const {
    return m_verificationGeneration;
}

InputVersion SourceBinding::version(DraftSnapshot draft) const {
    return {m_entry, m_path, m_contentRevision, m_stamp, std::move(draft)};
}

bool SourceBinding::recognizes(EntryRef requested) const {
    return requested.entryId != 0 &&
           (requested == m_requested || requested == m_entry ||
            std::find(m_predecessors.cbegin(), m_predecessors.cend(), requested) != m_predecessors.cend());
}

bool SourceBinding::accepts(EntryRef requested) const {
    return m_state != BindingState::Retired && recognizes(requested);
}

std::optional<SourceBinding> SourceBinding::savedSuccessor(const SaveOutput &output, ExecutionPhase phase,
                                                           const MirrorSnapshot &mirror, const DiskStamp &disk) const {
    if(!isSourceSave(output, phase, m_entry, m_path))
        return std::nullopt;
    SourceBinding successor(m_entry, m_path);
    successor.m_requested = m_requested;
    successor.m_predecessors = m_predecessors;
    successor.m_verificationGeneration = m_verificationGeneration;
    successor.m_contentRevision = output.input.contentRevision;
    successor.acceptSave(output, phase, mirror, disk);
    return successor;
}

bool SourceBinding::capture(const MirrorSnapshot &mirror, const DiskStamp &disk) {
    if(m_state != BindingState::Uncaptured)
        return observe(mirror, disk);
    if(m_entry.entryId == 0 || mirror.entry != m_entry) {
        retire();
        return false;
    }
    m_stamp = disk;
    m_contentRevision = mirror.contentRevision;
    m_state = mirrorMatchesStamp(mirror, disk) ? BindingState::Bound : BindingState::CatchingUp;
    return true;
}

bool SourceBinding::acceptSave(const SaveOutput &output, ExecutionPhase phase, const MirrorSnapshot &mirror,
                               const DiskStamp &disk) {
    const auto &saved = output.receipt;
    if(m_state == BindingState::Retired || !isSourceSave(output, phase, m_entry, m_path))
        return false;
    m_receipt = saved;
    m_stamp = {true, saved.modified, saved.size};
    m_state = BindingState::AwaitingOwnSave;
    return observe(mirror, disk);
}

bool SourceBinding::observe(const MirrorSnapshot &mirror, const DiskStamp &disk) {
    if(m_state == BindingState::Retired)
        return false;
    if(mirror.entry.directoryEpoch != m_entry.directoryEpoch) {
        retire();
        return false;
    }
    if(m_state == BindingState::Uncaptured)
        return mirror.entry == m_entry;
    if(disk != m_stamp) {
        retire();
        return false;
    }
    if(m_state == BindingState::AwaitingOwnSave && mirrorMatchesStamp(mirror, m_stamp)) {
        if(mirror.entry != m_entry) {
            m_predecessors.push_back(m_entry);
            ++m_verificationGeneration;
        }
        m_entry = mirror.entry;
        m_contentRevision = mirror.contentRevision;
        m_state = BindingState::Bound;
        return true;
    }
    if(mirror.entry != m_entry || mirror.contentRevision < m_contentRevision) {
        retire();
        return false;
    }
    if(m_state == BindingState::CatchingUp || m_state == BindingState::AwaitingOwnSave) {
        m_contentRevision = mirror.contentRevision;
        if(mirrorMatchesStamp(mirror, m_stamp))
            m_state = BindingState::Bound;
        return true;
    }
    if(mirror.contentRevision != m_contentRevision) {
        retire();
        return false;
    }
    return true;
}

void SourceBinding::retire() {
    m_state = BindingState::Retired;
}

OperationContext::OperationContext(EntryRef requested, QString sourcePath)
    : origin(requested), path(std::move(sourcePath)), source(requested, path) {
}

void OperationContext::applySave(SaveOutput saved, const MirrorSnapshot &mirror, const DiskStamp &disk) {
    if(auto successor = source.savedSuccessor(saved, ExecutionPhase::Queued, mirror, disk))
        source = std::move(*successor);
    else if(source.state() != BindingState::Uncaptured)
        source.observe(mirror, disk);
    output = std::move(saved);
}

} // namespace DocumentInput
