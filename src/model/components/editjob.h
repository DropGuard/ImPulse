#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QObject>
#include <functional>
#include <memory>
#include "components/workerpool/workerpool.h"
#include "sourcecontainers/imagestatic.h"
#include "sourcecontainers/loadpolicy.h"

// One edit keystroke, run on the pool under PoolOwner::Editor. The UI thread
// hands over the image the edit applies to: the draft for a file already
// edited, else the full-resolution original when the cache holds one, else
// nothing - and then the job decodes the original itself. A first edit also
// pins the draft to its source bytes on the worker. A fresh decode consumes
// the same captured input as its digest; a final source recheck still cancels
// a decode whose source changed while it was running.
//
// It always reports, exactly once, failure included: the model runs one edit
// per file at a time, and this report is what frees the file for the next.
class EditJob : public QObject, public PoolJob {
    Q_OBJECT
  public:
    using Transform = std::function<std::unique_ptr<const QImage>(std::shared_ptr<const QImage>)>;

    // firstEdit: no draft exists yet, so `source` (if any) is a cached
    // original and the job must produce the draft's base and digest.
    // sourceStamp: the disk mtime that cached original was decoded under,
    // read on the UI thread; the job holds the disk to it after digesting
    EditJob(quint64 ticket, QString path, bool firstEdit, std::shared_ptr<ImageStatic> source, QDateTime sourceStamp,
            const LoadPolicy &policy, Transform transform);
    void run() override;

    // SHA-256 through a closed-before-return shared read; empty on failure
    static QByteArray sourceDigest(const QString &path);

  signals:
    // base: the image the transform was applied to (the draft's base on a
    // first edit); digest: what a first edit was pinned to, else empty;
    // pixels: the transform's result, null on any failure
    void finished(quint64 ticket, QString path, std::shared_ptr<ImageStatic> base, QByteArray digest,
                  std::shared_ptr<const QImage> pixels);

  private:
    quint64 m_ticket;
    QString m_path;
    bool m_firstEdit;
    std::shared_ptr<ImageStatic> m_source;
    QDateTime m_sourceStamp;
    const LoadPolicy m_policy;
    Transform m_transform;
};
