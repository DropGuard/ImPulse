#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "pool_hold.h"

#include <atomic>
#include "components/workerpool/workerpool.h"
#include "components/loader/loader.h"
#include "utils/imagefactory.h"
#include <QSignalSpy>
#include <QSignalBlocker>
#include <QDateTime>
#include <QFile>
#include <QThread>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTimer>
#include "components/directorymanager/enginebridge.h"
#include "components/directorymodel.h"

// Occupies the pool's only worker so Loader jobs stay deterministically
// queued: the flight window's drop-and-promote is a queue operation, and a
// queue operation cannot be asserted against a pool that drains itself.
// Local rather than shared with machinery_tests: each suite owns its
// fixtures (the same reason the engine_stack units are separate binaries).
class DecodeHoldJob : public PoolJob {
  public:
    DecodeHoldJob(std::atomic_bool *_gate, std::atomic_int *_starts) : m_gate(_gate), m_starts(_starts) {
    }
    void run() override {
        m_starts->fetch_add(1);
        while(!m_gate->load())
            QThread::msleep(1);
    }

  private:
    std::atomic_bool *m_gate;
    std::atomic_int *m_starts;
};

// the two-tier decode pipeline: DirectoryModel plus Loader
// Slice 4's promises where they live: tier-1 is a screen-sized decode and
// JPEG-only (Qt scales every other format AFTER a full decode, which costs
// more than it saves — measured, and the reason for the gate); tier-2 is
// the full-res upgrade of a tier-1 cached image. The queued upgrade that
// the next flip's window drain kills is deliberately not asserted: an idle
// pool thread can start the decode before the flip lands, so that behavior
// is a race by construction and belongs to the real-machine logs.
class TestDecode : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestDecode() : EngineStackFixture("decode") {
    }

    static std::optional<EngineBridge::EngineEntry> engineEntryFor(EngineBridge &bridge, const QString &path) {
        EngineBridge::Snapshot snapshot;
        if(!bridge.readSnapshot(snapshot))
            return std::nullopt;
        for(const auto &entry : snapshot.files) {
            if(entry.path == path)
                return entry;
        }
        return std::nullopt;
    }

    static bool advanceFileSnapshot(EngineBridge::Snapshot &snapshot, const QString &path, qint64 mtimeMs,
                                    quint64 size) {
        for(auto &entry : snapshot.files) {
            if(entry.path != path)
                continue;
            ++snapshot.revision;
            ++entry.contentRevision;
            entry.mtimeMs = mtimeMs;
            entry.size = size;
            return true;
        }
        return false;
    }

    static bool replaceFileSnapshot(EngineBridge::Snapshot &snapshot, const QString &path, qint64 mtimeMs,
                                    quint64 size) {
        quint64 replacementId = 1;
        for(const auto &entry : snapshot.files) {
            if(entry.id >= replacementId)
                replacementId = entry.id + 1;
        }
        for(const auto &entry : snapshot.dirs) {
            if(entry.id >= replacementId)
                replacementId = entry.id + 1;
        }
        if(!advanceFileSnapshot(snapshot, path, mtimeMs, size))
            return false;
        for(auto &entry : snapshot.files) {
            if(entry.path == path) {
                entry.id = replacementId;
                entry.contentRevision = 1;
                return true;
            }
        }
        return false;
    }

    static bool writeStampedFile(const QString &path, const QByteArray &bytes, const QDateTime &modified) {
        QFile file(path);
        if(!file.open(QIODevice::ReadWrite | QIODevice::Truncate) || file.write(bytes) != bytes.size() || !file.flush())
            return false;
        return file.setFileTime(modified, QFileDevice::FileModificationTime);
    }

    // How the save's own commit reaches the listing. The engine keeps a row's
    // ID across an in-place replace on both platforms, so the own save is the
    // same row catching up to the saved stamp; a different row is not it.
    enum class OwnSavePublication {
        BeforeSaveCompletion,
        BeforePixelsDelivery,
        NewRowWithSavedStamp,
        LaterContentRevision,
        OriginalRowCatchup,
        DifferentBytes
    };
    void checkOwnSaveFullPixels(OwnSavePublication publication);
};

TEST_F(TestDecode, jpegTwoTierDecodesScaledThenUpgradesToFull) {
    resetFixture();
    const QSize screen = offscreenScreenPixels();
    const QSize orig = screen * 2;
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.jpg", "jpg", orig));

    WorkerPool pool(2);
    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(ready.isValid());
    EXPECT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 4, 10000);

    model.load(m_fixtureDir + "/big.jpg", true); // tier-1 by default
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 1, 10000);
    EXPECT_EQ(ready.at(0).at(2).toBool(), true);
    EXPECT_EQ(spyImage(ready, 0)->size(), screen);

    model.upgradeToFull(m_fixtureDir + "/big.jpg");
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 2, 10000);
    EXPECT_EQ(ready.at(1).at(2).toBool(), false);
    EXPECT_EQ(spyImage(ready, 1)->size(), orig);
}

TEST_F(TestDecode, pngDecodesFullQualityInOneTier) {
    // regression: the scaled request once applied to every format. Qt
    // scales PNG after a full decode, so the "fast" tier was slower than
    // the thing it replaced (84ms vs 46ms measured). The gate is
    // JPEG-only, and this pins it.
    resetFixture();
    const QSize orig = offscreenScreenPixels() * 2;
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.png", "png", orig));

    WorkerPool pool(2);
    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 4, 10000);

    model.load(m_fixtureDir + "/big.png", true);
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 1, 10000);
    waitLoaderIdle(model); // a second tier would have arrived by now
    EXPECT_EQ(ready.count(), 1);
    EXPECT_EQ(ready.at(0).at(2).toBool(), false);
    EXPECT_EQ(spyImage(ready, 0)->size(), orig);
}

// The UI-decode guard is the instrument that keeps decodes off the GUI thread:
// every census of its hits is only as good as its counting. Three cases, one
// verdict each: an unpermitted decode on the GUI thread counts, the same decode
// under a permit does not, and a decode on a pool worker never asks at all.
TEST_F(TestDecode, theUiDecodeGuardCountsOnlyUnpermittedGuiThreadDecodes) {
    resetFixture();
    const QString path = m_fixtureDir + "/guard.png";
    QImage img(8, 8, QImage::Format_RGB32);
    img.fill(Qt::red);
    ASSERT_TRUE(img.save(path, "PNG"));

    const int start = UiDecodePermit::unpermittedDecodes();
    {
        UiDecodePermit permit("test: the permitted leg");
        EXPECT_TRUE(ImageFactory::createImage(path, false, LoadPolicy::fromSettings()).has_value());
    }
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start) << "a permitted decode was counted";
    EXPECT_FALSE(UiDecodePermit::held()) << "the permit outlived its scope";

    WorkerPool pool(2);
    Loader loader(pool);
    QSignalSpy finished(&loader, &Loader::loadFinished);
    loader.loadAsyncFull(path, LoadPolicy::fromSettings());
    ASSERT_TRY_EQ_TIMEOUT(finished.count(), 1, 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start) << "a pool decode was counted";

    // last: under QT_FATAL_WARNINGS=1 this leg is the abort, by design
    if(qEnvironmentVariableIsSet("QT_FATAL_WARNINGS"))
        GTEST_SKIP() << "the unpermitted leg warns, and fatal warnings abort on it by design";
    EXPECT_TRUE(ImageFactory::createImage(path, false, LoadPolicy::fromSettings()).has_value());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start + 1) << "an unpermitted GUI-thread decode went uncounted";
}

