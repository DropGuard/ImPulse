#define QT_STATICPLUGIN
#include <gtest/gtest.h>

#include "animationdecoder.h"
#include <QBuffer>
#include <QColor>
#include <QFile>
#include <QImageIOPlugin>
#include <QImageReader>
#include <QTemporaryDir>
#include <QVariant>
#include <algorithm>
#include <array>
#include <vector>

namespace {
enum class CodecCall {
    Created,
    Count,
    Loops,
    Size,
    Format,
    CanRead,
    Read,
    Delay,
    Destroyed
};

struct CodecTrace {
    std::vector<CodecCall> calls;

    int count(CodecCall call) const {
        return static_cast<int>(std::count(calls.begin(), calls.end(), call));
    }
};

thread_local CodecTrace *activeCodecTrace = nullptr;

class ControlledAnimationHandler final : public QImageIOHandler {
  public:
    ControlledAnimationHandler() : m_trace(activeCodecTrace) {
        record(CodecCall::Created);
    }

    ~ControlledAnimationHandler() override {
        record(CodecCall::Destroyed);
    }

    bool canRead() const override {
        record(CodecCall::CanRead);
        return m_nextIndex < 3;
    }

    bool read(QImage *image) override {
        record(CodecCall::Read);
        if(m_nextIndex >= 3)
            return false;
        const std::array<Qt::GlobalColor, 3> colors{Qt::red, Qt::green, Qt::blue};
        *image = QImage(2, 2, QImage::Format_ARGB32);
        image->fill(colors.at(m_nextIndex++));
        return true;
    }

    int imageCount() const override {
        record(CodecCall::Count);
        return 3;
    }

    int loopCount() const override {
        record(CodecCall::Loops);
        return 2;
    }

    int nextImageDelay() const override {
        record(CodecCall::Delay);
        return m_nextIndex * 10;
    }

    bool supportsOption(ImageOption option) const override {
        return option == Size || option == ImageFormat || option == Animation;
    }

    QVariant option(ImageOption option) const override {
        if(option == Size) {
            record(CodecCall::Size);
            return QSize(2, 2);
        }
        if(option == ImageFormat) {
            record(CodecCall::Format);
            return QImage::Format_ARGB32;
        }
        if(option == Animation)
            return true;
        return {};
    }

  private:
    void record(CodecCall call) const {
        if(m_trace)
            m_trace->calls.push_back(call);
    }

    CodecTrace *const m_trace;
    int m_nextIndex = 0;
};

class AnimationDecodeCancellation : public ::testing::Test {
  protected:
    void SetUp() override {
        activeCodecTrace = &m_trace;
    }

    void TearDown() override {
        activeCodecTrace = nullptr;
    }

    CodecTrace m_trace;
};
} // namespace

class ControlledAnimationPlugin final : public QImageIOPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QImageIOHandlerFactoryInterface_iid FILE "animation_unknown_count.json")

  public:
    Capabilities capabilities(QIODevice *, const QByteArray &format) const override {
        return format == "qimgv-test-unknown-count" ? Capabilities(CanRead) : Capabilities();
    }

    QImageIOHandler *create(QIODevice *device, const QByteArray &format) const override {
        auto *handler = new ControlledAnimationHandler();
        handler->setDevice(device);
        handler->setFormat(format);
        return handler;
    }
};

Q_IMPORT_PLUGIN(ControlledAnimationPlugin)

