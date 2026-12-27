#include "utils/fileopresult.h"
#include <unistd.h>
#include <cerrno>
#include <QFile>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QScopeGuard>

#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "testhelpers.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

import impulse.files;

class FileOperationsTestPeer {
  public:
    static bool openShared(QFile &file, const QString &path, FileOpResult &result) {
        return FileOperations::openShared(file, path, result);
    }
};

// The file-operation substrate the interactive commands delegate to: copy /
// move / rename / remove against temp directories, success paths and every
// FileOpResult the surface can name. The contracts pinned here are the ones
// the code carries as comments: the backup that is only claimed when the move
// happened, the revert that reports where it left the trail, and the
// timestamp restore that makes a copy indistinguishable from the original.
// No dialogs, no Core — the interactive slots in core.cpp wrap these.
class TestFileOps : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestFileOps() : EngineStackFixture("fileops") {
    }

    static bool directoryRenameUnsupported(const FileOpResult &result) {
        if(result != FileOpResult::OTHER_ERROR)
            return false;
        if(result.nativeError == 0 &&
           result.detail == QStringLiteral("No-replace rename is unsupported on this platform."))
            return true;
#ifdef Q_OS_WIN
        return result.nativeError == ERROR_CALL_NOT_IMPLEMENTED || result.nativeError == ERROR_NOT_SUPPORTED;
#elif defined(Q_OS_LINUX)
        // With existing sibling paths, EINVAL means the filesystem lacks RENAME_NOREPLACE.
        return result.nativeError == ENOSYS || result.nativeError == EINVAL || result.nativeError == EOPNOTSUPP;
#else
        return false;
#endif
    }
    void stampMTime(const QString &path) {
        // a timestamp no fixture step could produce by accident
        QFile f(path);
        EXPECT_TRUE(f.open(QIODevice::ReadWrite)) << qPrintable(path);
        QDateTime past = QDateTime::currentDateTimeUtc().addDays(-17);
        EXPECT_TRUE(f.setFileTime(past, QFileDevice::FileModificationTime));
        f.close();
    }
};

TEST_F(TestFileOps, readSharedReturnsBinaryPrefixesAndDistinguishesEmptyFromFailure) {
    resetFixture();
    const QByteArray bytes = QByteArray::fromHex("00010d0a1a7f80ff00414243");
    const QString src = writeTestFile(m_fixtureDir + QStringLiteral("/中文数据.bin"), bytes);
    FileOpResult result = FileOpResult::fromErrno(EACCES);

    const auto all = FileOperations::readShared(src, result);
    ASSERT_TRUE(all.has_value()) << qPrintable(result.detail);
    EXPECT_EQ(*all, bytes);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_EQ(result.nativeError, 0);
    EXPECT_TRUE(result.detail.isEmpty());

    const qint64 prefixSizes[] = {0, 1, 5, bytes.size(), bytes.size() + 5};
    for(const qint64 maxBytes : prefixSizes) {
        const auto prefix = FileOperations::readShared(src, result, maxBytes);
        ASSERT_TRUE(prefix.has_value()) << "maxBytes=" << maxBytes << ": " << qPrintable(result.detail);
        EXPECT_EQ(*prefix, bytes.left(maxBytes));
        EXPECT_EQ(result, FileOpResult::SUCCESS);
    }

    const QString empty = writeTestFile(m_fixtureDir + "/empty.bin", {});
    for(const qint64 maxBytes : {-1, 0, 5}) {
        const auto data = FileOperations::readShared(empty, result, maxBytes);
        ASSERT_TRUE(data.has_value()) << qPrintable(result.detail);
        EXPECT_TRUE(data->isEmpty());
        EXPECT_EQ(result, FileOpResult::SUCCESS);
    }

    const QString failures[] = {m_fixtureDir + "/missing.bin", m_fixtureDir + "/subdir", src + "/child.bin"};
    for(const QString &path : failures) {
        // Even a zero-byte prefix must open the source and report its error.
        for(const qint64 maxBytes : {-1, 0}) {
            result = FileOpResult::SUCCESS;
            EXPECT_FALSE(FileOperations::readShared(path, result, maxBytes).has_value()) << qPrintable(path);
            EXPECT_EQ(result, FileOpResult::OTHER_ERROR) << qPrintable(path);
            EXPECT_FALSE(result.detail.isEmpty()) << qPrintable(path);
        }
    }
}

TEST_F(TestFileOps, openSharedAllowsRenameWhileReaderIsAlive) {
    resetFixture();
    const QByteArray bytes = QByteArray::fromHex("00010d0a1a7f80ff00414243");
    const QString src = writeTestFile(m_fixtureDir + "/shared.bin", bytes);
    const QString dest = m_fixtureDir + "/renamed.bin";
    QFile holder;
    FileOpResult result;
    ASSERT_TRUE(FileOperationsTestPeer::openShared(holder, src, result)) << qPrintable(result.detail);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    ASSERT_TRUE(holder.isOpen());

#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(src);
    // Qt's default open is not a share-all probe: sharing checks both handles.
    for(const DWORD access : {DWORD{GENERIC_WRITE}, DWORD{GENERIC_READ}}) {
        const HANDLE probe = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), access,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL, nullptr);
        const DWORD error = probe == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
        const auto closeProbe = qScopeGuard([probe] {
            if(probe != INVALID_HANDLE_VALUE)
                CloseHandle(probe);
        });
        EXPECT_NE(probe, INVALID_HANDLE_VALUE) << "access=" << access << ", Win32 " << error;
    }
#endif

    result = FileOperations::renameEntryToPath(src, dest);
    ASSERT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(src));
    EXPECT_EQ(readTestFile(dest), bytes);
    EXPECT_EQ(holder.readAll(), bytes) << "the live reader must still refer to the renamed file";
    EXPECT_EQ(holder.error(), QFileDevice::NoError);
}

TEST_F(TestFileOps, readSharedReleasesWindowsHandleAndRefreshesNativeErrors) {
#ifndef Q_OS_WIN
    GTEST_SKIP() << "Windows file-sharing and native-error contract";
#else
    resetFixture();
    const QByteArray bytes("shared bytes");
    const QString src = writeTestFile(m_fixtureDir + "/shared.bin", bytes);
    const QString nativePath = QDir::toNativeSeparators(src);
    FileOpResult result;
    {
        QFile holder;
        ASSERT_TRUE(FileOperationsTestPeer::openShared(holder, src, result)) << qPrintable(result.detail);
        const HANDLE probe = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), GENERIC_READ, 0, nullptr,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const DWORD error = probe == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
        const auto closeProbe = qScopeGuard([probe] {
            if(probe != INVALID_HANDLE_VALUE)
                CloseHandle(probe);
        });
        EXPECT_EQ(probe, INVALID_HANDLE_VALUE);
        EXPECT_EQ(error, DWORD{ERROR_SHARING_VIOLATION});
    }

    const auto data = FileOperations::readShared(src, result);
    ASSERT_TRUE(data.has_value()) << qPrintable(result.detail);
    EXPECT_EQ(*data, bytes);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    {
        const HANDLE probe = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), GENERIC_READ, 0, nullptr,
                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const DWORD error = probe == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
        const auto closeProbe = qScopeGuard([probe] {
            if(probe != INVALID_HANDLE_VALUE)
                CloseHandle(probe);
        });
        EXPECT_NE(probe, INVALID_HANDLE_VALUE) << "Win32 " << error;
        EXPECT_EQ(*data, bytes) << "returned bytes must not keep a file handle alive";
    }

    EXPECT_FALSE(FileOperations::readShared(m_fixtureDir + "/missing.bin", result).has_value());
    EXPECT_EQ(result, FileOpResult::OTHER_ERROR);
    EXPECT_EQ(result.nativeError, int(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(result.detail.contains(QStringLiteral("Win32 %1").arg(ERROR_FILE_NOT_FOUND)))
        << qPrintable(result.detail);
    const auto again = FileOperations::readShared(src, result);
    ASSERT_TRUE(again.has_value()) << qPrintable(result.detail);
    EXPECT_EQ(*again, bytes);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_EQ(result.nativeError, 0);
    EXPECT_TRUE(result.detail.isEmpty());
#endif
}

TEST_F(TestFileOps, copyFileToCopiesContentKeepsSourceAndRestoresTimestamps) {
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "original");
    stampMTime(src);
    QString destDir = m_fixtureDir + "/dest";
    EXPECT_TRUE(QDir().mkpath(destDir));

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(src, destDir, false, result);

    EXPECT_EQ(result, FileOpResult::SUCCESS);
    QString dest = destDir + "/a.txt";
    EXPECT_EQ(readTestFile(dest), QByteArray("original")); // content travelled
    EXPECT_EQ(readTestFile(src), QByteArray("original"));  // and the source stayed
    EXPECT_EQ(QFileInfo(dest).lastModified(), QFileInfo(src).lastModified());
    EXPECT_TRUE(!QFileInfo(src).isDir());
}

TEST_F(TestFileOps, copyFileToNamesItsRefusals) {
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "x");

    // the destination being the source's own directory is a no-op, not a copy
    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(src, m_fixtureDir, false, result);
    EXPECT_EQ(result, FileOpResult::NOTHING_TO_DO);

    result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(m_fixtureDir + "/missing.txt", m_fixtureDir + "/dest", false, result);
    EXPECT_EQ(result, FileOpResult::SOURCE_DOES_NOT_EXIST);

    EXPECT_TRUE(QDir().mkpath(m_fixtureDir + "/dest"));
    result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(src, m_fixtureDir + "/nowhere", false, result);
    EXPECT_EQ(result, FileOpResult::DESTINATION_DOES_NOT_EXIST);
}

