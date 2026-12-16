#include "threadcontracts.h"
#include "enginebridge.h"

#include <QDebug>
#include <QPointer>
#include <QtEndian>
#include <algorithm>
#include <cerrno>
#include <cstring>

#include "qimgv_engine.h"
#include "settings.h"
#include "utils/directorytrace.h"

namespace {
// Unknown metadata is one FFI sentinel; C++ rows carry an explicit flag and
// zero the unused fields so no consumer can confuse the sentinel with a size.
void setEntryMetadata(EngineBridge::EngineEntry &entry, quint64 size, qint64 mtimeMs, bool known) {
    entry.metadataKnown = known;
    entry.size = known ? size : 0;
    entry.mtimeMs = known ? mtimeMs : 0;
}

void traceNotice(bool trace, const QElapsedTimer &openTimer, const qimgv_event &event,
                 const qimgv_listing_times &times) {
    if(trace)
        qDebug() << "[bridge trace] notice" << event.kind << "session" << event.epoch << "revision" << event.revision;
    if(openTimer.isValid() && event.kind == QIMGV_EVENT_DIR_LISTED)
        qDebug() << "[dir-trace] engine session" << event.epoch << "rev" << event.revision << "scan-ms" << times.scan_ms
                 << "metadata-ms" << times.metadata_ms << "install-ms" << times.install_ms << "queue-ms"
                 << times.queue_ms << "open-to-event-ms" << openTimer.elapsed();
}
} // namespace

bool EngineBridge::installLogSink(LogSink sink) noexcept {
    return qimgv_engine_install_log_sink(sink) == 1;
}

QByteArray EngineBridge::extensionListFor(const QList<QByteArray> &formats) {
    // the '\n'-joined extension whitelist for the engine, sourced from the
    // deployed QImageReader plugins — the same list
    // Settings::supportedFormatsRegex() builds its pattern from. Empty means
    // "accept everything" (FFI contract: NULL).
    QStringList out;
    for(const auto &f : formats)
        out << QString::fromUtf8(f);
    return out.join('\n').toUtf8();
}

void EngineBridge::notifyCb(void *user) noexcept {
    try {
        // Runs on an engine thread. The queued call is the whole wake: drainEvents
        // drains until the engine is empty, so N callbacks cost N idempotent drains
        // and no event is ever lost. (The Linux tree used an eventfd and a
        // QSocketNotifier for this hop; the queued invoke is the same hop in Qt's
        // own vocabulary, which is why this file carries no platform branch.)
        //
        // LIFETIME, in one place: `user` is the bridge, and this callback may run
        // on any engine thread until qimgv_engine_free returns. That free lives in
        // ~EngineHandle, a by-value member, so it runs as part of the bridge's own
        // destruction — and it JOINS the loop thread (which joins the watcher)
        // before returning. After that join no engine thread can be inside this
        // function, and the queued metacalls already posted to the bridge were
        // cancelled with it. Holding the handle by value is what makes that
        // ordering true by construction: there is no path that destroys the
        // bridge without first stopping the threads that call back into it.
        auto *bridge = static_cast<EngineBridge *>(user);
        Q_ASSERT(bridge);
        QMetaObject::invokeMethod(
            bridge,
            [bridge] {
                bridge->drainEvents();
            },
            Qt::QueuedConnection);
    } catch(...) {
        qFatal("EngineBridge notification callback threw");
    }
}

EngineBridge::EngineBridge(QObject *parent, Metadata metadata) : QObject(parent) {
    const QByteArray exts = settings ? extensionListFor(settings->supportedFormats()) : QByteArray();
    const auto create = metadata == Metadata::OnDemand ? qimgv_engine_new_for_navigation : qimgv_engine_new;
    m_engine.adopt(create(&EngineBridge::notifyCb, this, exts.isEmpty() ? nullptr : exts.constData()));
    if(!m_engine) {
        const char *err = qimgv_last_error();
        qWarning() << "[EngineBridge] engine init failed:" << (err ? err : "unknown");
        return;
    }
    qDebug() << "[EngineBridge] ctor done";
}

