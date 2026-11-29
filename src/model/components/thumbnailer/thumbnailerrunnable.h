#pragma once

#include <QProcess>
#include <QThread>
#include <QCryptographicHash>
#include <ctime>
#include "sourcecontainers/thumbnail.h"
#include "components/cache/thumbnailcache.h"
#include "components/workerpool/workerpool.h"
#include "utils/imagefactory.h"
#include "utils/imagelib.h"
#include "settings.h"
#include <memory>
#include <QImageWriter>

class ThumbnailerRunnable : public QObject, public PoolJob {
    Q_OBJECT
  public:
    ThumbnailerRunnable(ThumbnailCache *_cache, QString _path, int _size, bool _crop, bool _force,
                        const LoadPolicy &_policy);
    // What this job was asked for. A drained job is destroyed without ever
    // reporting, so the owner has to be able to ask it what to forget.
    const QString &requestedPath() const {
        return m_path;
    }
    int requestedSize() const {
        return m_size;
    }
    bool requestedCrop() const {
        return m_crop;
    }
    // Test-only observation: how many runnables have been constructed. The
    // dedup contract is "one job per request triple", and the only honest way
    // to assert it from outside is to count the jobs — a delivered-thumbnail
    // count cannot tell one job from three racing on the same file.
    static std::atomic_int &constructionCount() {
        static std::atomic_int count{0};
        return count;
    }
    ~ThumbnailerRunnable() override;
    void run() override;
    static std::shared_ptr<Thumbnail> generate(ThumbnailCache *cache, const QString &path, int size, bool crop,
                                               bool force, const LoadPolicy &policy,
                                               const CancelToken *cancel = nullptr);
    // The frame a video decode writes out lands in a shared directory, so its
    // name must be unique per SOURCE PATH, SIZE and CROP — two presenters (or
    // two processes) extracting the same clip concurrently used to hand two
    // mpv writers one file, and the reader that lost the race cached a torn
    // frame under its own correct id. The pid keeps the cross-process face of
    // that race out too; the file is deleted once read, so nothing accumulates.
    // Public static so a test can pin the seam, the way
    // EngineBridge::extensionListFor does.
    static QString videoFrameTempPath(const QString &tmpDir, const QString &path, int size, bool crop);
    // Waits for the frame extractor the way a cancellable job has to: in slices,
    // so a job that is no longer wanted can stop a wait that would otherwise hold
    // a worker for the whole timeout. A null cancel waits in one call. Public
    // static for the same reason as above — a test pins it against a real process.
    static void waitForProcess(QProcess &process, const CancelToken *cancel, int timeoutMs);

  private:
    static QString tempIdFor(const QString &path, int size, bool crop);
    // What one decode leg produced. `transformation` comes from the very
    // QImageReader that decoded, in the flag vocabulary ImageLib::exifRotated
    // takes (QImageIOHandler::Transformations): Qt's EXIF→flag mapping, the
    // same one DocumentInfo exposes to the full-size path. Reading the tag
    // elsewhere instead (the engine probe reports raw EXIF 1..=8) would be a
    // second, hand-kept table that disagrees with what the rest of the app
    // applies — and did: raw code 1 (normal) fed the flag switch's case 1,
    // which mirrors.
    struct DecodedThumbnail {
        std::unique_ptr<QImage> image;
        QSize originalSize;
        int transformation = 0;
    };
    // Decodes at `box` (a square the result must fit inside, never upscaled
    // past the source) WITHOUT cropping: a cropped image is not shareable, so
    // the bucket store only ever holds aspect-preserved pictures.
    // the decode leg reads no file: it receives the encoded bytes
    static DecodedThumbnail createThumbnail(const QByteArray &bytes, const char *format, int box);
    static DecodedThumbnail readAndDecode(const QString &path, const char *format, int box, const CancelToken *cancel);
    // no EXIF orientation to report: the extractor already wrote the frame
    // upright, so `transformation` stays 0
    static DecodedThumbnail createVideoThumbnail(const QString &path, int box, const QString &tmpDir,
                                                 const QString &mpvBinary, const CancelToken *cancel);
    // The display half: takes the stored (or freshly decoded) aspect-preserved
    // image and produces what the widget wants — scaled to `size`, or cropped
    // to a centered `size` square when the thumbnail strip asks for square
    // previews (`squareThumbnails`); the folder grid never asks.
    // This is the only place a crop happens.
    static std::unique_ptr<QImage> fitForDisplay(const QImage &source, int size, bool crop);
    QString m_path;
    int m_size;
    bool m_crop, m_force;
    // the environment, carried from the dispatch site: the pool thread never
    // reads the settings global
    LoadPolicy m_policy;
    ThumbnailCache *m_cache = nullptr;

  signals:
    void taskEnd(std::shared_ptr<Thumbnail>, QString, bool crop);
};