// The Source overload is a decode entrance too, but forwarding between the
// two entrances must not count the same GUI-thread decode twice. The path
// overload's existing guard test pins its own single hit independently.
TEST_F(TestDecode, theCapturedSourceFactoryCountsExactlyOneUnpermittedGuiThreadDecode) {
    resetFixture();
    const QString path = m_fixtureDir + "/captured-guard.png";
    QImage original(8, 8, QImage::Format_RGB32);
    original.fill(Qt::red);
    ASSERT_TRUE(original.save(path, "PNG"));
    const LoadPolicy policy = loadPolicy();
    const int start = UiDecodePermit::unpermittedDecodes();
    auto permittedSource = DocumentInfo::capture(path, policy);
    ASSERT_TRUE(permittedSource.has_value());
    {
        UiDecodePermit permit("test: the captured-source permitted leg");
        EXPECT_TRUE(ImageFactory::createImage(std::move(*permittedSource), false, policy).has_value());
    }
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start);
    EXPECT_FALSE(UiDecodePermit::held());

    class CapturedDecodeJob : public PoolJob {
      public:
        CapturedDecodeJob(DocumentInfo::Source source, const LoadPolicy &carriedPolicy, std::atomic_bool &decoded)
            : m_source(std::move(source)), m_policy(carriedPolicy), m_decoded(decoded) {
        }
        void run() override {
            m_decoded.store(ImageFactory::createImage(std::move(m_source), false, m_policy).has_value());
        }

      private:
        DocumentInfo::Source m_source;
        LoadPolicy m_policy;
        std::atomic_bool &m_decoded;
    };
    auto workerSource = DocumentInfo::capture(path, policy);
    ASSERT_TRUE(workerSource.has_value());
    std::atomic_bool workerDecoded{false};
    WorkerPool pool(1);
    pool.submit(PoolOwner::Loader, 0,
                std::make_unique<CapturedDecodeJob>(std::move(*workerSource), policy, workerDecoded));
    pool.waitForOwner(PoolOwner::Loader);
    EXPECT_TRUE(workerDecoded.load());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start);

    if(qEnvironmentVariableIsSet("QT_FATAL_WARNINGS"))
        GTEST_SKIP() << "the unpermitted leg warns, and fatal warnings abort on it by design";
    auto unpermittedSource = DocumentInfo::capture(path, policy);
    ASSERT_TRUE(unpermittedSource.has_value());
    static QStringList warned;
    warned.clear();
    QtMessageHandler previous =
        qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &message) {
            if(type == QtWarningMsg)
                warned << message;
        });
    const bool decoded = ImageFactory::createImage(std::move(*unpermittedSource), false, policy).has_value();
    qInstallMessageHandler(previous);
    EXPECT_TRUE(decoded);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start + 1);
    ASSERT_EQ(warned.size(), 1);
    EXPECT_TRUE(warned.first().startsWith(QStringLiteral("[ui-decode] unpermitted GUI-thread decode:")));
    EXPECT_TRUE(warned.first().contains(path));
}

// A frame decoded from bytes the disk no longer holds is never published. The
// race: the worker reads the file, the file is rewritten, and the watcher's
// notice is applied before the finished frame is - with nothing cached the
// notice has nothing to reload, the old frame lands after it, and nothing ever
// reloads. The test reaches the same state deterministically: the decode has
// run to completion (the pool no longer holds the job) but its delivery is
// still queued, because the event loop has not run; loaderBusy() deliberately
// holds through that delivery, so the worker-retired observable is the pool's
// own record, read with the dedup query. The file is rewritten with a later
// mtime; then the loop runs. The first frame the model publishes must be the
// new content.
TEST_F(TestDecode, aFrameOlderThanTheDiskIsNeverPublished) {
    resetFixture();
    const QString path = m_fixtureDir + "/stale.png";
    {
        QImage old(8, 8, QImage::Format_RGB32);
        old.fill(Qt::red);
        ASSERT_TRUE(old.save(path, "PNG"));
    }
    WorkerPool pool(2);
    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);

    model.load(path, true);
    // no event loop from here until the rewrite: the decode runs on the pool,
    // its finished() waits in this thread's queue. The spin reads only the
    // pool's worker record — processing events here would deliver the frame
    // and untest the race.
    QElapsedTimer deadline;
    deadline.start();
    const auto anyJob = [](const LoaderRunnable &) {
        return true;
    };
    while(pool.hasQueuedOrRunning<LoaderRunnable>(PoolOwner::Loader, anyJob) && deadline.elapsed() < 10000)
        QThread::msleep(1);
    ASSERT_FALSE(pool.hasQueuedOrRunning<LoaderRunnable>(PoolOwner::Loader, anyJob)) << "the decode never finished";
    ASSERT_EQ(ready.count(), 0) << "the frame was delivered before the rewrite - nothing is being tested";
    {
        QImage fresh(20, 10, QImage::Format_RGB32);
        fresh.fill(Qt::blue);
        ASSERT_TRUE(fresh.save(path, "PNG"));
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addSecs(30), QFileDevice::FileModificationTime));
    }

    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 1, 10000);
    EXPECT_EQ(spyImage(ready, 0)->size(), QSize(20, 10))
        << "the first published frame is the content the disk no longer holds";
    ASSERT_TRY_TRUE_TIMEOUT(model.isLoaded(path) && !model.loaderBusy(), 10000);
    EXPECT_EQ(model.cachedImage(path)->size(), QSize(20, 10)) << "the cache settled on the stale frame";
}

// A named open's first frame does not wait for membership: the explicit name
// is the authority to decode, and the landing confirms (or retires) the row
// afterwards. Nothing here has opened the file's directory.
TEST_F(TestDecode, aNamedLoadPublishesWithoutWaitingForTheListing) {
    resetFixture();
    const QString path = m_fixtureDir + "/named-only.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 8)));

    WorkerPool pool(2);
    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(model.listing().directoryPath().isEmpty());

    model.loadNamed(path);
    EXPECT_TRUE(model.loaderBusy());
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() == 1, 10000);
    EXPECT_EQ(ready.at(0).at(1).toString(), path);
    EXPECT_TRUE(!model.listing().containsFile(path)) << "the listing named the file";
    ASSERT_TRUE(model.isLoaded(path));

    model.discardNamed(path);
    EXPECT_FALSE(model.isLoaded(path)) << "the retired frame stayed cached";
}