EngineBridge::~EngineBridge() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
}

// The handle's destructor runs as the FIRST member teardown, and qimgv_engine_free
// joins the engine's loop thread (which in turn joins the watcher). The order is
// therefore: engine threads joined -> bridge value state destroyed -> queued
// metacalls already posted to `this` were cancelled by QObject's own destruction.
// Nothing can call back into a half-destroyed bridge.
// The engine's C type lives here and nowhere else in the tree — not in the
// header, not in a comment. This struct is what lets the handle be a pimpl
// without an erased pointer.
struct EngineHandle::Impl {
    qimgv_engine *engine = nullptr;
};

EngineHandle::EngineHandle() : m_d(std::make_unique<Impl>()) {
}

EngineHandle::~EngineHandle() {
    // The one free. qimgv_engine_free joins the loop thread, which joins the
    // watcher, so when this returns no engine thread can be inside notifyCb.
    if(m_d->engine)
        qimgv_engine_free(m_d->engine);
}

void EngineHandle::adopt(void *created) {
    // called once, from the constructor, while m_d->engine is still null: the
    // engine is born here and never re-adopted over a live one (the destructor
    // is the only thing that frees it, and it joins the engine's threads first)
    Q_ASSERT(!m_d->engine);
    m_d->engine = static_cast<qimgv_engine *>(created);
}

EngineHandle::operator bool() const {
    return m_d->engine != nullptr;
}

bool EngineBridge::openDir(const QString &path, int sortMode, bool showHidden, const QString &named) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(!m_engine)
        return false;
    setShowHidden(showHidden);
    // sort rides with the open (atomic in the engine) — a separate setSort
    // would emit a stale resort event for the previous directory's state.
    // The engine now takes one target and resolves it itself (engine.rs
    // resolve()): a file opens its parent with itself named, which is
    // exactly `path`/`named` collapsed into one — `named`, when present, is
    // always a member of `path` here, so the resolved directory is `path`
    // either way.
    const QString target = named.isEmpty() ? path : named;
    const QByteArray utf8 = target.toUtf8();
    qDebug() << "[EngineBridge] openDir" << path;
    uint64_t epoch = 0;
    const auto timer = DirectoryTrace::timer();
    const int rc = qimgv_engine_open(m_engine.m_d->engine, utf8.constData(), sortMode, &epoch);
    if(rc == QIMGV_OK) {
        m_openTimer = timer;
        m_sessionEpoch = epoch;
        m_requestedDir = path;
        if(timer.isValid())
            qDebug() << "[dir-trace] open session" << epoch << "named-file" << !named.isEmpty();
    }
    return rc == QIMGV_OK;
}

void EngineBridge::setSort(int sortMode) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(m_engine)
        qimgv_engine_set_sort(m_engine.m_d->engine, sortMode);
}

void EngineBridge::setShowHidden(bool show) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(m_engine)
        qimgv_engine_set_show_hidden(m_engine.m_d->engine, show ? 1 : 0);
}

const QString &EngineBridge::listedDirectory() const {
    return m_listedDir;
}

int EngineBridge::fileCount() const {
    if(!m_engine)
        return 0;
    const int n = qimgv_engine_file_count(m_engine.m_d->engine);
    return n < 0 ? 0 : n;
}

int EngineBridge::dirCount() const {
    if(!m_engine)
        return 0;
    const int n = qimgv_engine_dir_count(m_engine.m_d->engine);
    return n < 0 ? 0 : n;
}

bool EngineBridge::traceEnabled() {
    // Read once: the value is a debugging switch, and a getenv per event would
    // make the trace change the timing of the thing it is tracing.
    static const bool on = [] {
        const QString value = qEnvironmentVariable("QIMGV_ENGINE_TRACE");
        return !value.isEmpty() && value != QLatin1String("0");
    }();
    return on;
}

void EngineBridge::stopWatch() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(m_engine)
        qimgv_engine_stop_watch(m_engine.m_d->engine);
}

