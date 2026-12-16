#include "utils/pngdecode.h"

#include "callbackboundary.h"
#include "engineoperations.h"

#include <QColorSpace>
#include <QHash>
#include <QVector>
#include <limits>

namespace {
void collectText(void *opaque, EngineSeam::Bytes key, EngineSeam::Bytes value) noexcept {
    CallbackBoundary::invoke([&] {
        auto *text = static_cast<QHash<QString, QString> *>(opaque);
        text->insert(QString::fromLatin1(reinterpret_cast<const char *>(key.data), qsizetype(key.size)),
                     QString::fromUtf8(reinterpret_cast<const char *>(value.data), qsizetype(value.size)));
    });
}

int outputLayout(QImage::Format format) {
    switch(format) {
    case QImage::Format_RGB32:
    case QImage::Format_ARGB32: return EngineSeam::PngOutputBgra32;
    case QImage::Format_Grayscale8: return EngineSeam::PngOutputGray8;
    case QImage::Format_Indexed8: return EngineSeam::PngOutputIndexed8;
    default: return -1;
    }
}

// The decoder returns three separately owned buffers. Keeping them in one
// owner frees every buffer on all exits, including the non-indexed path that
// never reads palette or transparency.
struct DecodeOutput {
    EngineSeam::PngDecodeResult result;

    DecodeOutput(const DecodeOutput &) = delete;
    DecodeOutput &operator=(const DecodeOutput &) = delete;
    DecodeOutput() = default;
    ~DecodeOutput() {
        EngineSeam::freePngDecodeResult(&result);
    }
};

void applyColorInfo(QImage &image, const EngineSeam::PngDecodeResult &output) {
    image.setDotsPerMeterX(int(output.dotsPerMeterX));
    image.setDotsPerMeterY(int(output.dotsPerMeterY));
    if(output.srgb)
        image.setColorSpace(QColorSpace::SRgb);
    else if(output.iccProfileLength)
        image.setColorSpace(QColorSpace::fromIccProfile(
            QByteArray(reinterpret_cast<const char *>(output.iccProfile), qsizetype(output.iccProfileLength))));
}

bool applyPalette(QImage &image, const EngineSeam::PngDecodeResult &output) {
    if(output.paletteLength % 3 != 0)
        return false;
    QVector<QRgb> colors;
    colors.reserve(qsizetype(output.paletteLength / 3));
    for(std::size_t i = 0; i < output.paletteLength; i += 3) {
        const int index = int(i / 3);
        const int alpha = index < int(output.transparencyLength) ? output.transparency[index] : 255;
        colors.append(qRgba(output.palette[i], output.palette[i + 1], output.palette[i + 2], alpha));
    }
    image.setColorTable(colors);
    return true;
}

void applyText(QImage &image, const QHash<QString, QString> &textKeys) {
    for(auto it = textKeys.cbegin(); it != textKeys.cend(); ++it)
        image.setText(it.key(), it.value());
}

bool outputMatchesFormat(QImage::Format format, const EngineSeam::PngDecodeResult &output) {
    switch(format) {
    case QImage::Format_Indexed8: return output.indexed != 0;
    case QImage::Format_Grayscale8: return output.indexed == 0 && output.hasAlpha == 0;
    case QImage::Format_RGB32: return output.indexed == 0 && output.hasAlpha == 0;
    case QImage::Format_ARGB32: return output.indexed == 0 && output.hasAlpha != 0;
    default: return false;
    }
}
} // namespace

QImage decodePng(const QByteArray &bytes, QSize expectedSize, QImage::Format outputFormat) {
    if(expectedSize.isEmpty() || expectedSize.width() > std::numeric_limits<int>::max() / 4)
        return {};
    const int layout = outputLayout(outputFormat);
    if(layout < 0)
        return {};
    QImage image(expectedSize, outputFormat);
    if(image.isNull())
        return {};
    // Rust borrows the QImage bytes as an initialized mutable slice, including
    // row padding that narrow layouts do not overwrite.
    image.fill(0);
    DecodeOutput output;
    QHash<QString, QString> textKeys;
    const int status = EngineSeam::decodePngDirect(reinterpret_cast<const std::uint8_t *>(bytes.constData()),
                                                   size_t(bytes.size()), image.bits(), size_t(image.bytesPerLine()),
                                                   layout, &output.result, {collectText, &textKeys});
    if(status != 0 || output.result.width != uint32_t(expectedSize.width()) ||
       output.result.height != uint32_t(expectedSize.height()) || !outputMatchesFormat(outputFormat, output.result))
        return {};
    applyColorInfo(image, output.result);
    if(outputFormat == QImage::Format_Indexed8 && !applyPalette(image, output.result))
        return {};
    applyText(image, textKeys);
    return image;
}
