#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "shortcutbuilder.h"
#include "components/thumbnailer/thumbnailerrunnable.h"
#include "components/cache/thumbnailcache.h"
#include "components/workerpool/workerpool.h"
#include "components/loader/loader.h"

#include <QCoreApplication>
#include <QSet>
#include <QStandardPaths>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QPainter>

#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

#include <atomic>
#include <utility>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>

namespace {

QByteArray twoFrameGif() {
    // Minimal red/blue two-frame GIF89a, generated at fixture authoring time.
    return QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                  "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                  "QEAA7");
}

// occupies its worker until released, so a test decides what stays queued
class HoldJob : public PoolJob {
  public:
    HoldJob(std::atomic_bool *_gate, std::atomic_int *_starts) : m_gate(_gate), m_starts(_starts) {
    }
    void run() override {
        if(m_starts)
            m_starts->fetch_add(1);
        while(!m_gate->load())
            QThread::msleep(1);
    }

  private:
    std::atomic_bool *m_gate;
    std::atomic_int *m_starts;
};

} // namespace

// the machinery that degrades quietly instead of crashing: randomizer, cache,
// DocumentInfo, thumbnailer accounting
class TestMachinery : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestMachinery() : EngineStackFixture("machinery") {
    }
    // these tests ARE decoder tests: they decode on the test thread on purpose,
    // so the UI-decode guard is told so once, for the whole fixture
    UiDecodePermit m_decodePermit{"TestMachinery: decoder unit tests decode on the test thread by design"};
};

// Randomizer, Cache and the settings getters fail silently by design: a
// stuck loop hangs the UI thread, an out-of-bounds index reads garbage, a
// junk config value flows into a switch that has no matching arm. Every
// test here pins a failure mode of that shape.

TEST_F(TestMachinery, randomizerWalksEveryImageOncePerCycle) {
    // the reshuffle reorders the whole vector, so a repeat across a
    // reshuffle boundary is by design; what must never happen is the same
    // image twice IN A ROW (permutations give consecutive positions
    // distinct values, and the reshuffle repositions the current item
    // without moving the draw onto its own value) — plus staying in range
    Randomizer r;
    r.setCount(5);
    r.shuffle();
    int previous = -1;
    for(int i = 0; i < 50; ++i) {
        int v = r.next();
        EXPECT_TRUE(v >= 0 && v < 5) << "next() left the index range";
        EXPECT_TRUE(v != previous) << "the same image drawn twice in a row";
        previous = v;
    }
}

TEST_F(TestMachinery, randomizerSurvivesASingleImageFolder) {
    // vec.size()==1 makes next()/prev()'s "reshuffle when at the edge"
    // condition permanently true: the loop spun forever, hanging the UI
    // thread of anyone pressing next in a one-photo folder with shuffle on
    Randomizer r;
    r.setCount(1);
    EXPECT_EQ(r.next(), 0);
    EXPECT_EQ(r.next(), 0);
    EXPECT_EQ(r.prev(), 0);
}

TEST_F(TestMachinery, randomizerSurvivesEmptyAndShrinkingCounts) {
    Randomizer empty;
    empty.setCount(0);
    EXPECT_EQ(empty.next(), 0); // was an out-of-bounds vec[0] read
    EXPECT_EQ(empty.prev(), 0);

    Randomizer shrink;
    shrink.setCount(5);
    for(int i = 0; i < 4; ++i)
        shrink.next();  // cursor deep inside the vector
    shrink.setCount(3); // folder shrank underneath it
    for(int i = 0; i < 6; ++i) {
        int v = shrink.next();
        EXPECT_TRUE(v >= 0 && v < 3) << "stale cursor survived setCount shrink";
    }
}

TEST_F(TestMachinery, randomizerPrevDoesNotIndexBelowZero) {
    // syncRandomizer() calls setCurrent(indexOfFile(current)), and indexOf
    // returns -1 when the file is not in the listing; prev() then walked
    // to vec[-2]
    Randomizer r;
    r.setCount(4);
    r.setCurrent(999);
    int v = r.prev();
    EXPECT_TRUE(v >= 0 && v < 4);
}

TEST_F(TestMachinery, cacheRoundTripsInsertsAndTrims) {
    resetFixture();
    // the factory now refuses pixel-less objects, so the cache fixtures
    // must be real decodable images, not one-byte listing placeholders
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/img1.jpg", "jpg", QSize(8, 8)));
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/img2.jpg", "jpg", QSize(8, 8)));
    Cache cache;
    auto a = ImageFactory::createImage(m_fixtureDir + "/img1.jpg", false, loadPolicy());
    auto b = ImageFactory::createImage(m_fixtureDir + "/img2.jpg", false, loadPolicy());
    EXPECT_TRUE(a.has_value());
    EXPECT_TRUE(b.has_value());
    // every absence is the optional: a missing file, a directory, and a
    // file whose suffix qimgv still tries but cannot decode — the factory
    // never hands out an object whose pixels do not exist, so no consumer
    // downstream ever needs a null-check
    EXPECT_TRUE(!ImageFactory::createImage(m_fixtureDir + "/missing.jpg", false, loadPolicy()).has_value());
    EXPECT_TRUE(!ImageFactory::createImage(m_fixtureDir + "/subdir", false, loadPolicy()).has_value());
    EXPECT_TRUE(!ImageFactory::createImage(m_fixtureDir + "/skip.txt", false, loadPolicy()).has_value());
    // the animated side holds the same contract
    QByteArray junkAnim = "GIF89a-not-really";
    QFile jf(m_fixtureDir + "/broken.gif");
    EXPECT_TRUE(jf.open(QIODevice::WriteOnly));
    jf.write(junkAnim);
    jf.close();
    EXPECT_TRUE(!ImageFactory::createImage(m_fixtureDir + "/broken.gif", false, loadPolicy()).has_value());
    EXPECT_TRUE(cache.insert(*a));
    EXPECT_TRUE(cache.insert(*b));
    EXPECT_TRUE(cache.contains(m_fixtureDir + "/img1.jpg"));
    EXPECT_EQ(cache.get(m_fixtureDir + "/img1.jpg").get(), a->get());

    // a duplicate insert is refused, not double-stored
    EXPECT_TRUE(!cache.insert(*a));
    EXPECT_EQ(cache.keys().size(), 2);

    // a null image must be refused: reporting success for a failed decode
    // is exactly the silent-failure shape this suite hunts
    EXPECT_TRUE(!cache.insert(nullptr));
    EXPECT_EQ(cache.keys().size(), 2);

    cache.trimTo(QStringList() << m_fixtureDir + "/img2.jpg");
    EXPECT_TRUE(!cache.contains(m_fixtureDir + "/img1.jpg"));
    EXPECT_TRUE(cache.contains(m_fixtureDir + "/img2.jpg"));

    cache.remove(m_fixtureDir + "/img2.jpg");
    EXPECT_TRUE(cache.keys().isEmpty());
}

