#pragma once

#include "components/editdraftpersistence.h"
#include <QHash>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QUuid>
#include <memory>
#include <mutex>
#include <condition_variable>

class WorkerPool;

class EditDraftStore : public QObject {
    Q_OBJECT
  public:
    explicit EditDraftStore(WorkerPool &pool);
    EditDraftStore(WorkerPool &pool, QString directory);
    ~EditDraftStore() override;

    void write(const QUuid &id, const QString &sourcePath, std::shared_ptr<const QImage> pixels);
    void remove(const QUuid &id);
    bool flush();
    QList<RecoverableEdit> recoverable() const;
    QImage read(const QUuid &id) const;
    // Capture a recovery read without decoding on the caller's thread.
    QString pathOf(const QUuid &id) const;

  signals:
    void writeFailed();

  private:
    class Writer;
    struct Change {
        QString sourcePath;
        std::shared_ptr<const QImage> pixels;
    };

    void enqueue(const QUuid &id, Change change);
    void drain();

    WorkerPool &m_pool;
    const EditDraftPersistence m_storage;
    std::mutex m_mutex;
    std::condition_variable m_idle;
    QHash<QUuid, Change> m_pending;
    QSet<QUuid> m_failed;
    bool m_writing = false;
    int m_writers = 0;
};
