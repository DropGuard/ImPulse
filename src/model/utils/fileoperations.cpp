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

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <linux/fs.h>
#include <sys/syscall.h>
#endif

#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

#include <atomic>
#include <cerrno>
#include <cstdio> // ::rename — the atomic step in rename()
#include <filesystem>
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

// Move one directory entry without ever replacing an existing destination.
// There is deliberately no check-then-rename or QFile fallback: either races
// with another creator or may copy through a dangling symlink on some Qt paths.
FileOpResult renameNoReplace(const QString &source, const QString &destination) {
#ifdef Q_OS_WIN
    const QString from = QDir::toNativeSeparators(source);
    const QString to = QDir::toNativeSeparators(destination);
    if(MoveFileExW(reinterpret_cast<LPCWSTR>(from.utf16()), reinterpret_cast<LPCWSTR>(to.utf16()),
                   MOVEFILE_WRITE_THROUGH))
        return FileOpResult::SUCCESS;
    return FileOpResult::fromWin32(GetLastError());
#elif defined(Q_OS_LINUX) && defined(SYS_renameat2)
    const QByteArray from = QFile::encodeName(source);
    const QByteArray to = QFile::encodeName(destination);
    if(::syscall(SYS_renameat2, AT_FDCWD, from.constData(), AT_FDCWD, to.constData(), RENAME_NOREPLACE) == 0)
        return FileOpResult::SUCCESS;
    return FileOpResult::fromErrno(errno);
#else
    Q_UNUSED(source);
    Q_UNUSED(destination);
    FileOpResult result;
    result.detail = QStringLiteral("No-replace rename is unsupported on this platform.");
    return result;
#endif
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

// ---- the copy-shaped front refusals, spelled once --------------------------
// copyFileTo and moveFileTo answer the same refusals in the same order; each
// helper returns true when it has set result. They are split source-side from
// destination-side so moveFileTo can slot its Win32 source-writability probe
// between them, exactly where it has always sat.

static bool refusedSourceSide(const QFileInfo &srcFile, const QString &destDirPath, FileOpResult &result) {
    if(destDirPath == srcFile.absolutePath()) {
        result = FileOpResult::NOTHING_TO_DO;
        return true;
    }
    if(!srcFile.exists()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return true;
    }
    return false;
}

static bool refusedDestinationSide(const QFileInfo &destDir, FileOpResult &result) {
    if(!destDir.exists()) {
        result = FileOpResult::DESTINATION_DOES_NOT_EXIST;
        return true;
    }
    if(!destDir.isWritable()) {
        result = FileOpResult::DESTINATION_NOT_WRITABLE;
        return true;
    }
    return false;
}

// The destination collision: Win32's writability probe, the directory
// refusal, the force gate and — with force — the displacement of the old
// file under a sibling temp name. A backup is claimed only after the
// displacement succeeded: it exists only while the temp does.
static bool refusedCollisionOrDisplaced(const QFileInfo &destFile, bool force, QString &tmpPath, bool &backedUp,
                                        FileOpResult &result) {
    // exists() follows links; retain a dangling link as a collision so force
    // displaces the link itself instead of letting a copy open its target.
    if(!destFile.exists() && !destFile.isSymLink())
        return false;
#ifdef Q_OS_WIN32
    if(destFile.exists() && !destFile.isWritable()) {
        result = FileOpResult::DESTINATION_NOT_WRITABLE;
        return true;
    }
#endif
    if(destFile.isDir()) {
        result = FileOpResult::DESTINATION_DIR_EXISTS;
        return true;
    }
    if(!force) {
        result = FileOpResult::DESTINATION_FILE_EXISTS;
        return true;
    }
    result = FileOperations::backupEntry(destFile.absoluteFilePath(), tmpPath);
    if(result != FileOpResult::SUCCESS)
        return true;
    backedUp = true;
    return false;
}

// The copy both shapes share. The stamps ride out because a move restores
// them only after its source removal has succeeded — by then the source is
// gone, so reading it there would answer nothing. Scoped QFile: the
// instance's errorString is what a failure reports, and no handle of it
// outlives the copy into a move's source removal.
static FileOpResult copyOnto(const QFileInfo &srcFile, const QFileInfo &destFile, QDateTime &srcModTime,
                             QDateTime &srcReadTime) {
    srcModTime = srcFile.lastModified();
    srcReadTime = srcFile.lastRead();
    FileOpResult copied;
    {
        QFile source(srcFile.absoluteFilePath());
        copied = source.copy(destFile.absoluteFilePath()) ? FileOpResult(FileOpResult::SUCCESS)
                                                          : FileOpResult::fromQt(source);
    }
    return copied;
}

FileOpResult FileOperations::restoreEntryTimestamps(const QString &path, const QDateTime &modified,
                                                    const QDateTime &accessed) {
    if(!modified.isValid() || !accessed.isValid()) {
        FileOpResult result;
        result.detail = QStringLiteral("Cannot restore invalid timestamps: ") + path;
        return result;
    }
#ifdef Q_OS_WIN
    constexpr qint64 epochMillis = 11644473600000LL;
    constexpr qint64 lastMillis = qint64(std::numeric_limits<quint64>::max() / 10000) - epochMillis;
    const auto fileTime = [](qint64 millis) {
        ULARGE_INTEGER ticks;
        ticks.QuadPart = quint64(millis + epochMillis) * 10000;
        return FILETIME{ticks.LowPart, ticks.HighPart};
    };
    const qint64 modifiedMillis = modified.toMSecsSinceEpoch();
    const qint64 accessedMillis = accessed.toMSecsSinceEpoch();
    if(modifiedMillis < -epochMillis || modifiedMillis > lastMillis || accessedMillis < -epochMillis ||
       accessedMillis > lastMillis)
        return FileOpResult::fromWin32(ERROR_INVALID_PARAMETER);
    const QString native = QDir::toNativeSeparators(path);
    const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), FILE_WRITE_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if(handle == INVALID_HANDLE_VALUE)
        return FileOpResult::fromWin32(GetLastError());
    const auto closeHandle = qScopeGuard([handle] {
        CloseHandle(handle);
    });
    const FILETIME writeTime = fileTime(modifiedMillis);
    const FILETIME accessTime = fileTime(accessedMillis);
    if(!SetFileTime(handle, nullptr, &accessTime, &writeTime))
        return FileOpResult::fromWin32(GetLastError());
#elif defined(Q_OS_UNIX)
    const auto timespecFor = [](const QDateTime &time) {
        const qint64 millis = time.toMSecsSinceEpoch();
        const qint64 seconds = time.toSecsSinceEpoch();
        return timespec{time_t(seconds), long((millis - seconds * 1000) * 1000000)};
    };
    const timespec times[2] = {timespecFor(accessed), timespecFor(modified)};
    const QByteArray native = QFile::encodeName(path);
    if(::utimensat(AT_FDCWD, native.constData(), times, AT_SYMLINK_NOFOLLOW) != 0)
        return FileOpResult::fromErrno(errno);
#else
    FileOpResult result;
    result.detail = QStringLiteral("Restoring timestamps is unsupported on this platform: ") + path;
    return result;
#endif
    return FileOpResult::SUCCESS;
}

