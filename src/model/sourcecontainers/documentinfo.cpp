#include "documentinfo.h"

#include "utils/metaprobe.h"
#include "utils/fileoperations.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <utility>

namespace {
bool hasKnownImageMime(const QByteArray &mimeName, const QByteArray &suffix) {
    return mimeName == "image/jpeg" || mimeName == "image/png" || mimeName == "image/gif" || mimeName == "image/webp" ||
           (mimeName == "audio/x-riff" && suffix == "webp") || mimeName == "image/jxl" || mimeName == "image/avif" ||
           mimeName == "image/bmp";
}

}

std::optional<DocumentInfo::Source> DocumentInfo::capture(const QString &path, const LoadPolicy &policy) {
    QFileInfo fileInfo(path);
    fileInfo.makeAbsolute();
    if(!fileInfo.isFile()) {
        qDebug() << "FileInfo: cannot open: " << path;
        return std::nullopt;
    }
    // QFileInfo is lazy: freeze every metadata field the captured document
    // exposes now, not on its first getter after a rename or deletion.
    (void)fileInfo.size();
    (void)fileInfo.lastModified();

    FileOpResult result;
    auto header = FileOperations::readShared(fileInfo.filePath(), result, ProbeBytes);
    if(!header)
        return std::nullopt;
    QMimeDatabase mimeDb;
    const auto mimeName = mimeDb.mimeTypeForData(*header).name().toUtf8();
    const auto suffix = fileInfo.suffix().toLower().toUtf8();
    const auto fileNameMimes = mimeDb.mimeTypesForFileName(fileInfo.fileName());
    const bool videoSuffix = std::any_of(fileNameMimes.cbegin(), fileNameMimes.cend(), [](const QMimeType &mime) {
        return mime.name().startsWith("video/");
    });
    // Recognized image MIME types outrank a video suffix.
    // Known video MIME/suffixes stay bounded even with playback off and no
    // configured formats; filename-only MIME lookup does not reopen the path.
    if(!hasKnownImageMime(mimeName, suffix) &&
       (mimeName.startsWith("video/") || videoSuffix || policy.videoFormats.contains(mimeName) ||
        policy.videoFormats.values().contains(suffix)))
        return Source{std::move(fileInfo), std::move(*header)};

    auto bytes = FileOperations::readShared(fileInfo.filePath(), result);
    if(!bytes)
        return std::nullopt;
    return Source{std::move(fileInfo), std::move(*bytes)};
}

DocumentInfo::DocumentInfo(QString path, const LoadPolicy &policy)
    : m_fileInfo(path), m_documentType(DocumentType::NONE), m_orientation(0), m_format("") {
    const auto source = capture(path, policy);
    if(!source)
        return;
    m_fileInfo = source->fileInfo;
    detectFormat(source->bytes, policy);
    loadExifTags(source->bytes);
}

DocumentInfo::DocumentInfo(const Source &source, const LoadPolicy &policy)
    : m_fileInfo(source.fileInfo), m_documentType(DocumentType::NONE), m_orientation(0), m_format("") {
    detectFormat(source.bytes, policy);
    loadExifTags(source.bytes);
}

DocumentInfo::~DocumentInfo() {
}

// ##############################################################
// ####################### PUBLIC METHODS #######################
// ##############################################################

QString DocumentInfo::directoryPath() const {
    return m_fileInfo.absolutePath();
}

QString DocumentInfo::filePath() const {
    return m_fileInfo.absoluteFilePath();
}

QString DocumentInfo::fileName() const {
    return m_fileInfo.fileName();
}

QString DocumentInfo::baseName() const {
    return m_fileInfo.baseName();
}

std::unique_ptr<DocumentInfo> DocumentInfo::atPath(const QString &path) const {
    auto copy = std::make_unique<DocumentInfo>(*this);
    if(path != filePath())
        copy->m_fileInfo.setFile(path);
    return copy;
}

// bytes
qint64 DocumentInfo::fileSize() const {
    return m_fileInfo.size();
}

DocumentType DocumentInfo::type() const {
    return m_documentType;
}

QMimeType DocumentInfo::mimeType() const {
    return m_mimeType;
}

const QString &DocumentInfo::format() const {
    return m_format;
}

QDateTime DocumentInfo::lastModified() const {
    return m_fileInfo.lastModified();
}

// For cases like orientation / even mimetype change we just reload
// Image from scratch, so don`t bother handling it here
void DocumentInfo::refresh() {
    m_fileInfo.refresh();
}

