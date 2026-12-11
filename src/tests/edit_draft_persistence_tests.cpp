#include "gtest_qt.h"
#include "components/editdraftpersistence.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
QImage sample(QRgb color) {
    QImage image(32, 24, QImage::Format_RGB32);
    image.fill(color);
    return image;
}
} // namespace

TEST(EditDraftPersistenceTests, explicitDirectoryRoundTripsProtocolAndReplacement) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    EditDraftPersistence storage(directory.path());
    const auto id = QUuid::createUuid();
    const QString source = QString::fromUtf8("/图片/source.jpg");
    EXPECT_EQ(storage.pathOf(id), directory.filePath(id.toString(QUuid::WithoutBraces) + ".png"));
    ASSERT_TRUE(storage.write(id, source, sample(qRgb(255, 0, 0))));
    ASSERT_EQ(storage.list().size(), 1);
    EXPECT_EQ(storage.list().constFirst().id, id);
    EXPECT_EQ(storage.list().constFirst().sourcePath, source);
    EXPECT_EQ(storage.read(id).text("Description"), "impulse-draft:" + source);
    ASSERT_TRUE(storage.write(id, source, sample(qRgb(0, 0, 255))));
    EXPECT_EQ(storage.read(id), sample(qRgb(0, 0, 255)));
    ASSERT_EQ(storage.list().size(), 1);
#ifndef Q_OS_WIN
    const auto permissions = QFileInfo(storage.pathOf(id)).permissions();
    EXPECT_EQ(permissions & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
                             QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther),
              QFileDevice::Permissions{});
    EXPECT_TRUE(permissions & QFileDevice::ReadOwner);
    EXPECT_TRUE(permissions & QFileDevice::WriteOwner);
#endif
    EXPECT_TRUE(storage.remove(id));
    EXPECT_TRUE(storage.remove(id));
    EXPECT_TRUE(storage.list().isEmpty());
    EXPECT_TRUE(storage.read(id).isNull());
}

TEST(EditDraftPersistenceTests, failedReplacementPreservesOldBytesAndLeavesNoTemporaryFile) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    EditDraftPersistence storage(directory.path());
    const auto id = QUuid::createUuid();
    ASSERT_TRUE(storage.write(id, "/old.jpg", sample(qRgb(255, 0, 0))));
    QFile before(storage.pathOf(id));
    ASSERT_TRUE(before.open(QIODevice::ReadOnly));
    const auto bytes = before.readAll();
    before.close();
    EXPECT_FALSE(storage.write(id, "/new.jpg", QImage()));
    QFile after(storage.pathOf(id));
    ASSERT_TRUE(after.open(QIODevice::ReadOnly));
    EXPECT_EQ(after.readAll(), bytes);
    EXPECT_EQ(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden).size(), 1);
    const auto blocked = QUuid::createUuid();
    ASSERT_TRUE(QDir().mkdir(storage.pathOf(blocked)));
    EXPECT_FALSE(storage.write(blocked, "/blocked.jpg", sample(qRgb(0, 0, 0))));
    EXPECT_FALSE(storage.remove(blocked));
    EXPECT_TRUE(QFileInfo(storage.pathOf(blocked)).isDir());
    EditDraftPersistence unavailable(storage.pathOf(id));
    EXPECT_FALSE(unavailable.write(QUuid::createUuid(), "/bad.jpg", sample(0)));
    EditDraftPersistence empty(QString{});
    EXPECT_FALSE(empty.write(id, "/bad.jpg", sample(0)));
    EXPECT_FALSE(empty.remove(id));
    EXPECT_TRUE(empty.list().isEmpty());
}

TEST(EditDraftPersistenceTests, enumerationIgnoresForeignCorruptAndInvalidNames) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    EditDraftPersistence storage(directory.path());
    const auto valid = QUuid::createUuid();
    ASSERT_TRUE(storage.write(valid, "/valid.jpg", sample(0)));
    auto foreign = sample(0);
    foreign.setText("Description", "someone else's comment");
    ASSERT_TRUE(foreign.save(storage.pathOf(QUuid::createUuid()), "png"));
    ASSERT_TRUE(foreign.save(directory.filePath("not-a-uuid.png"), "png"));
    QFile corrupt(storage.pathOf(QUuid::createUuid()));
    ASSERT_TRUE(corrupt.open(QIODevice::WriteOnly));
    corrupt.write("not png");
    corrupt.close();
    ASSERT_EQ(storage.list().size(), 1);
    EXPECT_EQ(storage.list().constFirst().id, valid);
}