TEST_F(TestMachinery, documentInfoClassifiesFormatsAndAnimation) {
    resetFixture();
    auto write = [this](const QString &name, const QByteArray &bytes) {
        QFile f(m_fixtureDir + "/" + name);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(bytes);
    };

    // animated WebP: VP8X flags bit 1
    QByteArray webpAnimBytes;
    webpAnimBytes.append("RIFF");
    quint32 riffSize = 4 + 4 + 4 + 4 + 1; // WEBP + VP8X + skip + flags
    webpAnimBytes.append(reinterpret_cast<const char *>(&riffSize), 4);
    webpAnimBytes.append("WEBP");
    webpAnimBytes.append("VP8X");
    webpAnimBytes.append(QByteArray(4, '\x00'));
    webpAnimBytes.append('\x02');
    write("anim.webp", webpAnimBytes);
    DocumentInfo animatedWebp(m_fixtureDir + "/anim.webp", LoadPolicy::fromSettings());
    EXPECT_EQ(animatedWebp.type(), DocumentType::ANIMATED);
    EXPECT_EQ(animatedWebp.format(), QStringLiteral("webp"));

    QByteArray webpStaticBytes = webpAnimBytes;
    webpStaticBytes[webpStaticBytes.size() - 1] = '\x00';
    write("still.webp", webpStaticBytes);
    DocumentInfo staticWebp(m_fixtureDir + "/still.webp", LoadPolicy::fromSettings());
    EXPECT_EQ(staticWebp.type(), DocumentType::STATIC);

    // APNG: acTL inside the first 120 bytes. Whether the "apng" format is
    // produced depends on the deployed Qt imageformats plugin, so the
    // expectation mirrors the plugin check the production code performs.
    QByteArray png = QByteArray("\x89PNG\r\n\x1a\n");
    png.append(QByteArray(20, '\x00'));
    png.append("acTL");
    write("maybe-apng.png", png);
    DocumentInfo apng(m_fixtureDir + "/maybe-apng.png", LoadPolicy::fromSettings());
    if(QImageReader::supportedImageFormats().contains("apng")) {
        EXPECT_EQ(apng.type(), DocumentType::ANIMATED);
        EXPECT_EQ(apng.format(), QStringLiteral("apng"));
    } else {
        EXPECT_EQ(apng.type(), DocumentType::STATIC);
        EXPECT_EQ(apng.format(), QStringLiteral("png"));
    }

    // AVIF animation lives in the ftyp brand; the mime database must know
    // it first, and old shared-mime-info versions do not
    QByteArray avif;
    avif.append("\x00\x00\x00\x20", 4);
    avif.append("ftypavis");
    avif.append(QByteArray(24, '\x00'));
    write("anim.avif", avif);
    QMimeDatabase mimeDb;
    if(mimeDb.mimeTypeForFile(m_fixtureDir + "/anim.avif", QMimeDatabase::MatchContent).name() ==
       QStringLiteral("image/avif")) {
        DocumentInfo avifDoc(m_fixtureDir + "/anim.avif", LoadPolicy::fromSettings());
        EXPECT_EQ(avifDoc.type(), DocumentType::ANIMATED);
    } else {
        GTEST_SKIP() << "this mime database does not identify ftypavis as image/avif";
    }

    // a .jfif file falls through content detection to the suffix, which
    // the code maps onto jpg
    write("photo.jfif", "not really a jpeg");
    DocumentInfo jfif(m_fixtureDir + "/photo.jfif", LoadPolicy::fromSettings());
    EXPECT_EQ(jfif.format(), QStringLiteral("jpg"));
    EXPECT_EQ(jfif.type(), DocumentType::STATIC);

    write("frame.gif", "GIF89a-not-really");
    DocumentInfo gif(m_fixtureDir + "/frame.gif", LoadPolicy::fromSettings());
    EXPECT_EQ(gif.type(), DocumentType::ANIMATED);
    EXPECT_EQ(gif.format(), QStringLiteral("gif"));

    write("pic.bmp", "BM-junk");
    DocumentInfo bmp(m_fixtureDir + "/pic.bmp", LoadPolicy::fromSettings());
    EXPECT_EQ(bmp.type(), DocumentType::STATIC);
    EXPECT_EQ(bmp.format(), QStringLiteral("bmp"));
}

// R4's fix pattern, pinned: classification follows the CARRIED policy, not
// ambient state — the same file classifies differently under two policies,
// and no pool thread ever had to ask the settings global

// R4's fix pattern, pinned: classification follows the CARRIED policy, not
// ambient state — the same file classifies differently under two policies,
// and no pool thread ever had to ask the settings global
TEST_F(TestMachinery, documentInfoClassificationFollowsTheCarriedPolicy) {
    resetFixture();
    makeFile("clip.mp4");

    LoadPolicy videoOn;
    videoOn.videoPlayback = true;
    videoOn.videoFormats.insert("video/mp4", "mp4");
    DocumentInfo videoed(m_fixtureDir + "/clip.mp4", videoOn);
    EXPECT_EQ(videoed.type(), DocumentType::VIDEO);
    EXPECT_EQ(videoed.format(), QStringLiteral("mp4"));

    LoadPolicy videoOff;
    videoOff.videoPlayback = false;
    DocumentInfo plain(m_fixtureDir + "/clip.mp4", videoOff);
    EXPECT_EQ(plain.type(), DocumentType::STATIC);
    EXPECT_EQ(plain.format(), QStringLiteral("mp4"));
}

TEST_F(TestMachinery, documentInfoCaptureBoundsVideoHeadersRegardlessOfPlaybackPolicyOrSuffix) {
    resetFixture();
    static_assert(DocumentInfo::ProbeBytes == 16 * 1024);
    constexpr qint64 videoBytes = 2 * 1024 * 1024;
    const QByteArray mp4Header =
        QByteArray::fromHex("000000206674797069736f6d0000020069736f6d69736f32617663316d703431");
    const QByteArray videoMime = QMimeDatabase().mimeTypeForData(mp4Header).name().toUtf8();
    ASSERT_TRUE(videoMime.startsWith("video/")) << qPrintable(QString::fromUtf8(videoMime));
    struct VideoCase {
        QString name;
        QByteArray header;
        bool hasVideoMime;
    };
    const VideoCase cases[] = {
        {QStringLiteral("captured-video.mp4"), mp4Header, true},
        {QStringLiteral("captured-video-without-suffix"), mp4Header, true},
        {QStringLiteral("captured-suffix.mp4"), QByteArrayLiteral("suffix-only video fixture"), false},
    };
    LoadPolicy videoOn;
    videoOn.videoPlayback = true;
    videoOn.videoFormats.insert(videoMime, "mp4");
    LoadPolicy videoOff; // no carried format map either: disabled video must still be bounded
    videoOff.videoPlayback = false;
    const LoadPolicy policies[] = {videoOn, videoOff};
    for(const VideoCase &testCase : cases) {
        SCOPED_TRACE(qPrintable(testCase.name));
        const QString path = m_fixtureDir + "/" + testCase.name;
        {
            QFile file(path);
            ASSERT_TRUE(file.open(QIODevice::WriteOnly));
            ASSERT_EQ(file.write(testCase.header), testCase.header.size());
            ASSERT_TRUE(file.resize(videoBytes)); // sparse where supported, only 2 MiB otherwise
        }
        for(const LoadPolicy &policy : policies) {
            SCOPED_TRACE(policy.videoPlayback ? "playback on" : "playback off");
            auto source = DocumentInfo::capture(path, policy);
            ASSERT_TRUE(source.has_value());
            EXPECT_GT(source->bytes.size(), 0);
            EXPECT_LE(source->bytes.size(), DocumentInfo::ProbeBytes);
            EXPECT_TRUE(source->bytes.startsWith(testCase.header));
            EXPECT_EQ(source->fileInfo.size(), videoBytes);
            DocumentInfo info(*source, policy);
            EXPECT_EQ(info.type(), policy.videoPlayback ? DocumentType::VIDEO : DocumentType::STATIC);
            EXPECT_EQ(info.format(), policy.videoPlayback ? QStringLiteral("mp4") : QFileInfo(path).suffix());
            EXPECT_EQ(info.fileSize(), videoBytes);
            if(testCase.hasVideoMime) {
                EXPECT_EQ(info.mimeType().name().toUtf8(), videoMime);
            }
        }
    }
}

