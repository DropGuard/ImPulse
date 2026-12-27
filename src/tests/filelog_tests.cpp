#include "gtest_qt.h"

#if defined(__SANITIZE_ADDRESS__)
#define IMPULSE_TEST_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define IMPULSE_TEST_ASAN 1
#endif
#endif
#include "engine_stack_fixture.h"
#include <thread>
#include <vector>
#include <QSet>
#include <QProcess>

import impulse.logging;

// the file logging machinery in utils/filelog
class TestFileLog : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestFileLog() : EngineStackFixture("filelog") {
    }
};

// Validate our adapter's retention policy, not spdlog's internal algorithm.
TEST_F(TestFileLog, rotationRetainsRecentRecordsWithinTheCap) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    FileLog::SessionLog log(160, 3);
    ASSERT_TRUE(log.open(dir.path() + "/impulse-test.log"));
    for(int i = 0; i < 30; ++i)
        log.write(QtWarningMsg, QString("record-%1").arg(i), "rotation.contract");
    const auto files = QDir(dir.path()).entryList({"impulse-*.log"}, QDir::Files);
    ASSERT_EQ(files.size(), 3);
    QFile current(dir.path() + "/impulse-test.log");
    ASSERT_TRUE(current.open(QIODevice::ReadOnly));
    const auto content = current.readAll();
    EXPECT_TRUE(content.contains("record-29"));
    EXPECT_TRUE(content.contains("[rotation.contract]"));
    EXPECT_TRUE(content.contains(" W [tid="));
    current.close(); // Release the reader before Windows rotation renames it.
    log.write(QtCriticalMsg, "critical-record");
    log.write(QtFatalMsg, "fatal-record"); // Sink adapter only; no Qt fatal abort.
    QByteArray retained;
    for(const auto &name : files) {
        QFile part(dir.path() + "/" + name);
        ASSERT_TRUE(part.open(QIODevice::ReadOnly));
        retained += part.readAll();
    }
    EXPECT_TRUE(retained.contains(" E [tid="));
    EXPECT_TRUE(retained.contains(" C [tid="));
    EXPECT_TRUE(retained.contains("critical-record"));
    EXPECT_TRUE(retained.contains("fatal-record"));
}

TEST_F(TestFileLog, openFailureIsReturnedWithAReason) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    FileLog::SessionLog log;
    EXPECT_FALSE(log.open(dir.path())); // A directory cannot be a log file.
    EXPECT_FALSE(log.lastError().isEmpty());
}

TEST_F(TestFileLog, rustRecordsRespectLevelAndBorrowedByteLengths) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QFile file(dir.path() + "/rust.log");
    FileLog::SessionLog log;
    ASSERT_TRUE(log.open(file.fileName()));
    const auto message = QByteArrayLiteral("测试\0tail");
    const std::string_view target = "engine::scan.extra";
    for(std::uint8_t level = 1; level <= 5; ++level)
        log.writeRust(level, target.substr(0, target.find('.')), message);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const QByteArray severities("EWIDT");
    for(const char severity : severities) {
        const auto line = file.readLine();
        EXPECT_TRUE(line.contains(QByteArray(" ") + severity + " [tid="));
        EXPECT_TRUE(line.contains(QByteArray("[engine::scan] ") + message));
    }
}

TEST_F(TestFileLog, fileLogPruneKeepsTheNewestTenSessions) {
    QTemporaryDir dir;
    EXPECT_TRUE(dir.isValid());
    for(int i = 1; i <= 12; ++i) {
        QFile f(dir.path() + QString("/qimgv-0101-%1.log").arg(i, 2, 10, QChar('0')));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        ASSERT_TRUE(f.setFileTime(QDateTime::fromSecsSinceEpoch(1700000000 + i), QFileDevice::FileModificationTime));
    }
    FileLog::pruneOldSessions(dir.path(), 10);
    QStringList left = QDir(dir.path()).entryList(QStringList() << "qimgv-*.log*", QDir::Files, QDir::Name);
    EXPECT_EQ(left.size(), 10);
    EXPECT_EQ(left.first(), QStringLiteral("qimgv-0101-03.log"));
    EXPECT_EQ(left.last(), QStringLiteral("qimgv-0101-12.log"));
}