// The bytes already landed: a metadata failure is a warning attached to that
// outcome, never a failure claiming that the destination was not written.
static void retainTimestampWarning(FileOpResult &result, const QString &path, const QDateTime &modified,
                                   const QDateTime &accessed) {
    const FileOpResult stamped = FileOperations::restoreEntryTimestamps(path, modified, accessed);
    if(stamped != FileOpResult::SUCCESS) {
        if(!result.detail.isEmpty())
            result.detail += QStringLiteral("; ");
        result.detail +=
            QStringLiteral("Could not restore timestamps for ") + path + QStringLiteral(": ") + stamped.detail;
    }
}

// the failed copy's tail: the destination never changed, so the backup goes
// back. A revert that itself fails means the previous file only exists as
// the backup — that fact rides with the copy's error, not in a log alone.
static void restoreDisplacedOrReport(const QString &tmpPath, const QFileInfo &destFile, bool backedUp,
                                     FileOpResult &result) {
    if(!backedUp)
        return;
    const FileOpResult restored = FileOperations::restoreBackup(tmpPath, destFile.absoluteFilePath());
    if(restored != FileOpResult::SUCCESS) {
        result.detail += QStringLiteral("; ") + restored.detail;
        qCritical() << "[FileOperations] copy failed and the backup could not be restored to"
                    << destFile.absoluteFilePath() << "— it is still in" << tmpPath;
    }
}