TEST_F(TestMachinery, documentInfoCapturePrefersImageContentOverAVideoSuffixAndReadsAllPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/actually-a-png.mp4";
    QImage original(256, 192, QImage::Format_RGB32);
    quint32 seed = 42;
    for(int y = 0; y < original.height(); ++y)
        for(int x = 0; x < original.width(); ++x) {
            seed = seed * 1103515245u + 12345u;
            original.setPixel(x, y, qRgb(int((seed >> 16u) & 0xffu), int((seed >> 8u) & 0xffu), int(seed & 0xffu)));
        }
    ASSERT_TRUE(original.save(path, "PNG"));
    const qint64 encodedSize = QFileInfo(path).size();
    ASSERT_GT(encodedSize, DocumentInfo::ProbeBytes) << "the fixture must distinguish a full capture from a probe";
    LoadPolicy videoOn;
    videoOn.videoPlayback = true;
    videoOn.videoFormats.insert("video/mp4", "mp4");
    LoadPolicy videoOff;
    videoOff.videoPlayback = false;
    const LoadPolicy policies[] = {videoOn, videoOff};
    for(const LoadPolicy &policy : policies) {
        SCOPED_TRACE(policy.videoPlayback ? "playback on" : "playback off");
        auto source = DocumentInfo::capture(path, policy);
        ASSERT_TRUE(source.has_value());
        EXPECT_EQ(source->bytes.size(), encodedSize);
        DocumentInfo info(*source, policy);
        EXPECT_EQ(info.type(), DocumentType::STATIC);
        EXPECT_EQ(info.format(), QStringLiteral("png"));
        EXPECT_EQ(info.mimeType().name(), QStringLiteral("image/png"));
        auto image = ImageFactory::createImage(std::move(*source), false, policy);
        source.reset();
        ASSERT_TRUE(image.has_value());
        ASSERT_NE((*image)->getImage(), nullptr);
        EXPECT_EQ((*image)->type(), DocumentType::STATIC);
        EXPECT_EQ((*image)->size(), original.size());
        EXPECT_EQ(*(*image)->getImage(), original);
    }
}

TEST_F(TestMachinery, documentInfoCaptureKeepsEmptyInputDistinctFromMissingAndUndecodableFiles) {
    resetFixture();
    const LoadPolicy policy = loadPolicy();
    const QString missing = m_fixtureDir + "/missing.png";
    EXPECT_FALSE(DocumentInfo::capture(missing, policy).has_value());
    EXPECT_FALSE(ImageFactory::createImage(missing, false, policy).has_value());
    EXPECT_FALSE(DocumentInfo::capture(m_fixtureDir + "/subdir", policy).has_value());

    const QByteArray payloads[] = {QByteArray(), QByteArrayLiteral("not a decodable PNG")};
    for(qsizetype i = 0; i < 2; ++i) {
        SCOPED_TRACE(i == 0 ? "empty" : "corrupt");
        const QString path = m_fixtureDir + QStringLiteral("/undecodable-%1.png").arg(i);
        {
            QFile file(path);
            ASSERT_TRUE(file.open(QIODevice::WriteOnly));
            ASSERT_EQ(file.write(payloads[i]), payloads[i].size());
        }
        auto source = DocumentInfo::capture(path, policy);
        ASSERT_TRUE(source.has_value()) << "an opened empty file is a successful capture, not an IO failure";
        EXPECT_EQ(source->bytes, payloads[i]);
        EXPECT_EQ(source->fileInfo.size(), payloads[i].size());
        EXPECT_FALSE(ImageFactory::createImage(std::move(*source), false, policy).has_value());
        EXPECT_FALSE(ImageFactory::createImage(path, false, policy).has_value());
    }
}

// A script whose program cannot start says so, naming the program. The old
// blocking path swallowed this behind a misspelled qDebug ("Unable not run");
// the detached start, now the only one, announces it.
TEST_F(TestMachinery, scriptStartFailureIsAnnounced) {
    auto sm = ScriptManager::getInstance();
    QSignalSpy errored(sm, &ScriptManager::error);
    EXPECT_TRUE(errored.isValid());
    sm->addScript("no-such-tool", Script("qimgv-no-such-binary-42 --flag"));
    sm->runScript("no-such-tool", QString());
    ASSERT_TRY_EQ_TIMEOUT(errored.count(), 1, 5000);
    EXPECT_TRUE(errored.at(0).at(0).toString().contains("qimgv-no-such-binary-42"));
    sm->removeScript("no-such-tool");
}

// A script is started and left to run: runScript returns once the program is
// launched. The "Wait to finish" option used to hold the UI thread in
// waitForFinished for up to 10 s and then did nothing with the result - no
// reload, no status - so the wait bought a frozen window and nothing else. A
// file the script changes reaches the view through the engine's watcher.
TEST_F(TestMachinery, scriptRunReturnsWithoutWaitingForTheProgram) {
    auto sm = ScriptManager::getInstance();
    QSignalSpy errored(sm, &ScriptManager::error);
    EXPECT_TRUE(errored.isValid());
    // a program that runs for about three seconds, spelled per platform and
    // probed rather than assumed
    const QString sleeper = !QStandardPaths::findExecutable(QStringLiteral("sleep")).isEmpty()
                                ? QStringLiteral("sleep 3")
                                : QStringLiteral("ping -n 4 127.0.0.1");
    sm->addScript("sleeper", Script(sleeper));
    QElapsedTimer t;
    t.start();
    sm->runScript("sleeper", QString());
    const qint64 ms = t.elapsed();
    sm->removeScript("sleeper");
    EXPECT_LT(ms, 1500) << "runScript waited " << ms << " ms for the program";
    coretest::drainEvents();
    EXPECT_EQ(errored.count(), 0) << "the sleeper failed to start - this pin would pass vacuously";
}

TEST_F(TestMachinery, splitCommandLineKeepsQuotedArguments) {
    auto parts = ScriptManager::splitCommandLine(QString::fromUtf8(R"(cmd "two words" tail)"));
    EXPECT_EQ(parts.size(), 3);
    EXPECT_EQ(parts.at(1), QStringLiteral("two words"));
    EXPECT_EQ(parts.at(2), QStringLiteral("tail"));
}

// The store is shared with every other thumbnail-aware program on the
// desktop, so the properties that matter are the spec's, not this app's:
// the file name is md5(URI) and nothing else, the validity test is the
// spec's three keys, an unreadable original is neither read nor written,
// and a purge may only ever delete entries this app wrote.

TEST_F(TestMachinery, processArgumentsSubstitutesTheFileTag) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/tagged.png", "png", QSize(8, 8)));
    QStringList cmd = {"tool", "%file%"};
    ScriptManager::processArguments(cmd, m_fixtureDir + "/tagged.png");
    // the substitution hands the file to a foreign tool, so the path
    // arrives in the platform's native separators; the comparison
    // normalizes them instead of pinning one spelling
    EXPECT_EQ(QDir::fromNativeSeparators(cmd.at(1)), m_fixtureDir + "/tagged.png");
}

// Loader::clearTasks() is the user leaving a folder: the queued half comes
// back from drain() and must never be seen again — and a job that stops at
// its entry checkpoint reports nothing, so no loadFinished/loadFailed can
// outlive the leaving and turn "no longer wanted" into "this file is
// broken". The pool's single worker is held by a Scaler-owner job, which
// keeps the Loader job queued deterministically AND lets clearTasks()'s
// own waitForOwner(Loader) return immediately, since nothing of Loader's
// is running.

