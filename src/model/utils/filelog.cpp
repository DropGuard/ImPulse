#include "filelog.h"
#include "fatalsignal.h"
#include "utils/envflags.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QLoggingCategory>
#include <QUuid>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <spdlog/logger.h>
#include <spdlog/sinks/rotating_file_sink.h>

namespace FileLog {

static std::atomic<QtMessageHandler> gPrevHandler{nullptr};

static SessionLog &session() {
    // Qt can log during static destruction. The bounded sink lives until exit.
    static auto *const sink = new SessionLog;
    return *sink;
}

static spdlog::level::level_enum level(QtMsgType type) {
    switch(type) {
    case QtDebugMsg: return spdlog::level::debug;
    case QtInfoMsg: return spdlog::level::info;
    case QtWarningMsg: return spdlog::level::warn;
    case QtCriticalMsg: return spdlog::level::err;
    case QtFatalMsg: return spdlog::level::critical;
    }
    return spdlog::level::err;
}

void pruneOldSessions(const QString &dir, int keep) {
    if(keep < 1)
        return;
    const auto logs = QDir(dir).entryList({"impulse-*.log*", "qimgv-*.log*"}, QDir::Files, QDir::Time | QDir::Reversed);
    for(int i = 0; i + keep < logs.size(); ++i)
        QFile::remove(dir + "/" + logs.at(i));
}

struct SessionLog::Impl {
    qint64 limit = 0;
    int parts = 0;
    QString error;
    std::unique_ptr<spdlog::logger> logger;
};

SessionLog::SessionLog(qint64 partLimitBytes, int maxParts)
    : m_impl(std::make_unique<Impl>(partLimitBytes, maxParts, QString{}, nullptr)) {
}
SessionLog::~SessionLog() = default;

bool SessionLog::open(const QString &basePath) {
    try {
        // filename_t is UTF-8 on Unix and wide on Windows: do not go through the
        // Windows ANSI codepage when the cache directory contains Unicode.
#ifdef Q_OS_WIN
        const auto filename = basePath.toStdWString();
#else
        const auto filename = basePath.toStdString();
#endif
        if(m_impl->limit <= 0 || m_impl->parts < 1) {
            m_impl->error = "Invalid log rotation limits";
            return false;
        }
        auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            filename, static_cast<std::size_t>(m_impl->limit), static_cast<std::size_t>(m_impl->parts - 1));
        auto logger = std::make_unique<spdlog::logger>("impulse", std::move(sink));
        logger->set_pattern("%Y-%m-%d %H:%M:%S.%e %L [tid=%t] %v");
        logger->set_level(spdlog::level::trace); // Qt and Rust filter before delivery.
        logger->flush_on(spdlog::level::trace);
        logger->set_error_handler([](const std::string &error) {
            // Never log a sink error through Qt or through the same sink.
            fprintf(stderr, "[log] %s\n", error.c_str());
        });
        m_impl->logger = std::move(logger);
        return true;
    } catch(const spdlog::spdlog_ex &error) {
        m_impl->error = QString::fromUtf8(error.what());
        return false;
    }
}

const QString &SessionLog::lastError() const {
    return m_impl->error;
}

void SessionLog::write(QtMsgType type, const QString &message, const char *category) {
    if(m_impl->logger) {
        const auto utf8 = message.toUtf8();
        m_impl->logger->log(level(type), "[{}] {}", category ? category : "default",
                            spdlog::string_view_t(utf8.constData(), static_cast<std::size_t>(utf8.size())));
    }
}

void SessionLog::writeRust(std::uint8_t severity, std::string_view target, std::string_view message) {
    // Rust log::Level is numbered from Error (1) through Trace (5).
    static constexpr spdlog::level::level_enum levels[] = {spdlog::level::err, spdlog::level::warn, spdlog::level::info,
                                                           spdlog::level::debug, spdlog::level::trace};
    if(m_impl->logger && severity >= 1 && severity <= std::size(levels))
        m_impl->logger->log(levels[severity - 1], "[{}] {}", target, message);
}

// Rust may call this from a panic hook. Keep out of Qt, including its message
// handler and event loop. The sink outlives the engine and all worker threads.
static void rustLogHandler(std::uint8_t severity, const std::uint8_t *target, std::size_t targetLen,
                           const std::uint8_t *message, std::size_t messageLen) noexcept {
    try {
        session().writeRust(severity, {reinterpret_cast<const char *>(target), targetLen},
                            {reinterpret_cast<const char *>(message), messageLen});
    } catch(...) {
        fprintf(stderr, "[log] Rust log delivery failed\n");
        fwrite(message, 1, messageLen, stderr);
        fputc('\n', stderr);
    }
}

RustLogSink rustSink() noexcept {
    return &rustLogHandler;
}

static void fileLogHandler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg) {
    static thread_local bool active = false;
    if(active) {
        fprintf(stderr, "[log recursive] %s\n", msg.toUtf8().constData());
        return;
    }
    active = true;
    // Logging must never unwind through Qt, including allocation/conversion and
    // a previously installed handler. Unexpected exceptions are fatal errors.
    try {
        if(const auto previous = gPrevHandler.load())
            previous(type, ctx, msg);
        else
            fprintf(stderr, "%s\n", msg.toUtf8().constData());
        session().write(type, msg, ctx.category);
    } catch(...) {
        fprintf(stderr, "[log] unexpected exception in Qt message handler\n");
        std::terminate();
    }
    active = false;
}

bool install(const QString &dir) {
    static std::mutex installMutex;
    const std::lock_guard lock(installMutex);
    static bool installed = false;
    if(installed)
        return true;
    QDir().mkpath(dir);
    pruneOldSessions(dir, 10);
    const auto base = dir + "/impulse-" + QDateTime::currentDateTime().toString("yyyyMMdd-hhmmsszzz") + "-" +
                      QString::number(QCoreApplication::applicationPid()) + "-" +
                      QUuid::createUuid().toString(QUuid::WithoutBraces) + ".log";
    if(!session().open(base)) {
        fprintf(stderr, "[log] open failed: %s\n", session().lastError().toLocal8Bit().constData());
        return false;
    }
    if(!FatalSignal::install(base))
        fprintf(stderr, "[log] fatal signal marker unavailable\n");
    fprintf(stderr, "[log] handler installed: %s\n", base.toLocal8Bit().constData());
    if(environmentFlag("QIMGV_DEBUG"))
        QLoggingCategory::setFilterRules("qimgv.perf.*.debug = true\n");
    gPrevHandler.store(qInstallMessageHandler(fileLogHandler));
    installed = true;
    return true;
}

} // namespace FileLog