void FileOperations::copyFileTo(const QString &srcFilePath, const QString &destDirPath, bool force,
                                FileOpResult &result) {
    QFileInfo srcFile(srcFilePath);
    QString tmpPath;
    bool backedUp = false;
    if(refusedSourceSide(srcFile, destDirPath, result))
        return;
    QFileInfo destDir(destDirPath);
    if(refusedDestinationSide(destDir, result))
        return;
    QFileInfo destFile(destDirPath + "/" + srcFile.fileName());
    if(refusedCollisionOrDisplaced(destFile, force, tmpPath, backedUp, result))
        return;
    QDateTime srcModTime, srcReadTime;
    const FileOpResult copied = copyOnto(srcFile, destFile, srcModTime, srcReadTime);
    if(copied != FileOpResult::SUCCESS) {
        result = copied;
        restoreDisplacedOrReport(tmpPath, destFile, backedUp, result);
        return;
    }
    result = FileOpResult::SUCCESS;
    retainTimestampWarning(result, destFile.absoluteFilePath(), srcModTime, srcReadTime);
    if(backedUp) {
        const FileOpResult removed = FileOperations::removeEntry(tmpPath);
        if(removed != FileOpResult::SUCCESS)
            result.detail += QStringLiteral("; the previous destination is preserved at ") + tmpPath +
                             QStringLiteral(": ") + removed.detail;
    }
}

void FileOperations::moveFileTo(const QString &srcFilePath, const QString &destDirPath, bool force,
                                FileOpResult &result) {
    QFileInfo srcFile(srcFilePath);
    QString tmpPath;
    bool backedUp = false;
    if(refusedSourceSide(srcFile, destDirPath, result))
        return;
#ifdef Q_OS_WIN32
    // a read-only source cannot be deleted once the copy has landed, so the
    // refusal comes before any byte moves
    if(!srcFile.isWritable()) {
        result = FileOpResult::SOURCE_NOT_WRITABLE;
        return;
    }
#endif
    QFileInfo destDir(destDirPath);
    if(refusedDestinationSide(destDir, result))
        return;
    QFileInfo destFile(destDirPath + "/" + srcFile.fileName());
    if(refusedCollisionOrDisplaced(destFile, force, tmpPath, backedUp, result))
        return;
    QDateTime srcModTime, srcReadTime;
    const FileOpResult copied = copyOnto(srcFile, destFile, srcModTime, srcReadTime);
    if(copied != FileOpResult::SUCCESS) {
        result = copied;
        restoreDisplacedOrReport(tmpPath, destFile, backedUp, result);
        return;
    }
    // The destination now holds the file. Whether the SOURCE can be removed
    // is a separate fact, and it is reported as one: the move is done at
    // the destination either way, and the old contract — undo the copy,
    // put the old destination back — threw away work the user can see
    // succeeded and answered with a generic error. A user told "moved to
    // X, but the original could not be deleted" knows exactly what is left
    // to do; a user told "Other error" after the file visibly appeared at
    // the destination knows nothing.
    FileOpResult removeResult;
    removeFile(srcFile.absoluteFilePath(), removeResult);
    if(removeResult == FileOpResult::SUCCESS) {
        result = FileOpResult::SUCCESS;
        retainTimestampWarning(result, destFile.absoluteFilePath(), srcModTime, srcReadTime);
        if(backedUp) {
            const FileOpResult removed = FileOperations::removeEntry(tmpPath);
            if(removed != FileOpResult::SUCCESS)
                result.detail += QStringLiteral("; the previous destination is preserved at ") + tmpPath +
                                 QStringLiteral(": ") + removed.detail;
        }
        return;
    }
    // The copy stands; only source removal failed. Timestamp errors remain
    // warnings on the factual SOURCE_NOT_REMOVED outcome.
    result = removeResult;
    result.code = FileOpResult::SOURCE_NOT_REMOVED;
    retainTimestampWarning(result, destFile.absoluteFilePath(), srcModTime, srcReadTime);
    if(backedUp) {
        const FileOpResult removed = FileOperations::removeEntry(tmpPath);
        if(removed != FileOpResult::SUCCESS)
            result.detail += QStringLiteral("; the previous destination is preserved at ") + tmpPath +
                             QStringLiteral(": ") + removed.detail;
    }
}