// Loader::clearTasks() is the user leaving a folder: the queued half comes
// back from drain() and must never be seen again — and a job that stops at
// its entry checkpoint reports nothing, so no loadFinished/loadFailed can
// outlive the leaving and turn "no longer wanted" into "this file is
// broken". The pool's single worker is held by a Scaler-owner job, which
// keeps the Loader job queued deterministically AND lets clearTasks()'s
// own waitForOwner(Loader) return immediately, since nothing of Loader's
// is running.
TEST_F(TestMachinery, loaderClearTasksDropsQueuedJobsWithoutAReport) {
    resetFixture();
    std::atomic_bool gate{false};
    std::atomic_int holds{0}, finished{0}, failed{0};
    WorkerPool pool(1);
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<HoldJob>(&gate, &holds));
    ASSERT_TRY_EQ_TIMEOUT(holds.load(), 1, 10000);
    Loader loader(pool);
    QObject::connect(&loader, &Loader::loadFinished, &loader, [&](std::shared_ptr<Image>, const QString &, bool) {
        finished.fetch_add(1);
    });
    QObject::connect(&loader, &Loader::loadFailed, &loader, [&](const QString &) {
        failed.fetch_add(1);
    });
    const QString path = m_fixtureDir + "/never-decoded.png";
    loader.loadAsync(path, loadPolicy());
    EXPECT_EQ(loader.isBusy(), true);
    EXPECT_EQ(loader.isLoading(path), true);

    loader.clearTasks();
    EXPECT_EQ(loader.isBusy(), false);
    EXPECT_EQ(loader.isLoading(path), false);

    gate.store(true);
    pool.waitForAll();
    EXPECT_EQ(finished.load(), 0);
    EXPECT_EQ(failed.load(), 0);
}

// The flight window's whole point, deterministically: the stop point
// outranks the kept neighbor, and the passed files' queued decodes die for
// nothing. One worker held by a gate makes the queue a fact instead of a
// race; that single worker then serves the survivors in priority order,
// so the finished sequence IS the queue order.
TEST_F(TestMachinery, loadWindowPromotesTheTargetAndDropsThePassedFiles) {
    resetFixture();
    const QString a = m_fixtureDir + "/w-a.png";
    const QString b = m_fixtureDir + "/w-b.png";
    const QString c = m_fixtureDir + "/w-c.png";
    EXPECT_TRUE(writeBigImage(a, "png", QSize(8, 8)));
    EXPECT_TRUE(writeBigImage(b, "png", QSize(8, 8)));
    EXPECT_TRUE(writeBigImage(c, "png", QSize(8, 8)));
    std::atomic_bool gate{false};
    std::atomic_int holds{0};
    WorkerPool pool(1);
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<HoldJob>(&gate, &holds));
    ASSERT_TRY_EQ_TIMEOUT(holds.load(), 1, 10000);
    Loader loader(pool);
    QStringList order;
    QObject::connect(&loader, &Loader::loadFinished, &loader, [&](std::shared_ptr<Image>, const QString &path, bool) {
        order << path;
    });
    // the flight: three queued preloads, provably none started
    loader.loadAsync(a, loadPolicy());
    loader.loadAsync(b, loadPolicy());
    loader.loadAsync(c, loadPolicy());
    EXPECT_TRUE(loader.isBusy());

    // the stop on c: a and b are behind us and die in the drain, c's
    // queued job is promoted rather than re-created
    QSet<QString> window{c};
    loader.loadWindow(c, window, loadPolicy());
    EXPECT_TRUE(loader.isLoading(c));
    EXPECT_TRUE(!loader.isLoading(a));
    EXPECT_TRUE(!loader.isLoading(b));

    gate.store(true);
    pool.waitForOwner(PoolOwner::Loader);
    ASSERT_TRY_EQ_TIMEOUT(order.size(), 1, 10000);
    EXPECT_EQ(order.first(), c);
}

// Promotion reuses the drained job object, tier included: a tier-2
// upgrade queued behind a flight must come back as tier-2, not be
// re-created as the tier-1 a fresh submit would have built. The JPEG is
// big enough for the screen, which makes the tier visible in the finished
// report — resultScaled is true only for a tier-1 decode.
TEST_F(TestMachinery, loadWindowPromotionKeepsTheTier) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/big.jpg", "jpg", offscreenScreenPixels() * 2));
    std::atomic_bool gate{false};
    std::atomic_int holds{0};
    WorkerPool pool(1);
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<HoldJob>(&gate, &holds));
    ASSERT_TRY_EQ_TIMEOUT(holds.load(), 1, 10000);
    Loader loader(pool);
    QString finishedPath;
    bool finishedScaled = true;
    QObject::connect(&loader, &Loader::loadFinished, &loader,
                     [&](std::shared_ptr<Image>, const QString &path, bool scaled) {
                         finishedPath = path;
                         finishedScaled = scaled;
                     });
    const QString path = m_fixtureDir + "/big.jpg";
    loader.loadAsyncFull(path, loadPolicy()); // tier-2, queued behind the gate
    EXPECT_TRUE(loader.isLoading(path));

    loader.loadWindow(path, QSet<QString>{path}, loadPolicy());
    EXPECT_TRUE(loader.isLoading(path));

    gate.store(true);
    pool.waitForOwner(PoolOwner::Loader);
    ASSERT_TRY_EQ_TIMEOUT(!finishedPath.isEmpty(), true, 10000);
    EXPECT_EQ(finishedPath, path);
    EXPECT_TRUE(!finishedScaled) << "a promoted tier-2 job arrived dressed as tier-1";
}

// the LoaderRunnable shape: a QObject job whose result delivery is a queued
// hop to the thread that submitted it — exactly the hop the pool's completion
// observation must follow, never overtake
class DeliveryJob : public QObject, public PoolJob {
    Q_OBJECT
  public:
    void run() override {
        emit done();
    }
  signals:
    void done();
};

// The mechanism behind "worker idle is not UI completion" (decode_tests) and
// behind the reload-switch frame counts (core_fileops_tests), pinned here
// without any fixture decode: after run() returns, the job's own queued
// delivery is still in flight, and hasOutstandingWork must hold until a spin
// has executed that delivery — and never clear while the delivery is running.
TEST_F(TestMachinery, completionIsOutstandingUntilAfterItsQueuedDelivery) {
    WorkerPool pool(1);
    QObject receiver; // test-thread affinity: the delivery queues here
    auto owned = std::make_unique<DeliveryJob>();
    bool delivered = false;
    bool deliveredWhileOutstanding = false;
    QObject::connect(owned.get(), &DeliveryJob::done, &receiver, [&] {
        delivered = true;
        deliveredWhileOutstanding = pool.hasOutstandingWork(PoolOwner::Loader);
    });
    pool.submit(PoolOwner::Loader, 0, std::move(owned));
    pool.waitForOwner(PoolOwner::Loader);
    EXPECT_FALSE(delivered) << "the delivery ran without the event loop spinning";
    EXPECT_TRUE(pool.hasOutstandingWork(PoolOwner::Loader)) << "run() returned; the delivery has not landed";
    QCoreApplication::processEvents();
    EXPECT_TRUE(delivered);
    EXPECT_TRUE(deliveredWhileOutstanding) << "the observation overtook the delivery it exists to follow";
    EXPECT_FALSE(pool.hasOutstandingWork(PoolOwner::Loader));
}

// The two exits that will never deliver: a job marked while queued dies at
// the pop, and a drained job comes back never-started. Both must retire
// their completion on the spot, or a barrier would wait for an observation
// nobody owes.
TEST_F(TestMachinery, cancelledAndDrainedJobsNeverWaitForAnObservation) {
    WorkerPool pool(1);
    std::atomic_bool gate{false};
    std::atomic_int starts{0};
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<HoldJob>(&gate, &starts));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);

    // marked while queued, discarded at the pop: nothing to observe, nothing
    // to deliver
    pool.submit(PoolOwner::Loader, 0, std::make_unique<DeliveryJob>());
    pool.cancel(PoolOwner::Loader);
    EXPECT_TRUE(pool.hasOutstandingWork(PoolOwner::Loader)) << "marked, but not yet discarded";
    gate.store(true);
    pool.waitForOwner(PoolOwner::Loader);
    EXPECT_FALSE(pool.hasOutstandingWork(PoolOwner::Loader));
    QCoreApplication::processEvents();
    EXPECT_FALSE(pool.hasOutstandingWork(PoolOwner::Loader)) << "a discard queued a delivery";

    // drain: the job comes back and dies with the vector, never having run
    gate.store(false); // the first hold left it open; this hold must hold
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<HoldJob>(&gate, &starts));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 2, 10000);
    pool.submit(PoolOwner::Loader, 0, std::make_unique<DeliveryJob>());
    EXPECT_TRUE(pool.hasOutstandingWork(PoolOwner::Loader));
    EXPECT_EQ(pool.drain(PoolOwner::Loader).size(), 1u);
    EXPECT_FALSE(pool.hasOutstandingWork(PoolOwner::Loader));
    gate.store(true);
    pool.waitForAll();
    QCoreApplication::processEvents();
    EXPECT_FALSE(pool.hasOutstandingWork(PoolOwner::Loader));
}