namespace {
QByteArray twoFrameGif() {
    // Two opaque 2x2 canvases, red then blue, with 100 ms frame delays.
    return QByteArray::fromBase64(
        "R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACwAAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQQEAA7");
}

QByteArray compositedGif() {
    // Six 4x3 canvases exercise transparent deltas and disposal modes 1/2/3.
    // GIF's 0 and 10 ms delays are normalized by Qt to 100 ms.
    return QByteArray::fromBase64(
        "R0lGODlhBAADAIIAAAAAAP8AAAD/AAAA////AP8A/wD//wAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQFAAAAACwAAAAABAADAAAICAADCBxIUGBAACH5BAkBAAAALAAAAAAEAAMAggAAAP8AAAD/AAAA////AP8A/wD//wAAAAgLAAEIFChgIICCAQEAIfkEDQIAAAAsAgAAAAIAAwCCAAAA/wAAAP8AAAD///8A/wD/AP//AAAACAgAAQwAIBBAQAAh+QQFAwAAACwAAAAABAADAIIAAAD/AAAA/wAAAP///wD/AP8A//8AAAAICwABCCRAQKBBgQEBACH5BAkHAAAALAAAAAAEAAMAggAAAP8AAAD/AAAA////AP8A/wD//wAAAAgLAAEIBFBgIEGBAQEAIfkEBQwAAAAsAQAAAAIAAwCCAAAA/wAAAP8AAAD///8A/wD/AP//AAAACAgAARgAIBBAQAA7");
}

AnimationSource captured(QByteArray bytes = twoFrameGif(), QByteArray format = "gif") {
    AnimationSource source;
    source.bytes = std::move(bytes);
    source.format = std::move(format);
    return source;
}

QColor colorFor(char pixel) {
    switch(pixel) {
    case 'R': return QColor(Qt::red);
    case 'G': return QColor(Qt::green);
    case 'B': return QColor(Qt::blue);
    case 'Y': return QColor(Qt::yellow);
    case 'M': return QColor(Qt::magenta);
    case 'C': return QColor(Qt::cyan);
    default: return QColor(Qt::transparent);
    }
}

void expectCanvas(const QImage &image, const QByteArray &pixels) {
    ASSERT_EQ(image.size(), QSize(4, 3));
    ASSERT_EQ(pixels.size(), 12);
    for(int y = 0; y < image.height(); ++y) {
        for(int x = 0; x < image.width(); ++x) {
            SCOPED_TRACE(::testing::Message() << "pixel " << x << ',' << y);
            const QColor expected = colorFor(pixels.at(y * image.width() + x));
            const QColor actual = image.pixelColor(x, y);
            EXPECT_EQ(actual.alpha(), expected.alpha());
            // RGB channels under a fully transparent pixel are unspecified.
            if(expected.alpha() != 0) {
                EXPECT_EQ(actual, expected);
            }
        }
    }
}

void expectEof(const AnimationDecodeResult &result) {
    EXPECT_FALSE(result.frame.has_value());
    EXPECT_TRUE(result.endOfStream);
    EXPECT_TRUE(result.error.isEmpty()) << result.error.toStdString();
}

void expectError(const AnimationDecodeResult &result) {
    EXPECT_FALSE(result.frame.has_value());
    EXPECT_FALSE(result.endOfStream);
    EXPECT_FALSE(result.error.isEmpty());
}

void expectInterrupted(const AnimationDecodeResult &result) {
    EXPECT_FALSE(result.frame.has_value());
    EXPECT_FALSE(result.endOfStream);
    EXPECT_TRUE(result.error.isEmpty()) << result.error.toStdString();
}

AnimationSource controlledSource() {
    return captured("controlled animation", "qimgv-test-unknown-count");
}

void expectControlledFrame(const AnimationDecodeResult &result, int index) {
    ASSERT_TRUE(result.frame.has_value()) << result.error.toStdString();
    ASSERT_NE(result.frame->image, nullptr);
    EXPECT_FALSE(result.endOfStream);
    EXPECT_TRUE(result.error.isEmpty());
    EXPECT_EQ(result.frame->index, index);
    EXPECT_EQ(result.frame->delayMs, (index + 1) * 10);
    EXPECT_EQ(result.frame->terminal, index == 2);
    EXPECT_EQ(result.frame->image->size(), QSize(2, 2));
    const std::array<Qt::GlobalColor, 3> colors{Qt::red, Qt::green, Qt::blue};
    EXPECT_EQ(result.frame->image->pixelColor(0, 0), QColor(colors.at(index)));
}
} // namespace

