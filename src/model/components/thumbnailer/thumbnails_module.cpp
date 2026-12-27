module;
#include "qtvaluefwd.h"
#include "thumbnailfwd.h"
#include <QtContainerFwd>
#include <memory>
#include <optional>

export module impulse.thumbnails;

export {
    namespace Thumbnails {
    // The freedesktop thumbnail store, thumbnail-spec 0.8.0, shared with every other
    // thumbnail-aware program on the desktop (Dolphin/KIO, GNOME Files, Tumbler).
    //
    //   $XDG_CACHE_HOME/thumbnails/{normal,large,x-large,xx-large}/<md5(uri)>.png
    //
    // Identity is the spec's, not this app's: the file name is the MD5 of the
    // canonical file URI and of nothing else — no size, no crop flag, no app name.
    // That is what makes a thumbnail Dolphin already made a cache hit here on first
    // sight, and it is also why zooming the grid no longer writes a new file per
    // pixel size: a request is answered from the smallest bucket that fits and
    // scaled down. (The old scheme keyed on md5(path+size+crop), so a zoom step was
    // a new key, a new decode and a new file — 2372 files where the shared store
    // held 163.)
    //
    // Validity is the spec's too (section 7): Thumb::URI must equal the computed
    // URI, Thumb::MTime must equal the source's mtime in whole seconds, and
    // Thumb::Size, when present, must equal the source's size. A missing
    // Thumb::MTime is a miss: a global thumbnail without it "must be recreated in
    // any case". Disagreement is a miss, and the next save replaces the file —
    // that is the spec's own repair path.
    //
    // Two consequences are deliberate and documented where they are implemented:
    // sub-second mtime discrimination is gone (the spec's clock is seconds, so a
    // file rewritten within one second at the same size serves the old picture),
    // and the cache directory is now owned by nobody in particular, which is why
    // the sweep below may only ever delete entries this app wrote.
    // Entries expire by IDLE time, not age. read() refreshes mtime on a hit, so
    // anything still being displayed survives while abandoned size variants
    // (and orphans of renamed/deleted sources) age out
    inline constexpr int cacheMaxIdleDays = 15;
    // The byte cap is a fuse, not a policy: it is consulted only after the idle
    // sweep has already run, so a library that lives inside its idle window
    // never loses an entry to it. mtime is the eviction order because, as above,
    // mtime is the last-used clock — which makes the fuse an LRU by reuse of the
    // existing mechanism rather than a second bookkeeping system.
    inline constexpr qint64 cacheMaxBytes = 500LL * 1024 * 1024;

    struct PurgeReport {
        int idleDropped = 0;   // ours, untouched for `days` or more
        int orphanDropped = 0; // ours, whose original is provably gone (spec 9)
        int sizeEvicted = 0;   // ours, sacrificed to bring the store under the cap
        qint64 bytesAfter = 0; // what the whole store holds when both passes are done
    };

    // $XDG_CACHE_HOME/thumbnails. QStandardPaths implements the spec's own rule
    // for the root ($XDG_CACHE_HOME when set and non-blank, $HOME/.cache
    // otherwise) — verified against both spellings, including a blank value.
    QString rootDir();
    // The canonical, minimally encoded URI the spec hashes. Byte-identical to
    // what KIO stores, checked against a live 163-entry store: QUrl keeps
    // unreserved characters literal and encodes space/#/%/? the same way, so
    // there is no reason to hand-roll an encoder that would drift from it.
    QString uriFor(const QString &localPath);
    // The bucket a fresh decode is stored at. Chosen from the request, because
    // the only thing the store knows is the URI and the box sizes are the
    // spec's: storing at the largest bucket the display can ask for would make
    // Dolphin's and the grid's reads pay for pixels neither shows.
    int bucketForRequest(int requestedPixels, bool crop, const QSize &sourceSize);
    QString thumbnailPath(const ThumbnailCache &cache, const QString &sourcePath, int bucket);
    bool exists(const ThumbnailCache &cache, const QString &sourcePath, int bucket);
    // std::nullopt on a miss, an unreadable source (spec 6.1: an unreadable
    // original is neither looked up nor written), or any validity disagreement
    std::optional<CachedThumbnail> read(const ThumbnailCache &cache, const QString &sourcePath, int bucket,
                                        const QFileInfo &source);
    // QImage & and not const QImage &: the spec keys are written onto the image,
    // and a shared QImage would detach into a second copy of the pixels here
    bool save(const ThumbnailCache &cache, QImage &image, const QString &sourcePath, int bucket,
              const QFileInfo &source, const QSize &originalSize, bool animated, bool video);
    PurgeReport purgeOlderThan(const ThumbnailCache &cache, int days, qint64 byteCap);

    std::shared_ptr<Thumbnail> generate(const ThumbnailCache *cache, const QString &path, int size, bool crop,
                                        bool force, const LoadPolicy &policy, const CancelToken *cancel = nullptr);
    // A fresh identity per extraction, including repeated identical requests.
    // Each extraction reads and removes only the file it allocated here.
    // Public so tests can pin filename isolation without requiring mpv.
    QString videoFrameTempPath(const QString &tmpDir, const QString &path, int size, bool crop);
    // Waits for the frame extractor the way a cancellable job has to: in slices,
    // so a job that is no longer wanted can stop a wait that would otherwise hold
    // a worker for the whole timeout. A null cancel waits in one call.
    void waitForProcess(QProcess &process, const CancelToken *cancel, int timeoutMs);
    }
}

namespace Thumbnails {
// The spec's buckets: normal/ is capped at 128x128, large/ at 256x256,
// x-large/ at 512x512, xx-large/ at 1024x1024. A thumbnail never exceeds
// its bucket on either edge; consumers scale down, never up.
inline constexpr int bucketSizes[] = {128, 256, 512, 1024};
inline constexpr int bucketCount = int(sizeof(bucketSizes) / sizeof(bucketSizes[0]));
}