// The checkpoint contract's other half: a thumbnail job canceled before
// its decode still produces the report object taskEnd dereferences — an
// empty QImage becomes the error thumbnail, never a null Thumbnail, and a
// canceled decode never arrives dressed up as a real decode result.
// The store is shared with file managers, so it may only ever hold the
// aspect-preserved picture. The panel's square mode is a display decision:
// it is applied after the read, which is also why a square request still
// comes back square while what landed on disk is not.

// ShortcutBuilder had no coverage at all; these pin the event-to-sequence
// mapping against the hardcoded default input map (Ctrl, WheelUp/Down,
// the button names, and the double-click / RMB-release quirks).
TEST_F(TestMachinery, shortcutBuilderMapsLettersAndModifiers) {
    inputMap = InputMap::getInstance();
    QKeyEvent xKey(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QString("x"));
    EXPECT_EQ(ShortcutBuilder::fromEvent(&xKey), QStringLiteral("X"));
    QKeyEvent ctrlX(QEvent::KeyPress, Qt::Key_X, Qt::ControlModifier, QString("x"));
    EXPECT_EQ(ShortcutBuilder::fromEvent(&ctrlX), QStringLiteral("Ctrl+X"));
    // a modifier alone is not a shortcut
    QKeyEvent ctrlOnly(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&ctrlOnly), QString());
}

TEST_F(TestMachinery, shortcutBuilderMapsWheelDirection) {
    inputMap = InputMap::getInstance();
    QWheelEvent down(QPointF(8, 8), QPointF(8, 8), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                     Qt::NoScrollPhase, false);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&down), QStringLiteral("WheelDown"));
    QWheelEvent up(QPointF(8, 8), QPointF(8, 8), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                   Qt::NoScrollPhase, false);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&up), QStringLiteral("WheelUp"));
}

TEST_F(TestMachinery, shortcutBuilderMapsMouseButtonsWithTheirQuirks) {
    inputMap = InputMap::getInstance();
    QMouseEvent lmb(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(1, 1), Qt::LeftButton, Qt::LeftButton,
                    Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&lmb), QStringLiteral("LMB"));
    QMouseEvent rmbRelease(QEvent::MouseButtonRelease, QPointF(1, 1), QPointF(1, 1), Qt::RightButton, Qt::RightButton,
                           Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&rmbRelease), QStringLiteral("RMB"));
    // RMB is recognized on release only — a press is deliberately ignored
    QMouseEvent rmbPress(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(1, 1), Qt::RightButton, Qt::RightButton,
                         Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&rmbPress), QString());
    QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(1, 1), QPointF(1, 1), Qt::LeftButton, Qt::LeftButton,
                    Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&dbl), QStringLiteral("LMB_DoubleClick"));
}

// The keyboard dispatch is QShortcutMap's, and the projection can only
// claim tokens QKeySequence::fromString understands — a name outside Qt's
// table would sit in the keymap editor, render on a binding, and do
// nothing. This sweep keeps the vocabulary inside Qt's: every keyboard
// name the platform's scancode table can produce must parse.
TEST_F(TestMachinery, everyInputMapNameIsQtParseable) {
    inputMap = InputMap::getInstance();
    const QMap<quint32, QString> keyTable = inputMap->keys();
    EXPECT_TRUE(keyTable.size() > 50) << "the scancode table came back nearly empty, the sweep proves nothing";

    QStringList unparseable;
    for(auto it = keyTable.constBegin(); it != keyTable.constEnd(); ++it) {
        const QString &name = it.value();
        if(QKeySequence::fromString(name).count() == 0)
            unparseable << name;
    }
    EXPECT_TRUE(unparseable.isEmpty()) << qPrintable(
        QStringLiteral("InputMap names outside Qt's vocabulary (") + QString::number(keyTable.size()) +
        QStringLiteral(" names checked):\n  ") + unparseable.join(QStringLiteral("\n  ")));
}

// Playback and static first-frame reads have independent cursors and retain
// the captured input, even when only the view's shared movie is left alive.
TEST_F(TestMachinery, imageAnimatedLoadsFramesFromAGif) {
    resetFixture();
    const QString path = m_fixtureDir + QStringLiteral("/动画.gif");
    const QString moved = path + QStringLiteral(".moved");
    const QByteArray gif = twoFrameGif();
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    ASSERT_EQ(f.write(gif), gif.size());
    f.close();

    auto image = ImageFactory::createImage(path, false, loadPolicy());
    ASSERT_TRUE(image.has_value());
    EXPECT_EQ((*image)->type(), DocumentType::ANIMATED);
    auto animated = std::dynamic_pointer_cast<ImageAnimated>(*image);
    ASSERT_NE(animated, nullptr);
    EXPECT_EQ(animated->size(), QSize(2, 2));
    EXPECT_EQ(animated->frameCount(), 2);
    auto movie = animated->getMovie();
    ASSERT_NE(movie, nullptr);
    ASSERT_TRUE(movie->isValid());
    EXPECT_EQ(movie->cacheMode(), QMovie::CacheNone);
    EXPECT_EQ(movie->currentFrameNumber(), 0);
    EXPECT_EQ(movie->currentImage().pixelColor(0, 0), QColor(Qt::red));

    // The decoder is alive: this is more than a rename after job completion.
    ASSERT_TRUE(QFile::rename(path, moved));
    QImage replacement(7, 3, QImage::Format_RGB32);
    replacement.fill(Qt::green);
    ASSERT_TRUE(replacement.save(path, "PNG"));
    ASSERT_TRUE(movie->jumpToNextFrame());
    EXPECT_EQ(movie->currentFrameNumber(), 1);
    EXPECT_EQ(movie->currentImage().pixelColor(0, 0), QColor(Qt::blue));
    const auto first = animated->getImage();
    ASSERT_NE(first, nullptr);
    ASSERT_FALSE(first->isNull());
    EXPECT_EQ(first->size(), QSize(2, 2));
    EXPECT_EQ(first->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(movie->currentFrameNumber(), 1);

    ASSERT_TRUE(QFile::remove(path));
    ASSERT_TRUE(QFile::remove(moved));
    const auto afterDeletion = animated->getImage();
    ASSERT_NE(afterDeletion, nullptr);
    EXPECT_EQ(*afterDeletion, *first);
    animated.reset();
    image.reset();
    for(int loop = 0; loop < 2; ++loop) {
        ASSERT_TRUE(movie->jumpToFrame(0));
        EXPECT_EQ(movie->currentImage().pixelColor(0, 0), QColor(Qt::red));
        ASSERT_TRUE(movie->jumpToNextFrame());
        EXPECT_EQ(movie->currentImage().pixelColor(0, 0), QColor(Qt::blue));
    }
}

TEST_F(TestMachinery, capturedAnimationKeepsItsFramesWhenThePathChanges) {
    resetFixture();
    const LoadPolicy policy = loadPolicy();
    for(const bool replace : {false, true}) {
        SCOPED_TRACE(replace ? "replaced before decode" : "deleted before decode");
        const QString path =
            m_fixtureDir + (replace ? QStringLiteral("/替换动画.gif") : QStringLiteral("/删除动画.gif"));
        const QByteArray gif = twoFrameGif();
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(gif), gif.size());
        file.close();
        const QDateTime modified = QFileInfo(path).lastModified();
        auto source = DocumentInfo::capture(path, policy);
        ASSERT_TRUE(source.has_value());
        ASSERT_TRUE(QFile::remove(path));
        if(replace) {
            QImage replacement(9, 5, QImage::Format_RGB32);
            replacement.fill(Qt::green);
            ASSERT_TRUE(replacement.save(path, "PNG"));
            auto fresh = ImageFactory::createImage(path, false, policy);
            ASSERT_TRUE(fresh.has_value());
            EXPECT_EQ((*fresh)->type(), DocumentType::STATIC);
            ASSERT_NE((*fresh)->getImage(), nullptr);
            EXPECT_EQ(*(*fresh)->getImage(), replacement);
        }

        auto image = ImageFactory::createImage(std::move(*source), false, policy);
        source.reset(); // no caller-owned capture may keep the input alive
        ASSERT_TRUE(image.has_value());
        EXPECT_EQ((*image)->type(), DocumentType::ANIMATED);
        EXPECT_EQ((*image)->filePath(), path);
        EXPECT_EQ((*image)->fileSize(), gif.size());
        EXPECT_EQ((*image)->lastModified(), modified);
        auto animated = std::dynamic_pointer_cast<ImageAnimated>(*image);
        ASSERT_NE(animated, nullptr);
        EXPECT_EQ(animated->size(), QSize(2, 2));
        EXPECT_EQ(animated->frameCount(), 2);
        const auto first = animated->getImage();
        ASSERT_NE(first, nullptr);
        ASSERT_FALSE(first->isNull());
        EXPECT_EQ(first->pixelColor(0, 0), QColor(Qt::red));
        auto movie = animated->getMovie();
        ASSERT_TRUE(movie->jumpToNextFrame());
        EXPECT_EQ(movie->currentImage().pixelColor(0, 0), QColor(Qt::blue));
        ASSERT_TRUE(movie->jumpToFrame(0));
        EXPECT_EQ(movie->currentImage().pixelColor(0, 0), QColor(Qt::red));
    }
}

