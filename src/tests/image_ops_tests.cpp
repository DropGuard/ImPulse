#include "sourcecontainers/documentsource.h"
#include "utils/fileopresult.h"
#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "components/savejob.h"
#include "sourcecontainers/imagestatic.h"
#include <QBuffer>
#include <QImageWriter>
#include <QDataStream>
#include <utility>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

import impulse.pixels;
import impulse.files;
import impulse.documents;
import impulse.images;

// The save path, and ImageLib's transforms
class TestImageOps : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestImageOps() : EngineStackFixture("image-ops") {
    }
    static SaveJob::Result saveStaticImage(ImageStatic &image, const QString &destination, int quality) {
        SaveJob::Request request;
        request.sourcePath = image.filePath();
        request.destination = destination;
        request.pixels = image.getImage();
        request.sourceDigest = image.sourceDigest();
        request.jpegQuality = quality;
        request.edited = image.isEdited();
        request.replacingSource = QFileInfo(request.sourcePath) == QFileInfo(destination);
        SaveJob job(std::move(request));
        auto result = job.result();
        job.run();
        return result.get().result;
    }
    EngineBridge m_bridge;
    // these tests ARE decoder tests: they decode on the test thread on purpose,
    // so the UI-decode guard is told so once, for the whole fixture
    UiDecodePermit m_decodePermit{"TestImageOps: decoder unit tests decode on the test thread by design"};
};

// tier-1 decodes a large JPEG at screen size via libjpeg DCT scaling, and
// the full-res upgrade rewrites the pixels later; the file's own
// dimensions must survive both — the header knows them before any decode,
// and the title reports them
// upstream issue #653: a 1-bit BMP carries a real color palette, and the
// Mono conversion used to flatten it to Grayscale8 — colored art opened
// as black and white while the folder view (no such conversion) was
// correct. RGB32 keeps the palette AND the scaling workaround.
TEST_F(TestImageOps, monoBitmapPaletteColorsSurviveTheLoad) {
    resetFixture();
    // hand-assembled 1-bit BMP: 8x8, two palette entries (blue, red),
    // alternating pixels. Qt's BMP writer does not do 1-bit, so the
    // fixture is raw bytes — the way machinery_tests writes its EXIF jpeg.
    QByteArray bmp;
    auto u32le = [&bmp](quint32 v) {
        for(unsigned i = 0; i < 4; ++i)
            bmp.append(char((v >> (8 * i)) & 0xFFu));
    };
    auto u16le = [&bmp](quint16 v) {
        const unsigned u = v; // a shifted quint16 promotes to signed int
        bmp.append(char(u & 0xFFu));
        bmp.append(char((u >> 8u) & 0xFFu));
    };
    bmp.append("BM");
    u32le(14 + 40 + 8 + 32); // file size: headers + palette + rows
    u16le(0);
    u16le(0);
    u32le(62); // reserved, pixel data offset
    u32le(40);
    u32le(8);
    u32le(8); // info header size, width, height
    u16le(1);
    u16le(1); // planes, 1 bpp
    u32le(0);
    u32le(32); // BI_RGB, image size
    u32le(0);
    u32le(0);
    u32le(2);
    u32le(0); // ppm, clrUsed=2, clrImportant
    // palette: entry0 blue, entry1 red (B,G,R,reserved)
    bmp.append(char(220));
    bmp.append(char(90));
    bmp.append(char(30));
    bmp.append(char(0));
    bmp.append(char(40));
    bmp.append(char(40));
    bmp.append(char(220));
    bmp.append(char(0));
    // bottom-up rows, alternating 0xAA / 0x55, each padded to 4 bytes
    for(int r = 0; r < 8; ++r) {
        bmp.append(r % 2 == 0 ? char(0xAA) : char(0x55));
        bmp.append(char(0));
        bmp.append(char(0));
        bmp.append(char(0));
    }
    const QString path = m_fixtureDir + "/palette-mono.bmp";
    QFile out(path);
    ASSERT_TRUE(out.open(QIODevice::WriteOnly)) << qPrintable(out.errorString());
    ASSERT_EQ(out.write(bmp), bmp.size());
    out.close();

    auto img = ImageFactory::createImage(path, false, loadPolicy());
    ASSERT_TRUE(img.has_value());
    ASSERT_NE(*img, nullptr);
    auto src = (*img)->getImage();
    ASSERT_NE(src, nullptr);
    EXPECT_TRUE(src->format() != QImage::Format_Mono);
    EXPECT_TRUE(src->format() != QImage::Format_Grayscale8);
    EXPECT_EQ(src->pixelColor(0, 0), QColor(30, 90, 220));
    EXPECT_EQ(src->pixelColor(1, 0), QColor(220, 40, 40));
}

TEST_F(TestImageOps, originalSizeSurvivesTheScaledTier) {
    resetFixture();
    QImage big(4000, 3000, QImage::Format_RGB32);
    big.fill(Qt::red);
    const QString path = m_fixtureDir + "/big.jpg";
    QImageWriter w(path, "jpg");
    ASSERT_TRUE(w.write(big)) << qPrintable(w.errorString());

    auto scaledImg = ImageFactory::createImage(path, true, loadPolicy());
    ASSERT_TRUE(scaledImg.has_value());
    ASSERT_NE(*scaledImg, nullptr);
    EXPECT_TRUE((*scaledImg)->isScaledResult());
    EXPECT_EQ((*scaledImg)->originalSize(), QSize(4000, 3000));
    EXPECT_TRUE((*scaledImg)->size().width() < 4000);

    auto fullImg = ImageFactory::createImage(path, false, loadPolicy());
    ASSERT_TRUE(fullImg.has_value());
    ASSERT_NE(*fullImg, nullptr);
    EXPECT_TRUE(!(*fullImg)->isScaledResult());
    EXPECT_EQ((*fullImg)->size(), QSize(4000, 3000));
    EXPECT_EQ((*fullImg)->originalSize(), QSize(4000, 3000));
}