bool EngineBridge::exportListing(QByteArray &out, quint32 &fileCount, quint32 &dirCount, quint64 &revision) {
    if(!m_engine)
        return false;
    uint32_t needed = 0, fc = 0, dc = 0;
    uint64_t rev = 0;
    if(qimgv_engine_export_listing(m_engine.m_d->engine, nullptr, 0, &needed, &fc, &dc, &rev) == QIMGV_OK) {
        out.clear(); // empty listing
        fileCount = fc;
        dirCount = dc;
        revision = rev;
        return true;
    }
    // Probe-then-write is two lock passes, and the listing is not frozen between
    // them: a folder being written while it is read grows the arena, the write
    // pass finds its buffer short and reports TRUNCATED with a larger `needed`,
    // and treating that as a failure would throw away a good listing. Go round
    // again on the new size, bounded so a permanently racing caller cannot spin.
    for(int attempt = 0;; ++attempt) {
        out.resize(int(needed));
        const int rc = qimgv_engine_export_listing(m_engine.m_d->engine, reinterpret_cast<unsigned char *>(out.data()),
                                                   size_t(out.size()), &needed, &fc, &dc, &rev);
        if(rc == QIMGV_OK) {
            // A successful write fills `needed` bytes and no more, and `needed`
            // may be SMALLER than the buffer this loop grew to on a previous
            // round if the listing shrank in between. Parsing the longer buffer
            // would leave trailing zeros past the last record and the exactness
            // check would report a corrupt arena, so hand back what was written.
            out.resize(int(needed));
            break;
        }
        if(rc != QIMGV_ERR_TRUNCATED || needed <= size_t(out.size()) || attempt >= 16) {
            qWarning() << "[EngineBridge] export listing failed:" << qimgv_last_error();
            return false;
        }
    }
    fileCount = fc;
    dirCount = dc;
    // `rev` came back with the pass that actually wrote these bytes: an earlier
    // round's number would name a listing the caller does not hold
    revision = rev;
    return true;
}

