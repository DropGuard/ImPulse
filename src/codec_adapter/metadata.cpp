#include "codecadapter.h"
#include "codecimplementation.h"
#include <QDebug>
#include <QObject>
#include <cmath>
#include <limits>
#include <new>
#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

QMap<QString, QString> CodecAdapter::exifTags(const QByteArray &bytes) noexcept {
    QMap<QString, QString> tags;
#ifdef USE_EXIV2
    if(bytes.isEmpty())
        return tags;
    try {
        std::unique_ptr<Exiv2::Image> image;

        // Both Exiv2 0.27 and 0.28 accept this memory overload. Metadata and
        // pixels see the same capture even if its path was replaced meanwhile.
        image = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()), bytes.size());

        if(!image)
            return {};
        image->readMetadata();
        Exiv2::ExifData &exifData = image->exifData();
        if(exifData.empty())
            return tags;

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
            tags.insert(QObject::tr("Make"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(model);
        if(it != exifData.end())
            tags.insert(QObject::tr("Model"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(dateTime);
        if(it != exifData.end())
            tags.insert(QObject::tr("Date/Time"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(exposureTime);
        if(it != exifData.end()) {
            Exiv2::Rational r = it->toRational();
            if(r.first < r.second) {
                qreal exp = round(static_cast<qreal>(r.second) / r.first);
                tags.insert(QObject::tr("ExposureTime"), "1/" + QString::number(exp) + QObject::tr(" sec"));
            } else {
                qreal exp = round(static_cast<qreal>(r.first) / r.second);
                tags.insert(QObject::tr("ExposureTime"), QString::number(exp) + QObject::tr(" sec"));
            }
        }

        it = exifData.findKey(fnumber);
        if(it != exifData.end()) {
            Exiv2::Rational r = it->toRational();
            qreal fn = static_cast<qreal>(r.first) / r.second;
            tags.insert(QObject::tr("F Number"), "f/" + QString::number(fn, 'g', 3));
        }

        it = exifData.findKey(isoSpeedRatings);
        if(it != exifData.end())
            tags.insert(QObject::tr("ISO Speed ratings"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(flash);
        if(it != exifData.end())
            tags.insert(QObject::tr("Flash"), QString::fromStdString(it->value().toString()));

        it = exifData.findKey(focalLength);
        if(it != exifData.end()) {
            Exiv2::Rational r = it->toRational();
            qreal fn = static_cast<qreal>(r.first) / r.second;
            tags.insert(QObject::tr("Focal Length"), QString::number(fn, 'g', 3) + QObject::tr(" mm"));
        }

        it = exifData.findKey(userComment);
        if(it != exifData.end()) {
            // crop out 'charset=ascii' etc"
            auto comment = QString::fromStdString(it->value().toString());
            if(comment.startsWith("charset="))
                comment.remove(0, comment.indexOf(" ") + 1);
            tags.insert(QObject::tr("UserComment"), comment);
        }
    }

    // Exiv2 0.27 and 0.28 expose read failures through this common base.
    catch(Exiv2::Error &e) {
        qDebug() << "Caught Exiv2 exception:\n" << e.what() << "\n";
        return tags;
    } catch(const std::bad_alloc &) {
        allocationFailure();
    } catch(...) {
        unexpectedException();
    }
    return tags;
#else
    Q_UNUSED(bytes)
    return tags;
#endif
}

std::optional<QByteArray> CodecAdapter::carryMetadata(const QByteArray &source, const QByteArray &pixels,
                                                      bool resetOrientation) noexcept {
#ifdef USE_EXIV2
    if(source.isEmpty() || pixels.isEmpty())
        return std::nullopt;
    try {
        const std::unique_ptr<Exiv2::Image> from =
            Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(source.constData()), source.size());
        if(!from)
            return std::nullopt;
        from->readMetadata();
        if(from->exifData().empty() && from->xmpData().empty() && from->iptcData().empty())
            return std::nullopt;

        const std::unique_ptr<Exiv2::Image> to =
            Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(pixels.constData()), pixels.size());
        if(!to)
            return std::nullopt;
        to->readMetadata();
        to->setExifData(from->exifData());
        to->setXmpData(from->xmpData());
        to->setIptcData(from->iptcData());
        if(resetOrientation) {
            Exiv2::ExifData &exif = to->exifData();
            auto it = exif.findKey(Exiv2::ExifKey("Exif.Image.Orientation"));
            if(it != exif.end())
                it->setValue("1"); // normal: the pixels already carry the rotation
            // the XMP twin: Lightroom-class tools sync tiff:Orientation into the
            // XMP block, and a stale one would double-rotate in XMP-respecting
            // viewers too. Absent = end = no touch, same as the EXIF reset
            auto xmpOrientation = to->xmpData().findKey(Exiv2::XmpKey("Xmp.tiff.Orientation"));
            if(xmpOrientation != to->xmpData().end())
                xmpOrientation->setValue("1");
        }
        // MemIo writes to its own storage. Copy the complete result before
        // destroying Exiv2; the caller's pixel encoding remains a safe fallback.
        to->writeMetadata();
        const auto size = to->io().size();
        if(size == 0 || static_cast<quint64>(size) > static_cast<quint64>(std::numeric_limits<qsizetype>::max()))
            return std::nullopt;
        const auto *data = to->io().mmap();
        if(!data)
            return std::nullopt;
        return QByteArray(reinterpret_cast<const char *>(data), static_cast<qsizetype>(size));
    } catch(const std::bad_alloc &) {
        allocationFailure();
    } catch(const Exiv2::Error &e) {
        // Keep the untouched pixel encoding if this format or metadata block
        // cannot be rewritten. Nothing has been committed to the destination.
        qDebug() << "[FileOperations] metadata carry failed:" << e.what();
        return std::nullopt;
    } catch(...) {
        unexpectedException();
    }
#else
    Q_UNUSED(source)
    Q_UNUSED(pixels)
    Q_UNUSED(resetOrientation)
    return std::nullopt;
#endif
}