// Capture is the boundary, not the later decode: reusing the name must not
// substitute pixels, classification or a lazily fetched file stamp. Do not
// inspect Source::fileInfo until the original has already moved away.
TEST_F(TestImageOps, capturedStaticImageKeepsItsPixelsAndIdentityAfterPathRemovalOrReplacement) {
    for(bool replacePath : {false, true}) {
        SCOPED_TRACE(replacePath ? "replaced path" : "missing path");
        resetFixture();
        const QString path = m_fixtureDir + QStringLiteral("/原图.png");
        const QString moved = m_fixtureDir + QStringLiteral("/移走的原图.png");
        const LoadPolicy policy = loadPolicy();
        QImage original(37, 23, QImage::Format_RGB32);
        original.fill(QColor(20, 70, 180));
        original.setPixelColor(3, 5, QColor(240, 30, 90));
        ASSERT_TRUE(original.save(path, "PNG"));
        const QDateTime originalModified = QDateTime::fromSecsSinceEpoch(1'600'000'000);
        {
            QFile stamp(path);
            ASSERT_TRUE(stamp.open(QIODevice::ReadWrite));
            ASSERT_TRUE(stamp.setFileTime(originalModified, QFileDevice::FileModificationTime));
        }
        const qint64 originalBytes = QFileInfo(path).size();
        ASSERT_EQ(QFileInfo(path).lastModified(), originalModified);
        const QString relativePath = QDir::current().relativeFilePath(path);
        const QString capturedPath = QFileInfo(relativePath).absoluteFilePath();
        auto source = DocumentInput::capture(relativePath, policy);
        ASSERT_TRUE(source.has_value());

        ASSERT_TRUE(QFile::rename(path, moved));
        ASSERT_FALSE(QFile::exists(path));
        if(replacePath) {
            QImage impostor(9, 11, QImage::Format_RGB32);
            impostor.fill(Qt::green);
            ASSERT_TRUE(impostor.save(path, "BMP")); // deliberately not the suffix's format
            const QDateTime impostorModified = originalModified.addSecs(600);
            {
                QFile stamp(path);
                ASSERT_TRUE(stamp.open(QIODevice::ReadWrite));
                ASSERT_TRUE(stamp.setFileTime(impostorModified, QFileDevice::FileModificationTime));
            }
            ASSERT_NE(QFileInfo(path).size(), originalBytes);
            ASSERT_EQ(QFileInfo(path).lastModified(), impostorModified);
        }

        EXPECT_TRUE(source->fileInfo.isAbsolute());
        EXPECT_EQ(source->fileInfo.absoluteFilePath(), capturedPath);
        EXPECT_EQ(source->fileInfo.size(), originalBytes);
        EXPECT_EQ(source->fileInfo.lastModified(), originalModified);
        EXPECT_EQ(source->bytes.size(), originalBytes);
        const auto info = DocumentInput::inspect(*source, policy);
        EXPECT_EQ(info.type, DocumentType::STATIC);
        EXPECT_EQ(info.format, QStringLiteral("png"));
        EXPECT_EQ(info.mimeType.name(), QStringLiteral("image/png"));
        EXPECT_EQ(info.exifOrientation, int(QImageIOHandler::TransformationNone));
        EXPECT_EQ(info.fileInfo.absoluteFilePath(), capturedPath);
        EXPECT_EQ(info.fileInfo.size(), originalBytes);
        EXPECT_EQ(info.fileInfo.lastModified(), originalModified);

        QByteArray retained = source->bytes;
        ASSERT_FALSE(retained.isDetached());
        auto image = ImageFactory::createImage(std::move(*source), false, policy);
        source.reset(); // no test-owned Source may keep the shared bytes alive
        ASSERT_TRUE(image.has_value());
        ASSERT_NE(*image, nullptr);
        EXPECT_EQ((*image)->type(), DocumentType::STATIC);
        EXPECT_EQ((*image)->filePath(), capturedPath);
        EXPECT_EQ((*image)->fileSize(), originalBytes);
        EXPECT_EQ((*image)->lastModified(), originalModified);
        EXPECT_EQ((*image)->size(), original.size());
        EXPECT_EQ((*image)->originalSize(), original.size());
        ASSERT_NE((*image)->getImage(), nullptr);
        EXPECT_EQ(*(*image)->getImage(), original);
        const auto still = std::dynamic_pointer_cast<ImageStatic>(*image);
        ASSERT_TRUE(still);
        EXPECT_EQ(still->sourceDigest(), DocumentInput::digestOf(retained));
        EXPECT_TRUE(retained.isDetached()) << "the live image retained its compressed source";
    }
}

// Reading bytes in a test has to fail the test when the read does not
// happen: QFile::open is nodiscard, and ignoring that would let an empty
// QByteArray compare equal to another empty one and pass
static QByteArray readBytes(const QString &path) {
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly))
        qFatal("cannot open %s", qPrintable(path));
    return f.readAll();
}

// The overwrite is atomic now (QSaveFile: unique temp in the same directory,
// rename on commit), so there is no backup file to look for — what replaces
// that assertion is stronger: the directory must contain the destination and
// nothing else, before and after, and a failed write must leave the original
// byte-identical with no residue.
TEST_F(TestImageOps, saveWithBackupOverwritesAndRestores) {
    resetFixture();
    const QString dest = m_fixtureDir + "/saved.png";
    // the fixture directory holds other files, so "no residue" is asserted
    // as "the set of names did not grow", not as an exact listing
    auto filesHere = [this]() {
        return QDir(m_fixtureDir).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    };

    QImage first(8, 8, QImage::Format_RGB32);
    first.fill(Qt::blue);
    EXPECT_TRUE(first.save(dest, "PNG"));
    const QByteArray firstBytes = readBytes(dest);
    const QStringList before = filesHere();

    // a successful overwrite: new content, and not one extra name
    QImage second(8, 8, QImage::Format_RGB32);
    second.fill(Qt::green);
    EXPECT_TRUE(FileOperations::saveWithBackup(second, dest, 95));
    EXPECT_TRUE(readBytes(dest) != firstBytes) << "the overwrite did not change the file";
    EXPECT_EQ(filesHere(), before);

    // a write that cannot happen at all (no encoder for this suffix) must
    // leave the original exactly as it was, and leave no temporary behind:
    // QSaveFile names its temp uniquely, so a leftover would be a new name
    QImage third(8, 8, QImage::Format_RGB32);
    third.fill(Qt::red);
    const QString odd = m_fixtureDir + "/saved.unknownsuffix";
    EXPECT_TRUE(QFile::copy(dest, odd));
    const QByteArray oddBytesBefore = readBytes(odd);
    const QStringList beforeFailure = filesHere();

    EXPECT_TRUE(!FileOperations::saveWithBackup(third, odd, 95)) << "an unsupported format reported success";
    EXPECT_EQ(readBytes(odd), oddBytesBefore);
    EXPECT_EQ(filesHere(), beforeFailure);
}

