#include "components/loadpolicycapture.h"
#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "pool_hold.h"

#include <atomic>
#include "components/workerpool/workerpool.h"
#include "components/loader/loader.h"
#include "components/thumbnailer/thumbnailerrunnable.h"
#include "utils/imagefactory.h"
#include <QByteArrayView>
#include <QColor>
#include <QSignalSpy>
#include <QSignalBlocker>
#include <QScopeGuard>
#include <QDateTime>
#include <QFile>
#include <QThread>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTimer>
#include <QVector>
#include <thread>
#if defined(Q_OS_UNIX)
#include <sys/resource.h>
#endif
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
//
// The full-pixels requests a save or an edit arms — the receipt protocol, the
// mirror catch-up and the retirements — are pixel_handoff_tests.cpp, whose
// fixture owns the snapshot-replay helpers its replay tests share.
class TestDecode : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestDecode() : EngineStackFixture("decode") {
    }
    EngineBridge m_bridge;
};

TEST(LoadPolicyBoundaryTests, captureRejectsWorkerThread) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#if defined(Q_OS_UNIX)
    const rlimit noCoreDump{0, 0};
    ASSERT_EQ(setrlimit(RLIMIT_CORE, &noCoreDump), 0);
#endif
    ASSERT_DEATH(([] {
                     std::thread worker([] {
                         (void)captureLoadPolicy();
                     });
                     worker.join();
                 }()),
                 "captureLoadPolicy\\(\\) must run on the GUI thread");
}

TEST_F(TestDecode, concurrentDecodesUseCapturedDisplayPolicyAndKeepTheStartupAllocationLimit) {
    resetFixture();
    const QString path = m_fixtureDir + "/carried-display.jpg";
    ASSERT_TRUE(writeBigImage(path, "jpg", QSize(1024, 768)));
    const int startupLimit = QImageReader::allocationLimit();
    const int configuredLimit = settings->memoryAllocationLimit();
    settings->setMemoryAllocationLimit(configuredLimit == 512 ? 1024 : 512);
    const auto restoreSetting = qScopeGuard([&] {
        settings->setMemoryAllocationLimit(configuredLimit);
    });

    struct Result {
        QSize decodedSize;
        std::shared_ptr<Thumbnail> thumbnail;
    };
    class DecodeJob : public PoolJob {
      public:
        DecodeJob(QString path, LoadPolicy policy, Result &result)
            : m_path(std::move(path)), m_policy(std::move(policy)), m_result(result) {
        }
        void run() override {
            if(auto image = ImageFactory::createImage(m_path, true, m_policy))
                m_result.decodedSize = (*image)->size();
            m_result.thumbnail = ThumbnailerRunnable::generate(nullptr, m_path, 64, false, true, m_policy);
        }

      private:
        QString m_path;
        LoadPolicy m_policy;
        Result &m_result;
    };

    LoadPolicy first = loadPolicy();
    first.scaledDecodeSize = QSize(128, 96);
    first.devicePixelRatio = 2.0;
    LoadPolicy second = first;
    second.scaledDecodeSize = QSize(256, 192);
    second.devicePixelRatio = 1.25;
    Result firstResult, secondResult;
    WorkerPool pool(2);
    pool.submit(PoolOwner::Loader, 0, std::make_unique<DecodeJob>(path, first, firstResult));
    pool.submit(PoolOwner::Loader, 0, std::make_unique<DecodeJob>(path, second, secondResult));
    pool.waitForOwner(PoolOwner::Loader);

    EXPECT_EQ(firstResult.decodedSize, first.scaledDecodeSize);
    EXPECT_EQ(secondResult.decodedSize, second.scaledDecodeSize);
    ASSERT_TRUE(firstResult.thumbnail && firstResult.thumbnail->image());
    ASSERT_TRUE(secondResult.thumbnail && secondResult.thumbnail->image());
    EXPECT_EQ(firstResult.thumbnail->image()->devicePixelRatio(), first.devicePixelRatio);
    EXPECT_EQ(secondResult.thumbnail->image()->devicePixelRatio(), second.devicePixelRatio);
    EXPECT_EQ(QImageReader::allocationLimit(), startupLimit);
}

