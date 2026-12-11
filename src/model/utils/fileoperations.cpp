#include "fileoperations.h"

#include "utils/stuff.h"
#include "utils/fileprimitives.h"

static_assert(int(FileOpResult::SUCCESS) == int(EngineFilePrimitives::ResultCode::Success));
static_assert(int(FileOpResult::DESTINATION_FILE_EXISTS) ==
              int(EngineFilePrimitives::ResultCode::DestinationFileExists));
static_assert(int(FileOpResult::DESTINATION_DIR_EXISTS) == int(EngineFilePrimitives::ResultCode::DestinationDirExists));
static_assert(int(FileOpResult::SOURCE_NOT_WRITABLE) == int(EngineFilePrimitives::ResultCode::SourceNotWritable));
static_assert(int(FileOpResult::DESTINATION_NOT_WRITABLE) ==
              int(EngineFilePrimitives::ResultCode::DestinationNotWritable));
static_assert(int(FileOpResult::SOURCE_DOES_NOT_EXIST) == int(EngineFilePrimitives::ResultCode::SourceDoesNotExist));
static_assert(int(FileOpResult::DESTINATION_DOES_NOT_EXIST) ==
              int(EngineFilePrimitives::ResultCode::DestinationDoesNotExist));
static_assert(int(FileOpResult::DIRECTORY_NOT_EMPTY) == int(EngineFilePrimitives::ResultCode::DirectoryNotEmpty));
static_assert(int(FileOpResult::NOTHING_TO_DO) == int(EngineFilePrimitives::ResultCode::NothingToDo));
static_assert(int(FileOpResult::SOURCE_NOT_REMOVED) == int(EngineFilePrimitives::ResultCode::SourceNotRemoved));
static_assert(int(FileOpResult::OTHER_ERROR) == int(EngineFilePrimitives::ResultCode::OtherError));

#include <QBuffer>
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

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

#include <cerrno>
#include <limits>
#include <utility>

namespace {
FileOpResult transactionResult(const EngineFilePrimitives::Result &native, bool *sourceRemoved = nullptr,
                               QString *resultPath = nullptr) {
    FileOpResult result(static_cast<FileOpResult::Code>(native.code));
    result.nativeError = native.nativeError;
    result.detail = native.detail;
    if(sourceRemoved)
        *sourceRemoved = native.sourceRemoved;
    if(resultPath)
        *resultPath = native.path;
    return result;
}
}