// A rejected overwrite preserves the existing bytes and listing identity
// through the next watcher publication.
TEST_F(TestImageOps, failedOverwriteKeepsTheExistingRowAndBytes) {
    // The premise "a file that refuses reopen-for-write" is empirical: the
    // read-only attribute refuses it on Windows, a 0600 file refuses it on
    // POSIX, and root reopens either — the probe answers for whichever host
    // is running, so no compile-time assumption speaks for the other side.
    const coretest::Capability readOnly = coretest::readOnlyFiles();
    if(!readOnly.ok)
        GTEST_SKIP() << qPrintable(readOnly.reason);
    resetFixture();
    DirectoryManager dm{m_bridge};
    EXPECT_TRUE(dm.setDirectory(m_fixtureDir));
    ASSERT_TRY_EQ_TIMEOUT(dm.fileCount(), 3UL, 10000);

    const QString dest = m_fixtureDir + "/img1.jpg";
    const int row = dm.indexOfFile(dest);
    EXPECT_TRUE(row >= 0) << qPrintable(QStringLiteral("precondition broken: ") + dest + " is not in the listing");
    const QByteArray original = readBytes(dest);
    const quint64 id = dm.fileEntryAt(row).id;
    bool replaced = false;
    QObject::connect(&dm, &DirectoryManager::listingChanged, &dm, [&] {
        replaced |= dm.fileEntryAt(dm.indexOfFile(dest)).id != id;
    });

    // Reject a read-only destination while its directory remains writable.
    EXPECT_TRUE(QFile::setPermissions(dest, QFileDevice::ReadOwner));
    QImage replacement(8, 8, QImage::Format_RGB32);
    replacement.fill(Qt::red);
    EXPECT_TRUE(!FileOperations::saveWithBackup(replacement, dest, 95))
        << "a save into a read-only file reported success";

    EXPECT_EQ(readBytes(dest), original);
    EXPECT_EQ(dm.indexOfFile(dest), row);
    // The row must still describe the preserved file.
    EXPECT_EQ(dm.fileEntryAt(row).size, static_cast<std::uintmax_t>(original.size()));

    // A later publication must still contain the original row identity.
    makeFile("fence.jpg");
    ASSERT_TRY_TRUE_TIMEOUT(dm.containsFile(m_fixtureDir + "/fence.jpg"), 10000);
    EXPECT_FALSE(replaced);
    assertMirrorMatchesEngineExport(m_bridge, dm);
    EXPECT_EQ(dm.fileCount(), 4UL);

    EXPECT_TRUE(QFile::setPermissions(dest, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
}

// Failure preserves both files and keeps the unsaved in-memory draft.
TEST_F(TestImageOps, failedSaveToAnotherPathDoesNotTouchTheOriginal) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/orig.png", "png", QSize(24, 24)));
    QFile orig(m_fixtureDir + "/orig.png");
    EXPECT_TRUE(orig.open(QIODevice::ReadOnly));
    const QByteArray origBefore = orig.readAll();
    orig.close();
    const QByteArray targetBefore("ORIGINAL TARGET CONTENTS");
    {
        QFile t(m_fixtureDir + "/target.xyz");
        EXPECT_TRUE(t.open(QIODevice::WriteOnly));
        t.write(targetBefore);
    }

    auto loaded = ImageFactory::createImage(m_fixtureDir + "/orig.png", false, loadPolicy());
    ASSERT_TRUE(loaded.has_value());
    auto image = std::dynamic_pointer_cast<ImageStatic>(*loaded);
    ASSERT_NE(image, nullptr);
    ASSERT_NE(image->getImage(), nullptr);
    const QImage draft = image->getImage()->copy(0, 0, 8, 8);
    const auto edited = image->editedCopy(image->filePath(), std::make_shared<const QImage>(draft));
    ASSERT_TRUE(edited);
    EXPECT_EQ(saveStaticImage(*edited, m_fixtureDir + "/target.xyz", 95), SaveJob::Result::Failed);
    EXPECT_TRUE(edited->isEdited());
    EXPECT_EQ(*edited->getImage(), draft);

    QFile after(m_fixtureDir + "/orig.png");
    EXPECT_TRUE(after.open(QIODevice::ReadOnly));
    EXPECT_EQ(after.readAll(), origBefore);
    after.close();
    QFile target(m_fixtureDir + "/target.xyz");
    EXPECT_TRUE(target.open(QIODevice::ReadOnly));
    EXPECT_EQ(target.readAll(), targetBefore);
    EXPECT_EQ(int(QDir(m_fixtureDir).entryList(QStringList() << QStringLiteral("target.xyz_*"), QDir::Files).size()),
              0);
}

TEST_F(TestImageOps, imageStaticSaveRoundTripAndQuality) {
    resetFixture();
    FreshSettings fresh;

    QImage img(64, 64, QImage::Format_RGB32);
    quint32 seed = 42;
    for(int y = 0; y < 64; ++y)
        for(int x = 0; x < 64; ++x) {
            seed = seed * 1103515245u + 12345u;
            img.setPixel(x, y, QColor(int((seed >> 16u) & 0xffu), int((seed >> 8u) & 0xffu), int(seed & 0xffu)).rgb());
        }
    QString saveDir = m_fixtureDir + "/savedir";
    EXPECT_TRUE(QDir().mkpath(saveDir));
    QString srcPath = saveDir + "/noise-src.png";
    EXPECT_TRUE(img.save(srcPath, "PNG"));

    auto loaded = ImageFactory::createImage(srcPath, false, loadPolicy());
    ASSERT_TRUE(loaded.has_value());
    ASSERT_NE(*loaded, nullptr);
    auto imgStatic = std::dynamic_pointer_cast<ImageStatic>(*loaded);
    ASSERT_NE(imgStatic, nullptr);
    ASSERT_NE(imgStatic->getImage(), nullptr);

    EXPECT_EQ(saveStaticImage(*imgStatic, saveDir + "/round.png", 95), SaveJob::Result::Saved);
    EXPECT_TRUE(QFile::exists(saveDir + "/round.png"));
    auto savedAgain = ImageFactory::createImage(saveDir + "/round.png", false, loadPolicy());
    ASSERT_TRUE(savedAgain.has_value());
    ASSERT_NE(*savedAgain, nullptr);
    auto reloaded = *savedAgain;
    ASSERT_NE(reloaded->getImage(), nullptr);
    EXPECT_EQ(reloaded->getImage()->size(), img.size());
    EXPECT_EQ(*reloaded->getImage(), img);
    EXPECT_EQ(static_cast<int>(QDir(saveDir).entryList(QDir::Files).size()), 2);

    EXPECT_EQ(saveStaticImage(*imgStatic, saveDir + "/q10.jpg", 10), SaveJob::Result::Saved);
    qlonglong small = QFileInfo(saveDir + "/q10.jpg").size();
    EXPECT_EQ(saveStaticImage(*imgStatic, saveDir + "/q95.jpg", 95), SaveJob::Result::Saved);
    qlonglong big = QFileInfo(saveDir + "/q95.jpg").size();
    EXPECT_TRUE(small < big) << "q10 jpeg should be smaller than q95 for noise";
    EXPECT_EQ(saveStaticImage(*imgStatic, saveDir + "/q10.jpg", 10), SaveJob::Result::Saved);
    EXPECT_EQ(static_cast<int>(QDir(saveDir).entryList(QDir::Files).size()), 4);
}

TEST_F(TestImageOps, scalingRoutesFastAndPixelArtToQtAndResamplesPaddedRows) {
    QRgb rows[7][12] = {};
    auto src = std::make_shared<QImage>(reinterpret_cast<uchar *>(rows), 9, 7, sizeof(rows[0]), QImage::Format_RGB32);
    for(int y = 0; y < src->height(); ++y)
        for(int x = 0; x < src->width(); ++x)
            src->setPixel(x, y, qRgb(x * 29, y * 37, x == y ? 255 : 0));
    const auto packed = std::make_shared<const QImage>(src->copy());
    for(QSize size : {QSize(4, 3), QSize(19, 13)}) {
        const QImage fast = src->scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        EXPECT_EQ(*ImageLib::scaled(src, size, QI_FILTER_NEAREST), src->scaled(size));
        EXPECT_EQ(*ImageLib::scaled(src, size, QI_FILTER_BILINEAR), fast);
        const auto result = ImageLib::scaled(src, size, QI_FILTER_HIGH_QUALITY);
        ASSERT_EQ(result->size(), size);
        EXPECT_NE(*result, fast);
        EXPECT_EQ(*result, *ImageLib::scaled(packed, size, QI_FILTER_HIGH_QUALITY));
    }
    EXPECT_TRUE(ImageLib::scaled(src, QSize(-1, 2), QI_FILTER_HIGH_QUALITY)->isNull());
    EXPECT_EQ(*ImageLib::scaled(src, src->size(), QI_FILTER_HIGH_QUALITY_SHARPEN), *packed);
}

TEST_F(TestImageOps, sharpeningIncreasesContrastOnlyOnOpaqueReductions) {
    auto src = std::make_shared<QImage>(80, 40, QImage::Format_RGB32);
    for(int y = 0; y < src->height(); ++y)
        for(int x = 0; x < src->width(); ++x) {
            const int level = x < 40 ? 80 : 170;
            src->setPixel(x, y, qRgb(level, level, level));
        }
    auto transparent = std::make_shared<QImage>(src->convertToFormat(QImage::Format_ARGB32_Premultiplied));
    for(int y = 0; y < src->height(); ++y)
        transparent->setPixel(0, y, 0);

    const QSize smaller(40, 20);
    const QSize larger(160, 80);
    for(auto [plain, sharpen] : {std::pair{QI_FILTER_BILINEAR, QI_FILTER_BILINEAR_SHARPEN},
                                 std::pair{QI_FILTER_HIGH_QUALITY, QI_FILTER_HIGH_QUALITY_SHARPEN}}) {
        const auto normal = ImageLib::scaled(src, smaller, plain);
        const auto sharp = ImageLib::scaled(src, smaller, sharpen);
        ASSERT_EQ(normal->size(), smaller);
        ASSERT_EQ(sharp->size(), smaller);
        EXPECT_LT(qRed(sharp->pixel(19, 10)), qRed(normal->pixel(19, 10)));
        EXPECT_GT(qRed(sharp->pixel(20, 10)), qRed(normal->pixel(20, 10)));
        EXPECT_EQ(*ImageLib::scaled(src, larger, sharpen), *ImageLib::scaled(src, larger, plain));
        EXPECT_EQ(*ImageLib::scaled(transparent, smaller, sharpen), *ImageLib::scaled(transparent, smaller, plain));
    }
}

TEST_F(TestImageOps, resampledAlphaStaysPremultiplied) {
    auto src = std::make_shared<QImage>(17, 3, QImage::Format_ARGB32);
    src->fill(Qt::transparent);
    for(int y = 0; y < src->height(); ++y) {
        src->setPixel(6, y, qRgba(255, 0, 0, 128));
        src->setPixel(7, y, qRgba(0, 255, 0, 255));
    }
    for(auto filter : {QI_FILTER_BILINEAR_SHARPEN, QI_FILTER_HIGH_QUALITY, QI_FILTER_HIGH_QUALITY_SHARPEN}) {
        for(QSize size : {QSize(9, 2), QSize(37, 5)}) {
            auto dst = ImageLib::scaled(src, size, filter);
            ASSERT_EQ(dst->size(), size);
            const QImage premultiplied = dst->convertToFormat(QImage::Format_ARGB32_Premultiplied);
            for(int x = 0; x < size.width(); ++x) {
                const auto pixel = premultiplied.pixel(x, 0);
                EXPECT_LE(qRed(pixel), qAlpha(pixel));
                EXPECT_LE(qGreen(pixel), qAlpha(pixel));
                EXPECT_EQ(qBlue(pixel), 0);
            }
        }
    }
}

TEST_F(TestImageOps, resamplingExpandsThePalette) {
    QImage indexed(16, 16, QImage::Format_Indexed8);
    indexed.setColorTable({qRgb(0, 0, 0), qRgb(255, 255, 255)});
    for(int y = 0; y < 16; ++y)
        for(int x = 0; x < 16; ++x)
            indexed.setPixel(x, y, (x + y) % 2);
    auto dst = ImageLib::scaled(std::make_shared<const QImage>(indexed), QSize(8, 8), QI_FILTER_HIGH_QUALITY);
    ASSERT_NE(dst, nullptr);
    EXPECT_TRUE(!dst->isNull());
    EXPECT_EQ(dst->size(), QSize(8, 8));
    EXPECT_TRUE(dst->format() == QImage::Format_RGB32 || dst->format() == QImage::Format_ARGB32);
}

TEST_F(TestImageOps, editedCopyKeepsTheDecodedOriginalAndItsDigest) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/es.png", "png", QSize(8, 8)));
    auto img = ImageFactory::createImage(m_fixtureDir + "/es.png", false, loadPolicy());
    ASSERT_TRUE(img.has_value());
    auto es = std::dynamic_pointer_cast<ImageStatic>(*img);
    ASSERT_NE(es, nullptr);
    ASSERT_NE(es->getImage(), nullptr);
    const auto digest = DocumentInput::sourceDigest(es->filePath());
    ASSERT_FALSE(digest.isEmpty());
    EXPECT_EQ(es->sourceDigest(), digest);
    auto edit = std::make_shared<const QImage>(es->getImage()->copy(QRect(0, 0, 4, 4)));
    const auto edited = es->editedCopy(es->filePath(), edit);
    ASSERT_TRUE(edited);
    EXPECT_TRUE(edited->isEdited());
    EXPECT_EQ(edited->getImage(), edit);
    EXPECT_EQ(edited->getSourceImage(), es->getImage());
    EXPECT_EQ(edited->sourceDigest(), digest);
    EXPECT_FALSE(es->isEdited());
    EXPECT_EQ(es->getImage()->size(), QSize(8, 8));
}