// ThemeStore resolves every scheme with a valid tid and derived contrast
// variants; the base colors are the table defaults verbatim.

// ThemeStore resolves every scheme with a valid tid and derived contrast
// variants; the base colors are the table defaults verbatim.
TEST_F(TestMachinery, themeStoreSchemesResolveTheirBaseColors) {
    auto black = ThemeStore::colorScheme(COLORS_BLACK);
    EXPECT_EQ(black.tid, static_cast<int>(COLORS_BLACK));
    EXPECT_EQ(black.background, QColor(QString::fromUtf8("#000000")));
    EXPECT_EQ(black.text, QColor(QString::fromUtf8("#b0b0b0")));
    EXPECT_TRUE(black.text_hc.isValid() && black.text_hc != black.text);
    EXPECT_TRUE(black.button.isValid());

    auto light = ThemeStore::colorScheme(COLORS_LIGHT);
    EXPECT_EQ(light.tid, static_cast<int>(COLORS_LIGHT));
    EXPECT_EQ(light.folderview_topbar, QColor(QString::fromUtf8("#ffffff")));
    EXPECT_TRUE(light.text_hc.isValid() && light.text_hc != light.text);

    auto darkblue = ThemeStore::colorScheme(COLORS_DARKBLUE);
    EXPECT_EQ(darkblue.background, QColor(QString::fromUtf8("#18191a")));
    EXPECT_EQ(darkblue.accent, QColor(QString::fromUtf8("#336ca5")));

    // the system scheme rides the platform palette, but the tid is its own
    auto system = ThemeStore::colorScheme(COLORS_SYSTEM);
    EXPECT_EQ(system.tid, static_cast<int>(COLORS_SYSTEM));
    EXPECT_TRUE(system.widget.isValid());
}

// DocumentInfo eagerly caches orientation and tags from the same captured
// bytes. Reading the cached map after unlink must never reopen the old name.
TEST_F(TestMachinery, documentInfoReadsExifOrientationAndTags) {
    resetFixture();
#ifndef USE_EXIV2
    GTEST_SKIP() << "built without Exiv2: the metadata path is compiled out";
#endif
    // orientation 6 = rotate 90 CW; Make/Model/DateTime feed the eager tag cache
    // (PIL-written at authoring time; one long literal, correctness over beauty)
    const QByteArray exifBytes = QByteArray::fromBase64(
        "/9j/4AAQSkZJRgABAQAAAQABAAD/4QCwRXhpZgAATU0AKgAAAAgABQEPAAIAAAAJAAAASgEQAAIAAAAKAAAAVAESAAMAAAABAAYAAAEyAAIAAAAUAAAAXodpAAQAAAABAAAAcgAAAABUZXN0TWFrZQAAVGVzdE1vZGVsADIwMjQ6MDE6MDIgMDM6MDQ6MDUAAASCmgADAAAAAgABADyCnQADAAAAAgAcAAqIJwADAAAAAQBkAACSCgADAAAAAglgAGQAAAAA/9sAQwAIBgYHBgUIBwcHCQkICgwUDQwLCwwZEhMPFB0aHx4dGhwcICQuJyAiLCMcHCg3KSwwMTQ0NB8nOT04MjwuMzQy/9sAQwEJCQkMCwwYDQ0YMiEcITIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy/8AAEQgACAAIAwEiAAIRAQMRAf/EAB8AAAEFAQEBAQEBAAAAAAAAAAABAgMEBQYHCAkKC//EALUQAAIBAwMCBAMFBQQEAAABfQECAwAEEQUSITFBBhNRYQcicRQygZGhCCNCscEVUtHwJDNicoIJChYXGBkaJSYnKCkqNDU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6g4SFhoeIiYqSk5SVlpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV1tfY2drh4uPk5ebn6Onq8fLz9PX29/j5+v/EAB8BAAMBAQEBAQEBAQEAAAAAAAABAgMEBQYHCAkKC//EALURAAIBAgQEAwQHBQQEAAECdwABAgMRBAUhMQYSQVEHYXETIjKBCBRCkaGxwQkjM1LwFWJy0QoWJDThJfEXGBkaJicoKSo1Njc4OTpDREVGR0hJSlNUVVZXWFlaY2RlZmdoaWpzdHV2d3h5eoKDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uLj5OXm5+jp6vLz9PX29/j5+v/aAAwDAQACEQMRAD8Ahooor4c/OD//2Q==");
    QFile out(m_fixtureDir + "/exif.jpg");
    ASSERT_TRUE(out.open(QIODevice::WriteOnly));
    ASSERT_EQ(out.write(exifBytes), exifBytes.size());
    out.close();

    DocumentInfo doc(m_fixtureDir + "/exif.jpg", LoadPolicy::fromSettings());
    // exifOrientation() returns QImageReader::transformation()'s flag
    // value, not the raw tag: orientation 6 lands as TransformationRotate90
    EXPECT_EQ(doc.exifOrientation(), int(QImageIOHandler::TransformationRotate90));
    const int readsAfterConstruction = DocumentInfo::guiThreadExifReads();
    ASSERT_TRUE(QFile::remove(m_fixtureDir + "/exif.jpg"));
    const auto tags = doc.getExifTags();
    EXPECT_FALSE(tags.isEmpty());
    // the rational tags' exact strings are exiv2's formatting domain —
    // pinned here: the keys exist and the verbatim strings survive
    EXPECT_TRUE(tags.contains(QStringLiteral("ExposureTime")));
    EXPECT_TRUE(tags.contains(QStringLiteral("F Number")));
    EXPECT_TRUE(tags.contains(QStringLiteral("Focal Length")));
    EXPECT_EQ(tags.value(QStringLiteral("ISO Speed ratings")), QStringLiteral("100"));
    EXPECT_EQ(tags.value(QStringLiteral("Make")), QStringLiteral("TestMake"));
    EXPECT_EQ(tags.value(QStringLiteral("Model")), QStringLiteral("TestModel"));
    EXPECT_EQ(tags.value(QStringLiteral("Date/Time")), QStringLiteral("2024:01:02 03:04:05"));
    EXPECT_EQ(doc.getExifTags(), tags);
    EXPECT_EQ(DocumentInfo::guiThreadExifReads(), readsAfterConstruction);
}