TEST_F(AnimationDecodeCancellation, constructionAndPrecancelledDemandNeverEnterTheCodec) {
    {
        AnimationDecoder decoder(controlledSource(), 16);
        EXPECT_TRUE(m_trace.calls.empty());
        expectInterrupted(decoder.readNext([] {
            return true;
        }));
        expectInterrupted(decoder.seek(2, [] {
            return true;
        }));
        EXPECT_TRUE(m_trace.calls.empty());
    }
    EXPECT_TRUE(m_trace.calls.empty());
}

TEST_F(AnimationDecodeCancellation, explicitMetadataDemandInitializesOnceWithoutReadingPixels) {
    AnimationDecoder decoder(controlledSource(), 16);
    EXPECT_TRUE(m_trace.calls.empty());
    EXPECT_EQ(decoder.frameCount(), 3);
    EXPECT_EQ(decoder.loopCount(), 2);
    EXPECT_EQ(decoder.frameCount(), 3);
    EXPECT_EQ(decoder.loopCount(), 2);
    const std::vector<CodecCall> expected{CodecCall::Created, CodecCall::Count, CodecCall::Loops};
    EXPECT_EQ(m_trace.calls, expected);
    expectControlledFrame(decoder.readNext(), 0);
    EXPECT_EQ(m_trace.count(CodecCall::Count), 1);
    EXPECT_EQ(m_trace.count(CodecCall::Loops), 1);
}

TEST_F(AnimationDecodeCancellation, aFreshOutOfRangeSeekDoesNotDecodeReplayFrames) {
    AnimationDecoder decoder(controlledSource(), 16);
    expectError(decoder.seek(3));
    const std::vector<CodecCall> expected{CodecCall::Created, CodecCall::Count, CodecCall::Loops};
    EXPECT_EQ(m_trace.calls, expected);
    expectControlledFrame(decoder.readNext(), 0);
}

TEST_F(AnimationDecodeCancellation, initializationCanStopBetweenMetadataCallsAndResumeOnTheSameReader) {
    for(const bool seek : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "seek " << seek);
        for(const auto stopAfter : {CodecCall::Count, CodecCall::Loops}) {
            SCOPED_TRACE(static_cast<int>(stopAfter));
            m_trace.calls.clear();
            AnimationDecoder decoder(controlledSource(), 16);
            const auto interrupted = [&] {
                return m_trace.count(stopAfter) != 0;
            };
            expectInterrupted(seek ? decoder.seek(2, interrupted) : decoder.readNext(interrupted));
            std::vector<CodecCall> expected{CodecCall::Created, CodecCall::Count};
            if(stopAfter == CodecCall::Loops)
                expected.push_back(CodecCall::Loops);
            EXPECT_EQ(m_trace.calls, expected);

            // readNext must finish any remaining metadata before returning a
            // frame, without repeating the expensive count scan or reopening.
            expectControlledFrame(decoder.readNext(), 0);
            EXPECT_EQ(decoder.frameCount(), 3);
            EXPECT_EQ(decoder.loopCount(), 2);
            EXPECT_EQ(m_trace.count(CodecCall::Created), 1);
            EXPECT_EQ(m_trace.count(CodecCall::Count), 1);
            EXPECT_EQ(m_trace.count(CodecCall::Loops), 1);
            expectControlledFrame(decoder.readNext(), 1);
            expectControlledFrame(decoder.readNext(), 2);
            expectEof(decoder.readNext());
        }
    }
}