TEST_F(TestFileOps, copyFileToReportsCollisionWithoutForceAndOverwritesWithForce) {
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "new");
    stampMTime(src); // the forced overwrite below pins the timestamp restore
    QString destDir = m_fixtureDir + "/dest";
    EXPECT_TRUE(QDir().mkpath(destDir));
    writeTestFile(destDir + "/a.txt", "old");

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(src, destDir, false, result);
    EXPECT_EQ(result, FileOpResult::DESTINATION_FILE_EXISTS);
    EXPECT_EQ(readTestFile(destDir + "/a.txt"), QByteArray("old")); // untouched without force

    result = FileOpResult::OTHER_ERROR;
    // the forced overwrite restores the source's timestamp too: the copy is
    // meant to be indistinguishable from the original, overwrite or not
    const QDateTime srcMTime = QFileInfo(src).lastModified();
    FileOperations::copyFileTo(src, destDir, true, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_EQ(readTestFile(destDir + "/a.txt"), QByteArray("new"));
    EXPECT_EQ(QFileInfo(destDir + "/a.txt").lastModified(), srcMTime);
    // the overwrite moves the old file aside first; the successful copy must
    // have removed it again — no trail left behind
    const QStringList trail = QDir(destDir).entryList(QStringList() << "a.txt*", QDir::Files);
    EXPECT_EQ(trail, QStringList{QStringLiteral("a.txt")});

    // The temporary carries this process's pid. A name that is a pure function
    // of the destination is shared with every other process overwriting the
    // same file, and the loser of that race restores the wrong bytes. Planting
    // the old fixed name is how the property is observable without a second
    // process: the overwrite must not touch a path it did not create.
    const QString legacyName =
        destDir + "/a.txt_" +
        QString(QCryptographicHash::hash((destDir + "/a.txt").toUtf8(), QCryptographicHash::Md5).toHex());
    writeTestFile(legacyName, "someone else's");
    writeTestFile(destDir + "/a.txt", "old again");
    result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(src, destDir, true, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_TRUE(QFile::exists(legacyName)) << "the overwrite removed a file whose name it does not own";
    EXPECT_EQ(readTestFile(legacyName), QByteArray("someone else's"));
}

TEST_F(TestFileOps, copyFileToRejectsADirectoryCollision) {
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "x");
    QString destDir = m_fixtureDir + "/dest";
    EXPECT_TRUE(QDir(destDir).mkpath(destDir + "/a.txt")); // a DIRECTORY named like the file

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(src, destDir, true, result); // even force may not clobber a dir
    EXPECT_EQ(result, FileOpResult::DESTINATION_DIR_EXISTS);
}

TEST_F(TestFileOps, copyFileToReportsAnUnwritableDestination) {
    // The premise "a directory that refuses file creation" is the host's to
    // grant, not the compile target's — root ignores permission bits, ACL
    // storage has none. The empirical probe stages 0x5555 and answers on
    // what actually happened, so no compile-time assumption speaks for a
    // machine it never saw.
    const coretest::Capability unwritable = coretest::unwritableDirectories();
    if(!unwritable.ok)
        GTEST_SKIP() << qPrintable(unwritable.reason);
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "x");
    QString destDir = m_fixtureDir + "/rodest";
    EXPECT_TRUE(QDir().mkpath(destDir));
    EXPECT_TRUE(QFile::setPermissions(destDir, QFile::Permissions(0x5555)));

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::copyFileTo(src, destDir, false, result);
    EXPECT_EQ(result, FileOpResult::DESTINATION_NOT_WRITABLE);

    // restore so fixture teardown keeps working
    QFile::setPermissions(destDir, QFile::Permissions(0x7755));
}

TEST_F(TestFileOps, directoryConvenienceCallsPreserveDanglingSymlinkEntries) {
    resetFixture();
    const QString source = m_fixtureDir + QStringLiteral("/source-link");
    const QString copyDirectory = m_fixtureDir + QStringLiteral("/copy");
    const QString moveDirectory = m_fixtureDir + QStringLiteral("/move");
    ASSERT_TRUE(QDir().mkpath(copyDirectory));
    ASSERT_TRUE(QDir().mkpath(moveDirectory));
    if(!FileOperations::createSymlink(QStringLiteral("missing-target"), source))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    const auto linkText = std::filesystem::read_symlink(coretest::nativePath(source));
    FileOpResult result;
    FileOperations::copyFileTo(source, copyDirectory, false, result);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(copyDirectory + "/source-link")), linkText);
    EXPECT_TRUE(QFileInfo(source).isSymLink());
    FileOperations::moveFileTo(source, moveDirectory, false, result);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(moveDirectory + "/source-link")), linkText);
    EXPECT_FALSE(QFileInfo(source).isSymLink());
}

TEST_F(TestFileOps, moveFileToMovesContentAndRemovesTheSource) {
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "content");
    stampMTime(src);
    QString destDir = m_fixtureDir + "/dest";
    EXPECT_TRUE(QDir().mkpath(destDir));

    // capture the stamp before the move: after it, the source is gone and
    // QFileInfo(src) is an invalid QDateTime — a trap this test fell into once
    const QDateTime srcMTime = QFileInfo(src).lastModified();

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::moveFileTo(src, destDir, false, result);

    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_TRUE(!QFileInfo::exists(src)); // the source is gone
    EXPECT_EQ(readTestFile(destDir + "/a.txt"), QByteArray("content"));
    EXPECT_EQ(QFileInfo(destDir + "/a.txt").lastModified(), srcMTime);
}

TEST_F(TestFileOps, moveFileToNamesItsRefusals) {
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "x");

    // the destination being the source's own directory is a no-op, not a move
    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::moveFileTo(src, m_fixtureDir, false, result);
    EXPECT_EQ(result, FileOpResult::NOTHING_TO_DO);

    result = FileOpResult::OTHER_ERROR;
    FileOperations::moveFileTo(m_fixtureDir + "/missing.txt", m_fixtureDir + "/dest", false, result);
    EXPECT_EQ(result, FileOpResult::SOURCE_DOES_NOT_EXIST);

    EXPECT_TRUE(QDir().mkpath(m_fixtureDir + "/dest"));
    result = FileOpResult::OTHER_ERROR;
    FileOperations::moveFileTo(src, m_fixtureDir + "/nowhere", false, result);
    EXPECT_EQ(result, FileOpResult::DESTINATION_DOES_NOT_EXIST);
}

// A same-device move must not silently copy when rename is denied. Forced
// replacement restores the old destination if the native move cannot land.
TEST_F(TestFileOps, moveFileToRestoresDestinationWhenNativeRenameIsDenied) {
    // Same empirical premise as copyFileToReportsAnUnwritableDestination:
    // the probe stages the bit and answers on the host's actual behavior.
    const coretest::Capability unwritable = coretest::unwritableDirectories();
    if(!unwritable.ok)
        GTEST_SKIP() << qPrintable(unwritable.reason);
    resetFixture();
    QString srcDir = m_fixtureDir + "/mvsrc";
    EXPECT_TRUE(QDir().mkpath(srcDir));
    QString src = writeTestFile(srcDir + "/a.txt", "new");
    QString destDir = m_fixtureDir + "/mvdst";
    EXPECT_TRUE(QDir().mkpath(destDir));
    writeTestFile(destDir + "/a.txt", "old");

    // Removing the source name requires write permission on its directory.
    EXPECT_TRUE(QFile::setPermissions(srcDir, QFile::Permissions(0x5555)));

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::moveFileTo(src, destDir, true, result);
    EXPECT_TRUE(QFile::setPermissions(srcDir, QFile::Permissions(0x7755)));

    EXPECT_EQ(result, FileOpResult::OTHER_ERROR);
    EXPECT_NE(result.nativeError, 0);
    EXPECT_FALSE(result.detail.isEmpty());
    EXPECT_EQ(readTestFile(destDir + "/a.txt"), QByteArray("old")); // replacement rolled back
    EXPECT_EQ(readTestFile(src), QByteArray("new"));                // the source is still there
    // and nothing else was left in the destination directory
    const QStringList trail = QDir(destDir).entryList(QDir::Files, QDir::Name);
    EXPECT_EQ(trail, QStringList{QStringLiteral("a.txt")});
}

TEST_F(TestFileOps, backupAndRestoreUseNoReplaceAndPreserveDanglingLinks) {
    resetFixture();
    const QString source = m_fixtureDir + QStringLiteral("/dangling-link");
    if(!FileOperations::createSymlink(QStringLiteral("missing-target"), source))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    ASSERT_TRUE(QFileInfo(source).isSymLink());

    QString backup;
    const FileOpResult backedUp = FileOperations::backupEntry(source, backup);
    ASSERT_EQ(backedUp, FileOpResult::SUCCESS) << qPrintable(backedUp.detail);
    ASSERT_TRUE(QFileInfo(backup).isSymLink()) << "backup must move the link entry, not copy its target";
    // Qt on Windows reports the native link entry as existing even when its target is absent.
    std::error_code error;
    EXPECT_FALSE(std::filesystem::exists(coretest::nativePath(backup), error));
    EXPECT_FALSE(error) << error.message();
    EXPECT_FALSE(QFileInfo::exists(source));

    writeTestFile(source, "new destination");
    const FileOpResult refused = FileOperations::restoreBackup(backup, source);
    EXPECT_NE(refused, FileOpResult::SUCCESS);
    EXPECT_TRUE(QFileInfo(backup).isSymLink()) << "failed restore must leave the backup untouched";
    EXPECT_EQ(readTestFile(source), QByteArray("new destination")) << "restore must never replace an occupant";

    ASSERT_TRUE(QFile::remove(source));
    const FileOpResult restored = FileOperations::restoreBackup(backup, source);
    EXPECT_EQ(restored, FileOpResult::SUCCESS) << qPrintable(restored.detail);
    EXPECT_TRUE(QFileInfo(source).isSymLink());
    EXPECT_FALSE(std::filesystem::exists(coretest::nativePath(source), error));
    EXPECT_FALSE(error) << error.message();
}