TEST_F(TestDecode, fullQualityLoadRunsOnThePoolAndSettlesAfterDelivery) {
    resetFixture();
    const QSize orig = offscreenScreenPixels() * 2;
    ASSERT_TRUE(writeBigImage(m_fixtureDir + "/big.jpg", "jpg", orig));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 4, 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    const int decodes = UiDecodePermit::unpermittedDecodes();

    model.load(m_fixtureDir + "/big.jpg", false);
    EXPECT_EQ(ready.count(), 0);
    EXPECT_TRUE(model.loaderBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
    hold.release();
    pool.waitForOwner(PoolOwner::SaveReload);
    EXPECT_EQ(ready.count(), 0);
    EXPECT_TRUE(model.loaderBusy()) << "worker idle is not UI completion";
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() == 1 && !model.loaderBusy(), 10000);
    EXPECT_EQ(ready.at(0).at(2).toBool(), false);
    EXPECT_EQ(spyImage(ready, 0)->size(), orig);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
}

// Both arrival orders matter: an old report may already be posted when the
// refresh starts, or its lower-priority job may finish after the full refresh.
TEST_F(TestDecode, aFullReloadInvalidatesOlderSuccessAndFailureDeliveries) {
    resetFixture();
    const QString good = m_fixtureDir + "/refresh.jpg";
    ASSERT_TRUE(writeBigImage(good, "jpg", offscreenScreenPixels() * 2));
    const auto policy = LoadPolicy::fromSettings();
    for(bool oldPosted : {false, true}) {
        for(const QString &path : {good, m_fixtureDir + "/missing.jpg"}) {
            SCOPED_TRACE(qPrintable(path));
            SCOPED_TRACE(oldPosted);
            WorkerPool pool(1);
            Loader loader(pool);
            std::optional<testpool::PoolHold> hold;
            if(!oldPosted) {
                hold.emplace(pool);
                ASSERT_TRY_TRUE_TIMEOUT(hold->started(), 5000);
            }
            QSignalSpy finished(&loader, &Loader::loadFinished);
            QSignalSpy failed(&loader, &Loader::loadFailed);
            loader.loadAsync(path, policy);
            if(oldPosted)
                pool.waitForOwner(PoolOwner::Loader); // leave its UI report posted
            bool delivered = false;
            loader.reloadAsync(path, false, policy, [&](auto image, const QString &loaded, bool scaled) {
                delivered = true;
                EXPECT_EQ(loaded, path);
                EXPECT_FALSE(scaled);
                EXPECT_EQ(image.has_value(), path == good);
                if(image && *image) {
                    EXPECT_EQ((*image)->size(), offscreenScreenPixels() * 2);
                }
            });
            if(hold)
                hold->release();
            pool.waitForOwner(PoolOwner::SaveReload);
            pool.waitForOwner(PoolOwner::Loader);
            ASSERT_TRY_TRUE_TIMEOUT(delivered, 10000);
            EXPECT_EQ(finished.count(), 0) << "an older tier-1 result escaped the refresh boundary";
            EXPECT_EQ(failed.count(), 0) << "an older failure escaped the refresh boundary";
        }
    }
}

TEST_F(TestDecode, aDirectoryEpochInvalidatesAlreadyPostedLoaderResults) {
    resetFixture();
    const QString path = m_fixtureDir + "/epoch.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(8, 8)));
    WorkerPool pool(1);
    Loader loader(pool);
    QSignalSpy finished(&loader, &Loader::loadFinished);
    // Exercise a path-specific token before clearing: the new default epoch
    // must not accidentally equal an older path's generation.
    loader.reloadAsync(path, false, LoadPolicy::fromSettings());
    pool.waitForOwner(PoolOwner::Loader);
    loader.invalidate();
    loader.loadAsync(path, LoadPolicy::fromSettings());
    pool.waitForOwner(PoolOwner::Loader);
    ASSERT_TRY_EQ_TIMEOUT(finished.count(), 1, 10000);
    EXPECT_EQ(finished.at(0).at(1).toString(), path);
}

TEST_F(TestDecode, cachedFullImageReflipsWithoutRedecoding) {
    resetFixture();
    const QSize screen = offscreenScreenPixels();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.jpg", "jpg", screen * 2));

    WorkerPool pool(2);
    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 4, 10000);

    model.load(m_fixtureDir + "/big.jpg", true);
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 1, 10000);
    model.upgradeToFull(m_fixtureDir + "/big.jpg");
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 2, 10000);
    EXPECT_TRUE(!ready.at(1).at(2).toBool());

    // flipping back to a fully-cached image serves it from the cache and
    // schedules nothing: m_scaledCache forgot the path at the upgrade
    ready.clear();
    model.load(m_fixtureDir + "/big.jpg", true);
    EXPECT_EQ(ready.count(), 1);
    EXPECT_EQ(ready.at(0).at(2).toBool(), false);
    waitLoaderIdle(model);
    EXPECT_EQ(ready.count(), 1);
}

TEST_F(TestDecode, upgradeToFullRefusesWhatWasNeverScaled) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.png", "png", offscreenScreenPixels() * 2));

    WorkerPool pool(2);
    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 4, 10000);

    model.load(m_fixtureDir + "/big.png", true);
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 1, 10000);
    ready.clear();

    // a full-res image has left m_scaledCache: the upgrade is a no-op,
    // not a third decode of the same file
    model.upgradeToFull(m_fixtureDir + "/big.png");
    waitLoaderIdle(model);
    EXPECT_EQ(ready.count(), 0);

    // and a path outside the listing goes nowhere
    model.upgradeToFull(m_fixtureDir + "/missing.jpg");
    waitLoaderIdle(model);
    EXPECT_EQ(ready.count(), 0);
}

// The flip window: a rapid flight queues one preload per flip, and the
// stop point used to ride the P0 queue behind every passed file's queued
// decode. The window drain drops the passed files for nothing — queued
// jobs have not started — and promotes the stop target's own queued
// preload over whatever survives. With the only worker gated, the queue
// contents are facts rather than races.
TEST_F(TestDecode, theFlipWindowPromotesTheStopPointAndDropsThePassedFiles) {
    resetFixture();
    // real decodable files (the fixture's img*.jpg are placeholders that
    // decode to nothing), named so natural order is w2 < w3 < w10: a
    // flight forward has a neighbor to keep on both stops
    const QString w2 = m_fixtureDir + "/w2.png";
    const QString w3 = m_fixtureDir + "/w3.png";
    const QString w10 = m_fixtureDir + "/w10.png";
    EXPECT_TRUE(writeBigImage(w2, "png", QSize(8, 8)));
    EXPECT_TRUE(writeBigImage(w3, "png", QSize(8, 8)));
    EXPECT_TRUE(writeBigImage(w10, "png", QSize(8, 8)));
    std::atomic_bool gate{false};
    std::atomic_int holds{0};
    WorkerPool pool(1);
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<DecodeHoldJob>(&gate, &holds));
    ASSERT_TRY_EQ_TIMEOUT(holds.load(), 1, 10000);

    DirectoryModel model(pool, EngineBridge::instance());
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(ready.isValid());
    EXPECT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 6, 10000);

    // the flight: two flips forward, each queueing its direction
    // neighbor's preload — w2, then w3 — and with the worker gated both
    // provably sit in the queue
    model.preload(w2);
    model.preload(w3);
    EXPECT_TRUE(model.loaderBusy());

    // the stop on w3: w2 is behind us and dies in the drain, w3's queued
    // preload is promoted rather than re-created, w10 (the direction
    // neighbor) survives at background priority
    model.loadFocused(w3, true, true);

    gate.store(true);
    pool.waitForOwner(PoolOwner::Loader);
    // one worker serves the survivors in priority order, so the arrival
    // sequence IS the queue order: stop point, kept neighbor, and the
    // passed file never
    ASSERT_TRY_EQ_TIMEOUT(ready.count(), 2, 10000);
    EXPECT_EQ(ready.at(0).at(1).toString(), w3);
    EXPECT_EQ(ready.at(1).at(1).toString(), w10);
    waitLoaderIdle(model);
    EXPECT_EQ(ready.count(), 2);
    EXPECT_TRUE(!model.isLoaded(w2));
}