TEST_F(AnimationDecodeCancellation, frameBoundariesAndReplayCanBeInterruptedWithoutBreakingLaterReadsOrSeeks) {
    const std::array<CodecCall, 5> frameCalls{CodecCall::Size, CodecCall::Format, CodecCall::CanRead, CodecCall::Read,
                                              CodecCall::Delay};
    for(const bool replay : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "replay " << replay);
        for(const auto stopAfter : frameCalls) {
            SCOPED_TRACE(static_cast<int>(stopAfter));
            m_trace.calls.clear();
            AnimationDecoder decoder(controlledSource(), 16);
            const int interruptedFrame = replay ? 1 : 0;
            const auto interrupted = [&] {
                return m_trace.count(stopAfter) > interruptedFrame;
            };
            expectInterrupted(replay ? decoder.seek(2, interrupted) : decoder.readNext(interrupted));
            std::vector<CodecCall> expected{CodecCall::Created, CodecCall::Count, CodecCall::Loops};
            for(int index = 0; index < interruptedFrame; ++index)
                expected.insert(expected.end(), frameCalls.begin(), frameCalls.end());
            for(const auto call : frameCalls) {
                expected.push_back(call);
                if(call == stopAfter)
                    break;
            }
            EXPECT_EQ(m_trace.calls, expected);

            // A completed read consumes its frame even if cancellation drops
            // the result. Earlier boundaries leave that frame available.
            const bool consumed = stopAfter == CodecCall::Read || stopAfter == CodecCall::Delay;
            expectControlledFrame(decoder.readNext(), interruptedFrame + (consumed ? 1 : 0));
            EXPECT_EQ(m_trace.count(CodecCall::Created), 1);
            EXPECT_EQ(m_trace.count(CodecCall::Count), 1);
            EXPECT_EQ(m_trace.count(CodecCall::Loops), 1);
            expectControlledFrame(decoder.seek(2), 2);
            expectEof(decoder.readNext());
            expectControlledFrame(decoder.seek(0), 0);
        }
    }
}

TEST(AnimationDecode, gifPixelsDelaysIndicesAndDisposalStayInSequence) {
    AnimationDecoder decoder(captured(compositedGif()));
    ASSERT_EQ(decoder.frameCount(), 6);
    EXPECT_EQ(decoder.loopCount(), -1);
    const std::array<int, 6> delays{100, 100, 20, 30, 70, 120};
    const std::array<QByteArray, 6> canvases{"RRRRRRRRRRRR", "RRRRRGRRRRGR", "...B......B.",
                                             "...YY.......", "...YM....M..", "..C......C.."};
    for(int index = 0; index < 6; ++index) {
        SCOPED_TRACE(index);
        const auto result = decoder.readNext();
        ASSERT_TRUE(result.frame.has_value()) << result.error.toStdString();
        ASSERT_NE(result.frame->image, nullptr);
        EXPECT_FALSE(result.endOfStream);
        EXPECT_TRUE(result.error.isEmpty());
        EXPECT_EQ(result.frame->index, index);
        EXPECT_EQ(result.frame->delayMs, delays.at(index));
        EXPECT_EQ(result.frame->terminal, index == 5);
        EXPECT_EQ(result.frame->generation, 0u);
        EXPECT_EQ(result.frame->revision, 0u);
        expectCanvas(*result.frame->image, canvases.at(index));
    }
    expectEof(decoder.readNext());
    expectEof(decoder.readNext());
}

TEST(AnimationDecode, seekReplaysTheSameCompositedFramesInEitherDirection) {
    const auto source = captured(compositedGif());
    AnimationDecoder sequential(source);
    std::vector<AnimationFrame> expected;
    for(int index = 0; index < sequential.frameCount(); ++index) {
        const auto result = sequential.readNext();
        ASSERT_TRUE(result.frame.has_value());
        expected.push_back(*result.frame);
    }

    AnimationDecoder decoder(source);
    for(const int index : {5, 2, 4, 0, 1, 3, 0, 5}) {
        SCOPED_TRACE(index);
        const auto result = decoder.seek(index);
        ASSERT_TRUE(result.frame.has_value()) << result.error.toStdString();
        EXPECT_EQ(result.frame->index, index);
        EXPECT_EQ(result.frame->delayMs, expected.at(index).delayMs);
        EXPECT_EQ(*result.frame->image, *expected.at(index).image);
    }
    ASSERT_TRUE(decoder.seek(3).frame.has_value());
    const auto next = decoder.readNext();
    ASSERT_TRUE(next.frame.has_value());
    EXPECT_EQ(next.frame->index, 4);
    EXPECT_EQ(*next.frame->image, *expected.at(4).image);
}