TEST_F(TestFileOps, backupAndRestoreNeverCopyThroughAnOccupiedDanglingPath) {
    resetFixture();
    const QString source = writeTestFile(m_fixtureDir + QStringLiteral("/original.txt"), "original");
    QString firstBackup;
    ASSERT_EQ(FileOperations::backupEntry(source, firstBackup), FileOpResult::SUCCESS);
    const qsizetype counterStart = firstBackup.lastIndexOf(QLatin1Char('-')) + 1;
    bool parsed = false;
    const quint64 nextCounter = firstBackup.mid(counterStart).toULongLong(&parsed) + 1;
    ASSERT_TRUE(parsed);
    ASSERT_EQ(FileOperations::restoreBackup(firstBackup, source), FileOpResult::SUCCESS);

    const QString occupiedBackup = firstBackup.left(counterStart) + QString::number(nextCounter);
    const QString trap = m_fixtureDir + QStringLiteral("/must-not-be-created");
    if(!FileOperations::createSymlink(trap, occupiedBackup))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    QString refusedBackup = QStringLiteral("must be cleared");
    const FileOpResult refused = FileOperations::backupEntry(source, refusedBackup);
    EXPECT_NE(refused, FileOpResult::SUCCESS);
    EXPECT_TRUE(refusedBackup.isEmpty()) << "failed backup must not claim a path it does not own";
    EXPECT_EQ(readTestFile(source), QByteArray("original"));
    EXPECT_TRUE(QFileInfo(occupiedBackup).isSymLink());
    EXPECT_FALSE(QFileInfo::exists(trap)) << "backup must not copy source bytes through a dangling occupant";

    ASSERT_TRUE(QFile::remove(occupiedBackup));
    QString backup;
    ASSERT_EQ(FileOperations::backupEntry(source, backup), FileOpResult::SUCCESS);
    ASSERT_TRUE(FileOperations::createSymlink(trap, source));
    const FileOpResult restoreRefused = FileOperations::restoreBackup(backup, source);
    EXPECT_NE(restoreRefused, FileOpResult::SUCCESS);
    EXPECT_EQ(readTestFile(backup), QByteArray("original"));
    EXPECT_TRUE(QFileInfo(source).isSymLink());
    EXPECT_FALSE(QFileInfo::exists(trap)) << "restore must not copy bytes through a dangling occupant";

    const QString copySource = writeTestFile(m_fixtureDir + QStringLiteral("/dangling-target"), "copy source");
    const QString copyDirectory = m_fixtureDir + QStringLiteral("/copy-dangling");
    ASSERT_TRUE(QDir().mkpath(copyDirectory));
    const QString copyDestination = copyDirectory + QStringLiteral("/dangling-target");
    ASSERT_TRUE(FileOperations::createSymlink(trap, copyDestination));
    FileOpResult copyResult;
    FileOperations::copyFileTo(copySource, copyDirectory, false, copyResult);
    EXPECT_EQ(copyResult, FileOpResult::DESTINATION_FILE_EXISTS);
    EXPECT_TRUE(QFileInfo(copyDestination).isSymLink());
    FileOperations::copyFileTo(copySource, copyDirectory, true, copyResult);
    EXPECT_EQ(copyResult, FileOpResult::SUCCESS) << qPrintable(copyResult.detail);
    EXPECT_EQ(readTestFile(copyDestination), QByteArray("copy source"));
    EXPECT_FALSE(QFileInfo::exists(trap)) << "copy must displace the dangling link, not write its target";
}

TEST_F(TestFileOps, restoreEntryTimestampsWorksOnReadOnlyFilesAndReportsInvalidTimes) {
    resetFixture();
    const QString path = writeTestFile(m_fixtureDir + QStringLiteral("/readonly.txt"), "unchanged");
    const QDateTime modified = QDateTime::currentDateTimeUtc().addDays(-30);
    const QDateTime accessed = QDateTime::currentDateTimeUtc().addDays(-20);
    ASSERT_TRUE(QFile::setPermissions(path, QFile::ReadOwner | QFile::ReadUser | QFile::ReadGroup | QFile::ReadOther));
    const FileOpResult stamped = FileOperations::restoreEntryTimestamps(path, modified, accessed);
    ASSERT_EQ(stamped, FileOpResult::SUCCESS) << qPrintable(stamped.detail);
    EXPECT_EQ(QFileInfo(path).lastModified(), modified);
    EXPECT_EQ(QFileInfo(path).lastRead(), accessed)
        << QFileInfo(path).lastRead().toString(Qt::ISODateWithMs).toStdString() << " vs "
        << accessed.toString(Qt::ISODateWithMs).toStdString();
    EXPECT_EQ(readTestFile(path), QByteArray("unchanged"));

    const FileOpResult invalid = FileOperations::restoreEntryTimestamps(path, {}, accessed);
    EXPECT_NE(invalid, FileOpResult::SUCCESS);
    EXPECT_FALSE(invalid.detail.isEmpty());
    EXPECT_EQ(readTestFile(path), QByteArray("unchanged"));
}

TEST_F(TestFileOps, renameDirectoryToPathPreservesRootIdentityAndNestedContents) {
    resetFixture();
    const QString source = m_fixtureDir + QStringLiteral("/中文-source");
    const QString destination = m_fixtureDir + QStringLiteral("/中文-destination");
    ASSERT_TRUE(QDir().mkpath(source + QStringLiteral("/nested/deeper")));
    ASSERT_TRUE(QDir().mkpath(source + QStringLiteral("/empty")));
    writeTestFile(source + QStringLiteral("/root.txt"), "root bytes");
    writeTestFile(source + QStringLiteral("/nested/deeper/child.bin"), QByteArray::fromHex("000a80ff"));
    const auto sourceIdentity = coretest::entryIdentity(source);
    ASSERT_TRUE(sourceIdentity.has_value());

    const FileOpResult renamed = FileOperations::renameDirectoryToPath(source, destination);
    if(directoryRenameUnsupported(renamed))
        GTEST_SKIP() << qPrintable(renamed.detail);
    ASSERT_EQ(renamed, FileOpResult::SUCCESS) << qPrintable(renamed.detail);
    EXPECT_FALSE(QFileInfo::exists(source));
    ASSERT_TRUE(QFileInfo(destination).isDir());
    EXPECT_EQ(coretest::entryIdentity(destination), sourceIdentity);
    EXPECT_TRUE(QFileInfo(destination + QStringLiteral("/empty")).isDir());
    EXPECT_TRUE(QDir(destination + QStringLiteral("/empty")).isEmpty());
    ASSERT_TRUE(QFileInfo::exists(destination + QStringLiteral("/root.txt")));
    ASSERT_TRUE(QFileInfo::exists(destination + QStringLiteral("/nested/deeper/child.bin")));
    EXPECT_EQ(readTestFile(destination + QStringLiteral("/root.txt")), QByteArray("root bytes"));
    EXPECT_EQ(readTestFile(destination + QStringLiteral("/nested/deeper/child.bin")), QByteArray::fromHex("000a80ff"));
}

TEST_F(TestFileOps, renameDirectoryToPathRejectsMissingAndRegularFileSources) {
    resetFixture();
    const QString destination = m_fixtureDir + QStringLiteral("/destination");
    const FileOpResult missing =
        FileOperations::renameDirectoryToPath(m_fixtureDir + QStringLiteral("/missing"), destination);
    EXPECT_EQ(missing, FileOpResult::SOURCE_DOES_NOT_EXIST);
    EXPECT_FALSE(QFileInfo::exists(destination));

    const QString source = writeTestFile(m_fixtureDir + QStringLiteral("/file.txt"), "keep file bytes");
    const FileOpResult regularFile = FileOperations::renameDirectoryToPath(source, destination);
    EXPECT_EQ(regularFile, FileOpResult::OTHER_ERROR);
    EXPECT_FALSE(regularFile.detail.isEmpty());
    EXPECT_FALSE(QFileInfo::exists(destination));
    ASSERT_TRUE(QFileInfo(source).isFile());
    EXPECT_EQ(readTestFile(source), QByteArray("keep file bytes"));
}