TEST_F(TestDecode, fullPixelsJobRunsOffUiAndBusyLastsThroughQueuedDelivery) {
    resetFixture();
    const QString path = m_fixtureDir + "/pixels.jpg";
    const QSize original = offscreenScreenPixels() * 2;
    ASSERT_TRUE(writeBigImage(path, "jpg", original));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    bool timerRan = false;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    QTimer::singleShot(0, &receiver, [&timerRan] {
        timerRan = true;
    });
    model.requestFullPixels(path, &receiver, [&](DirectoryModel::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.pixelsBusy()) << "the flight retired before its callback returned";
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        EXPECT_EQ(result.type, DocumentType::STATIC);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->size(), original);
        EXPECT_FALSE(result.edited);
    });

    EXPECT_TRUE(model.pixelsBusy());
    EXPECT_FALSE(completed);
    ASSERT_TRY_TRUE_TIMEOUT(timerRan, 5000);
    EXPECT_FALSE(completed) << "a held worker did not hold the full-pixels result";
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy()) << "worker-idle preceded queued UI delivery";
    EXPECT_FALSE(completed);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.pixelsBusy());
}

TEST_F(TestDecode, cachedFullPixelsHitIsQueuedAndReturnsTheFullImage) {
    resetFixture();
    const QString path = m_fixtureDir + "/cached.jpg";
    const QSize original = offscreenScreenPixels() * 2;
    ASSERT_TRUE(writeBigImage(path, "jpg", original));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    model.load(path, false);
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() == 1 && !model.loaderBusy(), 10000);

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QObject receiver;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.requestFullPixels(path, &receiver, [&](DirectoryModel::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.pixelsBusy());
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->size(), original);
    });
    EXPECT_FALSE(completed) << "a cache hit must not call back inline";
    EXPECT_TRUE(model.pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestDecode, draftFullPixelsSurviveAnExternalSourceChangeWithoutUiDecode) {
    resetFixture();
    const QString path = m_fixtureDir + "/draft.png";
    const QSize original(32, 20);
    ASSERT_TRUE(writeBigImage(path, "png", original));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    const quint64 beforeChange = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    ASSERT_TRUE(model.editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    ASSERT_TRY_TRUE_TIMEOUT(model.hasEdit(path), 10000);

    QImage external(24, 12, QImage::Format_RGB32);
    external.fill(Qt::green);
    ASSERT_TRUE(external.save(path, "PNG"));
    QFile changed(path);
    ASSERT_TRUE(changed.open(QIODevice::ReadWrite));
    ASSERT_TRUE(changed.setFileTime(QDateTime::currentDateTime().addSecs(30), QFileDevice::FileModificationTime));
    changed.close();
    ASSERT_TRY_TRUE_TIMEOUT(
        model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision != beforeChange, 10000);

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QObject receiver;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.requestFullPixels(path, &receiver, [&](DirectoryModel::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.pixelsBusy());
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        EXPECT_TRUE(result.edited);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->size(), original);
        EXPECT_EQ(result.pixels->pixelColor(0, 0), QColor(Qt::blue));
    });
    EXPECT_FALSE(completed) << "a draft hit must still deliver asynchronously";
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestDecode, fullPixelsWaitsBehindEditAndSourceSave) {
    resetFixture();
    const QString path = m_fixtureDir + "/save-first.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    ASSERT_TRUE(model.editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    std::optional<DirectoryModel::SaveResult> saved;
    model.saveFile(path, path, [&saved](DirectoryModel::SaveResult result) {
        saved = result;
    });
    EXPECT_TRUE(model.editPending(path));
    EXPECT_FALSE(model.savePending(path));

    QObject receiver;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.requestFullPixels(path, &receiver, [&](DirectoryModel::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.pixelsBusy());
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, DirectoryModel::SaveResult::Saved);
        EXPECT_FALSE(model.hasEdit(path));
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->pixelColor(0, 0), QColor(Qt::blue));
    });
    EXPECT_TRUE(model.pixelsBusy());
    EXPECT_FALSE(completed);

    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestDecode, aRetiredPixelInputDoesNotHideALaterSaveSourceConflict) {
    resetFixture();
    const QString path = m_fixtureDir + "/save-conflict-lineage.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
    ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(-120)));
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    bool publishedSave = false;
    bool firstSaved = false;
    bool externalChange = false;
    std::optional<DirectoryModel::SaveResult> secondSave;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    QObject::connect(&model, &DirectoryModel::imageReady, &model,
                     [&](std::shared_ptr<Image>, const QString &readyPath, bool) {
                         if(readyPath != path || publishedSave || !model.savePending(path) || model.hasEdit(path))
                             return;
                         publishedSave = true;
                         const QFileInfo info(path);
                         ASSERT_TRUE(advanceFileSnapshot(snapshot, path, info.lastModified().toMSecsSinceEpoch(),
                                                         static_cast<quint64>(info.size())));
                         DirectoryManagerTestPeer::publish(model.listing(), snapshot);
                     });
    QObject::connect(&model, &DirectoryModel::imageUpdated, &model, [&](const QString &changed) {
        if(changed != path || !firstSaved || externalChange || !model.hasEdit(path))
            return;
        // landEdit emits before the dispatcher starts the following save. A
        // same-row external rewrite retires the earlier input, not the user's
        // draft or SaveJob's more precise SourceChanged result.
        externalChange = true;
        QImage replacement(16, 12, QImage::Format_RGB32);
        replacement.fill(Qt::green);
        ASSERT_TRUE(replacement.save(path, "PNG"));
        ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(60)));
        const QFileInfo info(path);
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, info.lastModified().toMSecsSinceEpoch(),
                                        static_cast<quint64>(info.size())));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
    });
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    ASSERT_TRUE(model.editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage result = *source;
        result.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(result));
    }));
    model.saveFile(path, path, [&](DirectoryModel::SaveResult result) {
        EXPECT_EQ(result, DirectoryModel::SaveResult::Saved);
        firstSaved = true;
    });
    ASSERT_TRUE(model.editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage result = *source;
        result.fill(Qt::red);
        return std::make_unique<const QImage>(std::move(result));
    }));
    model.saveFile(path, path, [&](DirectoryModel::SaveResult result) {
        EXPECT_TRUE(model.editBusy());
        secondSave = result;
    });
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(secondSave.has_value() && !model.editBusy() && !model.loaderBusy(), 10000);
    EXPECT_TRUE(publishedSave);
    EXPECT_TRUE(firstSaved);
    EXPECT_TRUE(externalChange);
    EXPECT_EQ(*secondSave, DirectoryModel::SaveResult::SourceChanged);
    EXPECT_TRUE(model.hasEdit(path));
    EXPECT_EQ(QImage(path).pixelColor(0, 0), QColor(Qt::green));
    const auto draft = model.cachedImage(path);
    ASSERT_TRUE(draft);
    EXPECT_EQ(draft->getImage()->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

void TestDecode::checkOwnSaveFullPixels(OwnSavePublication publication) {
    resetFixture();
    const bool publishAfterStart =
        publication == OwnSavePublication::BeforePixelsDelivery || publication == OwnSavePublication::DifferentBytes;
    const QString path = m_fixtureDir + "/own-save-handoff.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
    // The blocked mirror must describe the pre-save bytes even on a filesystem
    // whose clock can give two nearby writes the same modification time.
    ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(-120)));
    const qint64 originalMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();

    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    const int index = model.listing().indexOfFile(path);
    const quint64 originalId = model.listing().fileEntryAt(index).id;
    ASSERT_EQ(model.listing().fileEntryAt(index).mtimeMs, originalMs);

    // Both gates must die before model: an ASSERT_* returning early must not
    // leave its destructor waiting for a worker held by a still-live gate.
    testpool::PoolHold editHold(pool);
    std::optional<testpool::PoolHold> pixelsHold;
    ASSERT_TRY_TRUE_TIMEOUT(editHold.started(), 5000);
    QObject receiver;
    bool redisplayed = false;
    QDateTime savedModified;
    qint64 savedMs = 0;
    quint64 savedSize = 0;
    QByteArray savedBytes;
    std::optional<DirectoryModel::SaveResult> saved;
    std::optional<DirectoryModel::PixelResult> pixels;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    QObject::connect(&model, &DirectoryModel::imageReady, &receiver,
                     [&](std::shared_ptr<Image>, const QString &readyPath, bool scaled) {
                         if(readyPath != path || !model.savePending(path) || redisplayed)
                             return;
                         redisplayed = true;
                         EXPECT_FALSE(scaled);
                         EXPECT_FALSE(saved.has_value());
                         EXPECT_FALSE(pixels.has_value());
                         EXPECT_FALSE(model.hasEdit(path));
                         const QFileInfo savedFile(path);
                         savedModified = savedFile.lastModified();
                         savedMs = savedModified.toMSecsSinceEpoch();
                         savedSize = static_cast<quint64>(savedFile.size());
                         savedBytes = readTestFile(path);
                         ASSERT_NE(savedMs, originalMs);
                         ASSERT_EQ(static_cast<quint64>(savedBytes.size()), savedSize);

                         // Redisplay is inside finishSaveRefresh, before
                         // completeSave can submit the queued FullPixelsJob.
                         // Holding here also covers a cache-backed digest job.
                         pixelsHold.emplace(pool);
                         if(publishAfterStart)
                             return;
                         if(publication == OwnSavePublication::NewRowWithSavedStamp) {
                             ASSERT_TRUE(replaceFileSnapshot(snapshot, path, savedMs, savedSize));
                         } else {
                             ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
                         }
                         DirectoryManagerTestPeer::publish(model.listing(), snapshot);
                         EXPECT_TRUE(model.savePending(path));
                         EXPECT_FALSE(saved.has_value());
                         EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, savedMs);
                     });

    ASSERT_TRUE(model.editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    model.saveFile(path, path, [&](DirectoryModel::SaveResult result) {
        EXPECT_TRUE(redisplayed);
        EXPECT_FALSE(pixels.has_value());
        saved = result;
    });
    EXPECT_TRUE(model.editPending(path));
    EXPECT_FALSE(model.savePending(path));
    model.requestFullPixels(path, &receiver, [&](DirectoryModel::PixelResult result) {
        pixels = std::move(result);
        EXPECT_TRUE(model.pixelsBusy());
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, DirectoryModel::SaveResult::Saved);
        EXPECT_FALSE(model.hasEdit(path));
        EXPECT_EQ(pixels->path, path);
    });
    EXPECT_TRUE(model.pixelsBusy());
    EXPECT_FALSE(pixels.has_value());
    editHold.release();
    ASSERT_TRY_TRUE_TIMEOUT(saved.has_value(), 10000);
    ASSERT_EQ(*saved, DirectoryModel::SaveResult::Saved);
    ASSERT_TRUE(redisplayed);
    ASSERT_TRUE(pixelsHold.has_value());
    if(publication == OwnSavePublication::NewRowWithSavedStamp) {
        // Refused from the mirror alone, on the UI thread, before any worker
        // reads or hashes: a different row is never this save's output.
        EXPECT_FALSE(pool.hasQueuedOrRunning<FullPixelsJob>(PoolOwner::FullPixels, [](const FullPixelsJob &) {
            return true;
        })) << "a new row must not reach a worker on the save's receipt";
        ASSERT_TRY_TRUE_TIMEOUT(pixelsHold->started(), 5000);
        pixelsHold->release();
        ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled);
        EXPECT_FALSE(pixels->pixels);
        EXPECT_EQ(pixels->path, path);
        EXPECT_FALSE(model.pixelsBusy());
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
        return;
    }
    ASSERT_TRY_TRUE_TIMEOUT(pixelsHold->started(), 5000);
    ASSERT_FALSE(pixels.has_value());
    EXPECT_TRUE(pool.hasQueuedOrRunning<FullPixelsJob>(PoolOwner::FullPixels, [](const FullPixelsJob &) {
        return true;
    })) << "the receipt must be checked by a worker, including for cached redisplay pixels";
    const quint64 firstPublishedId = model.listing().fileEntryAt(index).id;
    if(publication == OwnSavePublication::NewRowWithSavedStamp)
        EXPECT_NE(firstPublishedId, originalId);
    else
        EXPECT_EQ(firstPublishedId, originalId);

    if(publication == OwnSavePublication::OriginalRowCatchup) {
        // The row's exact-stamp catch-up seals the receipt. It is not a
        // permanent path exemption: a later new row with that stamp is not it.
        ASSERT_TRUE(replaceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_NE(model.listing().fileEntryAt(index).id, firstPublishedId);
    } else if(publication == OwnSavePublication::LaterContentRevision) {
        const quint64 handoffRevision = model.listing().fileEntryAt(index).contentRevision;
        ASSERT_TRUE(writeStampedFile(path, QByteArrayLiteral("later external bytes"), savedModified.addSecs(30)));
        const QFileInfo changed(path);
        ASSERT_NE(changed.lastModified().toMSecsSinceEpoch(), savedMs);
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, changed.lastModified().toMSecsSinceEpoch(),
                                        static_cast<quint64>(changed.size())));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        ASSERT_TRUE(writeStampedFile(path, savedBytes, savedModified));
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, firstPublishedId);
        EXPECT_GT(model.listing().fileEntryAt(index).contentRevision, handoffRevision);
    } else if(publication == OwnSavePublication::DifferentBytes) {
        // The saved redisplay pixels are still available, but matching stat
        // values alone do not authorize handing those pixels to this ticket.
        QByteArray differentBytes = savedBytes;
        ASSERT_FALSE(differentBytes.isEmpty());
        const auto last = differentBytes.size() - 1;
        differentBytes[last] = static_cast<char>(differentBytes.at(last) ^ 1);
        ASSERT_TRUE(writeStampedFile(path, differentBytes, savedModified));
        // the same row, the saved stamp: only the worker's hash can tell
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, originalId);
    }
    EXPECT_EQ(QFileInfo(path).lastModified().toMSecsSinceEpoch(), savedMs);
    EXPECT_EQ(static_cast<quint64>(QFileInfo(path).size()), savedSize);

    pixelsHold->release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy());
    EXPECT_FALSE(pixels.has_value()) << "worker completion must not deliver inline";
    if(publication == OwnSavePublication::BeforePixelsDelivery) {
        // No event-loop turn between worker completion and this publication:
        // the flight started against a genuinely stale mirror of its row.
        ASSERT_EQ(model.listing().fileEntryAt(index).id, originalId);
        ASSERT_EQ(model.listing().fileEntryAt(index).mtimeMs, originalMs);
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, originalId);
    }
    ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
    if(publication == OwnSavePublication::BeforeSaveCompletion ||
       publication == OwnSavePublication::BeforePixelsDelivery) {
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Ready);
        EXPECT_EQ(pixels->type, DocumentType::STATIC);
        EXPECT_FALSE(pixels->edited);
        ASSERT_NE(pixels->pixels, nullptr);
        EXPECT_EQ(pixels->pixels->size(), QSize(16, 12));
        EXPECT_EQ(pixels->pixels->pixelColor(0, 0), QColor(Qt::blue));
    } else {
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled);
        EXPECT_FALSE(pixels->pixels);
    }
    EXPECT_EQ(pixels->path, path);
    EXPECT_FALSE(model.pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestDecode, ownSaveCatchupBeforeSaveCompletionKeepsFullPixels) {
    checkOwnSaveFullPixels(OwnSavePublication::BeforeSaveCompletion);
}