TEST(AnimationDecode, missingFramesAndInvalidSeekNeverReportSuccess) {
    AnimationDecoder decoder(captured());
    expectError(decoder.seek(-1));
    expectError(decoder.seek(2));
    expectError(decoder.seek(100));
    const auto valid = decoder.seek(1);
    ASSERT_TRUE(valid.frame.has_value());
    EXPECT_EQ(valid.frame->image->pixelColor(0, 0), QColor(Qt::blue));
    expectEof(decoder.readNext());

    QByteArray truncated = twoFrameGif();
    truncated.chop(10); // imageCount still advertises two; only one is readable.
    AnimationDecoder broken(captured(truncated));
    ASSERT_EQ(broken.frameCount(), 2);
    ASSERT_TRUE(broken.readNext().frame.has_value());
    expectError(broken.readNext());
    expectError(broken.readNext());
    expectError(broken.seek(1));
    const auto first = broken.seek(0);
    ASSERT_TRUE(first.frame.has_value());
    EXPECT_EQ(first.frame->index, 0);
}

TEST(AnimationDecode, emptyUnrecognizedAndTruncatedFirstFramesAreErrors) {
    QByteArray truncated = twoFrameGif();
    truncated.chop(90);
    for(const auto &bytes : {QByteArray(), QByteArray("not an image"), truncated}) {
        SCOPED_TRACE(bytes.size());
        AnimationDecoder decoder(captured(bytes));
        expectError(decoder.readNext());
        expectError(decoder.seek(0));
    }
}

TEST(AnimationDecode, outputLimitDoesNotTrustTheCachedFirstFrameSize) {
    auto source = captured();
    source.firstFrame = std::make_shared<const QImage>(1, 1, QImage::Format_ARGB32);
    ASSERT_EQ(source.firstFrame->sizeInBytes(), 4);
    for(const qsizetype limit : {0, 4}) {
        SCOPED_TRACE(limit);
        AnimationDecoder limited(source, limit);
        EXPECT_EQ(limited.frameCount(), 2);
        const auto result = limited.readNext();
        expectError(result);
        EXPECT_TRUE(result.error.contains(QStringLiteral("output byte limit")));
        expectError(limited.seek(1));
    }
    AnimationDecoder unlimited(source);
    const auto result = unlimited.readNext();
    ASSERT_TRUE(result.frame.has_value()) << result.error.toStdString();
    EXPECT_EQ(result.frame->image->size(), QSize(2, 2));
    EXPECT_EQ(result.frame->image->sizeInBytes(), 16);
}

TEST(AnimationDecode, unknownPixelFormatUsesAConservativeOutputBound) {
    const auto source = captured();
    QBuffer buffer;
    buffer.setData(source.bytes);
    ASSERT_TRUE(buffer.open(QIODevice::ReadOnly));
    QImageReader metadata(&buffer, source.format);
    ASSERT_EQ(metadata.size(), QSize(2, 2));
    ASSERT_EQ(metadata.imageFormat(), QImage::Format_Invalid);

    // GIF only advertises dimensions. Qt's largest pixel depth is 128 bits,
    // so these 16-byte outputs need a conservative 64-byte reservation.
    for(const qsizetype limit : {16, 63}) {
        SCOPED_TRACE(limit);
        AnimationDecoder limited(source, limit);
        expectError(limited.readNext());
        expectError(limited.seek(1));
    }
    AnimationDecoder fitting(source, 64);
    for(int index = 0; index < 2; ++index) {
        const auto result = fitting.readNext();
        ASSERT_TRUE(result.frame.has_value()) << result.error.toStdString();
        EXPECT_EQ(result.frame->index, index);
        EXPECT_EQ(result.frame->image->sizeInBytes(), 16);
    }
    expectEof(fitting.readNext());
    const auto replayed = fitting.seek(1);
    ASSERT_TRUE(replayed.frame.has_value()) << replayed.error.toStdString();
    EXPECT_EQ(replayed.frame->index, 1);
    EXPECT_EQ(replayed.frame->image->pixelColor(0, 0), QColor(Qt::blue));
}