TEST_F(TestFileOps, renameDirectoryToPathRefusesDirectorySymlinksWithoutMovingTheirTarget) {
    resetFixture();
    const QString target = m_fixtureDir + QStringLiteral("/target");
    const QString link = m_fixtureDir + QStringLiteral("/directory-link");
    const QString destination = m_fixtureDir + QStringLiteral("/destination");
    ASSERT_TRUE(QDir().mkpath(target + QStringLiteral("/nested")));
    writeTestFile(target + QStringLiteral("/nested/keep.txt"), "keep target bytes");
    std::error_code error;
    std::filesystem::create_directory_symlink(coretest::nativePath(target), coretest::nativePath(link), error);
#ifdef Q_OS_WIN
    if(error.value() == ERROR_PRIVILEGE_NOT_HELD)
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
#endif
    if(error == std::errc::operation_not_supported)
        GTEST_SKIP() << "directory symlinks are unsupported: " << error.message();
    ASSERT_FALSE(error) << error.message();
    ASSERT_TRUE(QFileInfo(link).isSymLink());
    const auto targetIdentity = coretest::entryIdentity(target);
    const auto linkIdentity = coretest::entryIdentity(link);
    ASSERT_TRUE(targetIdentity.has_value());
    ASSERT_TRUE(linkIdentity.has_value());

    const FileOpResult refused = FileOperations::renameDirectoryToPath(link, destination);
    EXPECT_EQ(refused, FileOpResult::SOURCE_DOES_NOT_EXIST);
    EXPECT_FALSE(QFileInfo::exists(destination));
    EXPECT_TRUE(QFileInfo(link).isSymLink());
    EXPECT_EQ(coretest::entryIdentity(link), linkIdentity);
    EXPECT_EQ(coretest::entryIdentity(target), targetIdentity);
    ASSERT_TRUE(QFileInfo::exists(target + QStringLiteral("/nested/keep.txt")));
    EXPECT_EQ(readTestFile(target + QStringLiteral("/nested/keep.txt")), QByteArray("keep target bytes"));
}

TEST_F(TestFileOps, renameDirectoryToPathNeverReplacesAnExistingDirectory) {
    resetFixture();
    const QString probe = m_fixtureDir + QStringLiteral("/probe");
    ASSERT_TRUE(QDir().mkpath(probe));
    const FileOpResult supported =
        FileOperations::renameDirectoryToPath(probe, m_fixtureDir + QStringLiteral("/renamed-probe"));
    if(directoryRenameUnsupported(supported))
        GTEST_SKIP() << qPrintable(supported.detail);
    ASSERT_EQ(supported, FileOpResult::SUCCESS) << qPrintable(supported.detail);

    for(const bool populated : {false, true}) {
        SCOPED_TRACE(populated ? "populated destination" : "empty destination");
        const QString suffix = populated ? QStringLiteral("-populated") : QStringLiteral("-empty");
        const QString source = m_fixtureDir + QStringLiteral("/source") + suffix;
        const QString destination = m_fixtureDir + QStringLiteral("/destination") + suffix;
        ASSERT_TRUE(QDir().mkpath(source + QStringLiteral("/nested")));
        ASSERT_TRUE(QDir().mkpath(destination));
        writeTestFile(source + QStringLiteral("/nested/source.txt"), "source tree bytes");
        if(populated) {
            ASSERT_TRUE(QDir().mkpath(destination + QStringLiteral("/nested")));
            writeTestFile(destination + QStringLiteral("/nested/destination.txt"), "destination tree bytes");
        }
        const auto sourceIdentity = coretest::entryIdentity(source);
        const auto destinationIdentity = coretest::entryIdentity(destination);
        ASSERT_TRUE(sourceIdentity.has_value());
        ASSERT_TRUE(destinationIdentity.has_value());

        const FileOpResult refused = FileOperations::renameDirectoryToPath(source, destination);
        EXPECT_EQ(refused, FileOpResult::OTHER_ERROR) << qPrintable(refused.detail);
        EXPECT_NE(refused.nativeError, 0);
        EXPECT_FALSE(refused.detail.isEmpty());
        EXPECT_FALSE(FileOperations::isCrossDeviceError(refused));
        EXPECT_EQ(coretest::entryIdentity(source), sourceIdentity);
        EXPECT_EQ(coretest::entryIdentity(destination), destinationIdentity);
        ASSERT_TRUE(QFileInfo::exists(source + QStringLiteral("/nested/source.txt")));
        EXPECT_EQ(readTestFile(source + QStringLiteral("/nested/source.txt")), QByteArray("source tree bytes"));
        EXPECT_FALSE(QFileInfo::exists(destination + QStringLiteral("/nested/source.txt")));
        if(populated) {
            ASSERT_TRUE(QFileInfo::exists(destination + QStringLiteral("/nested/destination.txt")));
            EXPECT_EQ(readTestFile(destination + QStringLiteral("/nested/destination.txt")),
                      QByteArray("destination tree bytes"));
            EXPECT_FALSE(QFileInfo::exists(source + QStringLiteral("/nested/destination.txt")));
        } else {
            EXPECT_TRUE(QDir(destination).isEmpty());
        }
    }
}

TEST_F(TestFileOps, transferEntryToPathPreservesTimestampsAndNamesRefusals) {
    resetFixture();
    const QString source = writeTestFile(m_fixtureDir + QStringLiteral("/source.txt"), "source bytes");
    const QDateTime modified = QDateTime::currentDateTimeUtc().addDays(-40);
    const QDateTime accessed = QDateTime::currentDateTimeUtc().addDays(-35);
    ASSERT_EQ(FileOperations::restoreEntryTimestamps(source, modified, accessed), FileOpResult::SUCCESS);
    const QString destination = m_fixtureDir + QStringLiteral("/destination.txt");

    bool sourceRemoved = true;
    const FileOpResult copied = FileOperations::transferEntryToPath(source, destination, false, false, &sourceRemoved);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_EQ(copied, FileOpResult::SUCCESS) << qPrintable(copied.detail);
    EXPECT_EQ(QFileInfo(destination).lastModified(), modified);
    EXPECT_EQ(QFileInfo(destination).lastRead(), accessed);
    EXPECT_EQ(readTestFile(destination), QByteArray("source bytes"));
    EXPECT_EQ(readTestFile(source), QByteArray("source bytes"));

    EXPECT_EQ(FileOperations::transferEntryToPath(source, destination, false, false),
              FileOpResult::DESTINATION_FILE_EXISTS);
    sourceRemoved = true;
    EXPECT_EQ(FileOperations::transferEntryToPath(source, destination, true, false, &sourceRemoved),
              FileOpResult::DESTINATION_FILE_EXISTS);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_EQ(readTestFile(source), QByteArray("source bytes"));
    EXPECT_EQ(readTestFile(destination), QByteArray("source bytes"));
    sourceRemoved = true;
    EXPECT_EQ(FileOperations::transferEntryToPath(source, source, true, true, &sourceRemoved),
              FileOpResult::NOTHING_TO_DO);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_EQ(
        FileOperations::transferEntryToPath(source, m_fixtureDir + QStringLiteral("/missing/out.txt"), false, true),
        FileOpResult::DESTINATION_DOES_NOT_EXIST);
    EXPECT_EQ(FileOperations::transferEntryToPath(m_fixtureDir + QStringLiteral("/absent"), destination, false, true),
              FileOpResult::SOURCE_DOES_NOT_EXIST);

    const QString directory = m_fixtureDir + QStringLiteral("/directory");
    ASSERT_TRUE(QDir().mkpath(directory));
    EXPECT_NE(FileOperations::transferEntryToPath(directory, destination, false, true), FileOpResult::SUCCESS);
    EXPECT_NE(FileOperations::transferEntryToPath(directory, destination, true, true), FileOpResult::SUCCESS);
    EXPECT_TRUE(QFileInfo(directory).isDir());
    EXPECT_EQ(readTestFile(destination), QByteArray("source bytes"))
        << "unsupported source type must be rejected before destination displacement";
}

TEST_F(TestFileOps, transferEntryToPathRollsBackAnOverwriteWhenSourceCannotBeRead) {
#ifndef Q_OS_UNIX
    GTEST_SKIP() << "needs mode-bit read refusal";
#endif
    resetFixture();
    const QString source = writeTestFile(m_fixtureDir + QStringLiteral("/unreadable.txt"), "new");
    const QString destination = writeTestFile(m_fixtureDir + QStringLiteral("/preserved.txt"), "old");
    ASSERT_TRUE(QFile::setPermissions(source, {}));
    const auto restorePermissions = qScopeGuard([&] {
        QFile::setPermissions(source, QFile::ReadOwner | QFile::WriteOwner);
    });
    QFile probe(source);
    if(probe.open(QIODevice::ReadOnly))
        GTEST_SKIP() << "host can read a file with all permission bits cleared";
    const FileOpResult failed = FileOperations::transferEntryToPath(source, destination, false, true);
    EXPECT_NE(failed, FileOpResult::SUCCESS);
    EXPECT_EQ(readTestFile(destination), QByteArray("old"));
    EXPECT_TRUE(QDir(m_fixtureDir).entryList({QStringLiteral("*.impulse-tmp-*")}, QDir::Files).isEmpty());
}

TEST_F(TestFileOps, transferEntryToPathOnlyFallsBackWhenRenameReportsCrossDevice) {
    resetFixture();
    const coretest::CrossDeviceTempDir crossDevice = coretest::crossDeviceTempDir(m_fixtureDir);
    if(!crossDevice.directory)
        GTEST_SKIP() << qPrintable(crossDevice.reason);
    const QString sourceDir = m_fixtureDir + QStringLiteral("/transfer-source");
    ASSERT_TRUE(QDir().mkpath(sourceDir));
    const QString source = writeTestFile(sourceDir + QStringLiteral("/a.txt"), "new");
    const QDateTime modified = QDateTime::currentDateTimeUtc().addDays(-50);
    const QDateTime accessed = QDateTime::currentDateTimeUtc().addDays(-45);
    ASSERT_EQ(FileOperations::restoreEntryTimestamps(source, modified, accessed), FileOpResult::SUCCESS);
    const QString destination = crossDevice.directory->filePath(QStringLiteral("transferred.txt"));

    bool sourceRemoved = false;
    const FileOpResult moved = FileOperations::transferEntryToPath(source, destination, true, false, &sourceRemoved);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_EQ(moved, FileOpResult::SUCCESS) << qPrintable(moved.detail);
    EXPECT_EQ(QFileInfo(destination).lastModified(), modified);
    EXPECT_EQ(QFileInfo(destination).lastRead(), accessed);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(readTestFile(destination), QByteArray("new"));
}