int DocumentInfo::exifOrientation() const {
    return m_orientation;
}

// ##############################################################
// ####################### PRIVATE METHODS ######################
// ##############################################################
void DocumentInfo::detectFormat(const QByteArray &bytes, const LoadPolicy &policy) {
    if(m_documentType != DocumentType::NONE)
        return;
    // The Rust probe consumes this same captured buffer; it does not reopen
    // the source path. Qt still owns MIME/video policy and codec-specific
    // behavior below.
    const auto rustProbe = EngineMetaProbe::probeCapturedBytes(bytes);
    const auto rustAnimatedFor = [&rustProbe](EngineMetaProbe::Format expected) -> std::optional<bool> {
        if(!rustProbe || rustProbe->format != expected)
            return std::nullopt;
        return rustProbe->animated;
    };
    QMimeDatabase mimeDb;
    m_mimeType = mimeDb.mimeTypeForData(bytes);
    auto mimeName = m_mimeType.name().toUtf8();
    auto suffix = m_fileInfo.suffix().toLower().toUtf8();
    if(mimeName == "image/jpeg") {
        m_format = "jpg";
        m_documentType = DocumentType::STATIC;
    } else if(mimeName == "image/png") {
        if(QImageReader::supportedImageFormats().contains("apng") && detectAPNG(bytes)) {
            m_format = "apng";
            m_documentType = DocumentType::ANIMATED;
        } else {
            m_format = "png";
            m_documentType = DocumentType::STATIC;
        }
    } else if(mimeName == "image/gif") {
        m_format = "gif";
        m_documentType = DocumentType::ANIMATED;
    } else if(mimeName == "image/webp" || (mimeName == "audio/x-riff" && suffix == "webp")) {
        m_format = "webp";
        const bool animated = rustAnimatedFor(EngineMetaProbe::Format::WebP).value_or(detectAnimatedWebP(bytes));
        m_documentType = animated ? DocumentType::ANIMATED : DocumentType::STATIC;
    } else if(mimeName == "image/jxl") {
        m_format = "jxl";
        m_documentType = detectAnimatedJxl(bytes) ? DocumentType::ANIMATED : DocumentType::STATIC;
        if(m_documentType == DocumentType::ANIMATED && !policy.jxlAnimation) {
            m_documentType = DocumentType::NONE;
            qDebug() << "animated jxl is off; skipping file";
        }
    } else if(mimeName == "image/avif") {
        m_format = "avif";
        const bool animated = rustAnimatedFor(EngineMetaProbe::Format::Avif).value_or(false);
        m_documentType = animated ? DocumentType::ANIMATED : DocumentType::STATIC;
    } else if(mimeName == "image/bmp") {
        m_format = "bmp";
        m_documentType = DocumentType::STATIC;
    } else if(policy.videoPlayback && policy.videoFormats.contains(mimeName)) {
        m_documentType = DocumentType::VIDEO;
        m_format = policy.videoFormats.value(mimeName);
    } else {
        // just try to open via suffix if all of the above fails
        m_format = suffix;
        if(m_format.compare("jfif", Qt::CaseInsensitive) == 0)
            m_format = "jpg";
        if(policy.videoPlayback && policy.videoFormats.values().contains(suffix))
            m_documentType = DocumentType::VIDEO;
        else
            m_documentType = DocumentType::STATIC;
    }
    loadExifOrientation(bytes);
}

// Keep Qt-facing APNG admission within 120 bytes; the general Rust probe uses
// a larger header window and must not widen this classification policy.
bool DocumentInfo::detectAPNG(const QByteArray &bytes) {
    return bytes.left(120).contains("acTL");
}

// Qt MIME can select WebP for a header the stricter Rust magic probe does not
// recognize. This narrow fallback retains that classification policy.
bool DocumentInfo::detectAnimatedWebP(const QByteArray &bytes) {
    return bytes.size() > 20 && bytes.mid(12, 4) == "VP8X" && (static_cast<unsigned char>(bytes.at(20)) & 0x02u) != 0;
}

// TODO avoid creating multiple QImageReader instances
bool DocumentInfo::detectAnimatedJxl(const QByteArray &bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader r(&buffer, "jxl");
    return r.supportsAnimation();
}

namespace {
std::atomic<int> s_guiThreadExifReads{0};
}

int DocumentInfo::guiThreadExifReads() {
    return s_guiThreadExifReads.load(std::memory_order_relaxed);
}

