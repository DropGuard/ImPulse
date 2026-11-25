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
// value type with public fields, so no m_ prefix (AGENTS.md naming).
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
        // A cross-directory move copies, then removes the source. The copy landed
        // and the source removal did not: the file exists at BOTH paths, and the
        // caller must say so rather than report a failure that contradicts what
        // the user can see at the destination.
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
  public:
    static void copyFileTo(const QString &srcFilePath, const QString &destDirPath, bool force, FileOpResult &result);
    static void moveFileTo(const QString &srcFilePath, const QString &destDirPath, bool force, FileOpResult &result);
    static void rename(const QString &srcFilePath, const QString &newName, bool force, FileOpResult &result);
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
    // before failing — a data-loss bug wrapped in a plausible name.
    static bool removeSymlink(const QString &linkPath);

    // the description, then the platform's own words when it said any
    static QString decodeResult(const FileOpResult &result);

    // The desktop's "file (1).jpg" pattern, owned here: the first
    // non-existing numbered sibling of filePath — the Save As prefill for an
    // edited image, so the quick path writes a copy instead of silently
    // overwriting the original.
    static QString nextFreeVariantPath(const QString &filePath);

    // The one implementation of "overwrite a file from memory, and put the old
    // contents back if the write fails". Both ImageStatic::save() and the
    // clipboard import carried their own copy; the copies had already diverged,
    // and the clipboard one still held the rollback bug the other fixed - it
    // deleted the original, then deleted the backup even when the restore
    // itself failed, turning "save failed" into "your file is gone".
    //
    // `metadataSource`, when it names an existing file, is where the metadata
    // to carry over is read from: Qt writes pixels and nothing else (its
    // writers emit no EXIF, XMP or IPTC), so an edit that goes through here
    // would otherwise strip everything the camera recorded. Empty for a source
    // that has none — the clipboard import, a brand-new file.
    static bool saveWithBackup(const QImage &image, const QString &destPath, int jpegQuality,
                               const QString &metadataSource = QString(), const std::function<bool()> &canCommit = {});

  private:
    friend class FileOperationsTestPeer;
    static bool openShared(QFile &file, const QString &path, FileOpResult &result);
    static QString describe(FileOpResult::Code code);
    // Copies EXIF, XMP and IPTC from `source` onto the file at `dest`, which
    // must already hold the written pixels. Returns false when the source has
    // no metadata to carry or the format cannot hold it; the pixels are
    // already saved either way, so a false here is never a failed save.
    static bool carryMetadata(const QString &source, const QString &dest, bool resetOrientation);
};