TEST_F(TestDecode, ownSaveCatchupBeforeQueuedDeliveryKeepsFullPixels) {
    checkOwnSaveFullPixels(OwnSavePublication::BeforePixelsDelivery);
}

TEST_F(TestDecode, aNewRowWithTheSavedStampIsNotTheOwnSave) {
    checkOwnSaveFullPixels(OwnSavePublication::NewRowWithSavedStamp);
}

TEST_F(TestDecode, ownSaveHandoffCannotAuthorizeALaterContentRevisionEvenAfterRestoringItsStamp) {
    checkOwnSaveFullPixels(OwnSavePublication::LaterContentRevision);
}

TEST_F(TestDecode, ownSaveReceiptClosesWhenTheOriginalRowPublishesTheSavedStamp) {
    checkOwnSaveFullPixels(OwnSavePublication::OriginalRowCatchup);
}

TEST_F(TestDecode, ownSaveReceiptRejectsDifferentBytesWithTheSavedStamp) {
    checkOwnSaveFullPixels(OwnSavePublication::DifferentBytes);
}

TEST_F(TestDecode, saveAsAndFailedSavesCannotAuthorizeANewSourceRow) {
    for(const auto expected : {DirectoryModel::SaveResult::Saved, DirectoryModel::SaveResult::Failed,
                               DirectoryModel::SaveResult::SourceChanged}) {
        SCOPED_TRACE(static_cast<int>(expected));
        resetFixture();
        const bool sourceChanged = expected == DirectoryModel::SaveResult::SourceChanged;
        const QString path = m_fixtureDir + "/non-replacing-save.png";
        const QString destination =
            sourceChanged ? path
                          : m_fixtureDir +
                                (expected == DirectoryModel::SaveResult::Failed ? "/output.no-encoder" : "/output.png");
        ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
        const QFileInfo original(path);
        const auto originalMs = original.lastModified().toMSecsSinceEpoch();
        const auto originalSize = static_cast<quint64>(original.size());
        EngineBridge bridge;
        WorkerPool pool(1);
        DirectoryModel model(pool, bridge);
        ASSERT_TRUE(model.setDirectory(m_fixtureDir));
        ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
        QSignalBlocker notifications(&bridge);
        EngineBridge::Snapshot snapshot;
        ASSERT_TRUE(bridge.readSnapshot(snapshot));
        const int index = model.listing().indexOfFile(path);
        const auto originalId = model.listing().fileEntryAt(index).id;
        ASSERT_TRUE(model.editImage(path, [](std::shared_ptr<const QImage> source) {
            QImage edited = *source;
            edited.fill(Qt::blue);
            return std::make_unique<const QImage>(std::move(edited));
        }));
        ASSERT_TRY_TRUE_TIMEOUT(!model.editBusy(), 10000);
        ASSERT_TRUE(model.hasEdit(path));
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        QObject receiver;
        std::optional<DirectoryModel::SaveResult> saved;
        std::optional<DirectoryModel::PixelResult> pixels;
        const auto uiDecodes = UiDecodePermit::unpermittedDecodes();
        model.saveFile(path, destination, [&](DirectoryModel::SaveResult result) {
            saved = result;
        });
        ASSERT_TRUE(model.savePending(path));
        model.requestFullPixels(path, &receiver, [&](DirectoryModel::PixelResult result) {
            EXPECT_TRUE(model.pixelsBusy());
            ASSERT_TRUE(saved.has_value());
            pixels = std::move(result);
        });
        ASSERT_TRUE(replaceFileSnapshot(snapshot, path, originalMs, originalSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        ASSERT_NE(model.listing().fileEntryAt(index).id, originalId);
        if(sourceChanged) {
            ASSERT_EQ(writeTestFile(path, QByteArrayLiteral("external replacement")), path);
        }
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, expected);
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled);
        EXPECT_FALSE(pixels->pixels);
        EXPECT_EQ(pixels->path, path);
        EXPECT_FALSE(model.pixelsBusy());
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    }
}

