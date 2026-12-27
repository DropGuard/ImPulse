#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QSize>
#include <QString>

#include "viewmodes.h" // SortingMode

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// The engine handle, owned by value. Its destructor is the ONLY place
// the engine is freed, and dropping it is what makes the ordering
// guarantee explicit: free joins the engine's loop thread, the loop joins the
// watcher thread, and only then can EngineBridge's own destruction finish —
// so a notify callback posted from an engine thread cannot outlive the
// receiving QObject. Holding the handle by value means that ordering cannot
// be skipped by forgetting a line in a destructor, which is the shape this
// tree avoids everywhere else (commit() for table writes, WorkerPool for
// jobs).
//
// TRUE PIMPL here, for a specific reason: the engine's C type must not appear
// in a public header at all. It used to, through reset()/get() parameters, and
// R2 — which scans for the FFI vocabulary — then could not see the leak. An
// erased void* fixed the symptom and cost compile-time type safety for no
// gain; a private implementation struct keeps both. The cost is a constructor
// and a destructor out of line, and it is the whole cost: the handle stays
// non-copyable and non-movable (both are deleted below, and the unique_ptr
// would not have made it movable on its own).
//
// Non-copyable, non-movable: exactly one owner, exactly one free.
class EngineHandle {
  public:
    EngineHandle();
    ~EngineHandle();
    EngineHandle(const EngineHandle &) = delete;
    EngineHandle &operator=(const EngineHandle &) = delete;
    EngineHandle(EngineHandle &&) = delete;
    EngineHandle &operator=(EngineHandle &&) = delete;

    // Takes ownership of an engine created by the FFI constructor; nullptr is a
    // live-but-dead bridge, which the callers test through operator bool.
    // The parameter is void* only because the FFI type is not nameable here —
    // the definition casts once, in the translation unit that owns the type.
    void adopt(void *created);
    explicit operator bool() const;
    // the .cpp's own FFI calls need the typed handle; nothing outside this
    // translation unit may ask for it, so it is not declared here — the .cpp
    // reads d->engine directly.

  private:
    struct Impl;
    // Defined in the .cpp: Impl is incomplete here, so this is also what makes
    // the destructor's ordering (see above) stay out of the header.
    std::unique_ptr<Impl> m_d;
    // EngineBridge issues the FFI calls; it reads d->engine and nothing else.
    // A narrower door than a public accessor: no other type can reach it.
    friend class EngineBridge;
};

// Owns the process-wide Rust engine instance and pumps its events into the
// Qt event loop. The engine's notify callback queues a drain on the UI
// thread's event loop, and the drain pulls the engine's events until the
// engine is empty. Engine calls never block the UI thread, and the hop is
// Qt's own queued-invoke vocabulary, so the file carries no platform branch.
class EngineBridge : public QObject {
    Q_OBJECT
  public:
    // Install once before the first engine starts. The process-wide sink borrows
    // UTF-8 target and message bytes only for the duration of each worker call.
    using LogSink = void (*)(std::uint8_t, const std::uint8_t *, std::size_t, const std::uint8_t *,
                             std::size_t) noexcept;
    [[nodiscard]] static bool installLogSink(LogSink sink) noexcept;

    enum class Metadata {
        Complete,
        OnDemand
    };

    struct EngineEntry {
        QString name, path;
        quint64 size = 0;
        qint64 mtimeMs = 0;
        bool isDir = false;
        quint64 id = 0;
        quint64 contentRevision = 0;
        bool metadataKnown = true;
    };

    struct Snapshot {
        QString directory;
        quint64 session = 0;
        quint64 revision = 0;
        int sort = 0;
        // what the open named (model.rs write_listing): empty for a folder
        // open, the named file's wire path for a file open
        QString named;
        // the folders before and after this one in its parent; empty while
        // siblingsKnown is false (model.rs write_listing)
        bool siblingsKnown = false;
        QString prevDir, nextDir;
        std::vector<EngineEntry> files, dirs;
    };

    // Each bridge owns its engine and joins its threads on destruction. Its
    // owner must destroy it before QApplication begins teardown.
    explicit EngineBridge(QObject *parent = nullptr, Metadata metadata = Metadata::Complete);
    ~EngineBridge() override;

    EngineBridge(EngineBridge const &) = delete;
    EngineBridge &operator=(EngineBridge const &) = delete;

