#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <deque>
#include <functional>
#include <optional>
#include <variant>
#include "cache/cache.h"
#include "directorymanager/directorymanager.h"
#include "documentinput.h"
#include "documentoperations.h"
#include "savejob.h"
#include "scaler/scaler.h"
#include "loader/loader.h"
#include "utils/fileoperations.h"

class ImageStatic;

class DirectoryModel : public QObject {
    Q_OBJECT
  public:
    // The bridge is required, not defaulted: the model drives whichever engine
    // it is given, and reaching for the process-wide instance here made every
    // Core built with an injected bridge silently drive the global one instead.
    // The rule is the one Thumbnailer already follows (pool + bridge named at
    // the construction site).
    DirectoryModel(WorkerPool &pool, EngineBridge &bridge, QObject *parent = nullptr);
    ~DirectoryModel() override;

    // public: Core connects its scalingFinished and drives requests through it
    std::unique_ptr<Scaler> scaler;

    // The manager that owns the listing. The model's own surface is the image
    // side — cache, loader, divergence — and everything the manager decides is
    // reached through here rather than re-declared query by query: a
    // pass-through layer must be edited in triplicate and hides which layer
    // decides. Connect to the manager for listing publications and opens.
    DirectoryManager &listing() {
        return m_dirManager;
    }
    const DirectoryManager &listing() const {
        return m_dirManager;
    }

    // Document commands and their signals belong to this owner. Listing/cache
    // loading stays on the model; document helpers remain internal.
    DocumentOperations &documents() {
        return m_documents;
    }
    const DocumentOperations &documents() const {
        return m_documents;
    }

    void load(const QString &filePath, bool asyncHint);
    // The flip: one drain pass maintains the flight window — the target
    // promotes to priority 2, the direction neighbor survives at 0, everything
    // else queued dies (queued jobs have not started, so dropping them costs
    // nothing decoded) — and the display follows load()'s rules: a cache hit
    // shows instantly, a queued or running decode delivers when it lands. The
    // upgrade of a tier-1 cached image belongs to the dwell the delivered
    // frame schedules in the view, never to a submit on the load path itself.
    void loadFocused(const QString &filePath, bool forward, bool withPreload);
    // The first frame of the file the user named on this open, started while
    // the engine is still enumerating the directory — the load no longer waits
    // for the listing to land. Only the explicitly named path may take this
    // route: everything else is loaded because the listing named it, and
    // membership stays the listing's decision (the engine applies it). The
    // frame can therefore be shown for a file the landing then refuses; the
    // open's landing adopts or discards it, and discardNamed retires whatever
    // this started (frame delivery, cache) so nothing outlives the verdict.
    void loadNamed(const QString &filePath);
    // The listing refused the named file, or the open was superseded. The
    // generation bump drops a delivery still queued in front of the loader's
    // check; a decode already inside run() cannot be stopped individually (the
    // pool cancels per owner), so it finishes unobserved.
    void discardNamed(const QString &filePath);
    void preload(const QString &filePath);
    void upgradeToFull(const QString &filePath);
    // whether what is cached for the path is the tier-1 (scaled) form — the
    // upgrade decision, without decoding
    bool scaledCacheHolds(const QString &filePath) const;

    void copyFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result);
    void moveFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result);
    void removeFile(const QString &filePath, bool trash, FileOpResult &result);
    void removeDir(const QString &dirPath, bool trash, bool recursive, FileOpResult &result);

    // `named`: the file the user opened by path (DirectoryManager::setDirectory)
    bool setDirectory(const QString &, const QString &named = QString());

    void unload(int index);

    bool loaderBusy() const;

    // what the model already holds for the path — the draft, else the cached
    // image — or null. Never decodes: for questions about the image on
    // screen (its type, whether it plays) that must not cost a decode, and
    // whose honest answer for an undecodable file is "nothing is held".
    std::shared_ptr<Image> cachedImage(const QString &filePath) const;

    void unload(const QString &filePath);
    bool isLoaded(int index) const;
    bool isLoaded(const QString &filePath) const;
    void reload(const QString &filePath);
    void unloadExcept(const QString &filePath, bool keepNearby);

  signals:
    void filesReconciled(const ListingFileChanges &changes);
    void fileModified(const QString &filePath);
    void divergenceDetected(const QString &filePath);
    // EDGE events. fileModified fires when this model observed a real change
    // (reload, or a mirror report for an entry it holds nothing about);
    // divergenceDetected fires once per (path, disk mtime) when the disk
    // moved under an entry holding uncommitted edits. The dedup lives here
    // because the mtime comparison lives here.
    void loadFailed(const QString &path);
    void sortingChanged(SortingMode);
    void imageReady(std::shared_ptr<Image> img, const QString &, bool scaled);

  private:
    DirectoryManager m_dirManager;
    Loader m_loader;
    QSet<QString> m_scaledCache; // paths whose cached image is tier-1 (scaled)
    Cache m_cache;
    struct ReloadFlight {
        quint64 ticket;
        DocumentInput::EntryRef entry;
        // Saves wait for publication; ordinary F5 reloads have no completion.
        // Replacements retain all waiters until the newest refresh settles.
        QList<std::function<void()>> completions;
    };
    // Retained through UI delivery, not just while the worker is busy.
    QHash<QString, ReloadFlight> m_reloads;
    quint64 m_nextReloadTicket = 0;
    quint64 m_directoryEpoch = 0;
    DocumentInput::MirrorSnapshot mirrorAt(const QString &path) const;
    void startReload(const QString &path, std::function<void()> completion = {});
    void reloadImage(quint64 ticket, const QString &path);
    void onListingOpened();

    // Owns document requests and their jobs. Declared after the borrowed
    // listing/cache/loader services so those outlive its shutdown.
    DocumentOperations m_documents;
    // One request table owns redisplay for ordinary reloads and save refreshes.
    bool redisplayHeld(const QString &path) const;
    bool publishImage(const std::shared_ptr<Image> &img, const QString &path, bool scaled);
    void refreshModifiedFile(const QString &filePath, bool contentChanged);
    // The load body the public entries share; `allowUnlisted` is the named
    // open's single exception to membership (loadNamed).
    void loadPathImpl(const QString &filePath, bool forward, bool withPreload, bool allowUnlisted);

    // the disk mtime the last divergence announcement was made for, per path:
    // one external save surfaces as several wire/mirror cycles, and each must
    // not re-announce. Keyed by path and overwritten per divergence — bounded
    // by the listing, stale entries are harmless (mtimes only move forward).
    QHash<QString, QDateTime> m_announcedDivergences;
    // disk mtimes a stale frame was already re-decoded for: one retry each, so
    // a file rewritten faster than it decodes cannot loop the loader
    QHash<QString, QDateTime> m_staleRetried;

  private slots:
    void onImageReady(std::shared_ptr<Image> img, const QString &path, bool scaled);
    void onSortingChanged();
    void onFilesChanged(const ListingFileChanges &changes);
    void onFileModified(const QString &filePath);
};
