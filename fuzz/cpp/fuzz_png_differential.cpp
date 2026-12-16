#include <QBuffer>
#include <QByteArray>
#include <QColorSpace>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QSize>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "utils/pngdecode.h"

namespace {
constexpr qint64 MaxPixels = 1 << 18;

void ignoreQtMessages(QtMsgType, const QMessageLogContext &, const QString &) {
}

quint32 readBe32(const QByteArray &bytes, int offset) {
    const auto *data = reinterpret_cast<const unsigned char *>(bytes.constData()) + offset;
    return (quint32(data[0]) << 24) | (quint32(data[1]) << 16) | (quint32(data[2]) << 8) | quint32(data[3]);
}

struct PngShape {
    QSize size;
    QImage::Format format;
};

bool inspect(const QByteArray &bytes, PngShape &shape) {
    if(bytes.size() < 33 || std::memcmp(bytes.constData(), "\x89PNG\r\n\x1a\n", 8) != 0 ||
       std::memcmp(bytes.constData() + 12, "IHDR", 4) != 0 || readBe32(bytes, 8) != 13)
        return false;
    const int width = int(readBe32(bytes, 16));
    const int height = int(readBe32(bytes, 20));
    const int bitDepth = quint8(bytes.at(24));
    const int colorType = quint8(bytes.at(25));
    if(width <= 0 || height <= 0 || qint64(width) * height > MaxPixels)
        return false;

    bool hasTransparency = false;
    qint64 offset = 8;
    for(int chunk = 0; chunk < 16 && offset + 12 <= bytes.size(); ++chunk) {
        const quint32 length = readBe32(bytes, int(offset));
        if(offset + 12 + length > qint64(bytes.size()))
            return false;
        if(std::memcmp(bytes.constData() + offset + 4, "IDAT", 4) == 0)
            break;
        if(std::memcmp(bytes.constData() + offset + 4, "tRNS", 4) == 0)
            hasTransparency = true;
        offset += 12 + length;
    }

    if(colorType == 3) {
        if(bitDepth != 1 && bitDepth != 2 && bitDepth != 4 && bitDepth != 8)
            return false;
        shape.format = QImage::Format_Indexed8;
    } else if(colorType == 0 && bitDepth == 8 && !hasTransparency) {
        shape.format = QImage::Format_Grayscale8;
    } else if((colorType == 2 || colorType == 4 || colorType == 6) && bitDepth == 8) {
        shape.format = colorType == 2 && !hasTransparency ? QImage::Format_RGB32 : QImage::Format_ARGB32;
    } else {
        return false;
    }
    shape.size = QSize(width, height);
    return true;
}

bool sameMetadata(const QImage &left, const QImage &right) {
    // Dots-per-meter is omitted: without a pHYs chunk Qt supplies an
    // environment-dependent default while the direct decoder uses its fixed
    // 3937. The fixed seed replay checks the pHYs assertion directly.
    return left.colorSpace() == right.colorSpace();
}

bool samePixels(const QImage &left, const QImage &right) {
    if(left.size() != right.size() || left.format() != right.format())
        return false;
    int bytesPerPixel = 0;
    switch(left.format()) {
    case QImage::Format_RGB32:
    case QImage::Format_ARGB32: bytesPerPixel = 4; break;
    case QImage::Format_Grayscale8:
    case QImage::Format_Indexed8: bytesPerPixel = 1; break;
    default: return false;
    }
    const int rowBytes = left.width() * bytesPerPixel;
    for(int y = 0; y < left.height(); ++y)
        if(std::memcmp(left.constScanLine(y), right.constScanLine(y), size_t(rowBytes)) != 0)
            return false;
    if(left.format() == QImage::Format_Indexed8)
        return left.colorTable() == right.colorTable();
    return true;
}
} // namespace

extern "C" int LLVMFuzzerInitialize(int *, char ***) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    static int argc = 1;
    static char name[] = "fuzz_png_differential";
    static char *argv[] = {name, nullptr};
    static QGuiApplication application(argc, argv);
    qInstallMessageHandler(ignoreQtMessages);
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if(size > (size_t(1) << 20))
        return 0;
    const QByteArray bytes(reinterpret_cast<const char *>(data), qsizetype(size));
    PngShape shape{};
    if(!inspect(bytes, shape))
        return 0;

    // Decode with Rust first: malformed or unsupported files never reach the
    // Qt reference path (and its libpng stderr diagnostics). Only a successful
    // direct decode needs a pixel-for-pixel Qt comparison.
    const QImage direct = decodePng(bytes, shape.size, shape.format);
    if(direct.isNull())
        return 0;

    QBuffer referenceBuffer;
    referenceBuffer.setData(bytes);
    referenceBuffer.open(QIODevice::ReadOnly);
    QImageReader referenceReader(&referenceBuffer, "png");
    QImage reference;
    if(!referenceReader.read(&reference))
        return 0;
    // Text keys are checked by the fixed seed replay test instead: Qt and the
    // direct decoder may choose different byte encodings for malformed text
    // chunks, which is not a pixel or layout contract violation.
    if(!samePixels(direct, reference) || !sameMetadata(direct, reference))
        __builtin_trap();
    return 0;
}
