module;
#include "utils/fileopresult.h"
#include <QFileInfo>
#include <filesystem>

#include <QDir>

module impulse.files;

namespace FileOperationPaths {
EntryKind conflictKind(bool symlink, bool directory) {
    if(symlink)
        return Symlink;
    return directory ? Directory : RegularFile;
}

EntryKind entryKind(const QFileInfo &info) {
    if(info.isSymLink())
        return Symlink;
    if(!info.exists())
        return Missing;
    if(info.isDir())
        return Directory;
    return info.isFile() ? RegularFile : Unsupported;
}

namespace {
std::filesystem::path nativePath(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::path(path.toUtf8().constData());
#endif
}

QString displayPath(const std::filesystem::path &path) {
#ifdef Q_OS_WIN
    return QDir::fromNativeSeparators(QString::fromStdWString(path.native()));
#else
    return QString::fromUtf8(path.u8string().c_str());
#endif
}

FileOpResult filesystemError(const std::error_code &error) {
#ifdef Q_OS_WIN
    return FileOpResult::fromWin32(error.value());
#else
    return FileOpResult::fromErrno(error.value());
#endif
}

} // namespace

bool isFile(const QString &path) {
    const auto native = nativePath(path);
    return std::filesystem::exists(native) && std::filesystem::is_regular_file(native);
}

bool isDir(const QString &path) {
    const auto native = nativePath(path);
    return std::filesystem::exists(native) && std::filesystem::is_directory(native);
}

// weakly_canonical resolves the existing prefix before normalizing the missing
// suffix. Cleaning the string first gets symlink/../ and missing ancestors wrong.
QString resolvedPath(const QString &path, FileOpResult &result) {
    std::error_code error;
    const auto resolved = std::filesystem::weakly_canonical(nativePath(path), error);
    if(error) {
        result = filesystemError(error);
        return {};
    }
    result = FileOpResult::SUCCESS;
    return displayPath(resolved);
}

// Resolve ancestors before lexical normalization, but do not dereference the
// final entry: a root symlink is copied as a link. QFileInfo::absoluteFilePath
// alone would clean a symlink/../ path before the filesystem could resolve it.
QString sourceEntryPath(const QString &path, FileOpResult &result) {
    if(path.isEmpty()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return {};
    }
    std::error_code error;
    const auto status = std::filesystem::symlink_status(nativePath(path), error);
    if(status.type() == std::filesystem::file_type::not_found || error == std::errc::no_such_file_or_directory) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return {};
    }
    if(error) {
        result = filesystemError(error);
        return {};
    }
    auto entry = nativePath(path);
    while(entry.has_relative_path() && (entry.filename().empty() || entry.filename() == "."))
        entry = entry.parent_path();
    if(entry.empty() || entry.filename() == "..") {
        const QString resolved = resolvedPath(displayPath(entry.empty() ? std::filesystem::path(".") : entry), result);
        if(result != FileOpResult::SUCCESS)
            return {};
        entry = nativePath(resolved);
    }
    if(entry.filename().empty()) {
        result = FileOpResult::OTHER_ERROR;
        result.detail = QStringLiteral("A filesystem root cannot be transferred as an entry.");
        return {};
    }
    const QString parent =
        resolvedPath(displayPath(entry.has_parent_path() ? entry.parent_path() : std::filesystem::path(".")), result);
    if(result != FileOpResult::SUCCESS)
        return {};
    return QDir(parent).filePath(displayPath(entry.filename()));
}

bool equalPath(const QString &left, const QString &right) {
#ifdef Q_OS_WIN
    return left.compare(right, Qt::CaseInsensitive) == 0;
#else
    return left == right;
#endif
}

bool safeBasename(const QString &name) {
    return !name.isEmpty() && name != QLatin1String(".") && name != QLatin1String("..") &&
           !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\')) && !name.contains(QLatin1Char(':')) &&
           !name.contains(QChar::Null) && !QDir::isAbsolutePath(name);
}

// Every planned path has physically resolved ancestors. Rechecking every
// item, not only directories at mkdir, rejects an ancestor swapped to a link
// while a conflict or progress report was in flight. This is an observation
// check, not an atomic compare-and-swap against external filesystem writers.
FileOpResult unchangedParent(const QString &path) {
    const QString expected = QFileInfo(path).absolutePath();
    FileOpResult checked;
    const QString current = resolvedPath(expected, checked);
    if(checked == FileOpResult::SUCCESS && !equalPath(current, expected)) {
        checked = FileOpResult::OTHER_ERROR;
        checked.detail = QStringLiteral("A source or destination ancestor changed after scanning: ") + expected;
    }
    return checked;
}

bool sameOrBelow(const QString &path, const QString &directory) {
#ifdef Q_OS_WIN
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    const QString prefix = directory.endsWith(QLatin1Char('/')) ? directory : directory + QLatin1Char('/');
    return path.compare(directory, sensitivity) == 0 || path.startsWith(prefix, sensitivity);
}

} // namespace FileOperationPaths