// Decodes the arena written by DirectoryState::write_listing (model.rs).
// Little-endian: u32 file_count, u32 dir_count, u64 session, u64 revision,
// i32 applied_sort, u32 directory_len, directory bytes, then file_count +
// dir_count records of u64 id, u64 content_revision, u64 size, i64 mtime_ms,
// u32 has_metadata, u32 name_len, u32 path_len, name bytes, path bytes (no
// NUL) — files first.
// A record that does not fit is refused outright rather than yielding a
// short listing: a prefix that decoded cleanly is indistinguishable, at the
// call site, from a directory that genuinely has fewer entries.
//
// Returns false unless the arena held exactly file_count file records plus
// dir_count dir records and was consumed to the last byte. Both checks matter:
// the header counts are the only place where producer and consumer agree on how
// much data SHOULD be here, so a disagreeing count is drift, not an empty list.
bool EngineBridge::parseListing(const QByteArray &arena, Snapshot &out) {
    if(arena.size() < 32)
        return false;
    const auto *cursor = reinterpret_cast<const unsigned char *>(arena.constData());
    const auto *end = cursor + arena.size();
    auto read32 = [&cursor]() {
        const quint32 value = qFromLittleEndian<quint32>(cursor);
        cursor += 4;
        return value;
    };
    auto read64 = [&cursor]() {
        const quint64 value = qFromLittleEndian<quint64>(cursor);
        cursor += 8;
        return value;
    };
    auto readString = [&cursor](quint32 length) {
        const auto value = QString::fromUtf8(reinterpret_cast<const char *>(cursor), qsizetype(length));
        cursor += length;
        return value;
    };

    Snapshot snapshot;
    const quint32 files = read32();
    const quint32 dirs = read32();
    snapshot.session = read64();
    snapshot.revision = read64();
    const quint32 sort = read32();
    const quint32 dirLength = read32();
    if(sort > QIMGV_SORT_SIZE_DESC || dirLength > quint64(end - cursor))
        return false;
    snapshot.sort = int(sort);
    snapshot.directory = readString(dirLength);
    if(end - cursor < 8)
        return false;
    // what the open named (model.rs write_listing): u32 opened_as
    // (QIMGV_OPENED_DIR/FILE), u32 named_len, named bytes — empty for a
    // folder open
    const quint32 openedAs = read32();
    const quint32 namedLength = read32();
    if(openedAs > QIMGV_OPENED_FILE || namedLength > quint64(end - cursor))
        return false;
    // The two variants are closed (model.rs write_listing): a file open names
    // its file, a folder open names nothing. Either pairing broken is drifted
    // framing, not a listing with an odd extra field — accepting it would hand
    // the mirror a name it can neither attach nor ignore.
    if(openedAs == QIMGV_OPENED_FILE && namedLength == 0)
        return false;
    if(openedAs == QIMGV_OPENED_DIR && namedLength != 0)
        return false;
    snapshot.named = readString(namedLength);
    if(end - cursor < 12)
        return false;
    const quint32 siblingsKnown = read32();
    const quint32 prevLength = read32();
    const quint32 nextLength = read32();
    if(siblingsKnown > 1 || quint64(prevLength) + nextLength > quint64(end - cursor))
        return false;
    snapshot.siblingsKnown = siblingsKnown == 1;
    snapshot.prevDir = readString(prevLength);
    snapshot.nextDir = readString(nextLength);
    if(quint64(files) + dirs > quint64(end - cursor) / 44)
        return false;

    auto readRows = [&](quint32 count, bool isDir, std::vector<EngineEntry> &rows) {
        rows.reserve(count);
        for(quint32 row = 0; row < count; ++row) {
            if(end - cursor < 44)
                return false;
            EngineEntry entry;
            entry.id = read64();
            entry.contentRevision = read64();
            const quint64 size = read64();
            const qint64 mtimeMs = static_cast<qint64>(read64());
            const quint32 hasMetadata = read32();
            if(hasMetadata > 1)
                return false;
            setEntryMetadata(entry, size, mtimeMs, hasMetadata == 1);
            const quint32 nameLength = read32();
            const quint32 pathLength = read32();
            if(entry.id == 0 || quint64(nameLength) + pathLength > quint64(end - cursor))
                return false;
            entry.name = readString(nameLength);
            entry.path = readString(pathLength);
            entry.isDir = isDir;
            rows.push_back(std::move(entry));
        }
        return true;
    };
    if(!readRows(files, false, snapshot.files) || !readRows(dirs, true, snapshot.dirs) || cursor != end)
        return false;
    out = std::move(snapshot);
    return true;
}

bool EngineBridge::readSnapshot(Snapshot &out) {
    auto timer = DirectoryTrace::timer();
    QByteArray arena;
    quint32 files = 0, dirs = 0;
    quint64 revision = 0;
    const bool exported = exportListing(arena, files, dirs, revision);
    const qint64 exportMs = timer.isValid() ? timer.restart() : 0;
    const bool parsed = exported && parseListing(arena, out);
    if(timer.isValid())
        qDebug() << "[dir-trace] snapshot session" << (parsed ? out.session : m_sessionEpoch) << "rev" << revision
                 << "bytes" << arena.size() << "export-ms" << exportMs << "parse-ms" << timer.elapsed() << "ok"
                 << parsed;
    return parsed;
}

bool EngineBridge::entryAt(int index, bool dirs, EngineEntry &out) const {
    if(!m_engine || index < 0)
        return false;
    qimgv_entry_meta meta{};
    char name[512], path[4096];
    const int r =
        dirs ? qimgv_engine_dir_entry_at(m_engine.m_d->engine, index, &meta, name, sizeof(name), path, sizeof(path))
             : qimgv_engine_file_entry_at(m_engine.m_d->engine, index, &meta, name, sizeof(name), path, sizeof(path));
    if(r != QIMGV_OK)
        return false;
    out.name = QString::fromUtf8(name);
    out.path = QString::fromUtf8(path);
    setEntryMetadata(out, meta.size, meta.mtime_ms, meta.has_metadata != 0);
    out.isDir = meta.is_dir != 0;
    return true;
}