FileOpResult renameNoReplace(const QString &source, const QString &destination) {
    return transactionResult(
        EngineFilePrimitives::displace(EngineFilePrimitives::DisplaceOperation::RenameNoReplace, source, destination));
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

FileOpResult FileOperations::restoreEntryTimestamps(const QString &path, const QDateTime &modified,
                                                    const QDateTime &accessed) {
    if(!modified.isValid() || !accessed.isValid()) {
        FileOpResult result;
        result.detail = QStringLiteral("Cannot restore invalid timestamps: ") + path;
        return result;
    }
    return transactionResult(
        EngineFilePrimitives::restoreTimestamps(path, modified.toMSecsSinceEpoch(), accessed.toMSecsSinceEpoch()));
}

// The legacy directory-model entry points preserve their copy/remove semantics,
// while the filesystem transaction itself is owned by the Rust backend.
void FileOperations::copyFileTo(const QString &srcFilePath, const QString &destDirPath, bool force,
                                FileOpResult &result) {
    const QFileInfo source(srcFilePath);
    const QString destination = QDir(destDirPath).filePath(source.fileName());
    result = transactionResult(EngineFilePrimitives::transfer(
        srcFilePath, destination, EngineFilePrimitives::TransferOperation::LegacyCopyToDirectory, force));
}

void FileOperations::moveFileTo(const QString &srcFilePath, const QString &destDirPath, bool force,
                                FileOpResult &result) {
    const QFileInfo source(srcFilePath);
    const QString destination = QDir(destDirPath).filePath(source.fileName());
    result = transactionResult(EngineFilePrimitives::transfer(
        srcFilePath, destination, EngineFilePrimitives::TransferOperation::LegacyCopyRemoveMove, force));
}

FileOpResult FileOperations::backupEntry(const QString &path, QString &backupPath) {
    const auto native = EngineFilePrimitives::displace(EngineFilePrimitives::DisplaceOperation::Backup, path);
    return transactionResult(native, nullptr, &backupPath);
}

FileOpResult FileOperations::restoreBackup(const QString &backupPath, const QString &path) {
    return transactionResult(
        EngineFilePrimitives::displace(EngineFilePrimitives::DisplaceOperation::Restore, backupPath, path));
}

FileOpResult FileOperations::removeEntry(const QString &path, bool retryReadOnly) {
    const QFileInfo info(path);
    if(info.isSymLink())
        return removeSymlink(path);
    FileOpResult result;
    if(info.isDir()) {
        removeDir(path, false, result);
    } else {
        removeFile(path, result);
        if(retryReadOnly && result != FileOpResult::SUCCESS && info.isFile()) {
            const QFile::Permissions permissions = info.permissions();
            if(!(permissions & QFile::WriteUser)) {
                // Match QDir::removeRecursively's retry for a read-only child,
                // while leaving a retained file's permissions unchanged on failure.
                QFile file(path);
                if(!file.setPermissions(permissions | QFile::WriteUser))
                    return FileOpResult::fromQt(file);
                if(file.remove())
                    return FileOpResult::SUCCESS;
                result = FileOpResult::fromQt(file);
                if(!file.setPermissions(permissions))
                    result.detail += QStringLiteral("; could not restore original permissions: ") + file.errorString();
            }
        }
    }
    return result;
}

FileOpResult FileOperations::renameDirectoryToPath(const QString &sourcePath, const QString &destinationPath) {
    const QFileInfo source(sourcePath);
    if(source.isSymLink() || !source.exists())
        return FileOpResult::SOURCE_DOES_NOT_EXIST;
    if(!source.isDir()) {
        FileOpResult result;
        result.detail = QStringLiteral("A directory rename requires a real directory: ") + sourcePath;
        return result;
    }
    const QFileInfo parent(QFileInfo(destinationPath).absolutePath());
    if(!parent.exists() || !parent.isDir())
        return FileOpResult::DESTINATION_DOES_NOT_EXIST;
    if(!parent.isWritable())
        return FileOpResult::DESTINATION_NOT_WRITABLE;
    return renameNoReplace(sourcePath, destinationPath);
}

bool FileOperations::isCrossDeviceError(const FileOpResult &result) {
#ifdef Q_OS_WIN
    return result.nativeError == ERROR_NOT_SAME_DEVICE;
#else
    return result.nativeError == EXDEV;
#endif
}

FileOpResult FileOperations::transferEntryToPath(const QString &sourcePath, const QString &destinationPath, bool move,
                                                 bool overwrite, bool *sourceRemoved) {
    return transferEntry(sourcePath, destinationPath, move ? EntryOperation::Move : EntryOperation::Copy, overwrite,
                         sourceRemoved);
}

FileOpResult FileOperations::renameEntryToPath(const QString &sourcePath, const QString &destinationPath,
                                               bool overwrite, bool *sourceRemoved) {
    return transferEntry(sourcePath, destinationPath, EntryOperation::Rename, overwrite, sourceRemoved);
}

FileOpResult FileOperations::transferEntry(const QString &sourcePath, const QString &destinationPath,
                                           EntryOperation operation, bool overwrite, bool *sourceRemoved) {
    auto transferOperation = EngineFilePrimitives::TransferOperation::Copy;
    switch(operation) {
    case EntryOperation::Copy: transferOperation = EngineFilePrimitives::TransferOperation::Copy; break;
    case EntryOperation::Move: transferOperation = EngineFilePrimitives::TransferOperation::Move; break;
    case EntryOperation::Rename: transferOperation = EngineFilePrimitives::TransferOperation::Rename; break;
    }
    return transactionResult(EngineFilePrimitives::transfer(sourcePath, destinationPath, transferOperation, overwrite),
                             sourceRemoved);
}

void FileOperations::moveToTrash(const QString &filePath, FileOpResult &result) {
    QFileInfo file(filePath);
    if(!file.exists() && !file.isSymLink()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
#ifdef Q_OS_WIN32
    } else if(!file.isSymLink() && !file.isWritable()) {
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
