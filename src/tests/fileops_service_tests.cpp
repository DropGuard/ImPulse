#include "components/fileopsservice.h"
#include "components/workerpool/workerpool.h"
#include "gtest_qt.h"
#include "stack_test_helpers.h"
#include "testhelpers.h"

#include <QFile>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <functional>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

import impulse.files;

namespace {
class FunctionJob final : public PoolJob {
  public:
    explicit FunctionJob(std::function<void()> action) : m_action(std::move(action)) {
    }
    void run() override {
        m_action();
    }

  private:
    std::function<void()> m_action;
};
} // namespace

class TestFileOpsService : public ::testing::Test {
  protected:
    TestFileOpsService() : m_pool(1), m_service(m_pool) {
        QObject::connect(&m_service, &FileOpsService::finished, &m_service,
                         [this](quint64 id, const FileOpsService::Summary &summary) {
                             EXPECT_EQ(QThread::currentThread(), m_service.thread());
                             m_finished.push_back(id);
                             m_summary = summary;
                         });
        QObject::connect(&m_service, &FileOpsService::itemFinished, &m_service,
                         [this](quint64, const FileOpsService::ItemResult &item) {
                             EXPECT_EQ(QThread::currentThread(), m_service.thread());
                             m_items.push_back(item);
                         });
        QObject::connect(&m_service, &FileOpsService::conflict, &m_service,
                         [this](quint64 id, const FileOpsService::Conflict &conflict) {
                             EXPECT_EQ(QThread::currentThread(), m_service.thread());
                             m_conflictOperation = id;
                             m_conflicts.push_back(conflict);
                         });
    }

    QString path(const QString &name) const {
        return QDir(m_home.path()).filePath(name);
    }
    QString makeFile(const QString &name, const QByteArray &bytes = QByteArray("source")) {
        const QString fullPath = path(name);
        if(!QDir().mkpath(QFileInfo(fullPath).absolutePath()))
            qFatal("cannot create file parent");
        QFile file(fullPath);
        if(!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("cannot create test file");
        return fullPath;
    }
    QByteArray contents(const QString &fullPath) {
        QFile file(fullPath);
        if(!file.open(QIODevice::ReadOnly))
            return {};
        return file.readAll();
    }
    QStringList backups(const QString &directory = QString()) {
        const QString base = directory.isEmpty() ? path("destination") : directory;
        return QDir(base).entryList({QStringLiteral("*.impulse-tmp-*")},
                                    QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    }
    void expectMovedSubtree(const QStringList &sources, const QString &destinationDirectory) {
        ASSERT_FALSE(sources.isEmpty());
        ASSERT_EQ(m_items.size(), size_t(sources.size()));
        const QString destinationRoot = QDir(destinationDirectory).filePath(QFileInfo(sources.front()).fileName());
        QStringList observed;
        for(const auto &item : m_items) {
            EXPECT_TRUE(sources.contains(item.sourcePath)) << qPrintable(item.sourcePath);
            EXPECT_EQ(item.requestedSourcePath, item.sourcePath);
            const QString suffix = QDir(sources.front()).relativeFilePath(item.sourcePath);
            EXPECT_EQ(item.destinationPath,
                      suffix == QStringLiteral(".") ? destinationRoot : QDir(destinationRoot).filePath(suffix));
            EXPECT_EQ(item.selectedRoot, item.sourcePath == sources.front());
            EXPECT_EQ(item.result, FileOpResult::SUCCESS) << qPrintable(item.result.detail);
            EXPECT_FALSE(item.skipped);
            EXPECT_TRUE(item.sourceRemoved);
            observed.push_back(item.sourcePath);
        }
        for(const QString &source : sources) {
            EXPECT_EQ(observed.count(source), 1) << qPrintable(source);
            const QString parent = QFileInfo(source).absolutePath();
            if(sources.contains(parent)) {
                EXPECT_LT(observed.indexOf(source), observed.indexOf(parent)) << qPrintable(source);
            }
        }
        EXPECT_EQ(observed.back(), sources.front());
    }
    void overwrite() {
        QObject::connect(&m_service, &FileOpsService::conflict, &m_service,
                         [this](quint64 id, const FileOpsService::Conflict &conflict) {
                             m_service.resolve(id, conflict.id, FileOpsService::Resolution::Overwrite);
                         });
    }

    IsolatedHome m_home;
    WorkerPool m_pool;
    FileOpsService m_service;
    std::vector<quint64> m_finished;
    FileOpsService::Summary m_summary;
    std::vector<FileOpsService::ItemResult> m_items;
    std::vector<FileOpsService::Conflict> m_conflicts;
    quint64 m_conflictOperation = 0;
};

TEST_F(TestFileOpsService, DefersFilesystemWorkToPoolAndDeliversOnServiceThread) {
    QSemaphore entered, release;
    m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                      entered.release();
                      release.acquire();
                  }));
    const auto unblock = qScopeGuard([&] {
        release.release();
        m_pool.waitForOwner(PoolOwner::Maintenance);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    FileOpsService::Options options;
    options.createDestination = true;
    const auto id =
        m_service.start({path("not-created-yet.txt")}, path("destination"), FileOpsService::Mode::Copy, options);
    ASSERT_NE(id, 0U);
    EXPECT_TRUE(m_service.busy());
    EXPECT_EQ(m_service.start({path("other")}, path("other-destination"), FileOpsService::Mode::Copy), 0U);
    EXPECT_FALSE(QFileInfo::exists(path("destination")));
    makeFile("not-created-yet.txt", "created after start");
    release.release();
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_finished.front(), id);
    EXPECT_EQ(contents(path("destination/not-created-yet.txt")), QByteArray("created after start"));
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_FALSE(m_service.busy());
}

TEST_F(TestFileOpsService, CancelDrainsQueuedJobWithoutWaitingForBlockedPool) {
    QSemaphore entered, release;
    m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                      entered.release();
                      release.acquire();
                  }));
    const auto unblock = qScopeGuard([&] {
        release.release();
        m_pool.waitForOwner(PoolOwner::Maintenance);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    const QString source = makeFile("source.txt");
    FileOpsService::Options options;
    options.createDestination = true;
    const auto id = m_service.start({source}, path("destination"), FileOpsService::Mode::Move, options);
    m_service.cancel(id);
    EXPECT_EQ(m_finished.size(), 1U);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_FALSE(m_service.busy());
    EXPECT_TRUE(QFileInfo::exists(source));
    EXPECT_FALSE(QFileInfo::exists(path("destination")));
}

TEST_F(TestFileOpsService, CancelAfterWorkerReturnsBeforeDeliveryDoesNotStrandOperation) {
    const QString source = makeFile("source.txt");
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    const auto id = m_service.start({source}, path("destination"), FileOpsService::Mode::Copy);
    // The first scan report is queued, but the GUI has not observed it yet.
    m_pool.waitForOwner(PoolOwner::FileOps);
    m_service.cancel(id);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_FALSE(m_service.busy());
    EXPECT_FALSE(QFileInfo::exists(path("destination/source.txt")));
}

TEST_F(TestFileOpsService, CancellingDuringLargeDirectoryScanYieldsToGuiBeforeAnyDestinationMutation) {
    for(int index = 0; index < 300; ++index)
        makeFile(QStringLiteral("folder/file-%1.txt").arg(index));
    FileOpsService::Options options;
    options.createDestination = true;
    QObject::connect(
        &m_service, &FileOpsService::progress, &m_service,
        [this, scanNotifications = 0](quint64 id, quint64 completed, quint64 total, const QString &) mutable {
            if(!total && !completed && ++scanNotifications == 3)
                m_service.cancel(id);
        });
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Move, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 0U);
    EXPECT_FALSE(QFileInfo::exists(path("destination")));
    EXPECT_EQ(QDir(path("folder")).entryList(QDir::Files).size(), 300);
}

TEST_F(TestFileOpsService, ConflictReleasesSingleWorkerAndStaleRepliesDoNothing) {
    const QString source = makeFile("source.txt", "new");
    makeFile("destination/source.txt", "old");
    const auto id = m_service.start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    std::atomic_bool probeRan{false};
    m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                      probeRan.store(true);
                  }));
    ASSERT_TRY_TRUE_TIMEOUT(probeRan.load(), 5000);
    EXPECT_EQ(contents(path("destination/source.txt")), QByteArray("old"));
    m_service.resolve(id + 1, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    m_service.resolve(id, m_conflicts.front().id + 1, FileOpsService::Resolution::Overwrite);
    EXPECT_TRUE(m_service.busy());
    EXPECT_TRUE(m_finished.empty());
    m_service.resolve(id, m_conflicts.front().id, FileOpsService::Resolution::Skip);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.skipped, 1U);
    EXPECT_EQ(contents(source), QByteArray("new"));
    EXPECT_EQ(contents(path("destination/source.txt")), QByteArray("old"));
}

TEST_F(TestFileOpsService, SkipAllIsScopedToConflictKindAndOperation) {
    const QString a = makeFile("a.txt", "new-a");
    const QString b = makeFile("b.txt", "new-b");
    makeFile("folder/inside.txt", "inside");
    makeFile("destination/a.txt", "old-a");
    makeFile("destination/b.txt", "old-b");
    makeFile("destination/folder", "old-folder");
    const auto id = m_service.start({a, b, path("folder")}, path("destination"), FileOpsService::Mode::Copy);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Skip, true);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 2U, 5000);
    EXPECT_TRUE(m_conflicts.back().sourceDirectory);
    EXPECT_EQ(contents(path("destination/folder")), QByteArray("old-folder"));
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Skip);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(contents(path("destination/a.txt")), QByteArray("old-a"));
    EXPECT_EQ(contents(path("destination/b.txt")), QByteArray("old-b"));
    const auto second = m_service.start({a}, path("destination"), FileOpsService::Mode::Copy);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 3U, 5000);
    EXPECT_NE(second, id);
    m_service.cancel(second);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 2U, 5000);
}

TEST_F(TestFileOpsService, DirectoryCanReplaceFileAndMoveRemovesSourceAfterChildren) {
    makeFile("folder.with.dots/child/sub.txt", "nested");
    makeFile("destination/folder.with.dots", "previous");
    overwrite();
    m_service.start({path("folder.with.dots")}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(contents(path("destination/folder.with.dots/child/sub.txt")), QByteArray("nested"));
    EXPECT_FALSE(QFileInfo::exists(path("folder.with.dots")));
    EXPECT_TRUE(backups().isEmpty());
}

TEST_F(TestFileOpsService, CancelRetainsCompletedItemsAndReportsDisplacedDestination) {
    makeFile("folder/a.txt", "a");
    makeFile("folder/b.txt", "b");
    makeFile("destination/folder", "previous destination");
    overwrite();
    QObject::connect(&m_service, &FileOpsService::itemFinished, &m_service,
                     [this](quint64 id, const FileOpsService::ItemResult &item) {
                         if(item.result == FileOpResult::SUCCESS)
                             m_service.cancel(id);
                     });
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Copy);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.succeeded, 1U);
    const QStringList trail = backups();
    ASSERT_EQ(trail.size(), 1);
    const QString backup = path("destination/") + trail.front();
    EXPECT_EQ(contents(backup), QByteArray("previous destination"));
    EXPECT_TRUE(std::any_of(m_items.cbegin(), m_items.cend(), [&](const auto &item) {
        return item.result != FileOpResult::SUCCESS && item.result.detail.contains(backup);
    }));
    const QStringList transferred = QDir(path("destination/folder")).entryList(QDir::Files);
    EXPECT_EQ(transferred.size(), 1);
}

