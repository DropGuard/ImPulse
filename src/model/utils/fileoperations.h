#pragma once

#include <functional>
#include <optional>
#include <ostream>

#include <QByteArray>
#include <QDebug>
#include <QString>
#include <QFileDevice>
#include <QFileInfo>
#include <QDir>
#include <QDateTime>
#include <QStandardPaths>
#include <QtGlobal>

class QFile;
class QImage;

#ifdef Q_OS_WIN32
#include "windows.h"
#endif

// The outcome of a file operation. A refusal (a collision, a missing source)
// is a code alone; a failure the platform reported carries what it said: the
// OS error number when the OS call was ours (errno, GetLastError, captured
// right after it), Qt's error text when Qt made the call - a GetLastError read
// after a Qt call would be a guess. "Other error." alone was the whole log line
// when the Windows rename regression first ran; the sharing violation (32)
// behind it took a probe build to see.
//
// The codes stay unscoped and nested, so FileOpResult::SUCCESS, a switch, ==
// and `result = FileOpResult::X` read as they did when this was an enum. A
// value type with public fields, so no m_ prefix (the naming rule in .clang-tidy).
struct FileOpResult {
    enum Code {
        SUCCESS,
        DESTINATION_FILE_EXISTS,
        DESTINATION_DIR_EXISTS,
        SOURCE_NOT_WRITABLE,
        DESTINATION_NOT_WRITABLE,
        SOURCE_DOES_NOT_EXIST,
        DESTINATION_DOES_NOT_EXIST,
        DIRECTORY_NOT_EMPTY,
        NOTHING_TO_DO, // todo: maybe just return SUCCESS?
        // A copy/remove move landed the copy but could not remove the source:
        // the file exists at BOTH paths. The caller must report that state
        // rather than a failure that contradicts the visible destination.
        SOURCE_NOT_REMOVED,
        OTHER_ERROR
    };
    // OTHER_ERROR by default: a result nobody assigned never reads as success
    Code code = OTHER_ERROR;
    // the OS error number; 0 when no OS call of ours reported one
    int nativeError = 0;
    // what the platform said, tagged with its source; empty for a refusal
    QString detail;

    // implicit on purpose: a Code is a result without detail
    FileOpResult(Code c = OTHER_ERROR) : code(c) { // NOLINT(google-explicit-constructor)
    }
    operator Code() const { // NOLINT(google-explicit-constructor)
        return code;
    }
    static FileOpResult fromErrno(int error);
    static FileOpResult fromWin32(unsigned long error);
    static FileOpResult fromQt(const QFileDevice &file);

    friend bool operator==(const FileOpResult &result, Code c) {
        return result.code == c;
    }
    friend bool operator!=(const FileOpResult &result, Code c) {
        return result.code != c;
    }
    // what a failed EXPECT_EQ prints: the code and the platform's words
    friend void PrintTo(const FileOpResult &result, std::ostream *os) {
        *os << "FileOpResult(" << int(result.code);
        if(!result.detail.isEmpty())
            *os << ", " << result.detail.toStdString();
        *os << ")";
    }
};

class FileOperations {
    enum class EntryOperation {
        Copy,
        Move,
        Rename
    };
    static FileOpResult transferEntry(const QString &sourcePath, const QString &destinationPath,
                                      EntryOperation operation, bool overwrite, bool *sourceRemoved);

  public:
    static void copyFileTo(const QString &srcFilePath, const QString &destDirPath, bool force, FileOpResult &result);
    static void moveFileTo(const QString &srcFilePath, const QString &destDirPath, bool force, FileOpResult &result);
    // A single regular file or symlink, never its target. Moves try a native
    // no-replace rename first; only cross-device moves copy then remove. Forced
    // replacement restores the displaced destination if the transfer cannot land.
    // sourceRemoved reports the completed filesystem action independently of
    // later backup-cleanup errors. It remains false until the source is removed.
    static FileOpResult transferEntryToPath(const QString &sourcePath, const QString &destinationPath, bool move,
                                            bool overwrite, bool *sourceRemoved = nullptr);
    // Move one real directory without replacing an existing destination. This
    // is a native-only primitive: callers may fall back to a recursive copy
    // only when its result carries the platform's cross-device error.
    static FileOpResult renameDirectoryToPath(const QString &sourcePath, const QString &destinationPath);
    static bool isCrossDeviceError(const FileOpResult &result);
    // The backup name is claimed by a no-replace rename; failure leaves the
    // entry at its original path. Only files and links may be displaced.
    static FileOpResult backupEntry(const QString &path, QString &backupPath);
    static FileOpResult restoreBackup(const QString &backupPath, const QString &path);
    // A recursive deletion may retry a read-only child like QDir::removeRecursively;
    // selected files and transfer cleanup keep the default refusal policy.
    static FileOpResult removeEntry(const QString &path, bool retryReadOnly = false);
    // Restore metadata without opening file contents for writing. Handles regular
    // files and directories, and returns the failing native call's detail.
    static FileOpResult restoreEntryTimestamps(const QString &path, const QDateTime &modified,
                                               const QDateTime &accessed);
    // Rename one file, directory or symlink entry without copying or merging.
    // Forced replacement uses the same recoverable displacement as transfers.
    static FileOpResult renameEntryToPath(const QString &sourcePath, const QString &destinationPath,
                                          bool overwrite = false, bool *sourceRemoved = nullptr);
    static void removeFile(const QString &filePath, FileOpResult &result);
    static void removeDir(const QString &dirPath, bool recursive, FileOpResult &result);
    static void moveToTrash(const QString &filePath, FileOpResult &result);

