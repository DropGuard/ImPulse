#pragma once

#include <memory>
#include <QString>
#include <QtGlobal>

namespace FileLog {

// Prune old application log parts at startup, before creating the new session.
void pruneOldSessions(const QString &dir, int keep);

// Qt-to-spdlog adapter. Open before sharing with writers; spdlog owns write,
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

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Startup-only and idempotent. Qt keeps its category filters and console outlet.
// The process-lifetime sink also accepts late static-destructor messages.
bool install(const QString &dir);

} // namespace FileLog