TEST_F(TestFileOps, transferEntryToPathSameDeviceMovePreservesEntryIdentity) {
    resetFixture();
    const QString source =
        writeTestFile(m_fixtureDir + QStringLiteral("/中文-Ж-\U0001F5BC-source.txt"), "source bytes");
    const QString alias = m_fixtureDir + QStringLiteral("/hard-link.txt");
    std::error_code error;
    std::filesystem::create_hard_link(coretest::nativePath(source), coretest::nativePath(alias), error);
    if(error)
        GTEST_SKIP() << "host cannot create a hard-link identity probe: " << error.message();
    const QDateTime modified = QDateTime::currentDateTimeUtc().addDays(-33);
    const QDateTime accessed = QDateTime::currentDateTimeUtc().addDays(-29);
    ASSERT_EQ(FileOperations::restoreEntryTimestamps(source, modified, accessed), FileOpResult::SUCCESS);
    const QString destination = m_fixtureDir + QStringLiteral("/中文-Ж-\U0001F5BC-destination.txt");
    const QFile::Permissions permissions = QFile::permissions(source);
    QFile sharedReader;
    FileOpResult opened;
    ASSERT_TRUE(FileOperationsTestPeer::openShared(sharedReader, source, opened)) << qPrintable(opened.detail);

    bool sourceRemoved = false;
    const FileOpResult moved = FileOperations::transferEntryToPath(source, destination, true, false, &sourceRemoved);
    EXPECT_TRUE(sourceRemoved);
    ASSERT_EQ(moved, FileOpResult::SUCCESS) << qPrintable(moved.detail);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_TRUE(std::filesystem::equivalent(coretest::nativePath(alias), coretest::nativePath(destination), error));
    EXPECT_FALSE(error) << error.message();
    EXPECT_EQ(QFileInfo(destination).lastModified(), modified);
    EXPECT_EQ(QFileInfo(destination).lastRead(), accessed);
    EXPECT_EQ(QFile::permissions(destination), permissions);
    EXPECT_EQ(sharedReader.readAll(), QByteArray("source bytes"));
}

TEST_F(TestFileOps, transferEntryToPathDeniedRenameRestoresADanglingDestination) {
    resetFixture();
    const QString sourceDir = m_fixtureDir + QStringLiteral("/locked-source");
    ASSERT_TRUE(QDir().mkpath(sourceDir));
    const QString source = writeTestFile(sourceDir + QStringLiteral("/source.txt"), "source");
    const QString destination = m_fixtureDir + QStringLiteral("/destination-link");
    const QString linkText = m_fixtureDir + QStringLiteral("/missing-target");
    if(!FileOperations::createSymlink(linkText, destination))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
#ifdef Q_OS_WIN
    QFile holder(source);
    ASSERT_TRUE(holder.open(QIODevice::ReadOnly));
    const int expectedError = ERROR_SHARING_VIOLATION;
#else
    const auto capability = coretest::unwritableDirectories();
    if(!capability.ok)
        GTEST_SKIP() << qPrintable(capability.reason);
    ASSERT_TRUE(QFile::setPermissions(sourceDir, QFile::ReadOwner | QFile::ExeOwner));
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(sourceDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    });
    const int expectedError = EACCES;
#endif

    bool sourceRemoved = true;
    const FileOpResult refused = FileOperations::transferEntryToPath(source, destination, true, true, &sourceRemoved);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_EQ(refused, FileOpResult::OTHER_ERROR);
    EXPECT_EQ(refused.nativeError, expectedError) << qPrintable(refused.detail);
    EXPECT_FALSE(refused.detail.isEmpty());
    EXPECT_EQ(readTestFile(source), QByteArray("source"));
    EXPECT_TRUE(QFileInfo(destination).isSymLink());
    std::error_code error;
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(destination), error), coretest::nativePath(linkText));
    EXPECT_FALSE(error) << error.message();
    EXPECT_FALSE(QFileInfo::exists(linkText));
    EXPECT_TRUE(QDir(m_fixtureDir)
                    .entryList({QStringLiteral("*.impulse-tmp-*")}, QDir::Files | QDir::Hidden | QDir::System)
                    .isEmpty());
}

TEST_F(TestFileOps, transferEntryToPathSameDeviceMoveDoesNotNeedSourceReadPermission) {
#ifndef Q_OS_UNIX
    GTEST_SKIP() << "needs mode-bit read refusal";
#endif
    resetFixture();
    const QString source = writeTestFile(m_fixtureDir + QStringLiteral("/unreadable.txt"), "unreadable source");
    const QString destination = writeTestFile(m_fixtureDir + QStringLiteral("/destination.txt"), "old");
    const QFile::Permissions permissions = QFile::permissions(source);
    ASSERT_TRUE(QFile::setPermissions(source, {}));
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(source, permissions);
        QFile::setPermissions(destination, permissions);
    });
    QFile probe(source);
    if(probe.open(QIODevice::ReadOnly))
        GTEST_SKIP() << "host can read a file with all permission bits cleared";

    bool sourceRemoved = false;
    const FileOpResult moved = FileOperations::transferEntryToPath(source, destination, true, true, &sourceRemoved);
    EXPECT_TRUE(sourceRemoved);
    ASSERT_EQ(moved, FileOpResult::SUCCESS) << qPrintable(moved.detail);
    EXPECT_TRUE(moved.detail.isEmpty());
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(QFile::permissions(destination), QFile::Permissions{});
    ASSERT_TRUE(QFile::setPermissions(destination, permissions));
    EXPECT_EQ(readTestFile(destination), QByteArray("unreadable source"));
}

TEST_F(TestFileOps, transferEntryToPathMovesSymlinkEntriesOnBothDevices) {
    resetFixture();
    auto crossDevice = coretest::crossDeviceTempDir(m_fixtureDir);
    if(!crossDevice.directory)
        GTEST_SKIP() << qPrintable(crossDevice.reason);
    const QString target = writeTestFile(m_fixtureDir + QStringLiteral("/目标-Ж-\U0001F5BC.txt"), "precious file");
    const QString targetDirectory = m_fixtureDir + QStringLiteral("/目标目录-Ж-\U0001F5BC");
    ASSERT_TRUE(QDir().mkdir(targetDirectory));
    const QString keptChild = writeTestFile(targetDirectory + QStringLiteral("/kept.txt"), "precious child");
    const QString sameDevice = m_fixtureDir + QStringLiteral("/同设备-Ж-\U0001F5BC");
    ASSERT_TRUE(QDir().mkdir(sameDevice));
    const QStringList linkTexts{QStringLiteral("../missing-relative-target"), target, targetDirectory};
    for(int i = 0; i < linkTexts.size(); ++i) {
        const QString name = QStringLiteral("链接-Ж-\U0001F5BC-%1").arg(i);
        const QString source = QDir(m_fixtureDir).filePath(name);
        if(!FileOperations::createSymlink(linkTexts[i], source))
            GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
        QString previous = source;
        for(const QString &directory : {sameDevice, crossDevice.directory->path()}) {
            const QString destination = QDir(directory).filePath(name);
            ASSERT_TRUE(FileOperations::createSymlink(QStringLiteral("missing-destination-target"), destination));
            bool sourceRemoved = false;
            const FileOpResult moved =
                FileOperations::transferEntryToPath(previous, destination, true, true, &sourceRemoved);
            EXPECT_TRUE(sourceRemoved);
            ASSERT_EQ(moved, FileOpResult::SUCCESS) << qPrintable(moved.detail);
            EXPECT_TRUE(moved.detail.isEmpty());
            EXPECT_FALSE(QFileInfo(previous).isSymLink());
            EXPECT_TRUE(QFileInfo(destination).isSymLink());
            std::error_code error;
            EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(destination), error),
                      coretest::nativePath(linkTexts[i]));
            EXPECT_FALSE(error) << error.message();
            EXPECT_FALSE(QFileInfo::exists(QDir(directory).filePath("missing-destination-target")));
            EXPECT_TRUE(QDir(directory)
                            .entryList({QStringLiteral("*.impulse-tmp-*")}, QDir::Files | QDir::Hidden | QDir::System)
                            .isEmpty());
            previous = destination;
        }
    }
    EXPECT_EQ(readTestFile(target), QByteArray("precious file"));
    EXPECT_EQ(readTestFile(keptChild), QByteArray("precious child"));
    EXPECT_FALSE(QFileInfo::exists(m_fixtureDir + QStringLiteral("/missing-relative-target")));
}