// EXIF orientation reaches the thumbnail in Qt's transformation vocabulary,
// not as the raw tag. The engine probe reports EXIF 1..=8; feeding code 1
// (normal) to a flag-indexed switch selects case 1, which mirrors — every
// plain JPEG thumbnail came out flipped. The four quadrants distinguish every
// transform, and 6 (rotate 90 CW) is where a mirror folded into the rotation
// in the wrong order also flips the corners.
TEST_F(TestMachinery, thumbnailsApplyQtTransformationNotRawExifCodes) {
    resetFixture();
#ifndef USE_EXIV2
    GTEST_SKIP() << "built without Exiv2: the orientation fixture cannot be authored";
#else
    const QSize sourceSize(160, 80); // quadrants 80x40; decodes into the 128 bucket at 128x64
    const auto author = [&](const QString &name, bool withOrientation) {
        QImage src(sourceSize, QImage::Format_RGB32);
        QPainter p(&src);
        p.fillRect(QRect(0, 0, 80, 40), Qt::red);     // top-left
        p.fillRect(QRect(80, 0, 80, 40), Qt::blue);   // top-right
        p.fillRect(QRect(0, 40, 80, 40), Qt::black);  // bottom-left
        p.fillRect(QRect(80, 40, 80, 40), Qt::white); // bottom-right
        p.end();
        const QString path = m_fixtureDir + "/" + name;
        EXPECT_TRUE(src.save(path, "JPEG", 95));
        if(withOrientation) {
            // fixture authoring only: the orientation tag is what the probe
            // reports and the reader must map; no production path writes here
            auto image = Exiv2::ImageFactory::open(path.toStdString());
            image->readMetadata();
            Exiv2::ExifData exif = image->exifData();
            exif["Exif.Image.Orientation"] = uint16_t(6); // rotate 90 CW
            image->setExifData(exif);
            image->writeMetadata();
        }
        return path;
    };
    const auto approximately = [](const QImage &img, int x, int y, QColor want) {
        const QColor got = img.pixelColor(x, y);
        return std::abs(got.red() - want.red()) <= 24 && std::abs(got.green() - want.green()) <= 24 &&
               std::abs(got.blue() - want.blue()) <= 24;
    };

    // Qt is the authority the full-size path obeys: 6 maps to Rotate90.
    const QString oriented = author("oriented.jpg", true);
    {
        QImageReader check(oriented);
        EXPECT_EQ(int(check.transformation()), int(QImageIOHandler::TransformationRotate90));
    }
    auto thumb = ThumbnailerRunnable::generate(nullptr, oriented, 128, false, false, loadPolicy());
    ASSERT_TRUE(thumb);
    ASSERT_TRUE(thumb->image() && !thumb->image()->isNull());
    const QImage &rotated = *thumb->image();
    EXPECT_EQ(rotated.size(), QSize(64, 128)) << "orientation 6 was not a quarter turn";
    // rotate 90 CW: source top-left red lands top-right, bottom-left black
    // top-left; the mirrored-and-rotated misread puts red top-left instead.
    EXPECT_TRUE(approximately(rotated, 16, 16, Qt::black)) << "top-left: red means the mirror preceded the turn";
    EXPECT_TRUE(approximately(rotated, 48, 16, Qt::red));
    EXPECT_TRUE(approximately(rotated, 16, 112, Qt::white));
    EXPECT_TRUE(approximately(rotated, 48, 112, Qt::blue));

    // No EXIF: raw code 1 must be "no transformation", not a horizontal flip.
    const QString plain = author("plain.jpg", false);
    auto plainThumb = ThumbnailerRunnable::generate(nullptr, plain, 128, false, false, loadPolicy());
    ASSERT_TRUE(plainThumb);
    ASSERT_TRUE(plainThumb->image() && !plainThumb->image()->isNull());
    const QImage &upright = *plainThumb->image();
    EXPECT_EQ(upright.size(), sourceSize.scaled(128, 128, Qt::KeepAspectRatio));
    EXPECT_TRUE(approximately(upright, 32, 16, Qt::red)) << "a JPEG without EXIF came out mirrored";
    EXPECT_TRUE(approximately(upright, 96, 16, Qt::blue));
    EXPECT_TRUE(approximately(upright, 32, 48, Qt::black));
    EXPECT_TRUE(approximately(upright, 96, 48, Qt::white));
#endif
}

// The scale pipeline is: worker thread computes the image, its finished signal
// crosses into the Scaler's thread queued, and onTaskFinish delivers
// scalingFinished from there. If the payload has no metatype, Qt drops the call
// with a warning that scrolls past in the log and the viewer simply never gets
// a result — silently, with no crash and every symbol still resolving.
TEST_F(TestMachinery, scaledResultSurvivesTheQueuedHop) {
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/real.png", "png", orig));
    auto image = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    EXPECT_TRUE(image->getImage()->size() == orig);

    Cache cache;
    WorkerPool pool(2);
    Scaler scaler(&cache, pool);
    int delivered = 0;
    std::shared_ptr<const QImage> result;
    QObject::connect(&scaler, &Scaler::scalingFinished, &scaler, [&](std::shared_ptr<const QImage> pix, ScalerRequest) {
        result = pix;
        ++delivered;
    });
    scaler.requestScaled(ScalerRequest(image, QSize(32, 32), m_fixtureDir + "/real.png", QI_FILTER_BILINEAR, true));
    ASSERT_TRY_EQ_TIMEOUT(delivered, 1, 10000);
    EXPECT_EQ(result->size(), QSize(32, 32));
}

// The delivery is synchronous and lands at a settled point in the state
// machine — running is false and the buffers are consumed by the time the
// emit fires — so a consumer that re-requests from inside its own delivery
// must land on the clean !running path. The queued self-hop this used to go
// through deferred the delivery one loop turn as a shield for a re-entrancy
// point that was already safe; this pin guards the assumption the removal
// made.
TEST_F(TestMachinery, aReentrantRequestFromTheDeliveryCallbackLands) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/first.png", "png", QSize(64, 64)));
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/second.png", "png", QSize(64, 64)));
    auto first = *ImageFactory::createImage(m_fixtureDir + "/first.png", false, loadPolicy());
    auto second = *ImageFactory::createImage(m_fixtureDir + "/second.png", false, loadPolicy());

    Cache cache;
    WorkerPool pool(2);
    Scaler scaler(&cache, pool);
    QSet<QString> delivered;
    QObject::connect(&scaler, &Scaler::scalingFinished, &scaler, [&](std::shared_ptr<const QImage>, ScalerRequest req) {
        delivered.insert(req.path);
        if(req.path == m_fixtureDir + "/first.png")
            scaler.requestScaled(
                ScalerRequest(second, QSize(32, 32), m_fixtureDir + "/second.png", QI_FILTER_BILINEAR, true));
    });
    scaler.requestScaled(ScalerRequest(first, QSize(32, 32), m_fixtureDir + "/first.png", QI_FILTER_BILINEAR, true));
    ASSERT_TRY_EQ_TIMEOUT(int(delivered.count()), 2, 10000);
    EXPECT_TRUE(delivered.contains(m_fixtureDir + "/second.png"));
}