    // Accepted asynchronously (returns false only if the engine is dead);
    // results arrive later via dirListed()/openFailed(). sortMode uses the
    // engine sort codes; the caller maps qimgv's SortingMode through sortCode().
    // named: the file the user asked for in this folder, listed whatever its
    // extension and even while hidden, for this session only; empty for none
    bool openDir(const QString &path, int sortMode, bool showHidden, const QString &named = QString());
    quint64 session() const {
        return m_sessionEpoch;
    }
    void setSort(int sortMode);
    void setShowHidden(bool show);

    // The directory the reads below currently describe. openDir is accepted
    // asynchronously and the engine swaps its whole listing in one lock when the
    // scan finishes, so between the call and the dirListed event these reads
    // return the PREVIOUS directory — legitimately, and the reason a caller that
    // waits on a count alone can read someone else's listing. Comes from the
    // engine's own event, not from what was requested.
    const QString &listedDirectory() const;

    // synchronous reads of the engine's current listing. Test-only today:
    // production mirrors through exportListing below, and everything here
    // answers for the PREVIOUS directory until the scan lands (see above).
    int fileCount() const;
    int dirCount() const;
    bool entryAt(int index, bool dirs, EngineEntry &out) const;
    // Bulk pull: the whole listing serialized in one engine lock pass, and the
    // version it was taken at. The two come back together because they mean
    // one thing — without the revision a reader can only compare two pulls and
    // hope nothing moved between them.
    bool exportListing(QByteArray &out, quint32 &fileCount, quint32 &dirCount, quint64 &revision);
    // Decodes the arena produced by exportListing (wire format documented in
    // model.rs::write_listing). Static and side-effect free so the producer and
    // this consumer can be round-tripped against each other in a test.
    // Returns false unless the record counts and the arena agree exactly —
    // a truncated tail or producer/consumer drift.
    static bool parseListing(const QByteArray &arena, Snapshot &out);
    bool readSnapshot(Snapshot &out);

    // Joins the engine's extension whitelist wire format ('\n'-separated).
    // Pure: the formats come in, so tests can pin the seam where an empty
    // list once meant "accept nothing" against the documented NULL contract.
    // An empty result means "accept everything" (the FFI constructor's NULL).
    static QByteArray extensionListFor(const QList<QByteArray> &formats);

    // The one place qimgv's SortingMode becomes the engine's sort code (what
    // openDir and setSort take). Public so a test can pin it against the C
    // header's constants: the two enums are ordered differently, so a
    // positional mistake sorts by the wrong column silently.
    static int sortCode(SortingMode mode);
    // Its inverse, for the sort a snapshot reports; an unknown code is name order.
    static SortingMode sortingMode(int code);
    // The engine's last error on the calling thread; empty when it has none.
    static QString lastError();
    // The engine's single-open header probe: format, animation, EXIF
    // orientation (1..8) and pixel size. nullopt when the file cannot be read
    // or its format is not one the probe knows; the caller then falls back to
    // a full classification. Stateless and thread-safe: the thumbnailer calls
    // it from pool workers.
    struct Probe {
        QString format; // "jpg", "png", ... ; empty for a code this build does not name
        bool animated = false;
        int orientation = 1;
        QSize size; // invalid when the header did not say
    };
    static std::optional<Probe> probe(const QString &path);

    // The event-path trace, on when QIMGV_ENGINE_TRACE is set to anything but
    // "0". The engine reads the same variable name on its side. C++ currently
    // logs kind/session/revision; mutation seq remains available in the ABI for
    // diagnostics but is not printed by this mirror trace.
    static bool traceEnabled();
    void stopWatch();

  signals:
    void listingMeasured(quint64 session, quint64 scanMs, quint64 metadataMs, quint64 installMs, quint64 queueMs);
    void dirListed(const QString &dirPath);
    void listingChanged();
    void openFailed(const QString &dirPath, int statusCode);

  private:
    static void notifyCb(void *user) noexcept;

  private slots:
    void drainEvents();

  private:
    quint64 m_sessionEpoch = 0;
    QString m_requestedDir;
    QString m_listedDir;
    QElapsedTimer m_openTimer;
    // Last declared, first destroyed: join notification producers before any
    // bridge state is torn down. QObject cancels queued calls after members.
    EngineHandle m_engine;
};