TEST_F(TestImageOps, imageStaticLoadsCapturedIcoLayersByWidthAndKeepsTheFirstTie) {
    resetFixture();
    // ICONDIR + ICONDIRENTRY are little-endian; each payload is a PNG we
    // encode here, so neither an external fixture generator nor QIcon(path)
    // can provide the result after the original name has been removed.
    auto encodeIco = [](const QList<QImage> &layers) -> std::optional<QByteArray> {
        QList<QByteArray> pngs;
        for(const QImage &layer : layers) {
            QByteArray png;
            QBuffer buffer(&png);
            if(!buffer.open(QIODevice::WriteOnly) || !layer.save(&buffer, "PNG"))
                return std::nullopt;
            buffer.close();
            pngs.append(std::move(png));
        }
        QByteArray ico;
        QDataStream directory(&ico, QIODevice::WriteOnly);
        directory.setByteOrder(QDataStream::LittleEndian);
        directory << quint16(0) << quint16(1) << static_cast<quint16>(layers.size());
        quint32 offset = 6u + 16u * static_cast<quint32>(layers.size());
        for(qsizetype i = 0; i < layers.size(); ++i) {
            const QSize size = layers.at(i).size();
            directory << static_cast<quint8>(size.width()) << static_cast<quint8>(size.height()) << quint8(0)
                      << quint8(0) << quint16(1) << quint16(32) << static_cast<quint32>(pngs.at(i).size()) << offset;
            offset += static_cast<quint32>(pngs.at(i).size());
        }
        if(directory.status() != QDataStream::Ok)
            return std::nullopt;
        for(const QByteArray &png : pngs)
            ico.append(png);
        return ico;
    };
    struct IcoCase {
        IcoCase(const char *description, QList<QSize> layerSizes, qsizetype selectedLayer)
            : name(description), sizes(std::move(layerSizes)), selected(selectedLayer) {
        }

        const char *name;
        QList<QSize> sizes;
        qsizetype selected;
    };
    const IcoCase cases[] = {
        {"16/32/64 layers, maximum is not the last entry", {QSize(16, 16), QSize(64, 64), QSize(32, 32)}, 1},
        {"width outranks area", {QSize(16, 16), QSize(32, 64), QSize(64, 16)}, 2},
        {"first equal-width entry wins", {QSize(16, 16), QSize(64, 16), QSize(64, 64)}, 1},
    };
    const QColor colors[] = {QColor(210, 30, 70), QColor(40, 170, 90), QColor(50, 80, 220)};
    const LoadPolicy policy = loadPolicy();
    for(const IcoCase &testCase : cases) {
        SCOPED_TRACE(testCase.name);
        QList<QImage> layers;
        for(qsizetype i = 0; i < testCase.sizes.size(); ++i) {
            QImage layer(testCase.sizes.at(i), QImage::Format_ARGB32);
            layer.fill(colors[i]);
            layers.append(std::move(layer));
        }
        const auto ico = encodeIco(layers);
        ASSERT_TRUE(ico.has_value());
        const QString path = m_fixtureDir + "/app.ico";
        {
            QFile file(path);
            ASSERT_TRUE(file.open(QIODevice::WriteOnly));
            ASSERT_EQ(file.write(*ico), ico->size());
        }
        auto source = DocumentInput::capture(path, policy);
        ASSERT_TRUE(source.has_value());
        ASSERT_TRUE(QFile::remove(path));
        const auto info = DocumentInput::inspect(*source, policy);
        EXPECT_EQ(info.type, DocumentType::STATIC);
        EXPECT_EQ(info.format, QStringLiteral("ico"));
        QByteArray retained = source->bytes;
        ASSERT_FALSE(retained.isDetached());
        auto image = ImageFactory::createImage(std::move(*source), false, policy);
        source.reset();
        ASSERT_TRUE(image.has_value());
        ASSERT_NE(*image, nullptr);
        EXPECT_EQ((*image)->type(), DocumentType::STATIC);
        EXPECT_EQ((*image)->filePath(), path);
        const QSize expectedSize = testCase.sizes.at(testCase.selected);
        ASSERT_EQ((*image)->size(), expectedSize);
        EXPECT_EQ((*image)->originalSize(), expectedSize);
        const auto pixels = (*image)->getImage();
        ASSERT_NE(pixels, nullptr);
        ASSERT_FALSE(pixels->isNull());
        EXPECT_EQ(pixels->pixelColor(0, 0), colors[testCase.selected]);
        EXPECT_EQ(pixels->pixelColor(expectedSize.width() / 2, expectedSize.height() / 2), colors[testCase.selected]);
        EXPECT_TRUE(retained.isDetached());
    }
}

