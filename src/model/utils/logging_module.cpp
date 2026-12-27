module;
#include <cstdint>
#include <memory>
#include <string_view>
#include <QtContainerFwd>
#include <QtCore/qlogging.h>
#include <QtGlobal>

export module impulse.logging;

namespace FileLog {
struct SessionLogImpl;
}

export {
    namespace FileLog {

    // Prune old application log parts at startup, before creating the new session.
    void pruneOldSessions(const QString &dir, int keep);

    // Callback shape matching the engine's process-lifetime Rust log sink.
    using RustLogSink = void (*)(std::uint8_t, const std::uint8_t *, std::size_t, const std::uint8_t *,
                                 std::size_t) noexcept;
    RustLogSink rustSink() noexcept;

    // Shared Qt and Rust sink. Open before sharing with writers; spdlog owns write,
    // flush and rotation synchronization. Retain the newest bounded session tail.
    class SessionLog {
      public:
        SessionLog(qint64 partLimitBytes = 5 * 1024 * 1024, int maxParts = 4);
        ~SessionLog();
        SessionLog(const SessionLog &) = delete;
        SessionLog &operator=(const SessionLog &) = delete;
        bool open(const QString &basePath);
        const QString &lastError() const;
        void write(QtMsgType type, const QString &message, const char *category = "default");
        void writeRust(std::uint8_t severity, std::string_view target, std::string_view message);

      private:
        std::unique_ptr<SessionLogImpl> m_impl;
    };

    // Startup-only and idempotent. Opens the session log, installs the Qt handler
    // and, on Linux, arms the fatal-signal marker that appends to that log. The
    // composition root must separately install rustSink() with the engine before
    // the first Rust engine starts. The process-lifetime sink also accepts late
    // static-destructor messages.
    bool install(const QString &dir);

    } // namespace FileLog
}

namespace FatalSignal {

// On Linux, append a marker line to logPath for fatal signals (SIGSEGV,
// SIGBUS, SIGILL, SIGFPE, SIGABRT) before the default action terminates the
// process. On Windows, record unhandled access violations and similar fatal
// exceptions through SetUnhandledExceptionFilter. Handlers already owned by
// another runtime (for example ASan) are left untouched. Other platforms are a
// no-op. Returns false only when setup of the marker file or filter fails.
bool install(const QString &logPath);

} // namespace FatalSignal
