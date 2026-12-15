#pragma once

#include "utils/fileoperations.h"

#include <QFileInfo>
#include <QString>
#include <filesystem>

// Filesystem path identity rules used by file operations: canonicalization,
// ancestor checks, and containment tests. No operation state lives here.
namespace FileOperationPaths {
enum EntryKind {
    Missing,
    RegularFile,
    Directory,
    Symlink,
    Unsupported
};

EntryKind entryKind(const QFileInfo &info);
std::filesystem::path nativePath(const QString &path);
QString displayPath(const std::filesystem::path &path);
FileOpResult filesystemError(const std::error_code &error);
QString resolvedPath(const QString &path, FileOpResult &result);
QString sourceEntryPath(const QString &path, FileOpResult &result);
bool equalPath(const QString &left, const QString &right);
bool safeBasename(const QString &name);
FileOpResult unchangedParent(const QString &path);
bool sameOrBelow(const QString &path, const QString &directory);
} // namespace FileOperationPaths