TEST_F(TestImageOps, imageLibTransformsFollowTheConventions) {
    QImage src(2, 3, QImage::Format_RGB32);
    for(int y = 0; y < 3; ++y)
        for(int x = 0; x < 2; ++x)
            src.setPixel(x, y, qRgb(0, x, y + 1));
    auto S = [&src]() {
        return std::make_shared<const QImage>(src);
    };
    auto px = [](const std::unique_ptr<const QImage> &im, int x, int y) {
        return im->pixel(x, y);
    };
    auto r90 = ImageLib::rotated(S(), 90);
    EXPECT_EQ(r90->size(), QSize(3, 2));
    EXPECT_EQ(px(r90, 2, 0), qRgb(0, 0, 1));
    EXPECT_EQ(px(r90, 2, 1), qRgb(0, 1, 1));
    EXPECT_EQ(px(r90, 0, 0), qRgb(0, 0, 3));
    auto r180 = ImageLib::rotated(S(), 180);
    EXPECT_EQ(r180->size(), QSize(2, 3));
    EXPECT_EQ(px(r180, 0, 0), qRgb(0, 1, 3));
    EXPECT_EQ(px(r180, 1, 2), qRgb(0, 0, 1));
    auto r270 = ImageLib::rotated(S(), 270);
    EXPECT_EQ(r270->size(), QSize(3, 2));
    EXPECT_EQ(px(r270, 0, 0), qRgb(0, 1, 1));
    EXPECT_EQ(px(r270, 0, 1), qRgb(0, 0, 1));
    EXPECT_EQ(px(r270, 2, 0), qRgb(0, 1, 3));
    auto fh = ImageLib::flippedH(S());
    EXPECT_EQ(px(fh, 0, 0), qRgb(0, 1, 1));
    EXPECT_EQ(px(fh, 1, 0), qRgb(0, 0, 1));
    auto fv = ImageLib::flippedV(S());
    EXPECT_EQ(px(fv, 0, 0), qRgb(0, 0, 3));
    EXPECT_EQ(px(fv, 0, 2), qRgb(0, 0, 1));
    auto crop = ImageLib::cropped(S(), QRect(1, 1, 1, 2));
    EXPECT_EQ(crop->size(), QSize(1, 2));
    EXPECT_EQ(px(crop, 0, 0), qRgb(0, 1, 2));
    // a rect that does not fit is refused with an empty image rather than
    // silently clipped, so callers can tell the two apart
    auto badCrop = ImageLib::cropped(S(), QRect(1, 1, 2, 2));
    EXPECT_TRUE(badCrop->isNull());

    // exifRotated takes the code QImageReader::transformation() reports —
    // QImageIOHandler::Transformation, a flag set — and NOT raw EXIF 1-8.
    // The name says orientation, which is how a reader ends up typing the
    // wrong table into the switch. Spelled by name here so a misaligned
    // case is a failure rather than a shared misunderstanding of an integer.
    using T = QImageIOHandler::Transformation;
    auto E = [&](T code) {
        auto immutable = ImageLib::exifRotated(std::make_unique<const QImage>(src), int(code));
        auto mutablePixels = ImageLib::exifRotated(std::make_unique<QImage>(src), int(code));
        EXPECT_EQ(*mutablePixels, *immutable);
        return immutable;
    };
    EXPECT_EQ(*E(T::TransformationNone), src);
    EXPECT_EQ(*E(T::TransformationMirror), *ImageLib::flippedH(S()));
    EXPECT_EQ(*E(T::TransformationFlip), *ImageLib::flippedV(S()));
    EXPECT_EQ(*E(T::TransformationRotate180), *ImageLib::rotated(S(), 180));
    EXPECT_EQ(*E(T::TransformationRotate90), *ImageLib::rotated(S(), 90));

    // the combined codes mean "then" in the order Qt applies them: the flag
    // names say a mirror/flip precedes the rotation, and that is what the
    // switch does. QImage has no transform that produces this from the flags
    // alone, so the composition is spelled out here rather than trusted.
    QImage mirrorThen90 = src.flipped(Qt::Horizontal).transformed(QTransform().rotate(90), Qt::SmoothTransformation);
    EXPECT_EQ(*E(T::TransformationMirrorAndRotate90), mirrorThen90);
    QImage flipThen90 = src.flipped(Qt::Vertical).transformed(QTransform().rotate(90), Qt::SmoothTransformation);
    EXPECT_EQ(*E(T::TransformationFlipAndRotate90), flipThen90);
    EXPECT_EQ(*E(T::TransformationRotate270), *ImageLib::rotated(S(), -90));
}

