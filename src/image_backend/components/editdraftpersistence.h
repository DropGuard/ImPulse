#pragma once

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QString>
#include <QUuid>
#include <mutex>

struct RecoverableEdit {
    QUuid id;
    QString sourcePath;
};

// Synchronous recovery PNG protocol. The caller serializes mutations; reads may
// overlap a single writer on the same instance. Byte snapshots coordinate with
// QSaveFile publication; PNG encoding and decoding run outside that lock.
// Access from other instances or processes can fail.
class EditDraftPersistence final {
  public:
    explicit EditDraftPersistence(QString directory);
    bool write(const QUuid &id, const QString &sourcePath, const QImage &pixels) const;
    bool remove(const QUuid &id) const;
    QList<RecoverableEdit> list() const;
    QImage read(const QUuid &id) const;
    QString pathOf(const QUuid &id) const;

  private:
    QByteArray snapshot(const QString &path) const;

    const QString m_dir;
    mutable std::mutex m_publication;
};
