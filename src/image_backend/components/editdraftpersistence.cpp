#include "editdraftpersistence.h"

#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <utility>

#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <fcntl.h>
#include <io.h>
#include <qt_windows.h>
#endif

import impulse.pngoutput;

namespace {
bool openSnapshot(QFile &file, const QString &path) {
#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(path);
    const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if(handle == INVALID_HANDLE_VALUE)
        return false;
    auto closeHandle = qScopeGuard([handle] {
        CloseHandle(handle);
    });
    const int fd = _open_osfhandle(reinterpret_cast<qintptr>(handle), _O_RDONLY | _O_BINARY);
    if(fd == -1)
        return false;
    closeHandle.dismiss();
    auto closeFd = qScopeGuard([fd] {
        _close(fd);
    });
    if(!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        return false;
    closeFd.dismiss();
    return true;
#else
    file.setFileName(path);
    return file.open(QIODevice::ReadOnly);
#endif
}

} // namespace

EditDraftPersistence::EditDraftPersistence(QString directory) : m_dir(std::move(directory)) {
}

QString EditDraftPersistence::pathOf(const QUuid &id) const {
    return QDir(m_dir).filePath(id.toString(QUuid::WithoutBraces) + QStringLiteral(".png"));
}

bool EditDraftPersistence::write(const QUuid &id, const QString &sourcePath, const QImage &pixels) const {
    if(m_dir.isEmpty())
        return false;
    const QString path = pathOf(id);
    if(!QDir().mkpath(m_dir))
        return false;
    QSaveFile file(path);
    if(!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return false;
    if(!PngEncoding::writeDraft(file, sourcePath, pixels))
        return false;
    // QSaveFile publishes before closing its exclusive Windows handle. Readers
    // on this instance must not open that short-lived, already renamed handle.
    const std::lock_guard lock(m_publication);
    return file.commit();
}

QByteArray EditDraftPersistence::snapshot(const QString &path) const {
    const std::lock_guard lock(m_publication);
    QFile file;
    if(!openSnapshot(file, path))
        return {};
    const auto bytes = file.readAll();
    // QFile closes before the lock is released; decoding holds no file handle.
    return file.error() == QFileDevice::NoError ? bytes : QByteArray();
}

bool EditDraftPersistence::remove(const QUuid &id) const {
    if(m_dir.isEmpty())
        return false;
    const std::lock_guard lock(m_publication);
    const QString path = pathOf(id);
    return !QFile::exists(path) || QFile::remove(path);
}

QList<RecoverableEdit> EditDraftPersistence::list() const {
    QList<RecoverableEdit> result;
    if(m_dir.isEmpty())
        return result;
    const auto files = QDir(m_dir).entryInfoList({QStringLiteral("*.png")}, QDir::Files | QDir::NoSymLinks);
    for(const auto &file : files) {
        const QUuid id = QUuid::fromString(file.completeBaseName());
        if(!id.isNull()) {
            if(const auto source = PngEncoding::draftSource(snapshot(file.absoluteFilePath())))
                result.append({id, *source});
        }
    }
    return result;
}

QImage EditDraftPersistence::read(const QUuid &id) const {
    return m_dir.isEmpty() || id.isNull() ? QImage() : QImage::fromData(snapshot(pathOf(id)), "png");
}
