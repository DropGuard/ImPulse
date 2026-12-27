module;
#include "documentinfo.h"
#include "documentsource.h"
#include "loadpolicy.h"
#include "codecadapter.h"
#include <QBuffer>
#include <QCoreApplication>
#include <QImageReader>
#include <QMimeDatabase>
#include <QThread>
#include <atomic>
#include <optional>

module impulse.documents;
import impulse.media;

namespace {
std::atomic<int> s_guiThreadExifReads{0};

// Keep Qt-facing APNG admission within 120 bytes; the general Rust probe uses
// a larger header window and must not widen this classification policy.
bool detectAPNG(const QByteArray &bytes) {
    return bytes.left(120).contains("acTL");
}

// Qt MIME can select WebP for a header the stricter Rust magic probe does not
// recognize. This narrow fallback retains that classification policy.
bool detectAnimatedWebP(const QByteArray &bytes) {
    return bytes.size() > 20 && bytes.mid(12, 4) == "VP8X" && (static_cast<unsigned char>(bytes.at(20)) & 0x02u) != 0;
}

// TODO avoid creating multiple QImageReader instances
bool detectAnimatedJxl(const QByteArray &bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader r(&buffer, "jxl");
    return r.supportsAnimation();
}

void classifyJxl(DocumentInfo &info, const QByteArray &bytes, const LoadPolicy &policy) {
    info.type = detectAnimatedJxl(bytes) ? DocumentType::ANIMATED : DocumentType::STATIC;
    if(info.type == DocumentType::ANIMATED && !policy.jxlAnimation) {
        info.type = DocumentType::NONE;
        qDebug() << "animated jxl is off; skipping file";
    }
}

void classifyFallback(DocumentInfo &info, const QByteArray &suffix, const LoadPolicy &policy) {
    // just try to open via suffix if all of the above fails
    info.format = suffix;
    if(info.format.compare("jfif", Qt::CaseInsensitive) == 0)
        info.format = "jpg";
    if(policy.videoPlayback && policy.videoFormats.values().contains(suffix))
        info.type = DocumentType::VIDEO;
    else
        info.type = DocumentType::STATIC;
}

bool classifyKnownMime(DocumentInfo &info, const QByteArray &mimeName, const QByteArray &suffix,
                       const QByteArray &bytes, const LoadPolicy &policy, const EngineMetaProbe::Result *rustProbe) {
    const auto rustAnimatedFor = [rustProbe](EngineMetaProbe::Format expected) -> std::optional<bool> {
        if(!rustProbe || rustProbe->format != expected)
            return std::nullopt;
        return rustProbe->animated;
    };
    const auto format = DocumentInput::imageFormat(mimeName, suffix);
    if(format.isEmpty()) {
        if(!policy.videoPlayback || !policy.videoFormats.contains(mimeName))
            return false;
        info.type = DocumentType::VIDEO;
        info.format = policy.videoFormats.value(mimeName);
        return true;
    }
    info.format = QString::fromLatin1(format);
    info.type = DocumentType::STATIC;
    if(format == "png" && QImageReader::supportedImageFormats().contains("apng") && detectAPNG(bytes)) {
        info.format = "apng";
        info.type = DocumentType::ANIMATED;
    } else if(format == "gif" || (format == "avif" && rustAnimatedFor(EngineMetaProbe::Format::Avif).value_or(false))) {
        info.type = DocumentType::ANIMATED;
    } else if(format == "webp") {
        if(rustAnimatedFor(EngineMetaProbe::Format::WebP).value_or(detectAnimatedWebP(bytes)))
            info.type = DocumentType::ANIMATED;
    } else if(format == "jxl") {
        classifyJxl(info, bytes, policy);
    }
    return true;
}

void loadExifOrientation(DocumentInfo &info, const QByteArray &bytes) {
    if(info.type == DocumentType::VIDEO || info.type == DocumentType::NONE)
        return;

    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, info.format.toLatin1());
    if(reader.canRead())
        info.exifOrientation = static_cast<int>(reader.transformation());
}
} // namespace

int DocumentInput::guiThreadExifReads() {
    return s_guiThreadExifReads.load(std::memory_order_relaxed);
}

DocumentInfo DocumentInput::inspect(const QString &path, const LoadPolicy &policy) {
    if(const auto source = capture(path, policy))
        return inspect(*source, policy);
    DocumentInfo info;
    info.fileInfo.setFile(path);
    return info;
}

DocumentInfo DocumentInput::inspect(const DocumentSource &source, const LoadPolicy &policy) {
    DocumentInfo info;
    info.fileInfo = source.fileInfo;
    const auto &bytes = source.bytes;
    // The Rust probe consumes this same captured buffer; it does not reopen
    // the source path. Qt still owns MIME/video policy and codec-specific
    // behavior below.
    const auto rustProbe = EngineMetaProbe::probeCapturedBytes(bytes);
    QMimeDatabase mimeDb;
    info.mimeType = mimeDb.mimeTypeForData(bytes);
    const auto mimeName = info.mimeType.name().toUtf8();
    const auto suffix = info.fileInfo.suffix().toLower().toUtf8();
    if(!classifyKnownMime(info, mimeName, suffix, bytes, policy, rustProbe ? &*rustProbe : nullptr))
        classifyFallback(info, suffix, policy);
    loadExifOrientation(info, bytes);
#ifdef USE_EXIV2
    if(!bytes.isEmpty())
        if(const auto *app = QCoreApplication::instance(); app && QThread::currentThread() == app->thread())
            s_guiThreadExifReads.fetch_add(1, std::memory_order_relaxed);
#endif
    info.exifTags = CodecAdapter::exifTags(bytes);
    return info;
}