TEST_F(TestFileLog, concurrentWritersKeepEveryRecordAcrossRotation) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString base = dir.path() + "/impulse-concurrent.log";
    FileLog::SessionLog log(256, 100);
    ASSERT_TRUE(log.open(base));
    std::vector<std::thread> writers;
    for(int worker = 0; worker < 4; ++worker) {
        writers.emplace_back([&log, worker] {
            for(int row = 0; row < 100; ++row)
                log.write(QtInfoMsg, QString("record-%1-%2").arg(worker).arg(row));
        });
    }
    for(auto &writer : writers)
        writer.join();
    QSet<QByteArray> records;
    int count = 0;
    const auto files = QDir(dir.path()).entryList(QDir::Files);
    for(const auto &name : files) {
        QFile file(dir.path() + "/" + name);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        while(!file.atEnd()) {
            const QByteArray line = file.readLine().trimmed();
            EXPECT_TRUE(line.contains("[default] record-"));
            records.insert(line);
            ++count;
        }
    }
    EXPECT_EQ(count, 400);
    EXPECT_EQ(records.size(), 400);
}

TEST_F(TestFileLog, fatalSignalAppendsCrashMarkerToSessionLog) {
#if defined(IMPULSE_TEST_ASAN)
    GTEST_SKIP() << "the sanitizer runtime owns fatal signal dispositions";
#elif !defined(Q_OS_LINUX) && !defined(Q_OS_WIN)
    GTEST_SKIP() << "the fatal signal marker is installed on Linux and Windows only";
#else
#if defined(Q_OS_LINUX)
    const QByteArray marker("impulse fatal signal SIGSEGV(11)");
#else
    const QByteArray marker("impulse fatal exception ACCESS_VIOLATION");
#endif
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QProcess child;
    child.start(QString::fromUtf8(FILELOG_PROBE_PATH), {dir.path(), QStringLiteral("--fatal-signal")});
    ASSERT_TRUE(child.waitForFinished(10000));
    EXPECT_EQ(child.exitStatus(), QProcess::CrashExit);
    const auto files = QDir(dir.path()).entryList(QStringList{"impulse-*.log"}, QDir::Files);
    ASSERT_EQ(files.size(), 1);
    QFile file(dir.path() + "/" + files.first());
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const auto content = file.readAll();
    EXPECT_TRUE(content.contains(marker)) << content.constData();
    EXPECT_TRUE(content.contains("tid=")) << content.constData();
#endif
}

TEST_F(TestFileLog, installedHandlerWritesConcurrentCategoriesAndInstallsOnlyOnce) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QProcess child;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("QIMGV_RUST_LOG", "warn,qimgv_engine=debug");
    child.setProcessEnvironment(environment);
    child.start(QString::fromUtf8(FILELOG_PROBE_PATH), {dir.path()});
    ASSERT_TRUE(child.waitForFinished(10000));
    ASSERT_EQ(child.exitStatus(), QProcess::NormalExit);
    ASSERT_EQ(child.exitCode(), 0) << child.readAllStandardError().constData();
    const auto files = QDir(dir.path()).entryList(QStringList{"impulse-*.log"}, QDir::Files);
    ASSERT_EQ(files.size(), 1);
    QFile file(dir.path() + "/" + files.first());
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const auto content = file.readAll();
    EXPECT_EQ(content.count("[handler.contract]"), 100);
    EXPECT_EQ(content.count("record-"), 100);
    EXPECT_TRUE(content.contains("[qimgv_engine::")) << content.constData();
    EXPECT_FALSE(content.contains("Rust log sink unavailable"));
}