TEST_F(TestImageOps, orientationPreservesOwnershipForNoOpAndReturnsAnImageForNullInput) {
    for(const int orientation : {int(QImageIOHandler::TransformationNone), -1, 8}) {
        SCOPED_TRACE(orientation);
        auto mutablePixels = std::make_unique<QImage>(2, 3, QImage::Format_RGB32);
        mutablePixels->fill(Qt::red);
        const auto *mutableAddress = mutablePixels.get();
        auto mutableResult = ImageLib::exifRotated(std::move(mutablePixels), orientation);
        EXPECT_EQ(mutableResult.get(), mutableAddress);
        EXPECT_EQ(mutableResult->pixelColor(0, 0), QColor(Qt::red));

        auto immutablePixels = std::make_unique<const QImage>(*mutableResult);
        const auto *immutableAddress = immutablePixels.get();
        auto immutableResult = ImageLib::exifRotated(std::move(immutablePixels), orientation);
        EXPECT_EQ(immutableResult.get(), immutableAddress);
        EXPECT_EQ(*immutableResult, *mutableResult);
    }
    for(int orientation = 0; orientation < 8; ++orientation) {
        SCOPED_TRACE(orientation);
        auto mutableResult = ImageLib::exifRotated(std::unique_ptr<QImage>{}, orientation);
        ASSERT_NE(mutableResult, nullptr);
        EXPECT_TRUE(mutableResult->isNull());
        auto immutableResult = ImageLib::exifRotated(std::unique_ptr<const QImage>{}, orientation);
        ASSERT_NE(immutableResult, nullptr);
        EXPECT_TRUE(immutableResult->isNull());
    }
}