TEST_F(TestFileOps, transferEntryToPathCrossDeviceCopyFailureRestoresTheDestination) {
#ifndef Q_OS_UNIX
    GTEST_SKIP() << "needs mode-bit read refusal";
#endif
    resetFixture();
    auto crossDevice = coretest::crossDeviceTempDir(m_fixtureDir);
    if(!crossDevice.directory)
        GTEST_SKIP() << qPrintable(crossDevice.reason);
    const QString source = writeTestFile(m_fixtureDir + QStringLiteral("/unreadable.txt"), "new");
    const QString destination = writeTestFile(crossDevice.directory->filePath("destination.txt"), "old destination");
    ASSERT_TRUE(QFile::setPermissions(source, {}));
    const auto restore = qScopeGuard([&] {
        QFile::setPermissions(source, QFile::ReadOwner | QFile::WriteOwner);
    });
    QFile probe(source);
    if(probe.open(QIODevice::ReadOnly))
        GTEST_SKIP() << "host can read a file with all permission bits cleared";

    bool sourceRemoved = true;
    const FileOpResult failed = FileOperations::transferEntryToPath(source, destination, true, true, &sourceRemoved);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_NE(failed, FileOpResult::SUCCESS);
    EXPECT_FALSE(failed.detail.isEmpty());
    EXPECT_TRUE(QFileInfo::exists(source));
    EXPECT_EQ(readTestFile(destination), QByteArray("old destination"));
    EXPECT_TRUE(QDir(crossDevice.directory->path())
                    .entryList({QStringLiteral("*.impulse-tmp-*")}, QDir::Files | QDir::Hidden | QDir::System)
                    .isEmpty());
}

TEST_F(TestFileOps, renameEntryMovesTheFileAndRefusesCollisions) {
    resetFixture();
    const QString src = writeTestFile(m_fixtureDir + "/a.txt", "x");
    const QString renamed = m_fixtureDir + "/c.txt";
    const QString destination = writeTestFile(m_fixtureDir + "/b.txt", "y");
    const auto sourceIdentity = coretest::entryIdentity(src);
    ASSERT_TRUE(sourceIdentity.has_value());

    bool sourceRemoved = false;
    FileOpResult result = FileOperations::renameEntryToPath(src, renamed, false, &sourceRemoved);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_FALSE(QFileInfo::exists(src));
    EXPECT_EQ(coretest::entryIdentity(renamed), sourceIdentity);
    EXPECT_EQ(readTestFile(renamed), QByteArray("x"));

    sourceRemoved = true;
    result = FileOperations::renameEntryToPath(renamed, destination, false, &sourceRemoved);
    EXPECT_EQ(result, FileOpResult::DESTINATION_FILE_EXISTS);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_EQ(readTestFile(renamed), QByteArray("x"));
    EXPECT_EQ(readTestFile(destination), QByteArray("y"));

    // The unique backup flow must never claim the historical fixed-md5 name.
    const QString planted =
        destination + "_" + QString(QCryptographicHash::hash(destination.toUtf8(), QCryptographicHash::Md5).toHex());
    writeTestFile(planted, "not ours");
    result = FileOperations::renameEntryToPath(renamed, destination, true, &sourceRemoved);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_FALSE(QFileInfo::exists(renamed));
    EXPECT_EQ(coretest::entryIdentity(destination), sourceIdentity);
    EXPECT_EQ(readTestFile(destination), QByteArray("x"));
    EXPECT_EQ(readTestFile(planted), QByteArray("not ours"));
    EXPECT_TRUE(
        QDir(m_fixtureDir).entryList({"*.impulse-tmp-*"}, QDir::AllEntries | QDir::Hidden | QDir::System).isEmpty());

    writeTestFile(renamed, "x");
    ASSERT_TRUE(QDir(m_fixtureDir).mkdir("dircollision"));
    sourceRemoved = true;
    result = FileOperations::renameEntryToPath(renamed, m_fixtureDir + "/dircollision", true, &sourceRemoved);
    EXPECT_EQ(result, FileOpResult::DESTINATION_DIR_EXISTS);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_EQ(readTestFile(renamed), QByteArray("x"));

    sourceRemoved = true;
    result = FileOperations::renameEntryToPath(m_fixtureDir + "/missing.txt", m_fixtureDir + "/x.txt", false,
                                               &sourceRemoved);
    EXPECT_EQ(result, FileOpResult::SOURCE_DOES_NOT_EXIST);
    EXPECT_FALSE(sourceRemoved);

    sourceRemoved = true;
    result = FileOperations::renameEntryToPath(renamed, renamed, false, &sourceRemoved);
    EXPECT_EQ(result, FileOpResult::NOTHING_TO_DO);
    EXPECT_FALSE(sourceRemoved);
}

TEST_F(TestFileOps, renameEntryMovesDanglingLinksAndRequiresPermissionToReplaceThem) {
    resetFixture();
    const QString missing = m_fixtureDir + "/missing-target";
    const QString source = m_fixtureDir + "/dangling-source";
    const QString destination = m_fixtureDir + "/dangling-destination";
    if(!FileOperations::createSymlink(missing, source))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    const auto sourceIdentity = coretest::entryIdentity(source);
    ASSERT_TRUE(sourceIdentity.has_value());
    const auto linkText = std::filesystem::read_symlink(coretest::nativePath(source));
    bool sourceRemoved = false;
    FileOpResult result = FileOperations::renameEntryToPath(source, destination, false, &sourceRemoved);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_FALSE(QFileInfo(source).isSymLink());
    EXPECT_TRUE(QFileInfo(destination).isSymLink());
    EXPECT_EQ(coretest::entryIdentity(destination), sourceIdentity);
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(destination)), linkText);

    writeTestFile(source, "replacement");
    const auto replacementIdentity = coretest::entryIdentity(source);
    ASSERT_TRUE(replacementIdentity.has_value());
    sourceRemoved = true;
    result = FileOperations::renameEntryToPath(source, destination, false, &sourceRemoved);
    EXPECT_EQ(result, FileOpResult::DESTINATION_FILE_EXISTS);
    EXPECT_FALSE(sourceRemoved);
    EXPECT_EQ(readTestFile(source), QByteArray("replacement"));
    EXPECT_EQ(coretest::entryIdentity(destination), sourceIdentity);
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(destination)), linkText);

    result = FileOperations::renameEntryToPath(source, destination, true, &sourceRemoved);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_FALSE(QFileInfo(destination).isSymLink());
    EXPECT_EQ(coretest::entryIdentity(destination), replacementIdentity);
    EXPECT_EQ(readTestFile(destination), QByteArray("replacement"));
    EXPECT_FALSE(std::filesystem::exists(coretest::nativePath(missing)));
    EXPECT_TRUE(
        QDir(m_fixtureDir).entryList({"*.impulse-tmp-*"}, QDir::AllEntries | QDir::Hidden | QDir::System).isEmpty());
}

TEST_F(TestFileOps, renameEntryTreatsDirectorySymlinksAsEntries) {
    resetFixture();
    const QString target = m_fixtureDir + "/directory-target";
    const QString source = m_fixtureDir + "/directory-link";
    const QString destination = m_fixtureDir + "/renamed-link";
    ASSERT_TRUE(QDir().mkpath(target));
    writeTestFile(target + "/keep.txt", "target bytes");
    std::error_code error;
    std::filesystem::create_directory_symlink(coretest::nativePath(target), coretest::nativePath(source), error);
#ifdef Q_OS_WIN
    if(error.value() == ERROR_PRIVILEGE_NOT_HELD)
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
#endif
    if(error == std::errc::operation_not_supported)
        GTEST_SKIP() << error.message();
    ASSERT_FALSE(error) << error.message();
    const auto targetIdentity = coretest::entryIdentity(target);
    const auto linkIdentity = coretest::entryIdentity(source);
    ASSERT_TRUE(targetIdentity.has_value());
    ASSERT_TRUE(linkIdentity.has_value());
    const auto linkText = std::filesystem::read_symlink(coretest::nativePath(source));

    bool sourceRemoved = false;
    FileOpResult result = FileOperations::renameEntryToPath(source, destination, false, &sourceRemoved);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_FALSE(QFileInfo(source).isSymLink());
    EXPECT_TRUE(QFileInfo(destination).isSymLink());
    EXPECT_EQ(coretest::entryIdentity(destination), linkIdentity);
    EXPECT_EQ(std::filesystem::read_symlink(coretest::nativePath(destination)), linkText);

    writeTestFile(source, "replacement");
    result = FileOperations::renameEntryToPath(source, destination, true, &sourceRemoved);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_FALSE(QFileInfo(destination).isSymLink());
    EXPECT_EQ(readTestFile(destination), QByteArray("replacement"));
    EXPECT_EQ(coretest::entryIdentity(target), targetIdentity);
    EXPECT_EQ(readTestFile(target + "/keep.txt"), QByteArray("target bytes"));
}

TEST_F(TestFileOps, renameEntryMovesARealDirectoryWithoutRecreatingItsContents) {
    resetFixture();
    const QString source = m_fixtureDir + "/source-directory";
    const QString destination = m_fixtureDir + "/renamed-directory";
    ASSERT_TRUE(QDir().mkpath(source + "/nested"));
    writeTestFile(source + "/nested/child.txt", "source bytes");
    const auto sourceIdentity = coretest::entryIdentity(source);
    const auto childIdentity = coretest::entryIdentity(source + "/nested/child.txt");
    ASSERT_TRUE(sourceIdentity.has_value());
    ASSERT_TRUE(childIdentity.has_value());

    bool sourceRemoved = false;
    const FileOpResult result = FileOperations::renameEntryToPath(source, destination, false, &sourceRemoved);
    ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
    EXPECT_TRUE(sourceRemoved);
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(coretest::entryIdentity(destination), sourceIdentity);
    EXPECT_EQ(coretest::entryIdentity(destination + "/nested/child.txt"), childIdentity);
    EXPECT_EQ(readTestFile(destination + "/nested/child.txt"), QByteArray("source bytes"));
}