TEST(AnimationDecode, knownPixelFormatIncludesScanlinePaddingAtTheExactLimit) {
    // Built-in PGM exposes an 8-bit output format: two one-pixel rows still
    // occupy eight bytes because QImage pads each scanline to four bytes.
    const auto source = captured("P2\n1 2\n255\n0 255\n", "pgm");
    for(const qsizetype limit : {0, 2, 7}) {
        SCOPED_TRACE(limit);
        AnimationDecoder limited(source, limit);
        const auto result = limited.readNext();
        expectError(result);
        EXPECT_TRUE(result.error.contains(QStringLiteral("output byte limit")));
    }
    AnimationDecoder fitting(source, 8);
    const auto result = fitting.readNext();
    ASSERT_TRUE(result.frame.has_value()) << result.error.toStdString();
    EXPECT_EQ(result.frame->image->size(), QSize(1, 2));
    EXPECT_EQ(result.frame->image->depth(), 8);
    EXPECT_EQ(result.frame->image->bytesPerLine(), 4);
    EXPECT_EQ(result.frame->image->sizeInBytes(), 8);
    EXPECT_EQ(result.frame->image->pixelColor(0, 0), QColor(Qt::black));
    EXPECT_EQ(result.frame->image->pixelColor(0, 1), QColor(Qt::white));
    const auto replayed = fitting.seek(0);
    ASSERT_TRUE(replayed.frame.has_value()) << replayed.error.toStdString();
    EXPECT_EQ(*replayed.frame->image, *result.frame->image);
}

TEST(AnimationDecode, gifLogicalScreenCanExceedTheReadersPerFrameMetadata) {
    QByteArray bytes = twoFrameGif();
    // A valid large logical screen with two tiny image descriptors exercises
    // Qt GIF's different scan/decode heuristics without a large fixture.
    bytes[6] = char(0xa0);
    bytes[7] = char(0x0f);
    QBuffer buffer(&bytes);
    ASSERT_TRUE(buffer.open(QIODevice::ReadOnly));
    QImageReader reader(&buffer, "gif");
    ASSERT_EQ(reader.size(), QSize(2, 2));
    const QImage image = reader.read();
    ASSERT_FALSE(image.isNull()) << reader.errorString().toStdString();
    EXPECT_EQ(image.size(), QSize(4000, 2));
    EXPECT_EQ(image.sizeInBytes(), 32000);
}

TEST(AnimationDecode, gifOutputBoundIncludesTheLogicalScreenForBothSignaturesAndAxes) {
    for(const QByteArray &signature : {QByteArray("GIF87a"), QByteArray("GIF89a")}) {
        SCOPED_TRACE(signature.toStdString());
        for(const bool wide : {false, true}) {
            SCOPED_TRACE(wide);
            QByteArray bytes = twoFrameGif();
            bytes.replace(0, 6, signature);
            const qsizetype offset = wide ? 6 : 8;
            bytes[offset] = char(0xa0);
            bytes[offset + 1] = char(0x0f);
            const QSize canvas = wide ? QSize(4000, 2) : QSize(2, 4000);
            for(const QByteArray &format : {QByteArray(), QByteArray("gif")}) {
                SCOPED_TRACE(format.toStdString());
                const auto source = captured(bytes, format);
                // Actual output is only 32000 bytes. This larger budget would
                // pass a post-read-only check, but must fail the conservative
                // 128-bit logical-canvas preflight before canRead decodes it.
                AnimationDecoder limited(source, 127999);
                const auto rejected = limited.readNext();
                expectError(rejected);
                EXPECT_TRUE(rejected.error.contains(QStringLiteral("output byte limit")));
                expectError(limited.seek(1));
                AnimationDecoder fitting(source, 128000);
                const auto first = fitting.readNext();
                ASSERT_TRUE(first.frame.has_value()) << first.error.toStdString();
                EXPECT_EQ(first.frame->image->size(), canvas);
                EXPECT_EQ(first.frame->image->sizeInBytes(), 32000);
                const auto replayed = fitting.seek(1);
                ASSERT_TRUE(replayed.frame.has_value()) << replayed.error.toStdString();
                EXPECT_EQ(replayed.frame->index, 1);
                EXPECT_EQ(replayed.frame->image->size(), canvas);
            }
        }
    }
}

