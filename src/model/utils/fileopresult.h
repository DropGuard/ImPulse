#pragma once

#include <QFileDevice>
#include <QString>
#include <ostream>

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