TEST_F(TestDecode, aSameStampNewRowWithoutOwnSaveCancelsFullPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/unowned-row-replacement.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
    const QFileInfo captured(path);
    const qint64 capturedMs = captured.lastModified().toMSecsSinceEpoch();
    const quint64 capturedSize = static_cast<quint64>(captured.size());
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    const int index = model.listing().indexOfFile(path);
    const quint64 originalId = model.listing().fileEntryAt(index).id;
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QObject receiver;
    std::optional<DirectoryModel::PixelResult> pixels;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.requestFullPixels(path, &receiver, [&](DirectoryModel::PixelResult result) {
        EXPECT_TRUE(model.pixelsBusy());
        pixels = std::move(result);
    });
    ASSERT_TRUE(replaceFileSnapshot(snapshot, path, capturedMs, capturedSize));
    DirectoryManagerTestPeer::publish(model.listing(), snapshot);
    EXPECT_NE(model.listing().fileEntryAt(index).id, originalId);
    EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, capturedMs);
    EXPECT_EQ(model.listing().fileEntryAt(index).size, capturedSize);
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
    EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled);
    EXPECT_FALSE(pixels->pixels);
    EXPECT_EQ(pixels->path, path);
    EXPECT_FALSE(model.pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestDecode, aFullPixelsRequestCancelsWhenTheDirectoryEpochChanges) {
    resetFixture();
    const QString path = m_fixtureDir + "/epoch-pixels.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    std::optional<DirectoryModel::PixelResult> result;
    model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
        result = std::move(value);
    });
    ASSERT_TRUE(model.setDirectory(m_fixtureDir + "/subdir"));
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.pixelsBusy());
}