TEST_F(TestFileOps, renameEntryNeverMergesAnOccupiedDirectory) {
    resetFixture();
    for(const bool populated : {false, true}) {
        SCOPED_TRACE(populated);
        const QString root = m_fixtureDir + (populated ? "/populated" : "/empty");
        const QString source = root + "/source";
        const QString destination = root + "/destination";
        ASSERT_TRUE(QDir().mkpath(source + "/nested"));
        ASSERT_TRUE(QDir().mkpath(destination));
        writeTestFile(source + "/nested/source.txt", "source bytes");
        if(populated)
            writeTestFile(destination + "/keep.txt", "destination bytes");
        const auto sourceIdentity = coretest::entryIdentity(source);
        const auto destinationIdentity = coretest::entryIdentity(destination);
        ASSERT_TRUE(sourceIdentity.has_value());
        ASSERT_TRUE(destinationIdentity.has_value());

        for(const bool overwrite : {false, true}) {
            SCOPED_TRACE(overwrite);
            bool sourceRemoved = true;
            const FileOpResult result =
                FileOperations::renameEntryToPath(source, destination, overwrite, &sourceRemoved);
            EXPECT_EQ(result, FileOpResult::DESTINATION_DIR_EXISTS);
            EXPECT_FALSE(sourceRemoved);
            EXPECT_EQ(coretest::entryIdentity(source), sourceIdentity);
            EXPECT_EQ(coretest::entryIdentity(destination), destinationIdentity);
            EXPECT_EQ(readTestFile(source + "/nested/source.txt"), QByteArray("source bytes"));
            EXPECT_FALSE(QFileInfo::exists(destination + "/nested"));
            if(populated) {
                EXPECT_EQ(readTestFile(destination + "/keep.txt"), QByteArray("destination bytes"));
            }
            EXPECT_TRUE(
                QDir(root).entryList({"*.impulse-tmp-*"}, QDir::AllEntries | QDir::Hidden | QDir::System).isEmpty());
        }
    }
}

TEST_F(TestFileOps, renameEntryCrossDeviceFailureNeverCopiesAndRestoresItsOverwriteTarget) {
    resetFixture();
    const auto crossDevice = coretest::crossDeviceTempDir(m_fixtureDir);
    if(!crossDevice.directory)
        GTEST_SKIP() << qPrintable(crossDevice.reason);
    for(const bool directory : {false, true}) {
        SCOPED_TRACE(directory);
        const QString name = directory ? "/source-directory" : "/source-file";
        const QString source = m_fixtureDir + name;
        const QString destination = crossDevice.directory->path() + name;
        if(directory) {
            ASSERT_TRUE(QDir().mkpath(source));
            writeTestFile(source + "/child.txt", "source bytes");
        } else {
            writeTestFile(source, "source bytes");
        }
        const auto sourceIdentity = coretest::entryIdentity(source);
        ASSERT_TRUE(sourceIdentity.has_value());

        for(const bool overwrite : {false, true}) {
            SCOPED_TRACE(overwrite);
            if(overwrite)
                writeTestFile(destination, "old destination");
            const auto destinationIdentity = coretest::entryIdentity(destination);
            bool sourceRemoved = true;
            const FileOpResult result =
                FileOperations::renameEntryToPath(source, destination, overwrite, &sourceRemoved);
            EXPECT_EQ(result, FileOpResult::OTHER_ERROR) << qPrintable(result.detail);
#ifdef Q_OS_WIN
            EXPECT_EQ(result.nativeError, ERROR_NOT_SAME_DEVICE) << qPrintable(result.detail);
#else
            EXPECT_EQ(result.nativeError, EXDEV) << qPrintable(result.detail);
#endif
            EXPECT_FALSE(sourceRemoved);
            EXPECT_EQ(coretest::entryIdentity(source), sourceIdentity);
            EXPECT_EQ(readTestFile(directory ? source + "/child.txt" : source), QByteArray("source bytes"));
            if(overwrite) {
                EXPECT_EQ(coretest::entryIdentity(destination), destinationIdentity);
                EXPECT_EQ(readTestFile(destination), QByteArray("old destination"));
                EXPECT_FALSE(QFileInfo::exists(destination + "/child.txt"));
            } else {
                EXPECT_FALSE(QFileInfo::exists(destination));
            }
            EXPECT_TRUE(QDir(crossDevice.directory->path())
                            .entryList({"*.impulse-tmp-*"}, QDir::AllEntries | QDir::Hidden | QDir::System)
                            .isEmpty());
        }
    }
}