FileOpResult FileOperations::backupEntry(const QString &path, QString &backupPath) {
    backupPath.clear();
    const QFileInfo info(path);
    if(!info.exists() && !info.isSymLink())
        return FileOpResult::SOURCE_DOES_NOT_EXIST;
    if(info.isDir() && !info.isSymLink())
        return FileOpResult::DESTINATION_DIR_EXISTS;
    if(!info.isSymLink() && !info.isFile()) {
        FileOpResult result;
        result.detail = QStringLiteral("Unsupported entry type cannot be backed up: ") + path;
        return result;
    }
    const QString candidate = siblingTempPath(path);
    const FileOpResult renamed = renameNoReplace(path, candidate);
    if(renamed != FileOpResult::SUCCESS)
        return renamed;
    backupPath = candidate;
    return FileOpResult::SUCCESS;
}

FileOpResult FileOperations::restoreBackup(const QString &backupPath, const QString &path) {
    const QFileInfo info(backupPath);
    if(!info.exists() && !info.isSymLink())
        return FileOpResult::SOURCE_DOES_NOT_EXIST;
    if(info.isDir() && !info.isSymLink())
        return FileOpResult::DESTINATION_DIR_EXISTS;
    if(!info.isSymLink() && !info.isFile()) {
        FileOpResult result;
        result.detail = QStringLiteral("Unsupported entry type cannot be restored: ") + backupPath;
        return result;
    }
    FileOpResult result = renameNoReplace(backupPath, path);
    if(result != FileOpResult::SUCCESS)
        result.detail += QStringLiteral("; the original destination is preserved at ") + backupPath;
    return result;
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
    if(sourceRemoved)
        *sourceRemoved = false;
    const QFileInfo source(sourcePath);
    const QFileInfo destination(destinationPath);
    if(!source.exists() && !source.isSymLink())
        return FileOpResult::SOURCE_DOES_NOT_EXIST;
    if(!source.isSymLink() && !source.isFile()) {
        FileOpResult result;
        result.detail = source.isDir() ? QStringLiteral("A directory requires the file-operation service.")
                                       : QStringLiteral("Unsupported source entry type: ") + sourcePath;
        return result;
    }
    // Existing copy/move-to-directory calls treat any transfer back into the
    // source directory as a no-op. Compare real files' resolved identities too,
    // but never follow a symlink as the copied entry.
    if(source.absoluteFilePath() == destination.absoluteFilePath() ||
       (!source.isSymLink() && !destination.isSymLink() && destination.exists() &&
        source.canonicalFilePath() == destination.canonicalFilePath()))
        return FileOpResult::NOTHING_TO_DO;
#ifdef Q_OS_WIN32
    if(move && !source.isSymLink() && !source.isWritable())
        return FileOpResult::SOURCE_NOT_WRITABLE;
#endif
    const QFileInfo parent(destination.absolutePath());
    if(!parent.exists() || !parent.isDir())
        return FileOpResult::DESTINATION_DOES_NOT_EXIST;
    if(!parent.isWritable())
        return FileOpResult::DESTINATION_NOT_WRITABLE;

    const bool destinationEntryExists = destination.exists() || destination.isSymLink();
    if(destinationEntryExists) {
#ifdef Q_OS_WIN32
        if(destination.exists() && !destination.isWritable())
            return FileOpResult::DESTINATION_NOT_WRITABLE;
#endif
        if(destination.isDir() && !destination.isSymLink())
            return FileOpResult::DESTINATION_DIR_EXISTS;
        if(!overwrite)
            return FileOpResult::DESTINATION_FILE_EXISTS;
    }

    QString backupPath;
    if(destinationEntryExists) {
        const FileOpResult displaced = backupEntry(destinationPath, backupPath);
        if(displaced != FileOpResult::SUCCESS)
            return displaced;
    }

    FileOpResult transferred(FileOpResult::SUCCESS);
    if(move)
        transferred = renameNoReplace(sourcePath, destinationPath);
    const bool renamed = move && transferred == FileOpResult::SUCCESS;
    if(renamed && sourceRemoved)
        *sourceRemoved = true;
    const bool crossDevice = isCrossDeviceError(transferred);
    QDateTime modified, accessed;
    // A denied or unsupported rename is final. In particular, copying after a
    // sharing/permission failure could leave a second copy the user never asked
    // for. Only a different device requires copy/remove semantics.
    if(!move || crossDevice) {
        if(source.isSymLink()) {
            // copy_symlink preserves a relative link verbatim. symLinkTarget()
            // expands it to an absolute path and would change a copied tree.
#ifdef Q_OS_WIN
            const std::filesystem::path from(sourcePath.toStdWString());
            const std::filesystem::path to(destinationPath.toStdWString());
#else
            const auto from = std::filesystem::u8path(sourcePath.toUtf8().constData());
            const auto to = std::filesystem::u8path(destinationPath.toUtf8().constData());
#endif
            std::error_code error;
            std::filesystem::copy_symlink(from, to, error);
#ifdef Q_OS_WIN
            transferred = error ? FileOpResult::fromWin32(error.value()) : FileOpResult(FileOpResult::SUCCESS);
#else
            transferred = error ? FileOpResult::fromErrno(error.value()) : FileOpResult(FileOpResult::SUCCESS);
#endif
        } else {
            transferred = copyOnto(source, destination, modified, accessed);
        }
    }

    if(transferred != FileOpResult::SUCCESS) {
        if(!backupPath.isEmpty()) {
            const FileOpResult restored = restoreBackup(backupPath, destinationPath);
            if(restored != FileOpResult::SUCCESS)
                transferred.detail += QStringLiteral("; ") + restored.detail;
        }
        return transferred;
    }

    FileOpResult result(FileOpResult::SUCCESS);
    if(!renamed && !source.isSymLink())
        retainTimestampWarning(result, destinationPath, modified, accessed);
    if(move && !renamed) {
        const FileOpResult removed = removeEntry(sourcePath);
        if(removed == FileOpResult::SUCCESS && sourceRemoved)
            *sourceRemoved = true;
        if(removed != FileOpResult::SUCCESS) {
            result.code = FileOpResult::SOURCE_NOT_REMOVED;
            if(!removed.detail.isEmpty()) {
                if(!result.detail.isEmpty())
                    result.detail.prepend(QStringLiteral("; "));
                result.detail.prepend(removed.detail);
            }
        }
    }
    if(!backupPath.isEmpty()) {
        const FileOpResult removed = removeEntry(backupPath);
        if(removed != FileOpResult::SUCCESS) {
            if(result == FileOpResult::SUCCESS)
                result.code = FileOpResult::OTHER_ERROR;
            if(!result.detail.isEmpty())
                result.detail += QStringLiteral("; ");
            result.detail += QStringLiteral("The previous destination is preserved at ") + backupPath +
                             QStringLiteral(": ") + removed.detail;
        }
    }
    return result;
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
        // no writability probe here, unlike the copy shape: the displacement
        // the copy performs needs the destination writable up front, while
        // the atomic replace reports the real error when the write is refused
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