TEST_F(TestImageOps, capturedExifAndPixelsIgnoreAReplacementAndTagsStayCached) {
#ifndef USE_EXIV2
    GTEST_SKIP() << "built without Exiv2: the metadata path is compiled out";
#else
    resetFixture();
    const QString path = m_fixtureDir + QStringLiteral("/旋转原图.jpg");
    const QString moved = m_fixtureDir + QStringLiteral("/已捕获的原图.jpg");
    const LoadPolicy policy = loadPolicy();
    QImage original(40, 24, QImage::Format_RGB32);
    original.fill(QColor(190, 20, 40));
    for(int y = 0; y < original.height(); ++y)
        for(int x = original.width() / 2; x < original.width(); ++x)
            original.setPixelColor(x, y, QColor(20, 70, 210));
    // Exiv2's narrow filename IO is not the input boundary under test.
    // Author at ASCII names, then make capture consume the Chinese paths.
    const QString jpegFixture = m_fixtureDir + "/metadata-fixture.jpg";
    ASSERT_TRUE(original.save(jpegFixture, "JPEG", 95));
    {
        auto metadata = Exiv2::ImageFactory::open(jpegFixture.toStdString());
        ASSERT_NE(metadata.get(), nullptr);
        metadata->readMetadata();
        metadata->exifData()["Exif.Image.Make"] = "Snapshot Camera";
        metadata->exifData()["Exif.Image.Model"] = "Original Model";
        metadata->exifData()["Exif.Image.DateTime"] = "2024:01:02 03:04:05";
        metadata->exifData()["Exif.Image.Orientation"] = uint16_t(6);
        metadata->exifData()["Exif.Photo.ISOSpeedRatings"] = uint16_t(125);
        metadata->writeMetadata();
    }
    ASSERT_TRUE(QFile::rename(jpegFixture, path));
    const QDateTime originalModified = QDateTime::fromSecsSinceEpoch(1'600'000'000);
    {
        QFile stamp(path);
        ASSERT_TRUE(stamp.open(QIODevice::ReadWrite));
        ASSERT_TRUE(stamp.setFileTime(originalModified, QFileDevice::FileModificationTime));
    }
    const qint64 originalBytes = QFileInfo(path).size();
    ASSERT_EQ(QFileInfo(path).lastModified(), originalModified);
    QImage decodedOriginal;
    {
        QImageReader reader(path, "jpg");
        reader.setAutoTransform(false);
        ASSERT_TRUE(reader.read(&decodedOriginal)) << qPrintable(reader.errorString());
    }
    ASSERT_EQ(decodedOriginal.size(), original.size());
    const QImage expected = decodedOriginal.transformed(QTransform().rotate(90), Qt::SmoothTransformation);
    auto source = DocumentInput::capture(path, policy);
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(QFile::rename(path, moved));
    ASSERT_TRUE(QFile::remove(moved));

    QImage impostor(9, 13, QImage::Format_RGB32);
    impostor.fill(Qt::green);
    const QString pngFixture = m_fixtureDir + "/metadata-fixture.png";
    ASSERT_TRUE(impostor.save(pngFixture, "PNG"));
    {
        auto metadata = Exiv2::ImageFactory::open(pngFixture.toStdString());
        ASSERT_NE(metadata.get(), nullptr);
        metadata->readMetadata();
        metadata->exifData()["Exif.Image.Make"] = "Replacement Camera";
        metadata->exifData()["Exif.Image.Model"] = "Replacement Model";
        metadata->exifData()["Exif.Image.DateTime"] = "2030:06:07 08:09:10";
        metadata->exifData()["Exif.Image.Orientation"] = uint16_t(3);
        metadata->exifData()["Exif.Photo.ISOSpeedRatings"] = uint16_t(800);
        metadata->writeMetadata();
    }
    ASSERT_TRUE(QFile::rename(pngFixture, path));
    {
        QFile stamp(path);
        ASSERT_TRUE(stamp.open(QIODevice::ReadWrite));
        ASSERT_TRUE(stamp.setFileTime(originalModified.addSecs(600), QFileDevice::FileModificationTime));
    }
    ASSERT_EQ(QImageReader::imageFormat(path), QByteArrayLiteral("png"));
    ASSERT_NE(QFileInfo(path).size(), originalBytes);

    const auto info = DocumentInput::inspect(*source, policy);
    EXPECT_EQ(info.type, DocumentType::STATIC);
    EXPECT_EQ(info.format, QStringLiteral("jpg"));
    EXPECT_EQ(info.mimeType.name(), QStringLiteral("image/jpeg"));
    EXPECT_EQ(info.exifOrientation, int(QImageIOHandler::TransformationRotate90));
    EXPECT_EQ(info.fileInfo.absoluteFilePath(), path);
    EXPECT_EQ(info.fileInfo.size(), originalBytes);
    EXPECT_EQ(info.fileInfo.lastModified(), originalModified);
    const int readsAfterConstruction = DocumentInput::guiThreadExifReads();
    const auto tags = info.exifTags;
    EXPECT_EQ(tags.value(QStringLiteral("Make")), QStringLiteral("Snapshot Camera"));
    EXPECT_EQ(tags.value(QStringLiteral("Model")), QStringLiteral("Original Model"));
    EXPECT_EQ(tags.value(QStringLiteral("Date/Time")), QStringLiteral("2024:01:02 03:04:05"));
    EXPECT_EQ(tags.value(QStringLiteral("ISO Speed ratings")), QStringLiteral("125"));
    EXPECT_EQ(DocumentInput::guiThreadExifReads(), readsAfterConstruction);

    QByteArray retained = source->bytes;
    ASSERT_FALSE(retained.isDetached());
    auto image = ImageFactory::createImage(std::move(*source), false, policy);
    source.reset();
    ASSERT_TRUE(image.has_value());
    ASSERT_NE(*image, nullptr);
    EXPECT_EQ((*image)->type(), DocumentType::STATIC);
    EXPECT_EQ((*image)->filePath(), path);
    EXPECT_EQ((*image)->fileSize(), originalBytes);
    EXPECT_EQ((*image)->lastModified(), originalModified);
    EXPECT_EQ((*image)->size(), QSize(24, 40));
    EXPECT_EQ((*image)->originalSize(), QSize(24, 40));
    ASSERT_NE((*image)->getImage(), nullptr);
    EXPECT_EQ(*(*image)->getImage(), expected);
    EXPECT_TRUE(retained.isDetached()) << "cached EXIF must not keep the encoded JPEG alive";

    ASSERT_TRUE(QFile::remove(path));
    const int readsAfterDecode = DocumentInput::guiThreadExifReads();
    EXPECT_EQ((*image)->getExifTags(), tags);
    EXPECT_EQ((*image)->getExifTags(), tags);
    EXPECT_EQ(info.exifTags, tags);
    EXPECT_EQ(DocumentInput::guiThreadExifReads(), readsAfterDecode) << "a cached tag getter performed metadata IO";
    EXPECT_TRUE(retained.isDetached());
#endif
}

// The edit that used to destroy the camera's metadata. Qt's writers emit no
// EXIF/XMP/IPTC (measured: a JPEG with Make/Orientation/GPS loaded and
// re-saved by QImage comes back with an empty text-key set and nothing
// exiftool can read), so a save has to carry the blocks over explicitly.
//
// The fixture is built with Exiv2 because no other tool here can put EXIF
// into a JPEG — which is the point of the test, not a shortcut.
TEST_F(TestImageOps, editingAnImageCarriesItsExifXmpAndIptcOntoTheSavedFile) {
    resetFixture();
    const QString fixture = m_fixtureDir + "/shot.jpg";
    const QString dir = m_fixtureDir + QStringLiteral("/元数据保存");
    ASSERT_TRUE(QDir().mkpath(dir));
    const QString source = dir + QStringLiteral("/原图.jpg");
    QImage img(64, 32, QImage::Format_RGB32);
    img.fill(qRgb(200, 10, 10));
    ASSERT_TRUE(img.save(fixture, "JPEG", 95));

#ifdef USE_EXIV2
    {
        auto meta = Exiv2::ImageFactory::open(fixture.toStdString());
        meta->readMetadata();
        Exiv2::ExifData &exif = meta->exifData();
        exif["Exif.Image.Make"] = "Canon";
        exif["Exif.Image.Orientation"] = uint16_t(6); // rotated 90 CW
        exif["Exif.Photo.DateTimeOriginal"] = "2024:05:01 10:00:00";
        exif["Exif.GPSInfo.GPSLatitude"] = "31/1 11/1 60/1";
        meta->xmpData()["Xmp.dc.subject"] = "holiday";
        meta->xmpData()["Xmp.tiff.Orientation"] = 6; // the XMP twin of the EXIF tag
        meta->iptcData()["Iptc.Application2.Keywords"] = "beach";
        meta->writeMetadata();
    }
    ASSERT_TRUE(QFile::rename(fixture, source));
    FileOpResult readResult;
    const auto captured = FileOperations::readShared(source, readResult);
    ASSERT_TRUE(captured.has_value()) << qPrintable(readResult.detail);

    const QImage rotated = img.transformed(QTransform().rotate(90), Qt::SmoothTransformation);
    // The save must capture metadata before overwriting its own source.
    auto loaded = ImageFactory::createImage(source, false, loadPolicy());
    ASSERT_TRUE(loaded.has_value());
    const auto original = std::dynamic_pointer_cast<ImageStatic>(*loaded);
    ASSERT_NE(original, nullptr);
    auto edited = original->editedCopy(source, std::make_shared<QImage>(rotated));
    ASSERT_NE(edited, nullptr);
    ASSERT_EQ(saveStaticImage(*edited, source, 95), SaveJob::Result::Saved);
    {
        const QByteArray saved = readBytes(source);
        auto metadata =
            Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(saved.constData()), saved.size());
        metadata->readMetadata();
        const auto make = metadata->exifData().findKey(Exiv2::ExifKey("Exif.Image.Make"));
        ASSERT_NE(make, metadata->exifData().end());
        EXPECT_EQ(make->toString(), "Canon");
    }
    ASSERT_TRUE(QFile::remove(source)); // only the capture may supply metadata now

    const QString dest = dir + QStringLiteral("/另存.jpg");
    ASSERT_TRUE(img.save(dest, "JPEG", 95));
    const QByteArray before = readBytes(dest);
    const auto namesBefore = QDir(dir).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    for(const bool commit : {false, true}) {
        int checks = 0;
        EXPECT_EQ(FileOperations::saveWithBackup(rotated, dest, 95, *captured,
                                                 [&] {
                                                     ++checks;
                                                     EXPECT_EQ(readBytes(dest), before)
                                                         << "the destination changed before commit authorization";
                                                     return commit;
                                                 }),
                  commit);
        EXPECT_EQ(checks, 1);
        if(!commit) {
            EXPECT_EQ(readBytes(dest), before);
        }
        EXPECT_EQ(QDir(dir).entryList(QDir::Files | QDir::Hidden, QDir::Name), namesBefore);
    }
    const QByteArray saved = readBytes(dest);
    auto check = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(saved.constData()), saved.size());
    check->readMetadata();
    const Exiv2::ExifData &exif = check->exifData();
    EXPECT_TRUE(!exif.empty()) << "the saved file carries no EXIF at all";
    auto make = exif.findKey(Exiv2::ExifKey("Exif.Image.Make"));
    ASSERT_TRUE(make != exif.end());
    EXPECT_EQ(QString::fromStdString(make->value().toString()), QStringLiteral("Canon"));
    // provenance survives, including the GPS block the crop/rotate does not
    // invalidate
    EXPECT_TRUE(exif.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSLatitude")) != exif.end());
    EXPECT_TRUE(!check->xmpData().empty());
    EXPECT_TRUE(!check->iptcData().empty());
    // the XMP twin of the orientation tag resets with the EXIF one, while
    // the rest of the XMP block carries intact
    auto xmpOrientation = check->xmpData().findKey(Exiv2::XmpKey("Xmp.tiff.Orientation"));
    ASSERT_TRUE(xmpOrientation != check->xmpData().end()) << "the saved XMP dropped the tiff:Orientation outright";
    EXPECT_EQ(QString::fromStdString(xmpOrientation->value().toString()), QStringLiteral("1"));
    auto subject = check->xmpData().findKey(Exiv2::XmpKey("Xmp.dc.subject"));
    ASSERT_TRUE(subject != check->xmpData().end()) << "the saved XMP lost the dc.subject it carried";
    EXPECT_EQ(QString::fromStdString(subject->value().toString()), QStringLiteral("holiday"));

    // and the orientation is reset: the pixels already carry the rotation,
    // so a carried "rotate 90 CW" would make every viewer rotate them again
    auto orientation = exif.findKey(Exiv2::ExifKey("Exif.Image.Orientation"));
    ASSERT_TRUE(orientation != exif.end()) << "orientation was dropped instead of reset";
    // toString, not toInt64/toUint32: the integer accessors differ across
    // Exiv2 versions (0.27's Exifdatum has neither; 0.28 added toInt64 and
    // hides the Metadatum ones), while toString is a Metadatum pure virtual in
    // both. Orientation is a uint16 in the spec, so the decimal form is "1".
    EXPECT_EQ(QString::fromStdString(orientation->toString()), QStringLiteral("1"));

    // the file is still a valid image after Exiv2 rewrote it
    QImage back(dest);
    EXPECT_TRUE(!back.isNull()) << "the metadata write left an unreadable file";
    EXPECT_EQ(back.size(), QSize(32, 64));

    const QString unsupported = dir + "/saved.unknownsuffix";
    ASSERT_TRUE(QFile::copy(dest, unsupported));
    const QByteArray unsupportedBefore = readBytes(unsupported);
    EXPECT_FALSE(FileOperations::saveWithBackup(rotated, unsupported, 95, *captured));
    EXPECT_EQ(readBytes(unsupported), unsupportedBefore);

    // Qt can encode BMP but Exiv2 cannot carry these blocks into it. A failed
    // in-memory rewrite must leave a complete, untouched pixel encoding.
    const QString bitmap = dir + QStringLiteral("/像素.bmp");
    EXPECT_TRUE(FileOperations::saveWithBackup(rotated, bitmap, 95, *captured));
    EXPECT_EQ(QImage(bitmap), rotated);
#else
    GTEST_SKIP() << "built without Exiv2: the metadata path is compiled out";
#endif
}

