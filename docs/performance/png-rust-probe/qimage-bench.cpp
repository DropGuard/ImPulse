#include "png_probe.h"

#include <QCoreApplication>
#include <QColorSpace>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QLibrary>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>
#include <algorithm>
#include <cstring>
#include <limits>

using Decode = int32_t (*)(const uint8_t *, size_t, uint32_t *, uint32_t *, uint32_t *, uint32_t *, uint32_t *,
                           uint32_t *, bool *, uint8_t **, size_t *, uint8_t **, size_t *);
using DecodeInto = int32_t (*)(const uint8_t *, size_t, uint8_t *, size_t, uint32_t *, uint32_t *, uint32_t *,
                               uint32_t *, uint32_t *, bool *, uint8_t **, size_t *);
using Free = void (*)(uint8_t *, size_t);

namespace {
QByteArray digest(const QImage &image) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for(int row = 0; row < image.height(); ++row)
        hash.addData(QByteArrayView(reinterpret_cast<const char *>(image.constScanLine(row)), image.bytesPerLine()));
    return hash.result().toHex();
}

QImage qimageFromRust(Free release, uint8_t *bytes, size_t length, uint32_t width, uint32_t height,
                      uint32_t channels, uint32_t bitDepth, uint32_t dpmX, uint32_t dpmY, bool srgb,
                      uint8_t *profile, size_t profileLength) {
    if(width > uint32_t(std::numeric_limits<int>::max()) || height > uint32_t(std::numeric_limits<int>::max()))
    {
        release(bytes, length);
        release(profile, profileLength);
        return {};
    }
    QImage source;
    if(bitDepth == 16 && channels == 1) {
        for(size_t index = 0; index + 1 < length; index += 2)
            std::swap(bytes[index], bytes[index + 1]);
        source = QImage(bytes, int(width), int(height), int(width * 2), QImage::Format_Grayscale16);
    } else if(channels == 3)
        source = QImage(bytes, int(width), int(height), int(width * 3), QImage::Format_RGB888);
    else if(channels == 4)
        source = QImage(bytes, int(width), int(height), int(width * 4), QImage::Format_RGBA8888);
    else if(channels == 1)
        source = QImage(bytes, int(width), int(height), int(width), QImage::Format_Grayscale8);
    else if(channels == 2) {
        QImage grayAlpha(int(width), int(height), QImage::Format_ARGB32_Premultiplied);
        if(grayAlpha.isNull()) {
            release(bytes, length);
            release(profile, profileLength);
            return {};
        }
        for(uint32_t y = 0; y < height; ++y) {
            auto *row = reinterpret_cast<QRgb *>(grayAlpha.scanLine(int(y)));
            for(uint32_t x = 0; x < width; ++x) {
                const size_t offset = (size_t(y) * width + x) * 2;
                row[x] = qPremultiply(qRgba(bytes[offset], bytes[offset], bytes[offset], bytes[offset + 1]));
            }
        }
        release(bytes, length);
        grayAlpha.setDotsPerMeterX(int(dpmX));
        grayAlpha.setDotsPerMeterY(int(dpmY));
        if(srgb)
            grayAlpha.setColorSpace(QColorSpace::SRgb);
        else if(profileLength)
            grayAlpha.setColorSpace(QColorSpace::fromIccProfile(
                QByteArray(reinterpret_cast<const char *>(profile), qsizetype(profileLength))));
        release(profile, profileLength);
        return grayAlpha;
    }
    else {
        release(bytes, length);
        release(profile, profileLength);
        return {};
    }
    QImage display = source.convertToFormat(channels == 4 ? QImage::Format_ARGB32_Premultiplied
                                      : channels == 1 && bitDepth == 16 ? QImage::Format_RGB32
                                                                        : QImage::Format_RGB32);
    display.setDotsPerMeterX(int(dpmX));
    display.setDotsPerMeterY(int(dpmY));
    if(srgb)
        display.setColorSpace(QColorSpace::SRgb);
    else if(profileLength)
        display.setColorSpace(QColorSpace::fromIccProfile(
            QByteArray(reinterpret_cast<const char *>(profile), qsizetype(profileLength))));
    release(bytes, length);
    release(profile, profileLength);
    return display;
}
} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if(argc != 5)
        return 2;
    const QString method = QString::fromLocal8Bit(argv[1]);
    const QString imagePath = QString::fromLocal8Bit(argv[2]);
    const int repeats = QString::fromLocal8Bit(argv[3]).toInt();
    const QString libraryPath = QString::fromLocal8Bit(argv[4]);
    if(repeats < 2)
        return 3;
    QFile input(imagePath);
    if(!input.open(QIODevice::ReadOnly))
        return 4;
    const QByteArray encoded = input.readAll();

    QLibrary library(libraryPath);
    Decode decode = nullptr;
    DecodeInto decodeInto = nullptr;
    Free release = nullptr;
    if(method == "rust_png" || method == "rust_png_direct") {
        if(!library.load())
            return 5;
        if(method == "rust_png_direct")
            decodeInto = reinterpret_cast<DecodeInto>(library.resolve("png_probe_decode_png_into"));
        else
            decode = reinterpret_cast<Decode>(library.resolve("png_probe_decode_png"));
        release = reinterpret_cast<Free>(library.resolve("png_probe_free"));
        if((method == "rust_png_direct" && !decodeInto) || (method == "rust_png" && !decode) || !release)
            return 6;
    }

    QJsonArray samples;
    QByteArray expected;
    for(int repeat = 0; repeat < repeats; ++repeat) {
        QImage image;
        double decodeMs = 0.0;
        double conversionMs = 0.0;
        uint32_t sourceChannels = 0;
        uint32_t sourceBitDepth = 0;
        QElapsedTimer timer;
        if(method == "qt") {
            timer.start();
            QImageReader reader(imagePath, "png");
            if(!reader.read(&image) || image.isNull())
                return 7;
            decodeMs = double(timer.nsecsElapsed()) / 1e6;
            timer.restart();
            const auto targetFormat = image.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied
                                                               : QImage::Format_RGB32;
            if(image.format() != targetFormat)
                image = image.convertToFormat(targetFormat);
            conversionMs = double(timer.nsecsElapsed()) / 1e6;
        } else {
            uint32_t width = 0, height = 0, channels = 0, bitDepth = 0, dpmX = 0, dpmY = 0;
            bool srgb = false;
            uint8_t *pixels = nullptr;
            size_t length = 0;
            uint8_t *profile = nullptr;
            size_t profileLength = 0;
            if(method == "rust_png_direct") {
                timer.start();
                QImageReader headerReader(imagePath, "png");
                const QSize dimensions = headerReader.size();
                if(!dimensions.isValid() || dimensions.width() <= 0 || dimensions.height() <= 0)
                    return 11;
                image = QImage(dimensions, QImage::Format_ARGB32_Premultiplied);
                if(image.isNull())
                    return 12;
                length = size_t(image.bytesPerLine()) * size_t(image.height());
            } else {
                timer.start();
            }
            const auto status = method == "rust_png_direct"
                                    ? decodeInto(reinterpret_cast<const uint8_t *>(encoded.constData()),
                                                 size_t(encoded.size()), image.bits(), length, &width, &height,
                                                 &channels, &dpmX, &dpmY, &srgb, &profile, &profileLength)
                                    : decode(reinterpret_cast<const uint8_t *>(encoded.constData()),
                                             size_t(encoded.size()), &width, &height, &channels, &bitDepth,
                                             &dpmX, &dpmY, &srgb, &profile, &profileLength, &pixels, &length);
            // The ABI returns ICC bytes separately so Qt can construct its
            // QColorSpace object using the same embedded profile.
            decodeMs = double(timer.nsecsElapsed()) / 1e6;
            if(status != 0 || (method == "rust_png" && !pixels))
                return 8;
            sourceChannels = channels;
            sourceBitDepth = method == "rust_png_direct" ? 8 : bitDepth;
            if(method == "rust_png_direct") {
                if(image.width() != int(width) || image.height() != int(height))
                    return 13;
                image.setDotsPerMeterX(int(dpmX));
                image.setDotsPerMeterY(int(dpmY));
                if(srgb)
                    image.setColorSpace(QColorSpace::SRgb);
                else if(profileLength)
                    image.setColorSpace(QColorSpace::fromIccProfile(
                        QByteArray(reinterpret_cast<const char *>(profile), qsizetype(profileLength))));
                release(profile, profileLength);
                conversionMs = 0.0;
            } else {
                timer.restart();
                image = qimageFromRust(release, pixels, length, width, height, channels, bitDepth, dpmX, dpmY,
                                        srgb, profile, profileLength);
                conversionMs = double(timer.nsecsElapsed()) / 1e6;
                if(image.isNull())
                    return 9;
            }
        }
        const QByteArray pixelHash = digest(image);
        if(repeat == 0)
            expected = pixelHash;
        if(pixelHash != expected)
            return 10;
        samples.append(QJsonObject{{"repeat", repeat},
                                   {"decode_ms", decodeMs},
                                   {"qimage_ms", conversionMs},
                                   {"combined_ms", decodeMs + conversionMs},
                                   {"width", image.width()},
                                   {"height", image.height()},
                                   {"format", int(image.format())},
                                   {"source_channels", int(sourceChannels)},
                                   {"source_bit_depth", int(sourceBitDepth)},
                                   {"bytes_per_line", image.bytesPerLine()},
                                   {"dots_per_meter_x", image.dotsPerMeterX()},
                                   {"dots_per_meter_y", image.dotsPerMeterY()},
                                   {"color_space_valid", image.colorSpace().isValid()},
                                   {"pixel_sha256", QString::fromLatin1(pixelHash)}});
    }
    const QJsonObject result{{"method", method},
                             {"input_bytes", encoded.size()},
                             {"input_sha256", QString::fromLatin1(QCryptographicHash::hash(encoded, QCryptographicHash::Sha256).toHex())},
                             {"samples", samples}};
    QTextStream(stdout) << QJsonDocument(result).toJson(QJsonDocument::Compact) << Qt::endl;
}