TEST_F(TestDecode, jpegTwoTierDecodesScaledThenUpgradesToFull) {
    resetFixture();
    const QSize screen = offscreenScreenPixels();
    const QSize orig = screen * 2;
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.jpg", "jpg", orig));

    WorkerPool pool(2);
    DirectoryModel model(pool, m_bridge);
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
    DirectoryModel model(pool, m_bridge);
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

TEST_F(TestDecode, pngDecodeKeepsTextMetadata) {
    resetFixture();
    UiDecodePermit permit("test: png text metadata");
    const QString path = m_fixtureDir + "/text-metadata.png";
    QImage source(2, 2, QImage::Format_RGB32);
    source.fill(Qt::red);
    source.setText("Author", "Impulse");
    ASSERT_TRUE(source.save(path, "PNG"));
    const QByteArray encoded = [&] {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }();
    ASSERT_TRUE(encoded.contains("tEXt"));
    auto image = ImageFactory::createImage(path, false, loadPolicy());
    ASSERT_TRUE(image.has_value());
    ASSERT_TRUE(image && *image);
    const auto pixels = (*image)->getImage();
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels->size(), source.size());
    EXPECT_EQ(pixels->text("Author"), QString("Impulse"));
}

TEST_F(TestDecode, pngDecodePreservesQtFormatsAndSixteenBitPrecision) {
    resetFixture();
    UiDecodePermit permit("test: png output format parity");
    const auto load = [&](const QString &name, const QImage &source) -> std::shared_ptr<const QImage> {
        const QString path = m_fixtureDir + "/" + name;
        EXPECT_TRUE(source.save(path, "PNG"));
        auto image = ImageFactory::createImage(path, false, loadPolicy());
        EXPECT_TRUE(image.has_value()) << qPrintable(name);
        return image && *image ? (*image)->getImage() : nullptr;
    };

    QImage rgb(3, 2, QImage::Format_RGB32);
    rgb.setPixel(0, 0, qRgb(1, 2, 3));
    rgb.setPixel(1, 0, qRgb(4, 5, 6));
    rgb.setPixel(2, 1, qRgb(250, 240, 230));
    const auto loadedRgb = load("format-rgb.png", rgb);
    ASSERT_TRUE(loadedRgb);
    EXPECT_EQ(loadedRgb->format(), QImage::Format_RGB32);
    for(int y = 0; y < rgb.height(); ++y)
        for(int x = 0; x < rgb.width(); ++x)
            EXPECT_EQ(loadedRgb->pixel(x, y), rgb.pixel(x, y));

    QImage argb(2, 2, QImage::Format_ARGB32);
    argb.setPixelColor(0, 0, QColor(10, 20, 30, 128));
    argb.setPixelColor(1, 0, QColor(200, 100, 50, 255));
    argb.setPixelColor(0, 1, QColor(1, 2, 3, 0));
    argb.setPixelColor(1, 1, QColor(4, 5, 6, 77));
    const auto loadedArgb = load("format-argb.png", argb);
    ASSERT_TRUE(loadedArgb);
    EXPECT_EQ(loadedArgb->format(), QImage::Format_ARGB32) << "RGBA PNGs decode to straight ARGB32";
    for(int y = 0; y < argb.height(); ++y)
        for(int x = 0; x < argb.width(); ++x)
            EXPECT_EQ(loadedArgb->pixelColor(x, y), argb.pixelColor(x, y));

    QImage gray(3, 2, QImage::Format_Grayscale8);
    for(int y = 0; y < gray.height(); ++y)
        for(int x = 0; x < gray.width(); ++x)
            gray.scanLine(y)[x] = uchar(y * 80 + x * 50);
    const auto loadedGray = load("format-gray8.png", gray);
    ASSERT_TRUE(loadedGray);
    EXPECT_EQ(loadedGray->format(), QImage::Format_Grayscale8);
    for(int y = 0; y < gray.height(); ++y)
        EXPECT_EQ(QByteArrayView(loadedGray->constScanLine(y), gray.width()),
                  QByteArrayView(gray.constScanLine(y), gray.width()));

    QImage gray16(2, 2, QImage::Format_Grayscale16);
    for(int y = 0; y < gray16.height(); ++y) {
        auto *line = reinterpret_cast<quint16 *>(gray16.scanLine(y));
        for(int x = 0; x < gray16.width(); ++x)
            line[x] = quint16(300 + y * 17 + x * 1000);
    }
    const auto loadedGray16 = load("format-gray16.png", gray16);
    ASSERT_TRUE(loadedGray16);
    EXPECT_EQ(loadedGray16->format(), QImage::Format_Grayscale16) << "16-bit PNGs must keep Qt precision";
    for(int y = 0; y < gray16.height(); ++y)
        EXPECT_EQ(QByteArrayView(loadedGray16->constScanLine(y), gray16.width() * 2),
                  QByteArrayView(gray16.constScanLine(y), gray16.width() * 2));

    QImage palette(5, 2, QImage::Format_Indexed8);
    QVector<QRgb> colors;
    colors << qRgb(255, 0, 0) << qRgb(0, 255, 0) << qRgba(0, 0, 255, 128);
    palette.setColorTable(colors);
    for(int y = 0; y < palette.height(); ++y)
        for(int x = 0; x < palette.width(); ++x)
            palette.setPixel(x, y, uchar((x + y) % 3));
    const auto loadedPalette = load("format-palette.png", palette);
    ASSERT_TRUE(loadedPalette);
    EXPECT_EQ(loadedPalette->format(), QImage::Format_Indexed8) << "odd-width palette rows keep their stride";
    for(int y = 0; y < palette.height(); ++y)
        for(int x = 0; x < palette.width(); ++x)
            EXPECT_EQ(loadedPalette->pixelIndex(x, y), palette.pixelIndex(x, y));
    ASSERT_EQ(loadedPalette->colorTable().size(), colors.size());
    for(int i = 0; i < colors.size(); ++i)
        EXPECT_EQ(loadedPalette->colorTable().at(i), colors.at(i));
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
        EXPECT_TRUE(ImageFactory::createImage(path, false, captureLoadPolicy()).has_value());
    }
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start) << "a permitted decode was counted";
    EXPECT_FALSE(UiDecodePermit::held()) << "the permit outlived its scope";

    WorkerPool pool(2);
    Loader loader(pool);
    QSignalSpy finished(&loader, &Loader::loadFinished);
    loader.loadAsyncFull(path, captureLoadPolicy());
    ASSERT_TRY_EQ_TIMEOUT(finished.count(), 1, 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), start) << "a pool decode was counted";

    // last: under QT_FATAL_WARNINGS=1 this leg is the abort, by design
    if(qEnvironmentVariableIsSet("QT_FATAL_WARNINGS"))
        GTEST_SKIP() << "the unpermitted leg warns, and fatal warnings abort on it by design";
    EXPECT_TRUE(ImageFactory::createImage(path, false, captureLoadPolicy()).has_value());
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
    DirectoryModel model(pool, m_bridge);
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
    DirectoryModel model(pool, m_bridge);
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
    DirectoryModel model(pool, m_bridge);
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
    const auto policy = captureLoadPolicy();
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
    loader.reloadAsync(path, false, captureLoadPolicy());
    pool.waitForOwner(PoolOwner::Loader);
    loader.invalidate();
    loader.loadAsync(path, captureLoadPolicy());
    pool.waitForOwner(PoolOwner::Loader);
    ASSERT_TRY_EQ_TIMEOUT(finished.count(), 1, 10000);
    EXPECT_EQ(finished.at(0).at(1).toString(), path);
}

