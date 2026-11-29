#include "fileoperations.h"

#include "utils/stuff.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSaveFile>

#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

#include <atomic>
#include <cerrno>
#include <cstdio> // ::rename — the atomic step in rename()
#include <limits>
#include <utility>

// A sibling path that belongs to THIS process. Used for the temporary a
// forced overwrite moves the old file to, before the new one is written under
// the real name.
//
// The pid is the point. The hash alone is a pure function of the destination,
// so two processes overwriting the same file used the same path: one removed
// the other's backup, and whichever lost that race could restore the wrong
// contents — or find its restore already consumed. A counter separates two
// operations inside one process, which is what a batch copy of the same file
// name into two directories can otherwise reduce to if the path is reused
// quickly.
QString siblingTempPath(const QString &destPath) {
    static std::atomic<quint64> seq{0};
    return destPath + QStringLiteral(".impulse-tmp-") + QString::number(QCoreApplication::applicationPid()) +
           QLatin1Char('-') + QString::number(seq.fetch_add(1, std::memory_order_relaxed));
}

FileOpResult FileOpResult::fromErrno(int error) {
    FileOpResult result(OTHER_ERROR);
    result.nativeError = error;
    result.detail = QStringLiteral("errno %1: %2").arg(error).arg(qt_error_string(error));
    return result;
}

// FormatMessageW rather than qt_error_string: the latter maps a few small
// numbers through its errno table first, and Win32 13 is not EACCES.
FileOpResult FileOpResult::fromWin32(unsigned long error) {
    FileOpResult result(OTHER_ERROR);
    result.nativeError = int(error);
    QString text;
#ifdef Q_OS_WIN32
    wchar_t *buffer = nullptr;
    const DWORD length =
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, error, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    if(length && buffer)
        text = QString::fromWCharArray(buffer, int(length)).trimmed();
    LocalFree(buffer);
#endif
    result.detail =
        text.isEmpty() ? QStringLiteral("Win32 %1").arg(error) : QStringLiteral("Win32 %1: %2").arg(error).arg(text);
    return result;
}

FileOpResult FileOpResult::fromQt(const QFileDevice &file) {
    FileOpResult result(OTHER_ERROR);
    result.detail = file.errorString();
    return result;
}

bool FileOperations::openShared(QFile &file, const QString &path, FileOpResult &result) {
#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(path);
    const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if(handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        result = FileOpResult::fromWin32(error);
        return false;
    }
    auto closeHandle = qScopeGuard([handle] {
        CloseHandle(handle);
    });
    // The CRT owns the HANDLE only after successful adoption. Binary mode is
    // essential: neither CRLF nor Ctrl-Z may change the bytes handed to Qt.
    const int fd = _open_osfhandle(reinterpret_cast<qintptr>(handle), _O_RDONLY | _O_BINARY);
    if(fd == -1) {
        const int error = errno;
        result = FileOpResult::fromErrno(error);
        return false;
    }
    closeHandle.dismiss();
    auto closeFd = qScopeGuard([fd] {
        _close(fd);
    });
    if(!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        result = FileOpResult::fromQt(file);
        return false;
    }
    closeFd.dismiss(); // QFile now owns both the CRT descriptor and HANDLE.
#else
    file.setFileName(path);
    if(!file.open(QIODevice::ReadOnly)) {
        result = FileOpResult::fromQt(file);
        return false;
    }
#endif
    result = FileOpResult::SUCCESS;
    return true;
}

std::optional<QByteArray> FileOperations::readShared(const QString &path, FileOpResult &result, qint64 maxBytes) {
    QByteArray bytes;
    {
        QFile file;
        if(!openShared(file, path, result))
            return std::nullopt;
        bytes = maxBytes < 0 ? file.readAll() : file.read(maxBytes);
        if(file.error() != QFileDevice::NoError) {
            result = FileOpResult::fromQt(file);
            return std::nullopt;
        }
    }
    result = FileOpResult::SUCCESS;
    return bytes;
}