TEST(AnimationDecode, seekRejectsAnOversizeReplayFrameBeforeASmallRequestedFrame) {
    QByteArray bytes = twoFrameGif();
    const qsizetype descriptor = bytes.indexOf(QByteArray::fromHex("2c000000000200020000"));
    ASSERT_GE(descriptor, 0);
    // The scan advertises a large first canvas, then a small last canvas.
    // Seeking the last index must apply the bound to the replay as well.
    bytes[6] = char(0xa0);
    bytes[7] = char(0x0f);
    bytes[descriptor + 5] = char(0xa0);
    bytes[descriptor + 6] = char(0x0f);
    AnimationDecoder limited(captured(bytes), 64);
    ASSERT_EQ(limited.frameCount(), 2);
    const auto result = limited.seek(1);
    expectError(result);
    EXPECT_TRUE(result.error.contains(QStringLiteral("output byte limit")));
}

TEST(AnimationDecode, cancellationIsObservedDuringReplayAndCanBeFollowedByASeek) {
    AnimationDecoder decoder(captured(compositedGif()));
    expectInterrupted(decoder.readNext([] {
        return true;
    }));
    const auto first = decoder.readNext();
    ASSERT_TRUE(first.frame.has_value());
    EXPECT_EQ(first.frame->index, 0);

    int checks = 0;
    expectInterrupted(decoder.seek(5, [&checks] {
        return ++checks >= 12;
    }));
    EXPECT_GE(checks, 12);
    const auto resumed = decoder.seek(5);
    ASSERT_TRUE(resumed.frame.has_value());
    EXPECT_EQ(resumed.frame->index, 5);
    EXPECT_EQ(resumed.frame->delayMs, 120);
    expectEof(decoder.readNext());
}

TEST(AnimationDecode, decoderOwnsTheCapturedBytesAndNeverReopensTheSourceName) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("动画.gif"));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(file.write(twoFrameGif()), twoFrameGif().size());
    file.close();
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    auto source = captured(file.readAll());
    file.close();
    AnimationDecoder decoder(source);
    source.bytes.fill('x'); // QByteArray detaches from the decoder's value copy.
    source.format = "png";
    ASSERT_TRUE(QFile::remove(path));
    QImage replacement(7, 3, QImage::Format_RGB32);
    replacement.fill(Qt::green);
    ASSERT_TRUE(replacement.save(path, "PNG"));
    const auto first = decoder.readNext();
    ASSERT_TRUE(first.frame.has_value());
    EXPECT_EQ(first.frame->image->size(), QSize(2, 2));
    EXPECT_EQ(first.frame->image->pixelColor(0, 0), QColor(Qt::red));
    ASSERT_TRUE(QFile::remove(path));
    const auto second = decoder.seek(1);
    ASSERT_TRUE(second.frame.has_value());
    EXPECT_EQ(second.frame->image->pixelColor(0, 0), QColor(Qt::blue));
}