TEST_F(TestDecode, aFullPixelsRequestCancelsAfterItsRowIsRenamed) {
    resetFixture();
    const QString path = m_fixtureDir + "/row-pixels.png";
    const QString renamed = m_fixtureDir + "/renamed-pixels.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    std::optional<DirectoryModel::PixelResult> result;
    model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
        result = std::move(value);
    });
    FileOpResult renamedResult;
    model.renameEntry(path, "renamed-pixels.png", false, renamedResult);
    ASSERT_EQ(renamedResult, FileOpResult::SUCCESS);
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(renamed) && !model.listing().containsFile(path), 10000);

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path) << "the request followed the rename instead of its original path";
    EXPECT_FALSE(model.pixelsBusy());
}

TEST_F(TestDecode, aContentRevisionChangeInvalidatesPixelsEvenWhenDiskStampReturns) {
    resetFixture();
    const QString path = m_fixtureDir + "/revision-pixels.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));
    QFileInfo initial(path);
    const QDateTime originalModified = initial.lastModified();
    const qint64 originalSize = initial.size();
    const QByteArray originalBytes = readTestFile(path);

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    const quint64 originalRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    std::optional<DirectoryModel::PixelResult> result;
    model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
        result = std::move(value);
    });

    QImage changed(30, 20, QImage::Format_RGB32);
    changed.fill(Qt::green);
    ASSERT_TRUE(changed.save(path, "PNG"));
    QFile changedFile(path);
    ASSERT_TRUE(changedFile.open(QIODevice::ReadWrite));
    ASSERT_TRUE(changedFile.setFileTime(originalModified.addSecs(30), QFileDevice::FileModificationTime));
    changedFile.close();
    ASSERT_TRY_TRUE_TIMEOUT(
        model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision != originalRevision, 10000);
    const quint64 changedRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;

    ASSERT_EQ(writeTestFile(path, originalBytes), path);
    QFile restored(path);
    ASSERT_TRUE(restored.open(QIODevice::ReadWrite));
    ASSERT_TRUE(restored.setFileTime(originalModified, QFileDevice::FileModificationTime));
    restored.close();
    ASSERT_TRY_TRUE_TIMEOUT(
        model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision != changedRevision, 10000);
    QFileInfo finalInfo(path);
    ASSERT_EQ(finalInfo.size(), originalSize);
    ASSERT_TRUE(finalInfo.lastModified() == originalModified);

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.pixelsBusy());
}

TEST_F(TestDecode, aDeadFullPixelsReceiverGetsNoCallbackAndDoesNotKeepTheModelBusy) {
    resetFixture();
    const QString path = m_fixtureDir + "/dead-receiver.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    auto receiver = std::make_unique<QObject>();
    bool called = false;
    model.requestFullPixels(path, receiver.get(), [&called](DirectoryModel::PixelResult) {
        called = true;
    });
    EXPECT_TRUE(model.pixelsBusy());
    receiver.reset();

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy()) << "the queued report has not retired yet";
    ASSERT_TRY_TRUE_TIMEOUT(!model.pixelsBusy(), 10000);
    EXPECT_FALSE(called);
}

TEST_F(TestDecode, aLateMirrorCatchupToTheCapturedStampDoesNotCancelDecodeFailure) {
    resetFixture();
    const QString path = m_fixtureDir + "/late-mirror.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));

    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    const int index = model.listing().indexOfFile(path);
    const quint64 originalRevision = model.listing().fileEntryAt(index).contentRevision;
    EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, QFileInfo(path).lastModified().toMSecsSinceEpoch());
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    // Let the engine observe two writes while its UI mirror remains old. The
    // next publication must jump revisions; this is not a timing-dependent batch.
    QSignalBlocker notifications(&bridge);
    const auto firstTime = QDateTime::currentDateTime().addSecs(30);
    ASSERT_TRUE(writeStampedFile(path, QByteArrayLiteral("first broken image"), firstTime));
    const qint64 firstMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto entry = engineEntryFor(bridge, path);
                                return entry && entry->contentRevision > originalRevision && entry->mtimeMs == firstMs;
                            })(),
                            10000);
    const auto intermediateEntry = engineEntryFor(bridge, path);
    ASSERT_TRUE(intermediateEntry.has_value());
    const quint64 intermediateRevision = intermediateEntry->contentRevision;
    ASSERT_TRUE(writeStampedFile(path, QByteArrayLiteral("final broken image bytes"), firstTime.addSecs(30)));
    const qint64 finalMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto entry = engineEntryFor(bridge, path);
                                return entry && entry->contentRevision > intermediateRevision &&
                                       entry->mtimeMs == finalMs;
                            })(),
                            10000);
    const auto finalEntry = engineEntryFor(bridge, path);
    ASSERT_TRUE(finalEntry.has_value());
    const quint64 finalRevision = finalEntry->contentRevision;

    QObject receiver;
    std::optional<DirectoryModel::PixelResult> result;
    model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
        result = std::move(value);
    });
    ASSERT_EQ(model.listing().fileEntryAt(index).contentRevision, originalRevision);
    notifications.unblock();
    ASSERT_TRUE(QMetaObject::invokeMethod(&bridge, "listingChanged", Qt::DirectConnection));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileEntryAt(index).contentRevision, finalRevision, 10000);
    EXPECT_GE(finalRevision - originalRevision, 2);
    EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, finalMs) << "the mirror lost the exact engine timestamp";

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Failed)
        << "a row catching up to the request's captured disk stamp is not a later rewrite";
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.pixelsBusy());
}