void FileOperations::removeFile(const QString &filePath, FileOpResult &result) {
    QFileInfo file(filePath);
    if(!file.exists()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
#ifdef Q_OS_WIN32
    } else if(!file.isWritable()) {
        result = FileOpResult::SOURCE_NOT_WRITABLE;
#endif
    } else {
        QFile target(filePath);
        result = target.remove() ? FileOpResult(FileOpResult::SUCCESS) : FileOpResult::fromQt(target);
    }
    return;
}

// recursive=false answers DIRECTORY_NOT_EMPTY for a directory that holds
// anything; recursive=true removes the tree. A symlink is removed AS A LINK,
// never followed: QDir(link).removeRecursively() dereferences the reparse
// point, empties the TARGET and then fails (measured on Linux) — deleting a
// shortcut folder must not delete what it points at.
void FileOperations::removeDir(const QString &dirPath, bool recursive, FileOpResult &result) {
    const QFileInfo info(dirPath);
    if(!info.exists() && !info.isSymLink()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return;
    }
    if(info.isSymLink()) {
        result = removeSymlink(dirPath);
        return;
    }
    QDir dir(dirPath);
    // A directory symlink INSIDE the tree is the one case removeRecursively()
    // cannot take: its iterator hands the link to QFile::remove, and on
    // Windows DeleteFileW answers ERROR_ACCESS_DENIED on a directory reparse
    // point (measured, error 5), so the whole recursive removal answers false
    // and the link survives. File symlinks are fine (DeleteFileW takes the
    // link), which is why the file case hides the gap. The sweep clears the
    // directory symlinks through removeSymlink before the recursion runs; on
    // Unix removeRecursively already removes them and the sweep is redundant,
    // not harmful. No FollowSymlinks: the walk visits real subdirectories and
    // lists directory symlinks as plain entries, so a link is never descended
    // into and a cycle is structurally impossible.
    //
    // Recursive mode only: recursive=false answers DIRECTORY_NOT_EMPTY for a
    // directory that holds anything, and a directory symlink is anything —
    // sweeping one out of a non-recursive remove would turn that refusal into
    // a success.
    if(recursive) {
        QDirIterator it(dirPath, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        while(it.hasNext()) {
            it.next();
            const QFileInfo fi = it.fileInfo();
            if(fi.isSymLink() && fi.isDir())
                removeSymlink(fi.filePath()); // the recursion below owns the verdict
        }
    }
    // QDir::rmdir and removeRecursively answer bool only — there is no native
    // detail to attach without changing the removal mechanism, so the sweep
    // and the recursion report the empty/not-empty split they can answer
    // truthfully and no more.
    if(recursive ? dir.removeRecursively() : dir.rmdir(dirPath))
        result = FileOpResult::SUCCESS;
    else if(!recursive && !dir.isEmpty())
        result = FileOpResult::DIRECTORY_NOT_EMPTY;
    else
        result = FileOpResult::OTHER_ERROR;
    return;
}

QString FileOperations::nextFreeVariantPath(const QString &filePath) {
    const QFileInfo fi(filePath);
    const QString suffix = fi.suffix().isEmpty() ? QString() : QLatin1Char('.') + fi.suffix();
    const QString stem = fi.completeBaseName(); // multi-dot names keep theirs: archive.tar, not archive
    for(int n = 1; n < 1000; n++) {
        const QString candidate = fi.absolutePath() + QLatin1Char('/') + stem + QStringLiteral(" (") +
                                  QString::number(n) + QLatin1Char(')') + suffix;
        if(!QFileInfo::exists(candidate))
            return candidate;
    }
    return filePath; // a thousand variants: let the user type
}

QString FileOperations::decodeResult(const FileOpResult &result) {
    const QString what = describe(result.code);
    return result.detail.isEmpty() ? what : what + QStringLiteral(" (") + result.detail + QLatin1Char(')');
}

QString FileOperations::describe(FileOpResult::Code code) {
    switch(code) {
    case FileOpResult::SUCCESS: return QObject::tr("Operation completed succesfully.");
    case FileOpResult::DESTINATION_FILE_EXISTS: return QObject::tr("Destination file exists.");
    case FileOpResult::DESTINATION_DIR_EXISTS: return QObject::tr("Destination directory exists.");
    case FileOpResult::SOURCE_NOT_WRITABLE: return QObject::tr("Source file is not writable.");
    case FileOpResult::DESTINATION_NOT_WRITABLE: return QObject::tr("Destination is not writable.");
    case FileOpResult::SOURCE_DOES_NOT_EXIST: return QObject::tr("Source file does not exist.");
    case FileOpResult::DESTINATION_DOES_NOT_EXIST: return QObject::tr("Destination does not exist.");
    case FileOpResult::DIRECTORY_NOT_EMPTY: return QObject::tr("Directory is not empty.");
    case FileOpResult::SOURCE_NOT_REMOVED: return QObject::tr("Copied, but the original could not be removed.");
    case FileOpResult::NOTHING_TO_DO: return QObject::tr("Nothing to do.");
    case FileOpResult::OTHER_ERROR: return QObject::tr("Other error.");
    }
    // Unreachable while the switch covers the enum, and -Wswitch makes a new
    // value say so at compile time. {} rather than nullptr: the return type is
    // QString, and a null QString is a different object from an empty one.
    return {};
}

void FileOperations::copyFileTo(const QString &srcFilePath, const QString &destDirPath, bool force,
                                FileOpResult &result) {
    QFileInfo srcFile(srcFilePath);
    QString tmpPath;
    bool exists = false;
    // error checks
    if(destDirPath == srcFile.absolutePath()) {
        result = FileOpResult::NOTHING_TO_DO;
        return;
    }
    if(!srcFile.exists()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return;
    }
    QFileInfo destDir(destDirPath);
    if(!destDir.exists()) {
        result = FileOpResult::DESTINATION_DOES_NOT_EXIST;
        return;
    }
    if(!destDir.isWritable()) {
        result = FileOpResult::DESTINATION_NOT_WRITABLE;
        return;
    }
    QFileInfo destFile(destDirPath + "/" + srcFile.fileName());
    if(destFile.exists()) {
#ifdef Q_OS_WIN32
        if(!destFile.isWritable()) {
            result = FileOpResult::DESTINATION_NOT_WRITABLE;
            return;
        }
#endif
        if(destFile.isDir()) {
            result = FileOpResult::DESTINATION_DIR_EXISTS;
            return;
        }
        if(!force) {
            result = FileOpResult::DESTINATION_FILE_EXISTS;
            return;
        }
        tmpPath = siblingTempPath(destFile.absoluteFilePath());
        // move backup — and only claim a backup exists if the move happened
        QFile displaced(destFile.absoluteFilePath());
        if(!displaced.rename(tmpPath)) {
            result = FileOpResult::fromQt(displaced);
            return;
        }
        exists = true;
    }
    // copy
    auto srcModTime = srcFile.lastModified();
    auto srcReadTime = srcFile.lastRead();
    // the instance, not the static: its errorString is what a failure reports.
    // Scoped, so no handle of it outlives the copy into a move's source removal.
    FileOpResult copied;
    {
        QFile source(srcFile.absoluteFilePath());
        copied = source.copy(destFile.absoluteFilePath()) ? FileOpResult(FileOpResult::SUCCESS)
                                                          : FileOpResult::fromQt(source);
    }
    if(copied == FileOpResult::SUCCESS) {
        result = FileOpResult::SUCCESS;
        // restore timestamps (best effort: the copy itself already succeeded)
        QFile dstF(destFile.absoluteFilePath());
        if(dstF.open(QIODevice::ReadWrite)) {
            dstF.setFileTime(srcModTime, QFileDevice::FileModificationTime);
            dstF.setFileTime(srcReadTime, QFileDevice::FileAccessTime);
            dstF.close();
        } else {
            qWarning() << "[FileOperations] timestamp restore failed:" << dstF.errorString();
        }
        // ok; remove the backup
        if(exists)
            QFile::remove(tmpPath);
    } else {
        result = copied;
        // fail; revert — a revert that itself fails means the previous file only
        // exists as the backup, so say where it is instead of losing the trail
        QFile backup(tmpPath);
        if(exists && !backup.rename(destFile.absoluteFilePath())) {
            // the user's file is still reachable, but only at the backup path:
            // that fact rides with the copy's error, not in a log alone
            result.detail += QStringLiteral("; the overwritten file is still at ") + tmpPath + QStringLiteral(" (") +
                             backup.errorString() + QLatin1Char(')');
            qCritical() << "[FileOperations] copy failed and the backup could not be"
                        << "restored to" << destFile.absoluteFilePath() << "— it is still in" << tmpPath;
        }
    }
    return;
}

void FileOperations::moveFileTo(const QString &srcFilePath, const QString &destDirPath, bool force,
                                FileOpResult &result) {
    QFileInfo srcFile(srcFilePath);
    QString tmpPath;
    bool exists = false;
    // error checks
    if(destDirPath == srcFile.absolutePath()) {
        result = FileOpResult::NOTHING_TO_DO;
        return;
    }
    if(!srcFile.exists()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return;
    }
#ifdef Q_OS_WIN32
    if(!srcFile.isWritable()) {
        result = FileOpResult::SOURCE_NOT_WRITABLE;
        return;
    }
#endif
    QFileInfo destDir(destDirPath);
    if(!destDir.exists()) {
        result = FileOpResult::DESTINATION_DOES_NOT_EXIST;
        return;
    }
    if(!destDir.isWritable()) {
        result = FileOpResult::DESTINATION_NOT_WRITABLE;
        return;
    }
    QFileInfo destFile(destDirPath + "/" + srcFile.fileName());
    if(destFile.exists()) {
#ifdef Q_OS_WIN32
        if(!destFile.isWritable()) {
            result = FileOpResult::DESTINATION_NOT_WRITABLE;
            return;
        }
#endif
        if(destFile.isDir()) {
            result = FileOpResult::DESTINATION_DIR_EXISTS;
            return;
        }
        if(!force) {
            result = FileOpResult::DESTINATION_FILE_EXISTS;
            return;
        }
        tmpPath = siblingTempPath(destFile.absoluteFilePath());
        // move backup
        QFile displaced(destFile.absoluteFilePath());
        if(!displaced.rename(tmpPath)) {
            result = FileOpResult::fromQt(displaced);
            return;
        }
        exists = true;
    }
    // move
    auto srcModTime = srcFile.lastModified();
    auto srcReadTime = srcFile.lastRead();
    // the instance, not the static: its errorString is what a failure reports.
    // Scoped, so no handle of it outlives the copy into a move's source removal.
    FileOpResult copied;
    {
        QFile source(srcFile.absoluteFilePath());
        copied = source.copy(destFile.absoluteFilePath()) ? FileOpResult(FileOpResult::SUCCESS)
                                                          : FileOpResult::fromQt(source);
    }
    if(copied == FileOpResult::SUCCESS) {
        // The destination now holds the file. Whether the SOURCE can be removed
        // is a separate fact, and it is reported as one: the move is done at
        // the destination either way, and the old contract — undo the copy,
        // put the old destination back — threw away work the user can see
        // succeeded and answered with a generic error. A user told "moved to
        // X, but the original could not be deleted" knows exactly what is left
        // to do; a user told "Other error" after the file visibly appeared at
        // the destination knows nothing.
        //
        // The backup is only restored when the COPY failed, which is the case
        // where the destination never changed.
        FileOpResult removeResult;
        removeFile(srcFile.absoluteFilePath(), removeResult);
        if(removeResult == FileOpResult::SUCCESS) {
            result = FileOpResult::SUCCESS;
            // restore timestamps
            QFile dstF(destFile.absoluteFilePath());
            if(dstF.open(QIODevice::ReadWrite)) {
                dstF.setFileTime(srcModTime, QFileDevice::FileModificationTime);
                dstF.setFileTime(srcReadTime, QFileDevice::FileAccessTime);
                dstF.close();
            } else {
                qWarning() << "[FileOperations] timestamp restore failed:" << dstF.errorString();
            }
            // remove backup
            if(exists)
                QFile::remove(tmpPath);
            return;
        }
        // the copy stands; only the source removal failed, and its words ride
        result = removeResult;
        result.code = FileOpResult::SOURCE_NOT_REMOVED;
        if(exists)
            QFile::remove(tmpPath);
        return;
    }
    // could not COPY: the destination is untouched, so the backup goes back
    result = copied;
    QFile backup(tmpPath);
    if(exists && !backup.rename(destFile.absoluteFilePath())) {
        result.detail += QStringLiteral("; the overwritten file is still at ") + tmpPath + QStringLiteral(" (") +
                         backup.errorString() + QLatin1Char(')');
        qCritical() << "[FileOperations] copy failed and the backup could not be"
                    << "restored to" << destFile.absoluteFilePath() << "— it is still in" << tmpPath;
    }
}

void FileOperations::rename(const QString &srcFilePath, const QString &newName, bool force, FileOpResult &result) {
    QFileInfo srcFile(srcFilePath);
    // error checks
    if(!srcFile.exists()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return;
    }
#ifdef Q_OS_WIN32
    if(!srcFile.isWritable()) {
        result = FileOpResult::SOURCE_NOT_WRITABLE;
        return;
    }
#endif
    if(newName.isEmpty() || newName == srcFile.fileName()) {
        result = FileOpResult::NOTHING_TO_DO;
        return;
    }
    QString newFilePath = srcFile.absolutePath() + "/" + newName;
    QFileInfo destFile(newFilePath);
    if(destFile.exists()) {
#ifdef Q_OS_WIN32
        if(!destFile.isWritable())
            result = FileOpResult::DESTINATION_NOT_WRITABLE;
#endif
        if(destFile.isDir()) {
            result = FileOpResult::DESTINATION_DIR_EXISTS;
            return;
        }
        if(!force) {
            result = FileOpResult::DESTINATION_FILE_EXISTS;
            return;
        }
    }
    // One rename(2), which replaces an existing destination atomically. The
    // previous shape moved the destination aside under a fixed
    // "<name>_<md5>" backup, renamed the source on top, then deleted the
    // backup — three syscalls where one does, and a backup file that a
    // concurrent process could delete (the name carried no pid) and that a
    // SIGKILL could leave on disk forever.
    //
    // ::rename rather than QFile::rename because Qt's is RENAME_NOREPLACE:
    // it answers EEXIST when the destination exists, which is exactly the
    // forced-overwrite case this branch is in. The bytes of the name are
    // UTF-8 for the same reason saveWithBackup's rollback used them — that is
    // what the listing keys on.
#ifdef Q_OS_WIN
    // mingw's rename() refuses an existing destination — it has no atomic
    // replace, and the forced-overwrite case above is exactly what this call
    // exists to serve. MoveFileEx with REPLACE_EXISTING is the Win32 spelling
    // of POSIX rename(2)'s atomic replace; WRITE_THROUGH keeps the durability,
    // and the wide forms carry Unicode names directly.
    const QString fromW = srcFile.filePath();
    const QString toW = newFilePath;
    result = MoveFileExW(reinterpret_cast<const WCHAR *>(fromW.utf16()), reinterpret_cast<const WCHAR *>(toW.utf16()),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
                 ? FileOpResult(FileOpResult::SUCCESS)
                 : FileOpResult::fromWin32(GetLastError());
#else
    const QByteArray from = srcFile.filePath().toUtf8();
    const QByteArray to = newFilePath.toUtf8();
    result = ::rename(from.constData(), to.constData()) == 0 ? FileOpResult(FileOpResult::SUCCESS)
                                                             : FileOpResult::fromErrno(errno);
#endif
}

void FileOperations::moveToTrash(const QString &filePath, FileOpResult &result) {
    QFileInfo file(filePath);
    if(!file.exists()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
#ifdef Q_OS_WIN32
    } else if(!file.isWritable()) {
        result = FileOpResult::SOURCE_NOT_WRITABLE;
#endif
    } else {
        QFile target(filePath);
        result = target.moveToTrash() ? FileOpResult(FileOpResult::SUCCESS) : FileOpResult::fromQt(target);
    }
    return;
}

// Prepare the complete image before the one commit. The captured metadata
// input remains valid even when the destination is the original source path.
bool FileOperations::saveWithBackup(const QImage &image, const QString &destPath, int jpegQuality,
                                    const QByteArray &metadataSource, const std::function<bool()> &canCommit) {
    const QString ext = QFileInfo(destPath).suffix();
    int quality = 95;
    if(ext.compare("png", Qt::CaseInsensitive) == 0)
        quality = 30;
    else if(ext.compare("jpg", Qt::CaseInsensitive) == 0 || ext.compare("jpeg", Qt::CaseInsensitive) == 0)
        quality = jpegQuality;

#ifdef USE_EXIV2
    const bool prepareMetadata = !metadataSource.isEmpty();
#else
    const bool prepareMetadata = false;
#endif
    // Pixel-only saves still encode directly into QSaveFile's temporary.
    // Exiv2 needs random access, so only a metadata-bearing request stages
    // its encoding in memory. Neither Exiv2 input is a filename.
    QByteArray encoded;
    QBuffer buffer(&encoded);
    QSaveFile out(destPath);
    if(!out.open(QIODevice::WriteOnly))
        return false;
    if(prepareMetadata && !buffer.open(QIODevice::WriteOnly)) {
        out.cancelWriting();
        return false;
    }
    QIODevice *output = prepareMetadata ? static_cast<QIODevice *>(&buffer) : &out;
    if(!image.save(output, ext.toStdString().c_str(), quality)) {
        out.cancelWriting();
        return false;
    }
    if(prepareMetadata) {
        buffer.close();
        if(auto prepared = carryMetadata(metadataSource, encoded, /*resetOrientation=*/true))
            encoded = std::move(*prepared);
        if(out.write(encoded) != encoded.size()) {
            out.cancelWriting();
            return false;
        }
    }
    // This is after encoding AND metadata assembly. A refused commit leaves
    // the old destination byte-identical; no post-commit writer can bypass it.
    if(canCommit && !canCommit()) {
        out.cancelWriting();
        return false;
    }
    return out.commit();
}

// Copy EXIF, XMP and IPTC as whole blocks. All three, because they are
// independent: EXIF holds the camera and GPS, XMP holds ratings and tags (what
// Lightroom and darktable write), IPTC holds keywords and captions. Carrying
// only EXIF would move a third of the metadata and call it preserved.
//
// Whole blocks rather than a tag whitelist: deleting individual tags leaves
// dangling IFD pointers behind (drop GPSLatitude and Exif.Image.GPSTag still
// points at an empty GPS IFD — measured on a real fixture), and a whitelist
// drops more than it keeps. The only tag that must change is Orientation.
std::optional<QByteArray> FileOperations::carryMetadata(const QByteArray &source, const QByteArray &pixels,
                                                        bool resetOrientation) {
#ifdef USE_EXIV2
    if(source.isEmpty() || pixels.isEmpty())
        return std::nullopt;
    try {
        const std::unique_ptr<Exiv2::Image> from =
            Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(source.constData()), source.size());
        if(!from)
            return std::nullopt;
        from->readMetadata();
        if(from->exifData().empty() && from->xmpData().empty() && from->iptcData().empty())
            return std::nullopt;

        const std::unique_ptr<Exiv2::Image> to =
            Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(pixels.constData()), pixels.size());
        if(!to)
            return std::nullopt;
        to->readMetadata();
        to->setExifData(from->exifData());
        to->setXmpData(from->xmpData());
        to->setIptcData(from->iptcData());
        if(resetOrientation) {
            Exiv2::ExifData &exif = to->exifData();
            auto it = exif.findKey(Exiv2::ExifKey("Exif.Image.Orientation"));
            if(it != exif.end())
                it->setValue("1"); // normal: the pixels already carry the rotation
            // the XMP twin: Lightroom-class tools sync tiff:Orientation into the
            // XMP block, and a stale one would double-rotate in XMP-respecting
            // viewers too. Absent = end = no touch, same as the EXIF reset
            auto xmpOrientation = to->xmpData().findKey(Exiv2::XmpKey("Xmp.tiff.Orientation"));
            if(xmpOrientation != to->xmpData().end())
                xmpOrientation->setValue("1");
        }
        // MemIo writes to its own storage. Copy the complete result before
        // destroying Exiv2; the caller's pixel encoding remains a safe fallback.
        to->writeMetadata();
        const auto size = to->io().size();
        if(size == 0 || static_cast<quint64>(size) > static_cast<quint64>(std::numeric_limits<qsizetype>::max()))
            return std::nullopt;
        const auto *data = to->io().mmap();
        if(!data)
            return std::nullopt;
        return QByteArray(reinterpret_cast<const char *>(data), static_cast<qsizetype>(size));
    } catch(const Exiv2::Error &e) {
        // Keep the untouched pixel encoding if this format or metadata block
        // cannot be rewritten. Nothing has been committed to the destination.
        qDebug() << "[FileOperations] metadata carry failed:" << e.what();
        return std::nullopt;
    }
#else
    Q_UNUSED(source)
    Q_UNUSED(pixels)
    Q_UNUSED(resetOrientation)
    return std::nullopt;
#endif
}