TEST(EditDraftPersistenceTests, externalReaderBlockingReplacementPreservesOldBytesAndClosesSnapshots) {
#ifdef Q_OS_WIN
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    EditDraftPersistence storage(directory.path());
    const auto id = QUuid::createUuid();
    const auto red = sample(qRgb(255, 0, 0));
    const auto blue = sample(qRgb(0, 0, 255));
    ASSERT_TRUE(storage.write(id, "/old.jpg", red));
    QFile before(storage.pathOf(id));
    ASSERT_TRUE(before.open(QIODevice::ReadOnly));
    const auto bytes = before.readAll();
    EXPECT_FALSE(storage.write(id, "/blocked.jpg", blue));
    before.close();
    QFile after(storage.pathOf(id));
    ASSERT_TRUE(after.open(QIODevice::ReadOnly));
    EXPECT_EQ(after.readAll(), bytes);
    after.close();
    EXPECT_EQ(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden).size(), 1);
    const auto recovered = storage.read(id);
    const auto entries = storage.list();
    EXPECT_EQ(recovered, red);
    ASSERT_EQ(entries.size(), 1);
    EXPECT_EQ(entries.constFirst().sourcePath, "/old.jpg");

    // Neither decoded pixels nor returned metadata keeps a file handle alive.
    {
        const QString nativePath = QDir::toNativeSeparators(storage.pathOf(id));
        const HANDLE exclusive = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), GENERIC_READ, 0, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(exclusive, INVALID_HANDLE_VALUE) << GetLastError();
        const auto closeExclusive = qScopeGuard([exclusive] {
            CloseHandle(exclusive);
        });
    }
    ASSERT_TRUE(storage.write(id, "/new.jpg", blue));
    EXPECT_EQ(storage.read(id), blue);
#else
    GTEST_SKIP() << "Windows sharing modes are required";
#endif
}

TEST(EditDraftPersistenceTests, concurrentReaderSeesOnlyCompleteReplacements) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    EditDraftPersistence storage(directory.path());
    const auto id = QUuid::createUuid();
    const auto red = sample(qRgb(255, 0, 0));
    const auto blue = sample(qRgb(0, 0, 255));
    ASSERT_TRUE(storage.write(id, "/source.jpg", red));
    std::mutex mutex;
    std::condition_variable changed;
    int arrived = 0;
    int generation = 0;
    bool cancelled = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    auto cancel = [&] {
        const std::lock_guard lock(mutex);
        cancelled = true;
        changed.notify_all();
    };
    auto rendezvous = [&] {
        std::unique_lock lock(mutex);
        if(cancelled)
            return false;
        const int phase = generation;
        if(++arrived == 2) {
            arrived = 0;
            ++generation;
            changed.notify_all();
            return true;
        }
        if(!changed.wait_until(lock, deadline, [&] {
               return cancelled || generation != phase;
           })) {
            cancelled = true;
            changed.notify_all();
        }
        return !cancelled;
    };
    auto reader = std::async(std::launch::async, [&] {
        auto cancelReader = qScopeGuard(cancel);
        bool complete = true;
        for(int i = 0; i < 30; ++i) {
            if(!rendezvous())
                return false;
            const auto image = storage.read(id);
            complete = complete && (image == red || image == blue);
            const auto entries = storage.list();
            complete = complete && entries.size() == 1 && entries.constFirst().id == id &&
                       entries.constFirst().sourcePath == "/source.jpg";
            if(!rendezvous())
                return false;
        }
        cancelReader.dismiss();
        return complete;
    });
    // Destroy this guard before the future if the writer exits unexpectedly.
    const auto cancelWriter = qScopeGuard(cancel);
    bool written = true;
    for(int i = 0; i < 30; ++i) {
        if(!rendezvous()) {
            written = false;
            break;
        }
        written = storage.write(id, "/source.jpg", i % 2 ? red : blue) && written;
        if(!rendezvous()) {
            written = false;
            break;
        }
    }
    EXPECT_TRUE(written);
    EXPECT_TRUE(reader.get());
    EXPECT_EQ(storage.read(id), red);
    EXPECT_EQ(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden).size(), 1);
}