// Apply the engine publication before processing the decode's posted result.
// Even a replacement row with the same path and stamp retires the old job;
// path equality alone must not repopulate a removed or replaced cache entry.
TEST_F(TestDecode, aDisplacedSourceRowRejectsPostedPixelsBeforePublication) {
    for(bool replaced : {false, true}) {
        SCOPED_TRACE(replaced);
        resetFixture();
        const QString path = m_fixtureDir + "/displaced.png";
        ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 8)));
        WorkerPool pool(1);
        DirectoryModel model(pool, m_bridge);
        ASSERT_TRUE(model.setDirectory(m_fixtureDir));
        ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
        QSignalBlocker notifications(&m_bridge);
        EngineBridge::Snapshot snapshot;
        ASSERT_TRUE(m_bridge.readSnapshot(snapshot));
        QSignalSpy ready(&model, &DirectoryModel::imageReady);
        QSignalSpy failed(&model, &DirectoryModel::loadFailed);
        model.loadFocused(path, true, false);
        pool.waitForOwner(PoolOwner::Loader);
        ASSERT_EQ(ready.count(), 0);
        ASSERT_TRUE(model.loaderBusy());
        auto row = std::find_if(snapshot.files.begin(), snapshot.files.end(), [&path](const auto &entry) {
            return entry.path == path;
        });
        ASSERT_NE(row, snapshot.files.end());
        const auto oldId = row->id;
        if(replaced) {
            quint64 nextId = 1;
            for(const auto &entry : snapshot.files)
                nextId = std::max(nextId, entry.id + 1);
            for(const auto &entry : snapshot.dirs)
                nextId = std::max(nextId, entry.id + 1);
            row->id = nextId;
        } else {
            snapshot.files.erase(row);
        }
        ++snapshot.revision;
        DirectoryManagerTestPeer::publish(model.listing(), std::move(snapshot));
        EXPECT_NE(model.listing().fileEntryAt(model.listing().indexOfFile(path)).id, oldId);
        ASSERT_TRY_TRUE_TIMEOUT(!model.loaderBusy(), 10000);
        EXPECT_EQ(ready.count(), 0);
        EXPECT_EQ(failed.count(), 0);
        EXPECT_FALSE(model.cachedImage(path));
    }
}