    // Close the file before returning, sharing read/write/delete on Windows.
    // -1 reads all bytes; nonnegative limits read only a prefix. An empty file
    // is an engaged empty array, while an open/read failure is nullopt.
    static std::optional<QByteArray> readShared(const QString &path, FileOpResult &result, qint64 maxBytes = -1);

    // Create a REAL symbolic link. QFile::link is the wrong API here: its
    // documented Windows contract is a shortcut ("be it a shortcut on Windows
    // or a symbolic link on Unix"), so a directory copy that trusted it would
    // degrade every link into a .lnk file. What the copy/move guard needs is
    // a real symlink, and on Windows that means the platform's own
    // CreateSymbolicLinkW. The unprivileged-create flag lets a Developer-Mode
    // machine make links without elevation, and where no privilege exists the
    // failure is loud instead of a .lnk that pretends to be a link. Unix
    // keeps QFile::link, whose contract there is the symlink itself.
    static bool createSymlink(const QString &target, const QString &linkPath);

    // Remove the LINK at linkPath — the link itself, never what it points at.
    // QFile::remove is the primary path and does exactly that on every platform
    // this builds on (verified on Linux: it unlinks the symlink and leaves the
    // target's contents intact). On Windows a DIRECTORY symlink is a reparse
    // point and QFile::remove can answer ACCESS_DENIED, so the fallback is
    // RemoveDirectoryW, whose documented contract is precisely "remove the
    // specified link regardless of whether the target directory is empty or
    // not" and "the target directory itself is not affected". The two APIs a
    // reader might reach for instead are both wrong here, measured on Linux:
    // QDir().rmdir refuses a symlink outright (returns false, link survives),
    // and QDir(link).removeRecursively FOLLOWS the link and empties the target
    // before failing — a data-loss bug wrapped in a plausible name. The result
    // carries the failing platform call's own words: the link removal used to
    // answer a bare OTHER_ERROR, indistinguishable from a permission refusal
    // anywhere else in the tree.
    static FileOpResult removeSymlink(const QString &linkPath);

    // the description, then the platform's own words when it said any
    static QString decodeResult(const FileOpResult &result);

    // The desktop's "file (1).jpg" pattern, owned here: the first
    // non-existing numbered sibling of filePath — the Save As prefill for an
    // edited image, so the quick path writes a copy instead of silently
    // overwriting the original.
    static QString nextFreeVariantPath(const QString &filePath);

    // Prepare pixels and optional metadata before one QSaveFile commit. A
    // reported failure leaves an existing destination intact, with no backup
    // or post-commit metadata write. canCommit runs after all preparation.
    //
    // metadataSource is a closed capture, never a path to reopen after encoding
    // or overwrite. SaveJob validates it against the edit's source digest.
    // Empty means pixels only. Metadata remains best effort: an absent/corrupt
    // block or an unsupported output format does not lose the user's pixels.
    static bool saveWithBackup(const QImage &image, const QString &destPath, int jpegQuality,
                               const QByteArray &metadataSource = QByteArray(),
                               const std::function<bool()> &canCommit = {});

  private:
    friend class FileOperationsTestPeer;
    static bool openShared(QFile &file, const QString &path, FileOpResult &result);
    static QString describe(FileOpResult::Code code);
    // Return complete encoded pixels plus EXIF/XMP/IPTC, or nullopt to retain
    // the untouched pixel encoding. Neither input is a path or modified on
    // failure; the returned value owns its bytes beyond Exiv2's lifetime.
    static std::optional<QByteArray> carryMetadata(const QByteArray &source, const QByteArray &pixels,
                                                   bool resetOrientation);
};