bool FileOperations::createSymlink(const QString &target, const QString &linkPath) {
#ifndef Q_OS_WIN32
    return QFile::link(target, linkPath);
#else
    // The unprivileged-create flag is accepted since Windows 10 build 14972;
    // older builds reject it outright with ERROR_INVALID_PARAMETER, so fall
    // back to the plain call and let the privilege error speak for itself.
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
    const DWORD dirFlag = QFileInfo(target).isDir() ? DWORD{SYMBOLIC_LINK_FLAG_DIRECTORY} : DWORD{0};
    const DWORD unprivFlag = DWORD{SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE};
    const QString linkName = QDir::toNativeSeparators(linkPath);
    const QString targetName = QDir::toNativeSeparators(target);
    if(::CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(linkName.utf16()), reinterpret_cast<LPCWSTR>(targetName.utf16()),
                             dirFlag | unprivFlag))
        return true;
    if(::GetLastError() == ERROR_INVALID_PARAMETER)
        return ::CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(linkName.utf16()),
                                     reinterpret_cast<LPCWSTR>(targetName.utf16()), dirFlag) != 0;
    return false;
#endif
}

FileOpResult FileOperations::removeSymlink(const QString &linkPath) {
    // QFile::remove unlinks the symlink itself on every platform (verified on
    // Linux: the target's contents survive). It is the whole answer there.
    QFile link(linkPath);
    if(link.remove())
        return FileOpResult::SUCCESS;
#ifdef _WIN32
    // A DIRECTORY symlink is a reparse point, and QFile::remove can answer
    // ACCESS_DENIED on one. RemoveDirectoryW's documented contract is exactly
    // what a link removal needs: it removes the specified link regardless of
    // whether the target is empty, and never touches the target.
    if(::RemoveDirectoryW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(linkPath).utf16())) != 0)
        return FileOpResult::SUCCESS;
    return FileOpResult::fromWin32(::GetLastError());
#else
    return FileOpResult::fromQt(link);
#endif
}