TEST_F(TestDecode, anObservedContentRevisionRetiresPostedPixelsEvenWhenTheTimestampIsUnchanged) {
    resetFixture();
    const QString path = m_fixtureDir + "/same-stamp.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 8)));
    const QDateTime modified = QFileInfo(path).lastModified();
    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&m_bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(m_bridge.readSnapshot(snapshot));
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    model.loadFocused(path, true, false);
    pool.waitForOwner(PoolOwner::Loader);
    ASSERT_EQ(ready.count(), 0);
    ASSERT_TRUE(writeBigImage(path, "png", QSize(20, 10)));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    ASSERT_TRUE(file.setFileTime(modified, QFileDevice::FileModificationTime));
    file.close();
    ASSERT_EQ(QFileInfo(path).lastModified(), modified);
    auto row = std::find_if(snapshot.files.begin(), snapshot.files.end(), [&path](const auto &entry) {
        return entry.path == path;
    });
    ASSERT_NE(row, snapshot.files.end());
    ++row->contentRevision;
    row->size = static_cast<quint64>(QFileInfo(path).size());
    ++snapshot.revision;
    DirectoryManagerTestPeer::publish(model.listing(), std::move(snapshot));
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() == 1 && !model.loaderBusy(), 10000);
    ASSERT_EQ(ready.count(), 1);
    EXPECT_EQ(spyImage(ready, 0)->size(), QSize(20, 10));
    ASSERT_TRUE(model.cachedImage(path));
    EXPECT_EQ(model.cachedImage(path)->size(), QSize(20, 10));
}

TEST_F(TestDecode, cachedFullImageReflipsWithoutRedecoding) {
    resetFixture();
    const QSize screen = offscreenScreenPixels();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.jpg", "jpg", screen * 2));

    WorkerPool pool(2);
    DirectoryModel model(pool, m_bridge);
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 4, 10000);

    model.load(m_fixtureDir + "/big.jpg", true);
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 1, 10000);
    // the barrier, not the delivery: run() emits its result before it returns
    // and the pool retires the running record after, so a query in between
    // still reads the tier-1 as running and the upgrade would be refused
    // (one gate red under load; never reproduced in isolation — the window
    // is microseconds, and the dwell that calls this in production is 400ms
    // behind the frame)
    waitLoaderIdle(model);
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

// A revisit through the production navigation path — loadFocused, not the
// model.load() leg pinned above — must hold the cached full image too. The
// flip window's drain still runs, but a fresh tier-1 decode for a target
// whose full pixels are cached lands later and REPLACES those pixels with
// scaled ones (publishImage swaps the cache wholesale), forcing a full
// re-decode and a visible quality flip on every cache revisit. The fixture
// is genuinely scaled (twice the screen) so the replacement would really be
// smaller, not merely re-flagged.
TEST_F(TestDecode, aCacheRevisitThroughLoadFocusedKeepsTheFullPixelsAndSubmitsNothing) {
    resetFixture();
    const QString path = m_fixtureDir + "/big.jpg";
    ASSERT_TRUE(writeBigImage(path, "jpg", offscreenScreenPixels() * 2));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    EXPECT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileCount(), 4, 10000);

    // the revisit's starting point: full pixels cached, m_scaledCache empty
    model.load(path, false); // full quality, decoded on the pool
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() >= 1, 10000);
    waitLoaderIdle(model);
    ASSERT_FALSE(model.scaledCacheHolds(path));
    ready.clear();

    model.loadFocused(path, true, false);
    EXPECT_EQ(ready.count(), 1) << "the cached pixels, synchronously";
    EXPECT_EQ(ready.at(0).at(2).toBool(), false);
    waitLoaderIdle(model);
    // nothing was submitted behind the cache answer: still one delivery, and
    // the cache still holds the full image
    EXPECT_EQ(ready.count(), 1);
    EXPECT_FALSE(model.scaledCacheHolds(path)) << "a scaled decode replaced the cached full image";
    ASSERT_TRUE(model.cachedImage(path));
    EXPECT_EQ(model.cachedImage(path)->getImage()->size(), offscreenScreenPixels() * 2);
}

TEST_F(TestDecode, upgradeToFullRefusesWhatWasNeverScaled) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.png", "png", offscreenScreenPixels() * 2));

    WorkerPool pool(2);
    DirectoryModel model(pool, m_bridge);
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

    DirectoryModel model(pool, m_bridge);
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