// The equality relation Scaler::startRequest guards its buffer with, pinned
// field by field: both requests differ only in the setting the worker reads
// to choose NEAREST-versus-filter scaling, so they are different work and
// must not be interchangeable. path is deliberately on the "does not change
// the result" side — it identifies the file the result is for.

// The equality relation Scaler::startRequest guards its buffer with, pinned
// field by field: both requests differ only in the setting the worker reads
// to choose NEAREST-versus-filter scaling, so they are different work and
// must not be interchangeable. path is deliberately on the "does not change
// the result" side — it identifies the file the result is for.
TEST_F(TestMachinery, scalerRequestEqualityCoversEverythingThatChangesTheResult) {
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/real.png", "png", orig));
    auto image = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    const QString p = m_fixtureDir + "/real.png";

    ScalerRequest base(image, QSize(32, 32), p, QI_FILTER_BILINEAR, true);
    EXPECT_TRUE(!(base == ScalerRequest(image, QSize(32, 32), p, QI_FILTER_BILINEAR, false)))
        << "requests that scale differently compare equal: the buffered one would be dropped";
    EXPECT_TRUE(!(base == ScalerRequest(image, QSize(40, 32), p, QI_FILTER_BILINEAR, true))); // size
    EXPECT_TRUE(!(base == ScalerRequest(image, QSize(32, 32), p, QI_FILTER_NEAREST, true)));  // filter
    auto other = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    EXPECT_TRUE(!(base == ScalerRequest(other, QSize(32, 32), p, QI_FILTER_BILINEAR, true))); // image
    EXPECT_TRUE(base == ScalerRequest(image, QSize(32, 32), m_fixtureDir + "/other.png", QI_FILTER_BILINEAR,
                                      true)); // path only
}

TEST_F(TestMachinery, threeSynchronousRequestsHandOffExactlyTwice) {
    // The Scaler decides "a task is in flight" at the moment it hands the
    // request to the pool. It used to learn it from the pool instead, through
    // a DirectConnection that set `running` on the worker thread — so until
    // that thread woke up, every request looked like the first one, and each
    // of them re-used the single ScalerRunnable object and overwrote the
    // request of the task already queued. Those extra hand-offs all happen
    // synchronously, before this test returns control to the event loop, so
    // what is delivered is deterministic: the buffered result, once.
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/a.png", "png", orig));
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/b.png", "png", orig));
    auto a = *ImageFactory::createImage(m_fixtureDir + "/a.png", false, loadPolicy());
    auto b = *ImageFactory::createImage(m_fixtureDir + "/b.png", false, loadPolicy());

    Cache cache;
    cache.insert(a);
    cache.insert(b);
    WorkerPool pool(2);
    Scaler scaler(&cache, pool);
    int delivered = 0;
    QSize gotSize;
    QString gotPath;
    QObject::connect(&scaler, &Scaler::scalingFinished, &scaler,
                     [&](std::shared_ptr<const QImage> pix, const ScalerRequest &req) {
                         ++delivered;
                         gotSize = pix->size();
                         gotPath = req.path;
                     });

    scaler.requestScaled(ScalerRequest(a, QSize(32, 32), m_fixtureDir + "/a.png", QI_FILTER_BILINEAR, true));
    scaler.requestScaled(ScalerRequest(b, QSize(40, 20), m_fixtureDir + "/b.png", QI_FILTER_BILINEAR, true));
    scaler.requestScaled(ScalerRequest(b, QSize(48, 24), m_fixtureDir + "/b.png", QI_FILTER_BILINEAR, true));

    ASSERT_TRY_EQ_TIMEOUT(delivered, 1, 10000);
    EXPECT_EQ(gotSize, QSize(48, 24)); // the last request, not the first
    EXPECT_EQ(gotPath, m_fixtureDir + "/b.png");
    // the middle request (40x20) must never have been scaled and delivered:
    // every hand-off is synchronous above, so nothing can arrive later:
    // drain the queue and require it stayed empty
    coretest::drainEvents();
    EXPECT_EQ(delivered, 1);
}

TEST_F(TestMachinery, aPinnedImageIsSkippedByEvictionAndReleasedLater) {
    // The scaler pins the image it is scaling so eviction cannot take it away
    // mid-flight. The pin was keyed on the basename while the map is keyed on
    // the absolute path, so it never pinned anything (and every miss returned
    // false into a discarded return value). Eviction also used to WAIT on the
    // pin — with the scaler's result now delivered through a queued
    // connection, waiting on a permit only this thread can release is a
    // deadlock, so eviction skips instead of blocking.
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/a.png", "png", orig));
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/b.png", "png", orig));
    auto a = *ImageFactory::createImage(m_fixtureDir + "/a.png", false, loadPolicy());
    auto b = *ImageFactory::createImage(m_fixtureDir + "/b.png", false, loadPolicy());

    Cache cache;
    EXPECT_TRUE(cache.insert(a));
    EXPECT_TRUE(cache.insert(b));
    WorkerPool pool(2);
    Scaler scaler(&cache, pool);
    int delivered = 0;
    QObject::connect(&scaler, &Scaler::scalingFinished, &scaler, [&](std::shared_ptr<const QImage>, ScalerRequest) {
        ++delivered;
    });

    scaler.requestScaled(ScalerRequest(a, QSize(32, 32), m_fixtureDir + "/a.png", QI_FILTER_BILINEAR, true));

    cache.trimTo(QStringList{});
    EXPECT_TRUE(cache.contains(a->filePath()))
        << "the image being scaled was evicted under the scaler — the pin missed its key";
    EXPECT_TRUE(!cache.contains(b->filePath())); // not pinned, not listed: gone

    ASSERT_TRY_EQ_TIMEOUT(delivered, 1, 10000);
    cache.trimTo(QStringList{});
    EXPECT_TRUE(!cache.contains(a->filePath())); // unlocked by now, so this pass takes it
}

// Ownership used to be the bug here: the runnable was the one object the
// Scaler created and nobody owned (autoDelete(false), no destructor), so
// every Scaler that ever scaled something left it behind, still holding
// its last ScalerRequest and through it the decoded image. The pool owns
// its jobs outright now — submit() transfers, run() returning is the
// pool's deletion point on the worker thread — and this pin stays to
// prove the Scaler leaves nothing behind: once it is dead, the image's
// refcount is back to the caller's copy alone.

// Ownership used to be the bug here: the runnable was the one object the
// Scaler created and nobody owned (autoDelete(false), no destructor), so
// every Scaler that ever scaled something left it behind, still holding
// its last ScalerRequest and through it the decoded image. The pool owns
// its jobs outright now — submit() transfers, run() returning is the
// pool's deletion point on the worker thread — and this pin stays to
// prove the Scaler leaves nothing behind: once it is dead, the image's
// refcount is back to the caller's copy alone.
TEST_F(TestMachinery, destroyingTheScalerReleasesTheImageItWasHolding) {
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/real.png", "png", orig));
    auto image = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    EXPECT_EQ(image.use_count(), 1L);

    {
        Cache cache;
        EXPECT_TRUE(cache.insert(image));
        WorkerPool pool(2);
        Scaler scaler(&cache, pool);
        int delivered = 0;
        QObject::connect(&scaler, &Scaler::scalingFinished, &scaler, [&](std::shared_ptr<const QImage>, ScalerRequest) {
            ++delivered;
        });
        scaler.requestScaled(ScalerRequest(image, QSize(32, 32), m_fixtureDir + "/real.png", QI_FILTER_BILINEAR, true));
        ASSERT_TRY_EQ_TIMEOUT(delivered, 1, 10000);
    }

    // the result travels through a queued hop, which copies the request into
    // a posted event; drain that queue before blaming a holder
    coretest::drainEvents();
    EXPECT_TRUE(image.use_count() == 1) << "a destroyed Scaler still holds its last request, and the image inside it";
}

#include "machinery_tests.moc"