void DocumentInfo::loadExifTags(const QByteArray &bytes) {
    m_exifTags.clear();
#ifdef USE_EXIV2
    if(bytes.isEmpty())
        return;
    if(const auto *app = QCoreApplication::instance(); app && QThread::currentThread() == app->thread())
        s_guiThreadExifReads.fetch_add(1, std::memory_order_relaxed);
    try {
        std::unique_ptr<Exiv2::Image> image;

        // Both Exiv2 0.27 and 0.28 accept this memory overload. Metadata and
        // pixels see the same capture even if its path was replaced meanwhile.
        image = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()), bytes.size());

        assert(image.get() != 0);
        image->readMetadata();
        Exiv2::ExifData &exifData = image->exifData();
        if(exifData.empty())
            return;

        Exiv2::ExifKey make("Exif.Image.Make");
        Exiv2::ExifKey model("Exif.Image.Model");
        Exiv2::ExifKey dateTime("Exif.Image.DateTime");
        Exiv2::ExifKey exposureTime("Exif.Photo.ExposureTime");
        Exiv2::ExifKey fnumber("Exif.Photo.FNumber");
        Exiv2::ExifKey isoSpeedRatings("Exif.Photo.ISOSpeedRatings");
        Exiv2::ExifKey flash("Exif.Photo.Flash");
        Exiv2::ExifKey focalLength("Exif.Photo.FocalLength");
        Exiv2::ExifKey userComment("Exif.Photo.UserComment");

        Exiv2::ExifData::const_iterator it;

        it = exifData.findKey(make);
        if(it != exifData.end() /* && it->count() */)
            m_exifTags.insert(QObject::tr("Make"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(model);
        if(it != exifData.end())
            m_exifTags.insert(QObject::tr("Model"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(dateTime);
        if(it != exifData.end())
            m_exifTags.insert(QObject::tr("Date/Time"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(exposureTime);
        if(it != exifData.end()) {
            Exiv2::Rational r = it->toRational();
            if(r.first < r.second) {
                qreal exp = round(static_cast<qreal>(r.second) / r.first);
                m_exifTags.insert(QObject::tr("ExposureTime"), "1/" + QString::number(exp) + QObject::tr(" sec"));
            } else {
                qreal exp = round(static_cast<qreal>(r.first) / r.second);
                m_exifTags.insert(QObject::tr("ExposureTime"), QString::number(exp) + QObject::tr(" sec"));
            }
        }

        it = exifData.findKey(fnumber);
        if(it != exifData.end()) {
            Exiv2::Rational r = it->toRational();
            qreal fn = static_cast<qreal>(r.first) / r.second;
            m_exifTags.insert(QObject::tr("F Number"), "f/" + QString::number(fn, 'g', 3));
        }

        it = exifData.findKey(isoSpeedRatings);
        if(it != exifData.end())
            m_exifTags.insert(QObject::tr("ISO Speed ratings"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(flash);
        if(it != exifData.end())
            m_exifTags.insert(QObject::tr("Flash"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(focalLength);
        if(it != exifData.end()) {
            Exiv2::Rational r = it->toRational();
            qreal fn = static_cast<qreal>(r.first) / r.second;
            m_exifTags.insert(QObject::tr("Focal Length"), QString::number(fn, 'g', 3) + QObject::tr(" mm"));
        }

        it = exifData.findKey(userComment);
        if(it != exifData.end()) {
            // crop out 'charset=ascii' etc"
            auto comment = QString::fromStdString(it->value().toString());
            if(comment.startsWith("charset="))
                comment.remove(0, comment.indexOf(" ") + 1);
            m_exifTags.insert(QObject::tr("UserComment"), comment);
        }
    }

    // Exiv2 0.27 and 0.28 expose read failures through this common base.
    catch(Exiv2::Error &e) {
        qDebug() << "Caught Exiv2 exception:\n" << e.what() << "\n";
        return;
    }
#else
    Q_UNUSED(bytes)
#endif
}

const QMap<QString, QString> &DocumentInfo::getExifTags() const {
    return m_exifTags;
}

void DocumentInfo::loadExifOrientation(const QByteArray &bytes) {
    if(m_documentType == DocumentType::VIDEO || m_documentType == DocumentType::NONE)
        return;

    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, m_format.toLatin1());
    if(reader.canRead())
        m_orientation = static_cast<int>(reader.transformation());
}