TEST(AnimationDecode, finiteGifLoopMetadataIsPreserved) {
    auto source = captured();
    const qsizetype extension = source.bytes.indexOf("NETSCAPE2.0");
    ASSERT_GE(extension, 0);
    source.bytes[extension + 13] = char(2);
    AnimationDecoder decoder(source);
    EXPECT_EQ(decoder.frameCount(), 2);
    EXPECT_EQ(decoder.loopCount(), 2);
}

TEST(AnimationDecode, availableWebpPluginPreservesPixelsAndDifferentDelays) {
    if(!QImageReader::supportedImageFormats().contains("webp"))
        GTEST_SKIP() << "Qt WebP image plugin unavailable";
    const auto bytes = QByteArray::fromBase64(
        "UklGRoQAAABXRUJQVlA4WAoAAAACAAAADwAADwAAQU5JTQYAAAAAAAAAAABBTk1GKAAAAAAAAAAAAA8AAA8AAGQAAAJWUDhMDwAAAC8PwAMABxD9j/4HIqL/AQBBTk1GKAAAAAAAAAAAAA8AAA8AAPoAAABWUDhMDwAAAC8PwAMABxDR//4HIqL/AQA=");
    AnimationDecoder decoder(captured(bytes, "webp"));
    ASSERT_EQ(decoder.frameCount(), 2);
    const auto first = decoder.readNext();
    const auto second = decoder.readNext();
    ASSERT_TRUE(first.frame.has_value());
    ASSERT_TRUE(second.frame.has_value());
    EXPECT_EQ(first.frame->index, 0);
    EXPECT_EQ(first.frame->delayMs, 100);
    EXPECT_EQ(first.frame->image->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(second.frame->index, 1);
    EXPECT_EQ(second.frame->delayMs, 250);
    EXPECT_EQ(second.frame->image->pixelColor(0, 0), QColor(Qt::blue));
    expectEof(decoder.readNext());
    const auto replay = decoder.seek(1);
    ASSERT_TRUE(replay.frame.has_value());
    EXPECT_EQ(*replay.frame->image, *second.frame->image);
    EXPECT_EQ(replay.frame->delayMs, 250);
}

TEST(AnimationDecode, availableJxlPluginCannotWrapPastItsAdvertisedCount) {
    if(!QImageReader::supportedImageFormats().contains("jxl"))
        GTEST_SKIP() << "Qt JPEG XL image plugin unavailable";
    const auto bytes = QByteArray::fromBase64(
        "/wpDBP80DAAA1gQIEDDECQAAAACIAEsSRwmlEwQhBTZkjMGkiTFOjDEPANhAAABhoO+F+h0s0wcIEDBqGABAAACIAEsSRwmlEwQhBTZkjMGkiTFOjDEPANhAAABhoO+F9h0s0wc=");
    QBuffer buffer;
    buffer.setData(bytes);
    ASSERT_TRUE(buffer.open(QIODevice::ReadOnly));
    QImageReader reference(&buffer, "jxl");
    const int advertised = reference.imageCount();
    ASSERT_GT(advertised, 0);
    AnimationDecoder decoder(captured(bytes, "jxl"));
    ASSERT_EQ(decoder.frameCount(), advertised);
    for(int index = 0; index < advertised; ++index) {
        const QImage expected = reference.read();
        ASSERT_FALSE(expected.isNull());
        const auto result = decoder.readNext();
        ASSERT_TRUE(result.frame.has_value()) << result.error.toStdString();
        EXPECT_EQ(result.frame->index, index);
        EXPECT_EQ(*result.frame->image, expected);
        EXPECT_EQ(result.frame->terminal, index == advertised - 1);
    }
    expectEof(decoder.readNext());
    expectEof(decoder.readNext());
    expectError(decoder.seek(advertised));
    const auto replay = decoder.seek(0);
    ASSERT_TRUE(replay.frame.has_value());
    EXPECT_EQ(replay.frame->index, 0);
}

#include "animation_decode_tests.moc"
