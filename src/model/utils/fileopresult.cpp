#include "fileopresult.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif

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
