#include "components/fileopsservice.h"
#include "components/workerpool/workerpool.h"
#include "gtest_qt.h"
#include "stack_test_helpers.h"

#include <QFile>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <functional>
#include <utility>
#include <vector>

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
        return m_home.filePath(name);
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
    void overwrite() {
        QObject::connect(&m_service, &FileOpsService::conflict, &m_service,
                         [this](quint64 id, const FileOpsService::Conflict &conflict) {
                             m_service.resolve(id, conflict.id, FileOpsService::Resolution::Overwrite);
                         });
    }

    QTemporaryDir m_home;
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

TEST_F(TestFileOpsService, SourceRemovalFailureIsWarningAndKeepsBothCopies) {
    const QString source = makeFile("source/file.txt", "copied");
    ASSERT_TRUE(QDir().mkdir(path("destination")));
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(source);
    const HANDLE holder =
        CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(holder, INVALID_HANDLE_VALUE);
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
    m_service.start({source}, path("destination"), FileOpsService::Mode::Move);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(m_summary.warnings, 1U);
    EXPECT_EQ(m_summary.failed, 0U);
    ASSERT_EQ(m_items.size(), 1U);
    EXPECT_EQ(m_items.front().result, FileOpResult::SOURCE_NOT_REMOVED);
    EXPECT_FALSE(m_items.front().result.detail.isEmpty());
    EXPECT_EQ(contents(source), QByteArray("copied"));
    EXPECT_EQ(contents(path("destination/file.txt")), QByteArray("copied"));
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

TEST_F(TestFileOpsService, SourceAncestorsResolveSymlinksBeforeDotDotWithoutFollowingRootLink) {
    makeFile("actual/folder/child.txt", "physical source");
    makeFile("folder/child.txt", "lexical decoy");
    ASSERT_TRUE(QDir().mkpath(path("actual/inner")));
    if(!FileOperations::createSymlink(path("actual/inner"), path("alias")))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    FileOpsService::Options options;
    options.createDestination = true;
    m_service.start({path("alias/../folder")}, path("destination"), FileOpsService::Mode::Move, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 1U, 5000);
    EXPECT_EQ(contents(path("destination/folder/child.txt")), QByteArray("physical source"));
    EXPECT_EQ(contents(path("folder/child.txt")), QByteArray("lexical decoy"));
    EXPECT_FALSE(QFileInfo::exists(path("actual/folder")));
    m_service.start({path("alias")}, path("second-destination"), FileOpsService::Mode::Copy, options);
    ASSERT_TRY_EQ_TIMEOUT(m_finished.size(), 2U, 5000);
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
                         if(total)
                             fixed = true;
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

TEST_F(TestFileOpsService, SourceAncestorSwappedToSymlinkNeverMovesExternalChildren) {
    makeFile("folder/child.txt", "planned source");
    makeFile("external/child.txt", "precious");
    ASSERT_TRUE(QDir().mkdir(path("destination")));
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
    ASSERT_TRUE(QDir().mkdir(path("destination")));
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