TEST_F(TestDecode, aLateIntermediateMirrorNoticeDoesNotCancelCapturedFullPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/intermediate-mirror.png";
    for(const bool catchupBeforeDelivery : {false, true}) {
        SCOPED_TRACE(catchupBeforeDelivery);
        ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));
        EngineBridge bridge;
        WorkerPool pool(1);
        DirectoryModel model(pool, bridge);
        ASSERT_TRUE(model.setDirectory(m_fixtureDir));
        ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
        QSignalBlocker notifications(&bridge);
        EngineBridge::Snapshot intermediate;
        ASSERT_TRUE(bridge.readSnapshot(intermediate));
        const int index = model.listing().indexOfFile(path);
        const quint64 entryId = model.listing().fileEntryAt(index).id;
        const quint64 initialRevision = model.listing().fileEntryAt(index).contentRevision;
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

        // The write is complete before the command. Replay the older truncate
        // notice afterwards, with no dependence on when the real watcher runs.
        ASSERT_TRUE(writeBigImage(path, "png", QSize(48, 24)));
        ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(30)));
        const QFileInfo captured(path);
        const qint64 capturedMs = captured.lastModified().toMSecsSinceEpoch();
        QObject receiver;
        std::optional<DirectoryModel::PixelResult> result;
        model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
            result = std::move(value);
        });
        ASSERT_TRUE(advanceFileSnapshot(intermediate, path, capturedMs - 1000, 0));
        DirectoryManagerTestPeer::publish(model.listing(), intermediate);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, entryId);
        EXPECT_GT(model.listing().fileEntryAt(index).contentRevision, initialRevision);
        EXPECT_EQ(model.listing().fileEntryAt(index).size, 0u);
        EXPECT_EQ(QFileInfo(path).size(), captured.size());
        EXPECT_TRUE(model.pixelsBusy());
        EXPECT_FALSE(result.has_value());

        auto finalSnapshot = intermediate;
        ASSERT_TRUE(advanceFileSnapshot(finalSnapshot, path, capturedMs, static_cast<quint64>(captured.size())));
        if(catchupBeforeDelivery)
            DirectoryManagerTestPeer::publish(model.listing(), finalSnapshot);
        hold.release();
        pool.waitForOwner(PoolOwner::FullPixels);
        EXPECT_TRUE(model.pixelsBusy());
        ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
        EXPECT_EQ(result->state, FullPixelsJob::State::Ready);
        ASSERT_TRUE(result->pixels);
        EXPECT_EQ(result->pixels->size(), QSize(48, 24));
        EXPECT_EQ(result->path, path);
        EXPECT_FALSE(model.pixelsBusy());
        if(!catchupBeforeDelivery)
            DirectoryManagerTestPeer::publish(model.listing(), finalSnapshot);
    }
}

TEST_F(TestDecode, aDiskChangeDuringMirrorCatchupPermanentlyCancelsFullPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/disk-change-during-catchup.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot intermediate;
    ASSERT_TRUE(bridge.readSnapshot(intermediate));
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    const QByteArray capturedBytes("captured broken image");
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, QDateTime::currentDateTime().addSecs(30)));
    const QFileInfo captured(path);
    const qint64 capturedMs = captured.lastModified().toMSecsSinceEpoch();
    QObject receiver;
    std::optional<DirectoryModel::PixelResult> result;
    model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
        result = std::move(value);
    });

    // Even before the mirror catches up, an observed change to the captured
    // disk is terminal. Restoring its bytes and stamp cannot revive the flight.
    ASSERT_TRUE(
        writeStampedFile(path, QByteArrayLiteral("different later bytes"), captured.lastModified().addSecs(30)));
    ASSERT_TRUE(advanceFileSnapshot(intermediate, path, capturedMs - 1000, 0));
    DirectoryManagerTestPeer::publish(model.listing(), intermediate);
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, captured.lastModified()));
    auto finalSnapshot = intermediate;
    ASSERT_TRUE(advanceFileSnapshot(finalSnapshot, path, capturedMs, static_cast<quint64>(captured.size())));
    DirectoryManagerTestPeer::publish(model.listing(), std::move(finalSnapshot));
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_FALSE(result->pixels);
    EXPECT_FALSE(model.pixelsBusy());
}

TEST_F(TestDecode, aLaterContentChangeCannotReuseTheMirrorCatchupEvenAfterRestoringItsStamp) {
    resetFixture();
    const QString path = m_fixtureDir + "/catchup-then-rewrite.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    const quint64 originalRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QSignalBlocker notifications(&bridge);
    const QByteArray capturedBytes("captured broken image");
    const auto capturedTime = QDateTime::currentDateTime().addSecs(30);
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, capturedTime));
    const qint64 capturedMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto entry = engineEntryFor(bridge, path);
                                return entry && entry->contentRevision > originalRevision &&
                                       entry->mtimeMs == capturedMs;
                            })(),
                            10000);
    const auto capturedEntry = engineEntryFor(bridge, path);
    ASSERT_TRUE(capturedEntry.has_value());

    QObject receiver;
    std::optional<DirectoryModel::PixelResult> result;
    model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
        result = std::move(value);
    });
    notifications.unblock();
    ASSERT_TRUE(QMetaObject::invokeMethod(&bridge, "listingChanged", Qt::DirectConnection));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision,
                          capturedEntry->contentRevision, 10000);

    // A real later change is observed after catch-up. Restoring the request's
    // bytes, size and timestamp must not make that old snapshot valid again.
    ASSERT_TRUE(
        writeStampedFile(path, QByteArrayLiteral("later, different broken image bytes"), capturedTime.addSecs(30)));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision !=
                                capturedEntry->contentRevision,
                            10000);
    const quint64 changedRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, QDateTime::fromMSecsSinceEpoch(capturedMs)));
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto &entry = model.listing().fileEntryAt(model.listing().indexOfFile(path));
                                return entry.contentRevision != changedRevision && entry.mtimeMs == capturedMs &&
                                       entry.size == static_cast<quint64>(capturedBytes.size());
                            })(),
                            10000);
    EXPECT_EQ(QFileInfo(path).lastModified().toMSecsSinceEpoch(), capturedMs);
    EXPECT_EQ(QFileInfo(path).size(), capturedBytes.size());
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_FALSE(model.pixelsBusy());
}

TEST_F(TestDecode, discardingADraftBeforeQueuedPixelsDeliveryCancelsTheSnapshot) {
    resetFixture();
    const QString path = m_fixtureDir + "/discard-draft.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));

    WorkerPool pool(1);
    DirectoryModel model(pool, EngineBridge::instance());
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    ASSERT_TRUE(model.editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    ASSERT_TRY_TRUE_TIMEOUT(model.hasEdit(path), 10000);

    QObject receiver;
    std::optional<DirectoryModel::PixelResult> result;
    model.requestFullPixels(path, &receiver, [&result](DirectoryModel::PixelResult value) {
        result = std::move(value);
    });
    EXPECT_TRUE(model.pixelsBusy());
    model.discardEdit(path);
    EXPECT_FALSE(model.hasEdit(path));
    EXPECT_TRUE(model.pixelsBusy()) << "the request remains in flight until its queued result is delivered";

    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.pixelsBusy());
}