#ifdef Q_OS_WIN
TEST_F(TestFileOps, renameEntryChangesCaseWithoutDisplacingItself) {
    resetFixture();
    for(const bool directory : {false, true}) {
        SCOPED_TRACE(directory);
        const QString oldName = directory ? "Mixed-Directory" : "Mixed-File.bin";
        const QString newName = oldName.toLower();
        const QString source = m_fixtureDir + "/" + oldName;
        const QString destination = m_fixtureDir + "/" + newName;
        if(directory) {
            ASSERT_TRUE(QDir().mkpath(source));
            writeTestFile(source + "/child.txt", "source bytes");
        } else {
            writeTestFile(source, "source bytes");
        }
        const auto sourceIdentity = coretest::entryIdentity(source);
        ASSERT_TRUE(sourceIdentity.has_value());
        bool sourceRemoved = false;
        const FileOpResult result = FileOperations::renameEntryToPath(source, destination, false, &sourceRemoved);
        ASSERT_EQ(result, FileOpResult::SUCCESS) << qPrintable(result.detail);
        EXPECT_TRUE(sourceRemoved);
        EXPECT_EQ(coretest::entryIdentity(destination), sourceIdentity);
        EXPECT_EQ(readTestFile(directory ? destination + "/child.txt" : destination), QByteArray("source bytes"));
        const QStringList names = QDir(m_fixtureDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
        EXPECT_TRUE(names.contains(newName, Qt::CaseSensitive));
        EXPECT_FALSE(names.contains(oldName, Qt::CaseSensitive));
        EXPECT_TRUE(QDir(m_fixtureDir)
                        .entryList({"*.impulse-tmp-*"}, QDir::AllEntries | QDir::Hidden | QDir::System)
                        .isEmpty());
    }
}
#endif

TEST_F(TestFileOps, removeFileAndRemoveDirReportExactResults) {
    resetFixture();
    QString src = writeTestFile(m_fixtureDir + "/a.txt", "x");

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::removeFile(src, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_TRUE(!QFileInfo::exists(src));

    result = FileOpResult::OTHER_ERROR;
    FileOperations::removeFile(src, result);
    EXPECT_EQ(result, FileOpResult::SOURCE_DOES_NOT_EXIST);

    writeTestFile(m_fixtureDir + "/subdir/inner.txt", "x"); // the fixture's subdir
    result = FileOpResult::OTHER_ERROR;
    FileOperations::removeDir(m_fixtureDir + "/subdir", false, result);
    EXPECT_EQ(result, FileOpResult::DIRECTORY_NOT_EMPTY); // non-recursive refuses
    EXPECT_TRUE(QFileInfo::exists(m_fixtureDir + "/subdir/inner.txt"));

    result = FileOpResult::OTHER_ERROR;
    FileOperations::removeDir(m_fixtureDir + "/subdir", true, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_TRUE(!QFileInfo::exists(m_fixtureDir + "/subdir"));

    result = FileOpResult::OTHER_ERROR;
    FileOperations::removeDir(m_fixtureDir + "/subdir", true, result);
    EXPECT_EQ(result, FileOpResult::SOURCE_DOES_NOT_EXIST);
}

// A symlink is removed as a LINK, never followed. The trap is real and was
// measured: QDir(link).removeRecursively() dereferences the point, empties the
// TARGET and then fails, so a "delete this shortcut folder" that trusted it
// would destroy the data behind the link. removeSymlink and removeDir both
// take the link and leave the target whole.
TEST_F(TestFileOps, aSymlinkIsRemovedAsALinkNeverFollowingIt) {
    resetFixture();
    const QString real = m_fixtureDir + "/realdir";
    ASSERT_TRUE(QDir().mkpath(real));
    writeTestFile(real + "/keep.txt", "precious");
    const QString link = m_fixtureDir + "/linkdir";
    if(!FileOperations::createSymlink(real, link))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    ASSERT_TRUE(QFileInfo(link).isSymLink());

    // removeSymlink: the link goes, the target and its contents stay
    EXPECT_TRUE(FileOperations::removeSymlink(link) == FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(link));
    EXPECT_TRUE(QFileInfo(real).isDir());
    EXPECT_TRUE(QFileInfo::exists(real + "/keep.txt"));

    // removeDir over a link: same result through the user-facing delete path,
    // and the target is untouched even though isDir() reported true on the link
    ASSERT_TRUE(FileOperations::createSymlink(real, link));
    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::removeDir(link, true, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(link));
    EXPECT_TRUE(QFileInfo::exists(real + "/keep.txt"));

    // and the link's removal did not touch a target that happens to be empty-
    // checked: a non-recursive removeDir on a link is still a link removal,
    // not a DIRECTORY_NOT_EMPTY refusal
    ASSERT_TRUE(FileOperations::createSymlink(real, link));
    result = FileOpResult::OTHER_ERROR;
    FileOperations::removeDir(link, false, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(link));
    EXPECT_TRUE(QFileInfo::exists(real + "/keep.txt"));
}

// The refusal's words: a link removal that fails names the failing call
// instead of the bare OTHER_ERROR every failure used to answer. The one
// construction where the failure is deterministic is a parent directory the
// process may no longer write — a mode-bit fact Windows ACLs do not map, so
// this is the POSIX-only construction, like the suite's other mode-bits skip.
TEST_F(TestFileOps, aRefusedSymlinkRemovalCarriesTheFailingCall) {
#ifndef Q_OS_UNIX
    GTEST_SKIP() << "needs a directory a mode bit can make unwritable";
#endif
    resetFixture();
    const QString real = m_fixtureDir + "/refused-target";
    ASSERT_TRUE(QDir().mkpath(real));
    const QString link = m_fixtureDir + "/refused-link";
    if(!FileOperations::createSymlink(real, link))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;
    ASSERT_TRUE(QFileInfo(link).isSymLink());
    ASSERT_TRUE(QFile::setPermissions(m_fixtureDir, QFileDevice::ReadOwner | QFileDevice::ExeOwner));

    FileOpResult refused;
    FileOperations::removeDir(link, false, refused);
    EXPECT_EQ(refused.code, FileOpResult::OTHER_ERROR);
    EXPECT_FALSE(refused.detail.isEmpty()) << "the refusal arrived without the failing call words";

    ASSERT_TRUE(
        QFile::setPermissions(m_fixtureDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    // permissions restored: the link goes now, and the target was never touched
    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::removeDir(link, false, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_TRUE(QFileInfo::exists(real));
}

// The sibling case of aSymlinkIsRemovedAsALinkNeverFollowingIt: the directory
// symlink sits INSIDE the removed tree, not at its root. removeRecursively
// alone cannot take it — its iterator hands the link to QFile::remove, and on
// Windows DeleteFileW answers ERROR_ACCESS_DENIED on a directory reparse point
// (measured, error 5) — so the whole removal answers false and the link
// survives. The recursive sweep clears the inner directory symlinks through
// removeSymlink first; the target sits OUTSIDE the tree, so a followed link
// would be visible as a lost keep.txt. Non-recursive keeps its contract: a
// tree that holds a link is not empty, and the refusal removes nothing.
TEST_F(TestFileOps, recursiveRemoveTakesADirectorySymlinkInsideTheTreeAndNeverItsTarget) {
    resetFixture();
    const QString tree = m_fixtureDir + "/tree";
    const QString target = m_fixtureDir + "/outside-target";
    ASSERT_TRUE(QDir().mkpath(tree + "/real"));
    ASSERT_TRUE(QDir().mkpath(target));
    writeTestFile(tree + "/real/inner.txt", "x");
    writeTestFile(target + "/keep.txt", "x");
    if(!FileOperations::createSymlink(target, tree + "/dirlink") ||
       !FileOperations::createSymlink(target + "/keep.txt", tree + "/filelink"))
        GTEST_SKIP() << coretest::kSymlinkPrivilegeSkip;

    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::removeDir(tree, false, result);
    EXPECT_EQ(result, FileOpResult::DIRECTORY_NOT_EMPTY) << "non-recursive must refuse a tree that holds a link";
    EXPECT_TRUE(QFileInfo::exists(tree + "/dirlink")) << "the refusal removed the link anyway";

    FileOperations::removeDir(tree, true, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(tree)) << "the tree itself survived the recursive remove";
    EXPECT_TRUE(QFileInfo::exists(target + "/keep.txt"))
        << "the recursive delete followed the directory symlink - the target is gone";
}

TEST_F(TestFileOps, moveToTrashRemovesTheFileFromItsPlace) {
    resetFixture();
    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::moveToTrash(m_fixtureDir + "/missing.txt", result);
    EXPECT_EQ(result, FileOpResult::SOURCE_DOES_NOT_EXIST);

    // Probe this mount before exercising the production wrapper's success path.
    const coretest::Capability trash = coretest::trashOnThisMount(m_fixtureDir);
    if(!trash.ok)
        GTEST_SKIP() << qPrintable(trash.reason);

    const QString source = m_fixtureDir + "/trash-wrapper.txt";
    writeTestFile(source, "trash me");
    FileOperations::moveToTrash(source, result);
    EXPECT_EQ(result, FileOpResult::SUCCESS);
    EXPECT_FALSE(QFileInfo::exists(source));
}

TEST_F(TestFileOps, decodeResultNamesEveryOutcome) {
    // every outcome must decode to a non-empty human string — the switch has no
    // default branch, so a new FileOpResult without a decode line would also
    // trip the compiler here
    const FileOpResult::Code all[] = {FileOpResult::SUCCESS,
                                      FileOpResult::DESTINATION_FILE_EXISTS,
                                      FileOpResult::DESTINATION_DIR_EXISTS,
                                      FileOpResult::SOURCE_NOT_WRITABLE,
                                      FileOpResult::DESTINATION_NOT_WRITABLE,
                                      FileOpResult::SOURCE_DOES_NOT_EXIST,
                                      FileOpResult::DESTINATION_DOES_NOT_EXIST,
                                      FileOpResult::DIRECTORY_NOT_EMPTY,
                                      FileOpResult::NOTHING_TO_DO,
                                      FileOpResult::SOURCE_NOT_REMOVED,
                                      FileOpResult::OTHER_ERROR};
    for(FileOpResult::Code r : all)
        EXPECT_TRUE(!FileOperations::decodeResult(r).isEmpty())
            << qPrintable(QStringLiteral("decodeResult(%1) is empty").arg(int(r)));
    EXPECT_EQ(FileOperations::decodeResult(FileOpResult::SUCCESS), QStringLiteral("Operation completed succesfully."));
    // a detail rides after the description, in the platform's own words
    EXPECT_EQ(FileOperations::decodeResult(FileOpResult::fromErrno(ENOENT)),
              QStringLiteral("Other error. (errno %1: %2)").arg(ENOENT).arg(qt_error_string(ENOENT)));
}

// A failure the platform reported carries what it said. "Other error." alone
// was the whole log line when the Windows rename regression first ran: the
// sharing violation (Win32 32) behind it took a probe build to see. Each
// platform is blocked by what blocks a rename there: a directory without write
// permission on POSIX (rename(2) answers EACCES), a handle held open on
// Windows (Qt opens without FILE_SHARE_DELETE, so MoveFileExW answers
// ERROR_SHARING_VIOLATION - the incident itself). removeFile is a Qt-made
// call: it reports Qt's error text and no number.
TEST_F(TestFileOps, aFailureThePlatformReportedCarriesWhatItSaid) {
    resetFixture();
    const QString dir = m_fixtureDir + "/locked";
    ASSERT_TRUE(QDir().mkpath(dir));
    const QString src = writeTestFile(dir + "/a.txt", "x");
#ifdef Q_OS_WIN32
    QFile holder(src);
    ASSERT_TRUE(holder.open(QIODevice::ReadOnly)) << qPrintable(holder.errorString());
    const int expected = ERROR_SHARING_VIOLATION;
    const QString tag = QStringLiteral("Win32 %1").arg(expected);
#else
    if(geteuid() == 0)
        GTEST_SKIP() << "root ignores directory permissions";
    const QFileDevice::Permissions before = QFile::permissions(dir);
    ASSERT_TRUE(QFile::setPermissions(dir, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    const int expected = EACCES;
    const QString tag = QStringLiteral("errno %1").arg(expected);
#endif
    const FileOpResult renamed = FileOperations::renameEntryToPath(src, m_fixtureDir + "/b.txt");
    FileOpResult removed;
    FileOperations::removeFile(src, removed);
#ifdef Q_OS_WIN32
    holder.close();
#else
    EXPECT_TRUE(QFile::setPermissions(dir, before));
#endif
    EXPECT_EQ(renamed, FileOpResult::OTHER_ERROR);
    EXPECT_EQ(renamed.nativeError, expected) << qPrintable(renamed.detail);
    EXPECT_TRUE(FileOperations::decodeResult(renamed).contains(tag))
        << qPrintable(FileOperations::decodeResult(renamed));
    EXPECT_EQ(removed, FileOpResult::OTHER_ERROR);
    EXPECT_EQ(removed.nativeError, 0) << "a Qt-made call reported a number it cannot know";
    EXPECT_FALSE(removed.detail.isEmpty()) << "a Qt-made call that failed reported nothing";
    EXPECT_TRUE(QFile::exists(src));
}

// The Save As prefill for an edited image: the desktop's numbered-variant
// pattern, so the quick path writes a copy and the original survives.
TEST_F(TestFileOps, saveAsSuggestsTheFirstFreeNumberedVariant) {
    resetFixture();
    const QString dir = m_fixtureDir;
    EXPECT_EQ(FileOperations::nextFreeVariantPath(QDir(dir).filePath("test.jpg")), QDir(dir).filePath("test (1).jpg"));

    EXPECT_TRUE(QFile(QDir(dir).filePath("test (1).jpg")).open(QIODevice::WriteOnly));
    EXPECT_EQ(FileOperations::nextFreeVariantPath(QDir(dir).filePath("test.jpg")), QDir(dir).filePath("test (2).jpg"));

    EXPECT_TRUE(QFile(QDir(dir).filePath("test (2).jpg")).open(QIODevice::WriteOnly));
    EXPECT_EQ(FileOperations::nextFreeVariantPath(QDir(dir).filePath("test.jpg")), QDir(dir).filePath("test (3).jpg"));

    // suffix-less and multi-dot names keep their shape
    EXPECT_EQ(FileOperations::nextFreeVariantPath(QDir(dir).filePath("test")), QDir(dir).filePath("test (1)"));
    EXPECT_EQ(FileOperations::nextFreeVariantPath(QDir(dir).filePath("archive.tar.jpg")),
              QDir(dir).filePath("archive.tar (1).jpg"));
}