TEST_F(TestFileOpsService, ChildFailureRetainsDisplacedDestinationAndReportsItsPath) {
    const QString child = makeFile("folder/child.txt", "new");
    makeFile("destination/folder", "previous destination");
    overwrite();
    QObject::connect(&m_service, &FileOpsService::progress, &m_service,
                     [child, removed = false](quint64, quint64 completed, quint64 total, const QString &) mutable {
                         if(total && !completed && !removed) {
                             removed = true;
                             EXPECT_TRUE(QFile::remove(child));
                         }
                     });
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Copy);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_GT(m_summary.failed, 0U);
    const QStringList trail = backups();
    ASSERT_EQ(trail.size(), 1);
    const QString backup = path("destination/") + trail.front();
    EXPECT_EQ(contents(backup), QByteArray("previous destination"));
    EXPECT_TRUE(std::any_of(m_items.cbegin(), m_items.cend(), [&](const auto &item) {
        return item.result.detail.contains(backup);
    }));
}

TEST_F(TestFileOpsService, CanonicalSubtreeGuardIncludesMissingAncestorsAndDotDot) {
    makeFile("source/child.txt", "kept");
    FileOpsService::Options options;
    options.createDestination = true;
    m_service.start({path("source")}, path("source/not-created/../inside"), FileOpsService::Mode::Move, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_GT(m_summary.failed, 0U);
    EXPECT_EQ(contents(path("source/child.txt")), QByteArray("kept"));
    EXPECT_FALSE(QFileInfo::exists(path("source/inside")));
    EXPECT_FALSE(QFileInfo::exists(path("source/not-created")));
}

TEST_F(TestFileOpsService, DirectoryLinksAreNotTraversedAndCollidingLinkTargetIsUntouched) {
    makeFile("external/precious.txt", "precious");
    makeFile("folder/normal.txt", "normal");
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    if(!FileOperations::createSymlink(path("external"), path("folder/link")) ||
       !FileOperations::createSymlink(path("external"), path("destination/folder")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    EXPECT_TRUE(m_conflicts.front().destinationSymlink);
    EXPECT_EQ(contents(path("external/precious.txt")), QByteArray("precious"));
    m_service.resolve(m_conflictOperation, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_TRUE(QFileInfo(path("destination/folder/link")).isSymLink());
    EXPECT_EQ(contents(path("external/precious.txt")), QByteArray("precious"));
    EXPECT_FALSE(QFileInfo::exists(path("folder")));
}

TEST_F(TestFileOpsService, SourceSymlinkCollisionAsksBeforeTouchingExistingDestination) {
    makeFile("external/precious.txt", "precious");
    makeFile("destination/link", "old destination");
    if(!FileOperations::createSymlink(path("external/precious.txt"), path("link")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    m_service.start({path("link")}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    EXPECT_TRUE(m_conflicts.front().sourceSymlink);
    EXPECT_EQ(contents(path("destination/link")), QByteArray("old destination"));
    m_service.resolve(m_conflictOperation, m_conflicts.front().id, FileOpsService::Resolution::Skip);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(QFileInfo(path("link")).isSymLink());
    EXPECT_EQ(contents(path("destination/link")), QByteArray("old destination"));
    EXPECT_EQ(contents(path("external/precious.txt")), QByteArray("precious"));
}

TEST_F(TestFileOpsService, QuickOptionsCreateDestinationSkipExistingAndRejectNonRegularSources) {
    const QString a = makeFile("a.txt", "new");
    makeFile("folder/inside.txt", "inside");
    FileOpsService::Options options;
    options.createDestination = true;
    options.skipExisting = true;
    options.regularFileOnly = true;
    m_service.start({a, path("folder")}, path("destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(contents(path("destination/a.txt")), QByteArray("new"));
    EXPECT_FALSE(QFileInfo::exists(path("destination/folder")));
    EXPECT_EQ(m_summary.skipped, 1U);
    makeFile("a.txt", "newer");
    m_service.start({a}, path("destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 2U, 5000);
    EXPECT_TRUE(m_conflicts.empty());
    EXPECT_EQ(m_summary.skipped, 1U);
    EXPECT_EQ(contents(path("destination/a.txt")), QByteArray("new"));
}

TEST_F(TestFileOpsService, SameDeviceMoveDenialRestoresDestinationAndDoesNotCopy) {
    const QString source = makeFile("source/file.txt", "kept source");
    const QString destination = makeFile("destination/file.txt", "old destination");
    ASSERT_TRUE(QDir().mkdir(path("empty-destination")));
    overwrite();
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(source);
    const HANDLE holder =
        CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(holder, INVALID_HANDLE_VALUE);
    const auto close = qScopeGuard([holder] {
        CloseHandle(holder);
    });
    const int expectedError = int(ERROR_SHARING_VIOLATION);
    const QString nativeTag = QStringLiteral("Win32 %1").arg(expectedError);
#else
    const auto capability = coretest::unwritableDirectories();
    if(!capability.ok)
        GTEST_SKIP() << qPrintable(capability.reason);
    ASSERT_TRUE(QFile::setPermissions(path("source"), QFile::ReadOwner | QFile::ExeOwner));
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(path("source"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    });
    const int expectedError = EACCES;
    const QString nativeTag = QStringLiteral("errno %1").arg(expectedError);
#endif
    ASSERT_NE(m_service.start({source}, path("destination"), FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(m_summary.succeeded, 0U);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_EQ(m_conflicts.size(), 1U);
    EXPECT_EQ(m_items.front().result, FileOpResult::OTHER_ERROR);
    EXPECT_FALSE(m_items.front().sourceRemoved);
    EXPECT_EQ(m_items.front().result.nativeError, expectedError) << qPrintable(m_items.front().result.detail);
    EXPECT_TRUE(m_items.front().result.detail.contains(nativeTag));
    EXPECT_EQ(contents(source), QByteArray("kept source"));
    EXPECT_EQ(contents(destination), QByteArray("old destination"));
    EXPECT_TRUE(backups().isEmpty());

    ASSERT_NE(m_service.start({source}, path("empty-destination"), FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 2U, 5000);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(m_summary.succeeded, 0U);
    ASSERT_EQ(m_items.size(), 2U);
    EXPECT_EQ(m_conflicts.size(), 1U);
    EXPECT_EQ(m_items.back().result, FileOpResult::OTHER_ERROR);
    EXPECT_FALSE(m_items.back().sourceRemoved);
    EXPECT_EQ(m_items.back().result.nativeError, expectedError) << qPrintable(m_items.back().result.detail);
    EXPECT_TRUE(m_items.back().result.detail.contains(nativeTag));
    EXPECT_EQ(contents(source), QByteArray("kept source"));
    EXPECT_FALSE(QFileInfo::exists(path("empty-destination/file.txt")));
    EXPECT_TRUE(backups(path("empty-destination")).isEmpty());
}

TEST_F(TestFileOpsService, SameDeviceOverwriteMovePreservesFileIdentityAtUnicodePaths) {
    const QString source = makeFile(QStringLiteral("来源/画像-Ж-\U0001F5BC.txt"), "source identity");
    const QString alias = path(QStringLiteral("别名-Ж-\U0001F5BC.txt"));
    std::error_code error;
    std::filesystem::create_hard_link(coretest::nativePath(source), coretest::nativePath(alias), error);
    if(error)
        GTEST_SKIP() << "host cannot create a hard-link identity probe: " << error.message();
    const QString destinationDirectory = path(QStringLiteral("移動先"));
    const QString destination = makeFile(QStringLiteral("移動先/画像-Ж-\U0001F5BC.txt"), "old destination");
    overwrite();

    ASSERT_NE(m_service.start({source}, destinationDirectory, FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(m_conflicts.size(), 1U);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_EQ(m_items.front().sourcePath, source);
    EXPECT_EQ(m_items.front().destinationPath, destination);
    EXPECT_TRUE(m_items.front().sourceRemoved);
    EXPECT_EQ(m_items.front().result, FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(contents(destination), QByteArray("source identity"));
    EXPECT_TRUE(std::filesystem::equivalent(coretest::nativePath(alias), coretest::nativePath(destination), error));
    EXPECT_FALSE(error) << error.message();
    EXPECT_TRUE(backups(destinationDirectory).isEmpty());
}

TEST_F(TestFileOpsService, MovesRelativeAndDanglingSymlinksWithoutChangingLinkTextOrTargets) {
    const QString target = makeFile("links/target.txt", "precious target");
    ASSERT_TRUE(QDir().mkdir(path("links/source")));
    const QString relative = path("links/source/relative-link");
    const QString dangling = path("links/source/dangling-link");
    const QString relativeText = QStringLiteral("../target.txt");
    const QString danglingText = QStringLiteral("../missing.txt");
    if(!FileOperations::createSymlink(relativeText, relative))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    ASSERT_TRUE(FileOperations::createSymlink(danglingText, dangling));
    std::error_code error;
    ASSERT_EQ(std::filesystem::read_symlink(coretest::nativePath(relative), error), coretest::nativePath(relativeText));
    ASSERT_FALSE(error) << error.message();
    ASSERT_EQ(std::filesystem::read_symlink(coretest::nativePath(dangling), error), coretest::nativePath(danglingText));
    ASSERT_FALSE(error) << error.message();
    makeFile("links/destination/relative-link", "old relative destination");
    makeFile("links/destination/dangling-link", "old dangling destination");
    overwrite();

    ASSERT_NE(m_service.start({relative, dangling}, path("links/destination"), FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 2U);
    EXPECT_EQ(m_summary.succeeded, 2U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(m_conflicts.size(), 2U);
    ASSERT_EQ(m_items.size(), 2U);
    for(const auto &item : m_items) {
        EXPECT_TRUE(item.sourceRemoved);
        EXPECT_EQ(item.result, FileOpResult::SUCCESS) << qPrintable(item.result.detail);
    }
    EXPECT_FALSE(QFileInfo(relative).isSymLink());
    EXPECT_FALSE(QFileInfo(dangling).isSymLink());
    const QString movedRelative = path("links/destination/relative-link");
    const QString movedDangling = path("links/destination/dangling-link");
    EXPECT_TRUE(QFileInfo(movedRelative).isSymLink());
    EXPECT_TRUE(QFileInfo(movedDangling).isSymLink());
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(movedRelative), error),
              coretest::nativePath(relativeText));
    EXPECT_FALSE(error) << error.message();
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(movedDangling), error),
              coretest::nativePath(danglingText));
    EXPECT_FALSE(error) << error.message();
    EXPECT_EQ(contents(movedRelative), QByteArray("precious target"));
    EXPECT_EQ(contents(target), QByteArray("precious target"));
    // Follow the target: QFileInfo::exists observes native link entries on Windows.
    EXPECT_FALSE(std::filesystem::exists(coretest::nativePath(movedDangling), error));
    EXPECT_FALSE(error) << error.message();
    EXPECT_FALSE(QFileInfo::exists(path("links/missing.txt")));
    EXPECT_TRUE(backups(path("links/destination")).isEmpty());
}

TEST_F(TestFileOpsService, SameDeviceDirectoryMoveRetainsIdentityAndReportsEveryEntryPostorder) {
    makeFile("folder/nested/deeper/child.txt", "nested source");
    makeFile("folder/.hidden", "hidden source");
    makeFile("external/precious.txt", "outside the moved tree");
    ASSERT_TRUE(QDir().mkdir(path("folder/empty")));
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    const QString source = path("folder");
    const QString destination = path("destination/folder");
    const auto identity = coretest::entryIdentity(source);
    ASSERT_TRUE(identity);
    QStringList sources{source,
                        path("folder/nested"),
                        path("folder/nested/deeper"),
                        path("folder/nested/deeper/child.txt"),
                        path("folder/.hidden"),
                        path("folder/empty")};
    const QString linkText = QStringLiteral("../../../external");
    const QString danglingText = QStringLiteral("missing-target");
    const bool withLinks = FileOperations::createSymlink(linkText, path("folder/nested/deeper/external-link"));
    if(withLinks) {
        ASSERT_TRUE(FileOperations::createSymlink(danglingText, path("folder/dangling-link")));
        sources.push_back(path("folder/nested/deeper/external-link"));
        sources.push_back(path("folder/dangling-link"));
    }

    ASSERT_NE(m_service.start({source}, path("destination"), FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, quint64(sources.size()));
    EXPECT_EQ(m_summary.succeeded, quint64(sources.size()));
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.skipped, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_TRUE(m_conflicts.empty());
    EXPECT_FALSE(m_service.busy());
    expectMovedSubtree(sources, path("destination"));
    EXPECT_EQ(coretest::entryIdentity(destination), identity);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(contents(path("destination/folder/nested/deeper/child.txt")), QByteArray("nested source"));
    EXPECT_EQ(contents(path("destination/folder/.hidden")), QByteArray("hidden source"));
    EXPECT_TRUE(QFileInfo(path("destination/folder/empty")).isDir());
    EXPECT_TRUE(QDir(path("destination/folder/empty")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    EXPECT_EQ(contents(path("external/precious.txt")), QByteArray("outside the moved tree"));
    if(withLinks) {
        std::error_code error;
        const QString movedLink = path("destination/folder/nested/deeper/external-link");
        const QString movedDangling = path("destination/folder/dangling-link");
        EXPECT_TRUE(QFileInfo(movedLink).isSymLink());
        EXPECT_TRUE(QFileInfo(movedDangling).isSymLink());
        EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(movedLink), error),
                  coretest::nativePath(linkText));
        EXPECT_FALSE(error) << error.message();
        EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(movedDangling), error),
                  coretest::nativePath(danglingText));
        EXPECT_FALSE(error) << error.message();
        // Follow the target: QFileInfo::exists observes native link entries on Windows.
        EXPECT_FALSE(std::filesystem::exists(coretest::nativePath(movedDangling), error));
        EXPECT_FALSE(error) << error.message();
        EXPECT_FALSE(QFileInfo::exists(path("destination/external")));
    }
    EXPECT_TRUE(backups().isEmpty());
}

TEST_F(TestFileOpsService, SameDeviceDirectoryMoveDenialFailsWithoutCopyingChildren) {
    makeFile("source/folder/nested/child.txt", "kept source");
    makeFile("source/folder/.hidden", "kept hidden");
    ASSERT_TRUE(QDir().mkdir(path("source/folder/empty")));
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    const QString source = path("source/folder");
    const auto identity = coretest::entryIdentity(source);
    ASSERT_TRUE(identity);
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(source);
    const HANDLE holder =
        CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if(holder == INVALID_HANDLE_VALUE)
        GTEST_SKIP() << "cannot hold directory without delete sharing: Win32 " << GetLastError();
    const auto close = qScopeGuard([holder] {
        CloseHandle(holder);
    });
#else
    const auto capability = coretest::unwritableDirectories();
    if(!capability.ok)
        GTEST_SKIP() << qPrintable(capability.reason);
    ASSERT_TRUE(QFile::setPermissions(path("source"), QFile::ReadOwner | QFile::ExeOwner));
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(path("source"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    });
#endif
    // Verify that this host denies renaming the root while its children remain
    // readable and writable, so an incorrect copy fallback would be observable.
    std::error_code error;
    const QString probe = path("destination/denial-probe");
    std::filesystem::rename(coretest::nativePath(source), coretest::nativePath(probe), error);
    if(!error) {
        std::filesystem::rename(coretest::nativePath(probe), coretest::nativePath(source), error);
        ASSERT_FALSE(error) << error.message();
        GTEST_SKIP() << "host did not enforce the staged directory rename denial";
    }
    ASSERT_NE(error, std::errc::cross_device_link);
    const int expectedError = error.value();

    ASSERT_NE(m_service.start({source}, path("destination"), FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 5U);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_EQ(m_summary.skipped, 4U);
    EXPECT_EQ(m_summary.succeeded, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_TRUE(m_conflicts.empty());
    ASSERT_EQ(m_items.size(), 5U);
    EXPECT_EQ(m_items.front().sourcePath, source);
    EXPECT_EQ(m_items.front().result, FileOpResult::OTHER_ERROR);
    EXPECT_EQ(m_items.front().result.nativeError, expectedError) << qPrintable(m_items.front().result.detail);
    EXPECT_TRUE(m_items.front().selectedRoot);
    EXPECT_FALSE(m_items.front().skipped);
    for(size_t index = 0; index < m_items.size(); ++index) {
        EXPECT_FALSE(m_items[index].sourceRemoved);
        if(index) {
            EXPECT_TRUE(m_items[index].skipped);
            EXPECT_EQ(m_items[index].result, FileOpResult::NOTHING_TO_DO);
        }
    }
    EXPECT_EQ(coretest::entryIdentity(source), identity);
    EXPECT_EQ(contents(path("source/folder/nested/child.txt")), QByteArray("kept source"));
    EXPECT_EQ(contents(path("source/folder/.hidden")), QByteArray("kept hidden"));
    EXPECT_TRUE(QFileInfo(path("source/folder/empty")).isDir());
    EXPECT_FALSE(QFileInfo::exists(path("destination/folder")));
    EXPECT_TRUE(QDir(path("destination"))
                    .entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)
                    .isEmpty());
}

TEST_F(TestFileOpsService, CrossDeviceDirectoryMoveFallsBackToCopyAndRemovesEntireSource) {
    auto crossDevice = coretest::crossDeviceTempDir(path(""));
    if(!crossDevice.directory)
        GTEST_SKIP() << qPrintable(crossDevice.reason);
    makeFile("folder/nested/child.txt", "directory across devices");
    makeFile("folder/.hidden", "hidden across devices");
    ASSERT_TRUE(QDir().mkdir(path("folder/empty")));
    const QString source = path("folder");
    const QString destinationDirectory = crossDevice.directory->path();
    const QString destination = crossDevice.directory->filePath("folder");
    const auto identity = coretest::entryIdentity(source);
    ASSERT_TRUE(identity);
    // Check an actual directory rename too: no fake error or merge can select
    // the fallback, and the failed probe leaves the service's destination absent.
    std::error_code error;
    std::filesystem::rename(coretest::nativePath(source), coretest::nativePath(destination), error);
    ASSERT_EQ(error, std::errc::cross_device_link) << error.message();
    ASSERT_FALSE(QFileInfo::exists(destination));
    ASSERT_TRUE(QFileInfo(source).isDir());
    const QStringList sources{source, path("folder/nested"), path("folder/nested/child.txt"), path("folder/.hidden"),
                              path("folder/empty")};

    ASSERT_NE(m_service.start({source}, destinationDirectory, FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, quint64(sources.size()));
    EXPECT_EQ(m_summary.succeeded, quint64(sources.size()));
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.skipped, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_TRUE(m_conflicts.empty());
    expectMovedSubtree(sources, destinationDirectory);
    const auto movedIdentity = coretest::entryIdentity(destination);
    ASSERT_TRUE(movedIdentity);
    EXPECT_NE(movedIdentity, identity);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(contents(QDir(destination).filePath("nested/child.txt")), QByteArray("directory across devices"));
    EXPECT_EQ(contents(QDir(destination).filePath(".hidden")), QByteArray("hidden across devices"));
    EXPECT_TRUE(QFileInfo(QDir(destination).filePath("empty")).isDir());
    EXPECT_TRUE(QDir(QDir(destination).filePath("empty")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    EXPECT_TRUE(backups(destinationDirectory).isEmpty());
}

TEST_F(TestFileOpsService, CrossDeviceMoveFallsBackToCopyAndRemovesSource) {
    auto crossDevice = coretest::crossDeviceTempDir(path(""));
    if(!crossDevice.directory)
        GTEST_SKIP() << qPrintable(crossDevice.reason);
    const QString source = makeFile("source/file.txt", "copied across devices");
    const QString destinationDirectory = crossDevice.directory->path();
    const QString destination = crossDevice.directory->filePath("file.txt");
    {
        QFile old(destination);
        ASSERT_TRUE(old.open(QIODevice::WriteOnly));
        ASSERT_EQ(old.write("old destination"), 15);
    }
    overwrite();

    ASSERT_NE(m_service.start({source}, destinationDirectory, FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(m_conflicts.size(), 1U);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_TRUE(m_items.front().sourceRemoved);
    EXPECT_EQ(m_items.front().result, FileOpResult::SUCCESS) << qPrintable(m_items.front().result.detail);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(contents(destination), QByteArray("copied across devices"));
    EXPECT_TRUE(backups(destinationDirectory).isEmpty());
}

TEST_F(TestFileOpsService, CrossDeviceSourceRemovalFailureIsWarningAndKeepsBothCopies) {
    auto crossDevice = coretest::crossDeviceTempDir(path(""));
    if(!crossDevice.directory)
        GTEST_SKIP() << qPrintable(crossDevice.reason);
    const QString source = makeFile("source/file.txt", "copied across devices");
    const QString destinationDirectory = crossDevice.directory->path();
    const QString destination = crossDevice.directory->filePath("file.txt");
    {
        QFile old(destination);
        ASSERT_TRUE(old.open(QIODevice::WriteOnly));
        ASSERT_EQ(old.write("old destination"), 15);
    }
    overwrite();
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(source);
    const HANDLE holder =
        CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(holder, INVALID_HANDLE_VALUE);
    const auto close = qScopeGuard([holder] {
        CloseHandle(holder);
    });
    const QString probe = QDir::toNativeSeparators(crossDevice.directory->filePath("locked-source-probe"));
    const BOOL renamed = MoveFileExW(reinterpret_cast<LPCWSTR>(native.utf16()),
                                     reinterpret_cast<LPCWSTR>(probe.utf16()), MOVEFILE_WRITE_THROUGH);
    const DWORD renameError = renamed ? ERROR_SUCCESS : GetLastError();
    ASSERT_FALSE(renamed);
    if(renameError != ERROR_NOT_SAME_DEVICE)
        GTEST_SKIP() << "locked-source rename reports Win32 " << renameError
                     << " before cross-device detection; copy/remove cannot be reached";
#else
    const auto capability = coretest::unwritableDirectories();
    if(!capability.ok)
        GTEST_SKIP() << qPrintable(capability.reason);
    ASSERT_TRUE(QFile::setPermissions(path("source"), QFile::ReadOwner | QFile::ExeOwner));
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(path("source"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    });
#endif

    ASSERT_NE(m_service.start({source}, destinationDirectory, FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.warnings, 1U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.succeeded, 0U);
    EXPECT_EQ(m_conflicts.size(), 1U);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_FALSE(m_items.front().sourceRemoved);
    EXPECT_EQ(m_items.front().result, FileOpResult::SOURCE_NOT_REMOVED);
    EXPECT_FALSE(m_items.front().result.detail.isEmpty());
    EXPECT_EQ(contents(source), QByteArray("copied across devices"));
    EXPECT_EQ(contents(destination), QByteArray("copied across devices"));
    EXPECT_TRUE(backups(destinationDirectory).isEmpty());
}

TEST_F(TestFileOpsService, DestructionWhileAwaitingConflictNeverWaitsForGuiReply) {
    const QString source = makeFile("source.txt", "new");
    makeFile("destination/source.txt", "old");
    auto service = std::make_unique<FileOpsService>(m_pool);
    bool waiting = false;
    QObject::connect(service.get(), &FileOpsService::conflict, service.get(),
                     [&](quint64, const FileOpsService::Conflict &) {
                         waiting = true;
                     });
    service->start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_TRUE_TIMEOUT(waiting, 5000);
    service.reset();
    QCoreApplication::processEvents();
    EXPECT_EQ(contents(source), QByteArray("new"));
    EXPECT_EQ(contents(path("destination/source.txt")), QByteArray("old"));
}

TEST_F(TestFileOpsService, RenameRebasesDirectoryChildrenAndAsksAgainForOccupiedName) {
    makeFile("folder/child/nested.txt", "new");
    makeFile("destination/folder", "original");
    makeFile("destination/taken", "also original");
    const auto id = m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Copy);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    const auto first = m_conflicts.front().id;
    m_service.resolve(id, first, FileOpsService::Resolution::Rename, false, "../escape");
    m_service.resolve(id, first, FileOpsService::Resolution::Rename, false, "");
    EXPECT_TRUE(m_service.busy());
    EXPECT_TRUE(m_finished.empty());
    m_service.resolve(id, first, FileOpsService::Resolution::Rename, true, "taken");
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 2U, 5000);
    EXPECT_EQ(m_conflicts.back().destinationPath, path("destination/taken"));
    EXPECT_NE(m_conflicts.back().id, first);
    m_service.resolve(id, first, FileOpsService::Resolution::Overwrite);
    EXPECT_EQ(contents(path("destination/taken")), QByteArray("also original"));
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Rename, false, "renamed.folder");
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(contents(path("destination/renamed.folder/child/nested.txt")), QByteArray("new"));
    EXPECT_EQ(contents(path("destination/folder")), QByteArray("original"));
    EXPECT_EQ(contents(path("destination/taken")), QByteArray("also original"));
    EXPECT_TRUE(backups().isEmpty());
}

TEST_F(TestFileOpsService, RenameDoesNotApplyToAllConflictsOfTheSameKind) {
    const QString a = makeFile("a.txt", "a");
    const QString b = makeFile("b.txt", "b");
    makeFile("destination/a.txt", "old a");
    makeFile("destination/b.txt", "old b");
    const auto id = m_service.start({a, b}, path("destination"), FileOpsService::Mode::Copy);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Rename, true, "renamed.txt");
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 2U, 5000);
    EXPECT_EQ(m_conflicts.back().sourcePath, b);
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Skip);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(contents(path("destination/renamed.txt")), QByteArray("a"));
    EXPECT_EQ(contents(path("destination/b.txt")), QByteArray("old b"));
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.skipped, 1U);
}

TEST_F(TestFileOpsService, AChangedConflictKindRequiresAnotherDecisionBeforeOverwrite) {
    const QString source = makeFile("source.txt", "new");
    makeFile("destination/source.txt", "old");
    makeFile("external.txt", "precious");
    if(!FileOperations::createSymlink(path("external.txt"), path("probe-link")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    const auto id = m_service.start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    ASSERT_TRUE(QFile::remove(path("destination/source.txt")));
    ASSERT_TRUE(FileOperations::createSymlink(path("external.txt"), path("destination/source.txt")));
    m_service.resolve(id, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 2U, 5000);
    EXPECT_TRUE(m_conflicts.back().destinationSymlink);
    EXPECT_EQ(contents(path("external.txt")), QByteArray("precious"));
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Skip);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(QFileInfo(path("destination/source.txt")).isSymLink());
    EXPECT_TRUE(QFileInfo::exists(source));
}

TEST_F(TestFileOpsService, ChangedSourceKindWhileConflictWaitsDoesNotTransferAnotherEntry) {
    const QString source = makeFile("source.txt", "new");
    makeFile("destination/source.txt", "old");
    const auto id = m_service.start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    ASSERT_TRUE(QFile::remove(source));
    ASSERT_TRUE(QDir().mkdir(source));
    m_service.resolve(id, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_EQ(contents(path("destination/source.txt")), QByteArray("old"));
    EXPECT_TRUE(backups().isEmpty());
}

TEST_F(TestFileOpsService, FileCannotReplaceARealDirectoryButCanRenameAroundIt) {
    const QString source = makeFile("source.txt", "new");
    makeFile("destination/source.txt/precious.txt", "precious");
    const auto id = m_service.start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    EXPECT_TRUE(m_conflicts.front().destinationDirectory);
    m_service.resolve(id, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_EQ(contents(path("destination/source.txt/precious.txt")), QByteArray("precious"));
    const auto second = m_service.start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 2U, 5000);
    m_service.resolve(second, m_conflicts.back().id, FileOpsService::Resolution::Rename, false, "renamed.txt");
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 2U, 5000);
    EXPECT_EQ(contents(path("destination/renamed.txt")), QByteArray("new"));
    EXPECT_EQ(contents(path("destination/source.txt/precious.txt")), QByteArray("precious"));
}

TEST_F(TestFileOpsService, TrailingSlashAndDotKeepTheSourceDirectoryName) {
    makeFile("folder/child.txt", "new");
    FileOpsService::Options options;
    options.createDestination = true;
    m_service.start({path("folder/")}, path("destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(contents(path("destination/folder/child.txt")), QByteArray("new"));
    EXPECT_FALSE(QFileInfo::exists(path("destination/child.txt")));
    m_service.start({path("folder/.")}, path("second-destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 2U, 5000);
    EXPECT_EQ(contents(path("second-destination/folder/child.txt")), QByteArray("new"));
    EXPECT_FALSE(QFileInfo::exists(path("second-destination/child.txt")));
}

TEST_F(TestFileOpsService, SourceAncestorsFollowNativeDotDotSemanticsWithoutFollowingRootLink) {
    makeFile("actual/folder/child.txt", "physical source");
    makeFile("folder/child.txt", "lexical decoy");
    makeFile("actual/inner/child.txt", "ancestor source");
    if(!FileOperations::createSymlink(path("actual/inner"), path("alias")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    FileOpsService::Options options;
    options.createDestination = true;
    m_service.start({path("alias/../folder")}, path("destination"), FileOpsService::Mode::Move, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
#ifdef Q_OS_WIN
    // Win32 collapses ".." before resolving native directory symlinks.
    EXPECT_EQ(contents(path("destination/folder/child.txt")), QByteArray("lexical decoy"));
    EXPECT_EQ(contents(path("actual/folder/child.txt")), QByteArray("physical source"));
    EXPECT_FALSE(QFileInfo::exists(path("folder")));
#else
    // POSIX traverses the symlink before applying "..".
    EXPECT_EQ(contents(path("destination/folder/child.txt")), QByteArray("physical source"));
    EXPECT_EQ(contents(path("folder/child.txt")), QByteArray("lexical decoy"));
    EXPECT_FALSE(QFileInfo::exists(path("actual/folder")));
#endif
    // Without "..", an ancestor symlink must be followed on both platforms.
    m_service.start({path("alias/child.txt")}, path("ancestor-destination"), FileOpsService::Mode::Move, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 2U, 5000);
    EXPECT_EQ(contents(path("ancestor-destination/child.txt")), QByteArray("ancestor source"));
    EXPECT_FALSE(QFileInfo::exists(path("actual/inner/child.txt")));
    m_service.start({path("alias")}, path("second-destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 3U, 5000);
    EXPECT_TRUE(QFileInfo(path("second-destination/alias")).isSymLink());
}

TEST_F(TestFileOpsService, CancellationWhileConflictWaitsFinishesAndIgnoresItsLateReply) {
    const QString source = makeFile("source.txt", "new");
    makeFile("destination/source.txt", "old");
    const auto id = m_service.start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    m_service.cancel(id);
    m_service.resolve(id, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 0U);
    EXPECT_EQ(contents(source), QByteArray("new"));
    EXPECT_EQ(contents(path("destination/source.txt")), QByteArray("old"));
}

TEST_F(TestFileOpsService, CancellationAfterAnItemKeepsTheFixedProgressTotal) {
    makeFile("folder/a.txt", "a");
    makeFile("folder/b.txt", "b");
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    quint64 lastTotal = 0;
    bool fixed = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [&fixed, &lastTotal](quint64, quint64 completed, quint64 total, const QString &) {
                         if(fixed) {
                             EXPECT_EQ(total, 3U);
                         }
                         if(total) {
                             fixed = true;
                         }
                         EXPECT_LE(completed, total);
                         lastTotal = total;
                     });
    QObject::connect(&m_service, &FileOpsService::itemFinished, &m_service, [this](quint64 id, const auto &) {
        m_service.cancel(id);
    });
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Copy);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(lastTotal, 3U);
    EXPECT_EQ(QDir(path("destination/folder")).entryList(QDir::Files).size(), 1);
}

TEST_F(TestFileOpsService, CancelBeforeDirectoryCommitLeavesTheScannedTreeUntouched) {
    makeFile("folder/nested/child.txt", "kept source");
    makeFile("folder/.hidden", "kept hidden");
    ASSERT_TRUE(QDir().mkdir(path("folder/empty")));
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    const QString source = path("folder");
    const auto identity = coretest::entryIdentity(source);
    ASSERT_TRUE(identity);
    QSemaphore entered, release;
    const auto unblock = qScopeGuard([&] {
        release.release();
        m_pool.waitForOwner(PoolOwner::Maintenance);
    });
    bool cancelled = false;
    quint64 lastTotal = 0;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [&](quint64 id, quint64 completed, quint64 total, const QString &) {
                         if(!total)
                             return;
                         EXPECT_EQ(total, 5U);
                         lastTotal = total;
                         if(cancelled)
                             return;
                         EXPECT_EQ(completed, 0U);
                         m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                                           entered.release();
                                           release.acquire();
                                       }));
                         ASSERT_TRUE(entered.tryAcquire(1, 5000));
                         m_service.cancel(id);
                         cancelled = true;
                     });

    ASSERT_NE(m_service.start({source}, path("destination"), FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_TRUE_TIMEOUT(cancelled, 5000);
    EXPECT_TRUE(m_finished.empty());
    EXPECT_TRUE(m_items.empty());
    EXPECT_FALSE(QFileInfo::exists(path("destination/folder")));
    EXPECT_EQ(coretest::entryIdentity(source), identity);
    release.release();
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 0U);
    EXPECT_EQ(m_summary.succeeded, 0U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(lastTotal, 5U);
    EXPECT_TRUE(m_items.empty());
    EXPECT_EQ(contents(path("folder/nested/child.txt")), QByteArray("kept source"));
    EXPECT_EQ(contents(path("folder/.hidden")), QByteArray("kept hidden"));
    EXPECT_TRUE(QFileInfo(path("folder/empty")).isDir());
    EXPECT_FALSE(QFileInfo::exists(path("destination/folder")));
}

TEST_F(TestFileOpsService, CancelAfterDirectoryCommitReportsWholeBatchWithoutFinalizingRecreatedSource) {
    makeFile("folder/nested/child.txt", "committed source");
    makeFile("folder/.hidden", "committed hidden");
    makeFile("pending/kept.txt", "pending source");
    ASSERT_TRUE(QDir().mkdir(path("folder/empty")));
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    const QString source = path("folder");
    const auto identity = coretest::entryIdentity(source);
    ASSERT_TRUE(identity);
    const QStringList sources{source, path("folder/nested"), path("folder/nested/child.txt"), path("folder/.hidden"),
                              path("folder/empty")};
    bool cancelled = false;
    quint64 lastTotal = 0;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [&](quint64, quint64 completed, quint64 total, const QString &) {
                         if(total) {
                             EXPECT_EQ(total, 7U);
                             EXPECT_LE(completed, quint64(sources.size()));
                             lastTotal = total;
                         }
                     });
    QObject::connect(&m_service, &FileOpsService::itemFinished, &context,
                     [&](quint64 id, const FileOpsService::ItemResult &item) {
                         if(cancelled)
                             return;
                         cancelled = true;
                         EXPECT_EQ(item.result, FileOpResult::SUCCESS);
                         EXPECT_TRUE(item.sourceRemoved);
                         EXPECT_FALSE(QFileInfo::exists(source));
                         EXPECT_EQ(coretest::entryIdentity(path("destination/folder")), identity);
                         makeFile("folder/after-commit.txt", "new source must survive");
                         m_service.cancel(id);
                         // A cancellation finalizer must not retire an operation
                         // halfway through delivering its committed native batch.
                         m_pool.waitForOwner(PoolOwner::FileOps);
                         QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
                         EXPECT_TRUE(m_finished.empty());
                     });

    ASSERT_NE(m_service.start({source, path("pending")}, path("destination"), FileOpsService::Mode::Move), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(cancelled);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, quint64(sources.size()));
    EXPECT_EQ(m_summary.succeeded, quint64(sources.size()));
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.skipped, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(lastTotal, 7U);
    EXPECT_TRUE(m_conflicts.empty());
    expectMovedSubtree(sources, path("destination"));
    EXPECT_EQ(coretest::entryIdentity(path("destination/folder")), identity);
    EXPECT_EQ(contents(path("destination/folder/nested/child.txt")), QByteArray("committed source"));
    EXPECT_EQ(contents(path("destination/folder/.hidden")), QByteArray("committed hidden"));
    EXPECT_EQ(contents(path("folder/after-commit.txt")), QByteArray("new source must survive"));
    EXPECT_FALSE(QFileInfo::exists(path("folder/nested")));
    EXPECT_EQ(contents(path("pending/kept.txt")), QByteArray("pending source"));
    EXPECT_FALSE(QFileInfo::exists(path("destination/pending")));
    EXPECT_FALSE(m_service.busy());
}

TEST_F(TestFileOpsService, SourceAncestorSwappedToSymlinkNeverMovesExternalChildren) {
    makeFile("folder/child.txt", "planned source");
    makeFile("external/child.txt", "precious");
    makeFile("destination/folder/existing.txt", "existing destination merge");
    if(!FileOperations::createSymlink(path("external"), path("probe-link")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    bool swapped = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &swapped](quint64, quint64 completed, quint64 total, const QString &current) {
                         if(swapped || !total || completed || current != path("folder") ||
                            !QFileInfo::exists(path("destination/folder")))
                             return;
                         swapped = true;
                         ASSERT_TRUE(QDir().rename(path("folder"), path("saved-folder")));
                         ASSERT_TRUE(FileOperations::createSymlink(path("external"), path("folder")));
                     });
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(swapped);
    EXPECT_EQ(contents(path("external/child.txt")), QByteArray("precious"));
    EXPECT_EQ(contents(path("saved-folder/child.txt")), QByteArray("planned source"));
    EXPECT_FALSE(QFileInfo::exists(path("destination/folder/child.txt")));
    EXPECT_GE(m_summary.failed, 1U);
}

TEST_F(TestFileOpsService, DestinationAncestorSwappedToSymlinkNeverWritesExternalChildren) {
    makeFile("folder/child.txt", "planned source");
    makeFile("external/child.txt", "precious");
    makeFile("destination/folder/existing.txt", "existing destination merge");
    if(!FileOperations::createSymlink(path("external"), path("probe-link")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    bool swapped = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &swapped](quint64, quint64 completed, quint64 total, const QString &current) {
                         if(swapped || !total || completed || current != path("folder") ||
                            !QFileInfo::exists(path("destination/folder")))
                             return;
                         swapped = true;
                         ASSERT_TRUE(QDir().rename(path("destination/folder"), path("saved-destination")));
                         ASSERT_TRUE(FileOperations::createSymlink(path("external"), path("destination/folder")));
                     });
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(swapped);
    EXPECT_EQ(contents(path("external/child.txt")), QByteArray("precious"));
    EXPECT_EQ(contents(path("folder/child.txt")), QByteArray("planned source"));
    EXPECT_FALSE(QFileInfo::exists(path("saved-destination/child.txt")));
    EXPECT_GE(m_summary.failed, 1U);
}

TEST_F(TestFileOpsService, SwappedDestinationBaseIsRejectedBeforeCreatingMissingSuffix) {
    const QString source = makeFile("source.txt", "source");
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    ASSERT_TRUE(QDir().mkdir(path("external")));
    if(!FileOperations::createSymlink(path("external"), path("probe-link")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    bool swapped = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &swapped](quint64, quint64, quint64 total, const QString &) {
                         if(swapped || !total)
                             return;
                         swapped = true;
                         ASSERT_TRUE(QDir().rename(path("destination"), path("saved-destination")));
                         ASSERT_TRUE(FileOperations::createSymlink(path("external"), path("destination")));
                     });
    FileOpsService::Options options;
    options.createDestination = true;
    m_service.start({source}, path("destination/missing/inner"), FileOpsService::Mode::Move, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(swapped);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_FALSE(QFileInfo::exists(path("external/missing")));
    EXPECT_EQ(contents(source), QByteArray("source"));
}

TEST_F(TestFileOpsService, NewDirectoriesRestoreSourceStampsAfterAllChildren) {
    makeFile("folder/nested/child.txt", "source");
    const QDateTime modified = QDateTime::currentDateTimeUtc().addDays(-17);
    const QDateTime accessed = modified.addDays(-2);
    ASSERT_EQ(FileOperations::restoreEntryTimestamps(path("folder"), modified, accessed), FileOpResult::SUCCESS);
    ASSERT_EQ(FileOperations::restoreEntryTimestamps(path("folder/nested"), modified, accessed), FileOpResult::SUCCESS);
    const QDateTime sourceModified = QFileInfo(path("folder")).lastModified();
    const QDateTime sourceAccessed = QFileInfo(path("folder")).lastRead();
    FileOpsService::Options options;
    options.createDestination = true;
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(QFileInfo(path("destination/folder")).lastModified(), sourceModified);
    EXPECT_EQ(QFileInfo(path("destination/folder")).lastRead(), sourceAccessed);
    EXPECT_EQ(QFileInfo(path("destination/folder/nested")).lastModified(), sourceModified);
    EXPECT_EQ(QFileInfo(path("destination/folder/nested")).lastRead(), sourceAccessed);
    EXPECT_EQ(contents(path("destination/folder/nested/child.txt")), QByteArray("source"));
}

TEST_F(TestFileOpsService, MergedDirectoriesRetainTheirOriginalDestinationStamps) {
    makeFile("folder/new.txt", "source");
    makeFile("destination/folder/old.txt", "old");
    const QDateTime modified = QDateTime::currentDateTimeUtc().addDays(-9);
    const QDateTime accessed = modified.addDays(-2);
    ASSERT_EQ(FileOperations::restoreEntryTimestamps(path("destination/folder"), modified, accessed),
              FileOpResult::SUCCESS);
    const QDateTime oldModified = QFileInfo(path("destination/folder")).lastModified();
    const QDateTime oldAccessed = QFileInfo(path("destination/folder")).lastRead();
    // A real directory merges without a conflict reply; only child collisions
    // need a decision. Its original destination timestamps survive the merge.
    m_service.start({path("folder")}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_conflicts.empty());
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(QFileInfo(path("destination/folder")).lastModified(), oldModified);
    EXPECT_EQ(QFileInfo(path("destination/folder")).lastRead(), oldAccessed);
    EXPECT_EQ(contents(path("destination/folder/new.txt")), QByteArray("source"));
    EXPECT_EQ(contents(path("destination/folder/old.txt")), QByteArray("old"));
    EXPECT_FALSE(QFileInfo::exists(path("folder")));
}

TEST_F(TestFileOpsService, ReadOnlyRegularFilePreservesTimestampsThroughService) {
    const QString source = makeFile("source.txt", "source");
    const QDateTime modified = QDateTime::currentDateTimeUtc().addDays(-17);
    const QDateTime accessed = modified.addDays(-2);
    ASSERT_EQ(FileOperations::restoreEntryTimestamps(source, modified, accessed), FileOpResult::SUCCESS);
    const QDateTime sourceModified = QFileInfo(source).lastModified();
    const QDateTime sourceAccessed = QFileInfo(source).lastRead();
    ASSERT_TRUE(QFile::setPermissions(source, QFile::ReadOwner));
    const auto restorePermissions = qScopeGuard([&] {
        QFile::setPermissions(source, QFile::ReadOwner | QFile::WriteOwner);
        QFile::setPermissions(path("destination/source.txt"), QFile::ReadOwner | QFile::WriteOwner);
    });
    FileOpsService::Options options;
    options.createDestination = true;
    m_service.start({source}, path("destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.warnings, 0U);
    EXPECT_EQ(QFileInfo(path("destination/source.txt")).lastModified(), sourceModified);
    EXPECT_EQ(QFileInfo(path("destination/source.txt")).lastRead(), sourceAccessed);
}

TEST_F(TestFileOpsService, DestructionAfterPartialReplacementLogsRetainedBackupPath) {
    makeFile("folder/a.txt", "a");
    makeFile("folder/b.txt", "b");
    makeFile("destination/folder", "original destination");
    auto service = std::make_unique<FileOpsService>(m_pool);
    bool itemDelivered = false;
    QObject::connect(service.get(), &FileOpsService::conflict, service.get(), [&](quint64 id, const auto &conflict) {
        service->resolve(id, conflict.id, FileOpsService::Resolution::Overwrite);
    });
    QObject::connect(service.get(), &FileOpsService::itemFinished, service.get(), [&](quint64, const auto &) {
        itemDelivered = true;
        service.reset();
    });
    ::testing::internal::CaptureStderr();
    service->start({path("folder")}, path("destination"), FileOpsService::Mode::Move);
    EXPECT_TRY_TRUE_TIMEOUT(itemDelivered, 5000);
    const std::string log = ::testing::internal::GetCapturedStderr();
    const QStringList trail = backups();
    ASSERT_EQ(trail.size(), 1);
    const QString backup = path("destination/") + trail.front();
    EXPECT_NE(log.find(backup.toStdString()), std::string::npos);
    EXPECT_NE(log.find("shutdown:"), std::string::npos);
    EXPECT_EQ(contents(backup), QByteArray("original destination"));
    EXPECT_TRUE(QFileInfo::exists(path("folder")));
    QCoreApplication::processEvents();
}

TEST_F(TestFileOpsService, DestructionBeforeItemDeliveryLogsTheCompletedOutcome) {
    const QString source = makeFile("source.txt", "source");
    ASSERT_TRUE(QDir().mkdir(path("destination")));
    auto service = std::make_unique<FileOpsService>(m_pool);
    service->start({source}, path("destination"), FileOpsService::Mode::Copy);
    // Root scan, fixed-plan publication, destination preparation: release each
    // report explicitly, then run the copy without delivering its report.
    for(int step = 0; step < 3; ++step) {
        m_pool.waitForOwner(PoolOwner::FileOps);
        QCoreApplication::sendPostedEvents(service.get(), QEvent::MetaCall);
    }
    m_pool.waitForOwner(PoolOwner::FileOps);
    ASSERT_TRUE(QFileInfo::exists(path("destination/source.txt")));
    ::testing::internal::CaptureStderr();
    service.reset();
    const std::string log = ::testing::internal::GetCapturedStderr();
    EXPECT_NE(log.find(source.toStdString()), std::string::npos);
    EXPECT_NE(log.find("shutdown:"), std::string::npos);
    EXPECT_EQ(contents(path("destination/source.txt")), QByteArray("source"));
    QCoreApplication::processEvents();
}

TEST_F(TestFileOpsService, RemovalDefersFilesystemWorkToPoolAndSharesBusyState) {
    QSemaphore entered, release;
    m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                      entered.release();
                      release.acquire();
                  }));
    const auto unblock = qScopeGuard([&] {
        release.release();
        m_pool.waitForOwner(PoolOwner::Maintenance);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    EXPECT_EQ(m_service.startRemoval({}, FileOpsService::RemovalMode::Permanent), 0U);
    const QString source = path("not-created-yet.txt");
    const auto id = m_service.startRemoval({source}, FileOpsService::RemovalMode::Permanent);
    ASSERT_NE(id, 0U);
    EXPECT_TRUE(m_service.busy());
    EXPECT_EQ(m_service.startRemoval({path("other.txt")}, FileOpsService::RemovalMode::Trash), 0U);
    EXPECT_EQ(m_service.start({source}, path("destination"), FileOpsService::Mode::Copy), 0U);
    EXPECT_TRUE(m_finished.empty());
    EXPECT_TRUE(m_items.empty());
    makeFile("not-created-yet.txt", "created after start");
    release.release();
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_finished.front(), id);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_FALSE(m_service.busy());
}

TEST_F(TestFileOpsService, RemovalCancelDrainsQueuedJobsWithoutWaitingForBlockedPool) {
    QSemaphore entered, release;
    m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                      entered.release();
                      release.acquire();
                  }));
    const auto unblock = qScopeGuard([&] {
        release.release();
        m_pool.waitForOwner(PoolOwner::Maintenance);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    const QString source = makeFile("source.txt", "untouched");
    for(const auto mode : {FileOpsService::RemovalMode::Permanent, FileOpsService::RemovalMode::Trash}) {
        SCOPED_TRACE(static_cast<int>(mode));
        const auto previousFinished = m_finished.size();
        const auto id = m_service.startRemoval({source}, mode);
        ASSERT_NE(id, 0U);
        m_service.cancel(id);
        ASSERT_EQ(m_finished.size(), previousFinished + 1);
        EXPECT_EQ(m_finished.back(), id);
        EXPECT_TRUE(m_summary.cancelled);
        EXPECT_EQ(m_summary.completed, 0U);
        EXPECT_TRUE(m_items.empty());
        EXPECT_FALSE(m_service.busy());
        EXPECT_EQ(contents(source), QByteArray("untouched"));
    }
}

TEST_F(TestFileOpsService, RemovalCancelAfterWorkerReturnsBeforeDeliveryDoesNotStrandOperation) {
    const QString source = makeFile("source.txt", "untouched");
    const auto id = m_service.startRemoval({source}, FileOpsService::RemovalMode::Permanent);
    // The first scan report is queued, but has not been delivered to the GUI.
    m_pool.waitForOwner(PoolOwner::FileOps);
    m_service.cancel(id);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 0U);
    EXPECT_TRUE(m_items.empty());
    EXPECT_FALSE(m_service.busy());
    EXPECT_EQ(contents(source), QByteArray("untouched"));
}

TEST_F(TestFileOpsService, RemovalCancelsLargeDirectoryScanBeforeRemovingAnyEntry) {
    for(int index = 0; index < 300; ++index)
        makeFile(QStringLiteral("folder/file-%1.txt").arg(index));
    int scanNotifications = 0;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &scanNotifications](quint64 id, quint64 completed, quint64 total, const QString &) {
                         EXPECT_EQ(QThread::currentThread(), m_service.thread());
                         if(!total && !completed && ++scanNotifications == 3)
                             m_service.cancel(id);
                     });
    ASSERT_NE(m_service.startRemoval({path("folder")}, FileOpsService::RemovalMode::Permanent), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_GE(scanNotifications, 3);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 0U);
    EXPECT_TRUE(m_items.empty());
    EXPECT_EQ(QDir(path("folder")).entryList(QDir::Files).size(), 300);
    EXPECT_FALSE(m_service.busy());
}

TEST_F(TestFileOpsService, PermanentRemovalReportsEveryEntryBottomUpWithFixedProgressTotal) {
    makeFile("folder/nested/child.txt", "nested");
    makeFile("folder/leaf.txt", "leaf");
    makeFile("folder/.hidden.txt", "hidden");
    ASSERT_TRUE(QDir().mkdir(path("folder/empty")));
    quint64 lastCompleted = 0;
    quint64 lastTotal = 0;
    bool sawScan = false;
    bool fixed = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &lastCompleted, &lastTotal, &sawScan, &fixed](quint64, quint64 completed, quint64 total,
                                                                          const QString &) {
                         EXPECT_EQ(QThread::currentThread(), m_service.thread());
                         EXPECT_GE(completed, lastCompleted);
                         EXPECT_LE(completed, total);
                         if(fixed) {
                             EXPECT_EQ(total, 6U);
                         }
                         if(total) {
                             fixed = true;
                             EXPECT_EQ(total, 6U);
                         } else {
                             sawScan = true;
                             EXPECT_EQ(completed, 0U);
                         }
                         lastCompleted = completed;
                         lastTotal = total;
                     });
    const auto id = m_service.startRemoval({path("folder")}, FileOpsService::RemovalMode::Permanent);
    ASSERT_NE(id, 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_finished.front(), id);
    EXPECT_TRUE(sawScan);
    EXPECT_TRUE(fixed);
    EXPECT_EQ(lastCompleted, 6U);
    EXPECT_EQ(lastTotal, 6U);
    EXPECT_EQ(m_summary.completed, 6U);
    EXPECT_EQ(m_summary.succeeded, 6U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_summary.skipped, 0U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_TRUE(m_conflicts.empty());
    ASSERT_EQ(m_items.size(), 6U);
    QStringList completedPaths;
    for(const auto &item : m_items) {
        EXPECT_EQ(item.result, FileOpResult::SUCCESS);
        EXPECT_FALSE(item.skipped);
        EXPECT_TRUE(item.destinationPath.isEmpty());
        completedPaths.push_back(item.sourcePath);
    }
    EXPECT_LT(completedPaths.indexOf(path("folder/nested/child.txt")), completedPaths.indexOf(path("folder/nested")));
    EXPECT_LT(completedPaths.indexOf(path("folder/nested")), completedPaths.indexOf(path("folder")));
    EXPECT_LT(completedPaths.indexOf(path("folder/empty")), completedPaths.indexOf(path("folder")));
    EXPECT_EQ(completedPaths.back(), path("folder"));
    completedPaths.sort();
    QStringList expected = {path("folder"),          path("folder/nested"), path("folder/nested/child.txt"),
                            path("folder/leaf.txt"), path("folder/empty"),  path("folder/.hidden.txt")};
    expected.sort();
    EXPECT_EQ(completedPaths, expected);
    EXPECT_FALSE(QFileInfo::exists(path("folder")));
}

TEST_F(TestFileOpsService, PermanentRemovalTreatsDirectoryAndDanglingSymlinksAsEntries) {
    makeFile("external/nested/precious.txt", "precious");
    makeFile("folder/inside.txt", "inside");
    if(!FileOperations::createSymlink(path("external"), path("folder/directory-link")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    const QString danglingTarget = makeFile("external/dangling-target.txt");
    ASSERT_TRUE(FileOperations::createSymlink(danglingTarget, path("folder/dangling-link")));
    ASSERT_TRUE(QFile::remove(danglingTarget));
    ASSERT_TRUE(QFileInfo(path("folder/dangling-link")).isSymLink());
    ASSERT_TRUE(FileOperations::createSymlink(path("external"), path("root-link")));
    ASSERT_NE(m_service.startRemoval({path("folder"), path("root-link")}, FileOpsService::RemovalMode::Permanent), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 5U);
    EXPECT_EQ(m_summary.succeeded, 5U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(m_items.size(), 5U);
    EXPECT_FALSE(QFileInfo::exists(path("folder")));
    EXPECT_FALSE(QFileInfo(path("root-link")).isSymLink());
    EXPECT_EQ(contents(path("external/nested/precious.txt")), QByteArray("precious"));
    EXPECT_TRUE(std::none_of(m_items.cbegin(), m_items.cend(), [this](const auto &item) {
        return item.sourcePath.startsWith(path("external") + '/');
    }));
}

TEST_F(TestFileOpsService, PermanentRemovalDeletesReadOnlyChildren) {
    const QString child = makeFile("folder/readonly.txt", "child");
    const QFile::Permissions originalPermissions = QFile::permissions(child);
    const auto restorePermissions = qScopeGuard([&] {
        if(QFileInfo::exists(child))
            QFile::setPermissions(child, originalPermissions);
    });
    ASSERT_TRUE(QFile::setPermissions(child, QFile::ReadOwner));
    ASSERT_NE(m_service.startRemoval({path("folder")}, FileOpsService::RemovalMode::Permanent), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.succeeded, 2U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_FALSE(QFileInfo::exists(path("folder")));
}

TEST_F(TestFileOpsService, PermanentRemovalKeepsSelectedReadOnlyFilePolicy) {
    const QString source = makeFile("readonly.txt", "selected file");
    const QFile::Permissions originalPermissions = QFile::permissions(source);
    const auto restorePermissions = qScopeGuard([&] {
        if(QFileInfo::exists(source))
            QFile::setPermissions(source, originalPermissions);
    });
    ASSERT_TRUE(QFile::setPermissions(source, QFile::ReadOwner));
    const QFile::Permissions readOnlyPermissions = QFile::permissions(source);
    ASSERT_NE(m_service.startRemoval({source}, FileOpsService::RemovalMode::Permanent), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    ASSERT_EQ(m_items.size(), 1U);
#ifdef Q_OS_WIN
    EXPECT_EQ(m_items.front().result, FileOpResult::SOURCE_NOT_WRITABLE);
    EXPECT_EQ(contents(source), QByteArray("selected file"));
    EXPECT_EQ(QFile::permissions(source), readOnlyPermissions);
#else
    Q_UNUSED(readOnlyPermissions);
    EXPECT_EQ(m_items.front().result, FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(source));
#endif
}

TEST_F(TestFileOpsService, PermanentRemovalRestoresReadOnlyChildPermissionsAfterFailedRetry) {
#ifndef Q_OS_WIN
    if(::geteuid() == 0)
        GTEST_SKIP() << "root ignores directory permissions";
#endif
    const QString child = makeFile("folder/readonly.txt", "retained child");
    const QFile::Permissions originalPermissions = QFile::permissions(child);
    const auto restorePermissions = qScopeGuard([&] {
        QFile::setPermissions(child, originalPermissions);
    });
    ASSERT_TRUE(QFile::setPermissions(child, QFile::ReadOwner));
    const QFile::Permissions readOnlyPermissions = QFile::permissions(child);
    ASSERT_FALSE(readOnlyPermissions & QFile::WriteUser);
#ifdef Q_OS_WIN
    // Qt's handle omits FILE_SHARE_DELETE, so clearing read-only cannot make
    // this removal succeed. The file must keep its original permissions.
    QFile holder(child);
    ASSERT_TRUE(holder.open(QIODevice::ReadOnly)) << qPrintable(holder.errorString());
#else
    const QFile::Permissions directoryPermissions = QFile::permissions(path("folder"));
    const auto restoreDirectoryPermissions = qScopeGuard([&] {
        QFile::setPermissions(path("folder"), directoryPermissions);
    });
    ASSERT_TRUE(QFile::setPermissions(path("folder"), QFile::ReadOwner | QFile::ExeOwner));
#endif
    ASSERT_NE(m_service.startRemoval({path("folder")}, FileOpsService::RemovalMode::Permanent), 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.succeeded, 0U);
    EXPECT_EQ(m_summary.failed, 2U);
    ASSERT_EQ(m_items.size(), 2U);
    EXPECT_EQ(m_items.front().sourcePath, child);
    EXPECT_EQ(m_items.front().result, FileOpResult::OTHER_ERROR);
    EXPECT_FALSE(m_items.front().result.detail.isEmpty());
    EXPECT_TRUE(QFileInfo::exists(path("folder")));
    EXPECT_EQ(contents(child), QByteArray("retained child"));
    EXPECT_EQ(QFile::permissions(child), readOnlyPermissions);
}

TEST_F(TestFileOpsService, PermanentRemovalUnlinksFifosAndUnixSocketsAtRootsAndInsideDirectories) {
#ifdef Q_OS_WIN
    GTEST_SKIP() << "FIFO and Unix socket fixtures require POSIX filesystem APIs.";
#else
    makeFile("folder/regular.txt");
    for(const QString &entry : {path("root-fifo"), path("folder/fifo")}) {
        ASSERT_EQ(::mkfifo(QFile::encodeName(entry).constData(), 0600), 0) << std::strerror(errno);
    }
    std::vector<int> sockets;
    const auto closeSockets = qScopeGuard([&] {
        for(const int descriptor : sockets)
            ::close(descriptor);
    });
    for(const QString &entry : {path("root-socket"), path("folder/socket")}) {
        const int descriptor = ::socket(AF_UNIX, SOCK_STREAM, 0);
        ASSERT_GE(descriptor, 0) << std::strerror(errno);
        sockets.push_back(descriptor);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const QByteArray encoded = QFile::encodeName(entry);
        ASSERT_LT(size_t(encoded.size()), sizeof(address.sun_path));
        std::memcpy(address.sun_path, encoded.constData(), size_t(encoded.size()));
        ASSERT_EQ(::bind(descriptor, reinterpret_cast<const sockaddr *>(&address), sizeof(address)), 0)
            << std::strerror(errno);
    }
    ASSERT_NE(m_service.startRemoval({path("root-fifo"), path("root-socket"), path("folder")},
                                     FileOpsService::RemovalMode::Permanent),
              0U);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 6U);
    EXPECT_EQ(m_summary.succeeded, 6U);
    EXPECT_EQ(m_summary.failed, 0U);
    ASSERT_EQ(m_items.size(), 6U);
    EXPECT_EQ(std::count_if(m_items.cbegin(), m_items.cend(),
                            [](const auto &item) {
                                return item.selectedRoot;
                            }),
              3);
    for(const auto &item : m_items) {
        EXPECT_EQ(item.result, FileOpResult::SUCCESS);
        EXPECT_FALSE(QFileInfo::exists(item.sourcePath));
    }
#endif
}

TEST_F(TestFileOpsService, PermanentRemovalCancelAfterAnItemRetainsRemainingTreeAndFixedTotal) {
    makeFile("folder/a.txt", "a");
    makeFile("folder/b.txt", "b");
    quint64 lastTotal = 0;
    bool fixed = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [&lastTotal, &fixed](quint64, quint64 completed, quint64 total, const QString &) {
                         if(fixed) {
                             EXPECT_EQ(total, 3U);
                         }
                         if(total) {
                             fixed = true;
                         }
                         EXPECT_LE(completed, total);
                         lastTotal = total;
                     });
    QObject::connect(&m_service, &FileOpsService::itemFinished, &context, [this](quint64 id, const auto &) {
        m_service.cancel(id);
    });
    m_service.startRemoval({path("folder")}, FileOpsService::RemovalMode::Permanent);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_EQ(lastTotal, 3U);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_FALSE(QFileInfo::exists(m_items.front().sourcePath));
    EXPECT_TRUE(QFileInfo(path("folder")).isDir());
    EXPECT_EQ(QDir(path("folder")).entryList(QDir::Files).size(), 1);
}

TEST_F(TestFileOpsService, PermanentRemovalKeepsUnplannedChildrenAndReportsPartialFailure) {
    const QString planned = makeFile("folder/planned.txt", "planned");
    bool added = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &added](quint64, quint64 completed, quint64 total, const QString &) {
                         if(added || !total || completed)
                             return;
                         EXPECT_EQ(total, 2U);
                         added = true;
                         makeFile("folder/unplanned.txt", "created after scan");
                     });
    m_service.startRemoval({path("folder")}, FileOpsService::RemovalMode::Permanent);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(added);
    EXPECT_EQ(m_summary.completed, 2U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_FALSE(QFileInfo::exists(planned));
    EXPECT_EQ(contents(path("folder/unplanned.txt")), QByteArray("created after scan"));
    ASSERT_EQ(m_items.size(), 2U);
    EXPECT_EQ(m_items.front().sourcePath, planned);
    EXPECT_EQ(m_items.front().result, FileOpResult::SUCCESS);
    EXPECT_EQ(m_items.back().sourcePath, path("folder"));
    EXPECT_EQ(m_items.back().result, FileOpResult::DIRECTORY_NOT_EMPTY);
}

TEST_F(TestFileOpsService, PermanentRemovalRejectsSourceAncestorSwappedAfterScanning) {
    const QString source = makeFile("folder/child.txt", "planned source");
    makeFile("external/child.txt", "precious");
    if(!FileOperations::createSymlink(path("external"), path("probe-link")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    bool swapped = false;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &swapped](quint64, quint64 completed, quint64 total, const QString &) {
                         if(swapped || !total || completed)
                             return;
                         swapped = true;
                         ASSERT_TRUE(QDir().rename(path("folder"), path("saved-folder")));
                         ASSERT_TRUE(FileOperations::createSymlink(path("external"), path("folder")));
                     });
    m_service.startRemoval({source}, FileOpsService::RemovalMode::Permanent);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(swapped);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.succeeded, 0U);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_EQ(contents(path("external/child.txt")), QByteArray("precious"));
    EXPECT_EQ(contents(path("saved-folder/child.txt")), QByteArray("planned source"));
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_EQ(m_items.front().sourcePath, source);
    EXPECT_NE(m_items.front().result, FileOpResult::SUCCESS);
    EXPECT_FALSE(m_items.front().result.detail.isEmpty());
}

TEST_F(TestFileOpsService, TrashRemovalReportsOnlySelectedRootsWithoutTraversingChildren) {
    const auto capability = coretest::trashOnThisMount(m_home.path());
    if(!capability.ok)
        GTEST_SKIP() << qPrintable(capability.reason);
    for(int index = 0; index < 70; ++index)
        makeFile(QStringLiteral("folder/nested/file-%1.txt").arg(index));
    const QString source = makeFile("source.txt", "source");
    quint64 lastTotal = 0;
    QObject context;
    QObject::connect(&m_service, &FileOpsService::progress, &context,
                     [this, &lastTotal](quint64, quint64 completed, quint64 total, const QString &) {
                         EXPECT_EQ(QThread::currentThread(), m_service.thread());
                         if(total) {
                             EXPECT_EQ(total, 2U);
                         }
                         EXPECT_LE(completed, total);
                         lastTotal = total;
                     });
    m_service.startRemoval({path("folder"), source}, FileOpsService::RemovalMode::Trash);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(lastTotal, 2U);
    EXPECT_EQ(m_summary.completed, 2U);
    EXPECT_EQ(m_summary.succeeded, 2U);
    EXPECT_EQ(m_summary.failed, 0U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_TRUE(m_conflicts.empty());
    ASSERT_EQ(m_items.size(), 2U);
    QStringList completedPaths;
    for(const auto &item : m_items) {
        EXPECT_EQ(item.result, FileOpResult::SUCCESS);
        EXPECT_FALSE(item.skipped);
        completedPaths.push_back(item.sourcePath);
    }
    completedPaths.sort();
    QStringList expected = {path("folder"), source};
    expected.sort();
    EXPECT_EQ(completedPaths, expected);
    EXPECT_FALSE(QFileInfo::exists(path("folder")));
    EXPECT_FALSE(QFileInfo::exists(source));
}

TEST_F(TestFileOpsService, TrashRemovalContinuesAfterFailureAndReportsEachRoot) {
    const auto capability = coretest::trashOnThisMount(m_home.path());
    if(!capability.ok)
        GTEST_SKIP() << qPrintable(capability.reason);
    const QString missing = path("missing.txt");
    const QString source = makeFile("source.txt", "source");
    m_service.startRemoval({missing, source}, FileOpsService::RemovalMode::Trash);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.completed, 2U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.failed, 1U);
    EXPECT_FALSE(m_summary.cancelled);
    EXPECT_FALSE(QFileInfo::exists(source));
    ASSERT_EQ(m_items.size(), 2U);
    EXPECT_EQ(m_items.front().sourcePath, missing);
    EXPECT_EQ(m_items.front().result, FileOpResult::SOURCE_DOES_NOT_EXIST);
    EXPECT_EQ(m_items.back().sourcePath, source);
    EXPECT_EQ(m_items.back().result, FileOpResult::SUCCESS);
}

TEST_F(TestFileOpsService, TrashRemovalCancelAfterAnItemKeepsUnprocessedRoots) {
    const auto capability = coretest::trashOnThisMount(m_home.path());
    if(!capability.ok)
        GTEST_SKIP() << qPrintable(capability.reason);
    const QString first = makeFile("a.txt", "a");
    const QString second = makeFile("b.txt", "b");
    QObject context;
    QObject::connect(&m_service, &FileOpsService::itemFinished, &context, [this](quint64 id, const auto &) {
        m_service.cancel(id);
    });
    m_service.startRemoval({first, second}, FileOpsService::RemovalMode::Trash);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_TRUE(m_summary.cancelled);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_summary.failed, 0U);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_FALSE(QFileInfo::exists(m_items.front().sourcePath));
    EXPECT_EQ(int(QFileInfo::exists(first)) + int(QFileInfo::exists(second)), 1);
}

TEST_F(TestFileOpsService, RemovalDestructionDrainsQueuedJobWithoutWaitingForBlockedPool) {
    QSemaphore entered, release;
    m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                      entered.release();
                      release.acquire();
                  }));
    const auto unblock = qScopeGuard([&] {
        release.release();
        m_pool.waitForOwner(PoolOwner::Maintenance);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    const QString source = makeFile("source.txt", "untouched");
    auto service = std::make_unique<FileOpsService>(m_pool);
    bool delivered = false;
    QObject context;
    QObject::connect(service.get(), &FileOpsService::itemFinished, &context, [&](quint64, const auto &) {
        delivered = true;
    });
    ASSERT_NE(service->startRemoval({source}, FileOpsService::RemovalMode::Permanent), 0U);
    EXPECT_TRUE(service->busy());
    service.reset();
    EXPECT_EQ(contents(source), QByteArray("untouched"));
    release.release();
    m_pool.waitForOwner(PoolOwner::Maintenance);
    m_pool.waitForOwner(PoolOwner::FileOps);
    QCoreApplication::processEvents();
    EXPECT_FALSE(delivered);
    EXPECT_EQ(contents(source), QByteArray("untouched"));
}

TEST_F(TestFileOpsService, PermanentRemovalDestructionAfterAnItemKeepsRemainingTree) {
    makeFile("folder/a.txt", "a");
    makeFile("folder/b.txt", "b");
    auto service = std::make_unique<FileOpsService>(m_pool);
    QString completedPath;
    QObject context;
    QObject::connect(service.get(), &FileOpsService::itemFinished, &context, [&](quint64, const auto &item) {
        EXPECT_EQ(item.result, FileOpResult::SUCCESS);
        completedPath = item.sourcePath;
        service.reset();
    });
    ASSERT_NE(service->startRemoval({path("folder")}, FileOpsService::RemovalMode::Permanent), 0U);
    ASSERT_TRY_TRUE_TIMEOUT(!completedPath.isEmpty(), 5000);
    EXPECT_FALSE(service);
    m_pool.waitForOwner(PoolOwner::FileOps);
    QCoreApplication::processEvents();
    EXPECT_FALSE(QFileInfo::exists(completedPath));
    EXPECT_TRUE(QFileInfo(path("folder")).isDir());
    EXPECT_EQ(QDir(path("folder")).entryList(QDir::Files).size(), 1);
}

TEST_F(TestFileOpsService, RenameDefersSourceLookupAndSharesTheBusyGate) {
    QSemaphore entered, release;
    m_pool.submit(PoolOwner::Maintenance, 2, std::make_unique<FunctionJob>([&] {
                      entered.release();
                      release.acquire();
                  }));
    const auto unblock = qScopeGuard([&] {
        release.release();
        m_pool.waitForOwner(PoolOwner::Maintenance);
    });
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    const QString source = path("created-after-start.txt");
    const QString destination = path("renamed.txt");
    const auto id = m_service.startRename(source, "renamed.txt");
    ASSERT_NE(id, 0U);
    EXPECT_TRUE(m_service.busy());
    EXPECT_EQ(m_service.startRename(source, "other.txt"), 0U);
    EXPECT_EQ(m_service.startRemoval({source}, FileOpsService::RemovalMode::Permanent), 0U);
    EXPECT_EQ(m_service.start({source}, path("copy"), FileOpsService::Mode::Copy), 0U);
    EXPECT_TRUE(m_finished.empty());
    EXPECT_FALSE(QFileInfo::exists(destination));
    makeFile("created-after-start.txt", "late source");
    release.release();
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_EQ(m_finished.front(), id);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_items.front().requestedSourcePath, source);
    EXPECT_EQ(m_items.front().destinationPath, destination);
    EXPECT_TRUE(m_items.front().selectedRoot);
    EXPECT_TRUE(m_items.front().sourceRemoved);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(contents(destination), QByteArray("late source"));
}

TEST_F(TestFileOpsService, RenameRechecksTheConflictKindBeforeAcceptingAnAnswer) {
    const QString source = makeFile("source.txt", "source bytes");
    const QString occupied = makeFile("occupied", "old target");
    const auto id = m_service.startRename(source, "occupied");
    ASSERT_NE(id, 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    EXPECT_FALSE(m_conflicts.front().destinationDirectory);
    m_service.resolve(id + 1, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    ASSERT_TRUE(QFile::remove(occupied));
    makeFile("occupied/keep.txt", "keep target");
    m_service.resolve(id, m_conflicts.front().id, FileOpsService::Resolution::Overwrite);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 2U, 5000);
    EXPECT_TRUE(m_conflicts.back().destinationDirectory);
    EXPECT_TRUE(m_items.empty());
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Rename, false, "../escape.txt");
    EXPECT_TRUE(m_service.busy());
    EXPECT_TRUE(m_finished.empty());
    m_service.resolve(id, m_conflicts.back().id, FileOpsService::Resolution::Rename, false, "chosen.txt");
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(contents(path("chosen.txt")), QByteArray("source bytes"));
    EXPECT_EQ(contents(path("occupied/keep.txt")), QByteArray("keep target"));
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_TRUE(backups(m_home.path()).isEmpty());
}

TEST_F(TestFileOpsService, DirectoryRenameConflictsInsteadOfMergingAndReportsOnlyTheRoot) {
    makeFile("source/subtree/child.txt", "child bytes");
    makeFile("occupied/keep.txt", "target bytes");
    const auto id = m_service.startRename(path("source"), "occupied");
    ASSERT_NE(id, 0U);
    ASSERT_TRY_EQ_TIMEOUT(m_conflicts.size(), 1U, 5000);
    EXPECT_TRUE(m_conflicts.front().sourceDirectory);
    EXPECT_TRUE(m_conflicts.front().destinationDirectory);
    EXPECT_TRUE(m_items.empty());
    m_service.resolve(id, m_conflicts.front().id, FileOpsService::Resolution::Rename, false, "renamed");
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_EQ(m_summary.completed, 1U);
    EXPECT_EQ(m_summary.succeeded, 1U);
    EXPECT_EQ(m_items.front().sourcePath, path("source"));
    EXPECT_TRUE(m_items.front().selectedRoot);
    EXPECT_TRUE(m_items.front().sourceRemoved);
    EXPECT_EQ(contents(path("renamed/subtree/child.txt")), QByteArray("child bytes"));
    EXPECT_EQ(contents(path("occupied/keep.txt")), QByteArray("target bytes"));
    EXPECT_FALSE(QFileInfo::exists(path("source")));
    EXPECT_FALSE(QFileInfo::exists(path("occupied/subtree")));
}