// A source with no metadata must not fail the save, and neither must a
// format Exiv2 cannot write into: retain the untouched pixel encoding when
// metadata preparation fails, then commit the complete pixel-only output.
TEST_F(TestImageOps, aSaveWithoutMetadataStillSucceeds) {
    resetFixture();
    const QString source = m_fixtureDir + "/plain.jpg";
    const QString dest = m_fixtureDir + "/plain-out.jpg";
    QImage img(16, 16, QImage::Format_RGB32);
    img.fill(Qt::blue);
    EXPECT_TRUE(img.save(source, "JPEG", 95));

    const QByteArray captured = readBytes(source);
    ASSERT_FALSE(captured.isEmpty());
    const QImage expected = QImage::fromData(captured);
    ASSERT_FALSE(expected.isNull());
    for(const auto &metadata : {captured, QByteArray(), QByteArrayLiteral("not an image or metadata")}) {
        EXPECT_TRUE(FileOperations::saveWithBackup(img, dest, 95, metadata));
        EXPECT_TRUE(QFile::exists(dest));
        const QImage saved(dest);
        ASSERT_FALSE(saved.isNull());
        EXPECT_EQ(saved.size(), img.size());
        EXPECT_EQ(saved, expected);
    }

    // and the no-source form the clipboard import uses is unchanged
    EXPECT_TRUE(FileOperations::saveWithBackup(img, m_fixtureDir + "/nosrc.jpg", 95));
    EXPECT_TRUE(QFile::exists(m_fixtureDir + "/nosrc.jpg"));
}