void EngineBridge::drainEvents() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(!m_engine)
        return;
    const auto session = m_sessionEpoch;
    const auto dir = m_requestedDir;
    bool changed = false;
    bool listed = false;
    int failure = QIMGV_OK;
    qimgv_event event{};
    qimgv_listing_times times{};
    for(;;) {
        const int result = qimgv_engine_take_notice(m_engine.m_d->engine, &event, &times);
        if(result != 1) {
            if(result != 0)
                qWarning() << "[EngineBridge] take_event refused:" << result;
            break;
        }
        if(event.epoch != session)
            continue;
        traceNotice(traceEnabled(), m_openTimer, event, times);
        if(event.kind == QIMGV_EVENT_OPEN_FAILED) {
            failure = event.code;
        } else {
            changed = true;
            listed |= event.kind == QIMGV_EVENT_DIR_LISTED;
        }
    }
    if(listed)
        m_listedDir = dir;
    const QPointer<EngineBridge> alive(this);
    if(listed) {
        emit listingMeasured(session, times.scan_ms, times.metadata_ms, times.install_ms, times.queue_ms);
        if(!alive || m_sessionEpoch != session)
            return;
    }
    if(changed)
        emit listingChanged();
    if(!alive || m_sessionEpoch != session)
        return;
    if(listed)
        emit dirListed(dir);
    if(alive && failure != QIMGV_OK && m_sessionEpoch == session)
        emit openFailed(dir, failure);
}

int EngineBridge::sortCode(SortingMode mode) {
    switch(mode) {
    case SORT_NAME: return QIMGV_SORT_NAME;
    case SORT_NAME_DESC: return QIMGV_SORT_NAME_DESC;
    case SORT_SIZE: return QIMGV_SORT_SIZE;
    case SORT_SIZE_DESC: return QIMGV_SORT_SIZE_DESC;
    case SORT_TIME: return QIMGV_SORT_TIME;
    case SORT_TIME_DESC: return QIMGV_SORT_TIME_DESC;
    }
    return QIMGV_SORT_NAME;
}

SortingMode EngineBridge::sortingMode(int code) {
    switch(code) {
    case QIMGV_SORT_NAME_DESC: return SORT_NAME_DESC;
    case QIMGV_SORT_SIZE: return SORT_SIZE;
    case QIMGV_SORT_SIZE_DESC: return SORT_SIZE_DESC;
    case QIMGV_SORT_TIME: return SORT_TIME;
    case QIMGV_SORT_TIME_DESC: return SORT_TIME_DESC;
    default: return SORT_NAME;
    }
}

QString EngineBridge::lastError() {
    const char *err = qimgv_last_error();
    return err ? QString::fromUtf8(err) : QString();
}

std::optional<EngineBridge::Probe> EngineBridge::probe(const QString &path) {
    qimgv_probe_result pr{};
    if(qimgv_engine_probe(path.toUtf8().constData(), &pr) != QIMGV_OK || pr.format == QIMGV_FMT_UNKNOWN)
        return std::nullopt;
    Probe out;
    switch(pr.format) {
    case QIMGV_FMT_JPEG: out.format = "jpg"; break;
    case QIMGV_FMT_PNG: out.format = "png"; break;
    case QIMGV_FMT_GIF: out.format = "gif"; break;
    case QIMGV_FMT_WEBP: out.format = "webp"; break;
    case QIMGV_FMT_AVIF: out.format = "avif"; break;
    case QIMGV_FMT_JXL: out.format = "jxl"; break;
    case QIMGV_FMT_BMP: out.format = "bmp"; break;
    case QIMGV_FMT_TIFF: out.format = "tiff"; break;
    default: break;
    }
    out.animated = pr.animated != 0;
    out.orientation = (pr.orientation >= 1 && pr.orientation <= 8) ? pr.orientation : 1;
    if(pr.width > 0 && pr.height > 0)
        out.size = QSize(pr.width, pr.height);
    return out;
}
