#include "animationdecoder.h"

#include <QBuffer>
#include <QImageReader>
#include <algorithm>
#include <limits>
#include <thread>
#include <utility>

namespace {
bool wasInterrupted(const std::function<bool()> &interrupted) {
    return interrupted && interrupted();
}

AnimationDecodeResult failure(QString error) {
    AnimationDecodeResult result;
    result.error = std::move(error);
    return result;
}

AnimationDecodeResult endOfStream() {
    AnimationDecodeResult result;
    result.endOfStream = true;
    return result;
}

QSize gifLogicalScreen(const QByteArray &bytes) {
    if(bytes.size() < 10 || (!bytes.startsWith("GIF87a") && !bytes.startsWith("GIF89a")))
        return {};
    const auto littleEndian16 = [&bytes](qsizetype offset) {
        return int(quint32(quint8(bytes.at(offset))) | (quint32(quint8(bytes.at(offset + 1))) << 8U));
    };
    return QSize(littleEndian16(6), littleEndian16(8));
}

std::optional<qsizetype> outputBytes(QSize size, QImage::Format format) {
    int depth = 0;
    if(format > QImage::Format_Invalid && format < QImage::NImageFormats)
        depth = QImage::toPixelFormat(format).bitsPerPixel();
    if(depth == 0) {
        // Some animation plugins expose dimensions but no output format.
        // Use every depth Qt can allocate rather than assuming the first frame.
        for(int value = 1; value < QImage::NImageFormats; ++value)
            depth = std::max(depth, int(QImage::toPixelFormat(static_cast<QImage::Format>(value)).bitsPerPixel()));
    }
    if(size.width() <= 0 || size.height() <= 0 || depth <= 0)
        return std::nullopt;
    const qsizetype maximum = std::numeric_limits<qsizetype>::max();
    const qsizetype width = size.width();
    const qsizetype height = size.height();
    if(width > (maximum - 31) / depth)
        return std::nullopt;
    // QImage scanlines are padded to a multiple of 32 bits.
    const qsizetype stride = ((width * depth + 31) / 32) * 4;
    if(stride > maximum / height)
        return std::nullopt;
    return stride * height;
}
} // namespace

class AnimationDecoder::Impl {
  public:
    Impl(const AnimationSource &source, qsizetype frameByteLimit, ReserveOutput reserve)
        : bytes(source.bytes), format(source.format), logicalScreenSize(gifLogicalScreen(bytes)),
          caller(std::this_thread::get_id()), maxFrameBytes(frameByteLimit), reserveOutput(std::move(reserve)) {
    }

    void requireCaller() const {
        if(std::this_thread::get_id() != caller)
            qFatal("AnimationDecoder must be constructed, used and destroyed on the same thread");
    }

    bool reopen(const std::function<bool()> &interrupted = {}) {
        requireCaller();
        // Destroy the handler before its device, including during seek replay.
        reader.reset();
        buffer.reset();
        nextIndex = 0;
        count = 0;
        loops = 0;
        ended = false;
        error.clear();
        countInitialized = false;
        metadataInitialized = false;
        return initialize(interrupted);
    }

    bool initialize(const std::function<bool()> &interrupted = {}) {
        requireCaller();
        if(wasInterrupted(interrupted))
            return false;
        if(metadataInitialized || !error.isEmpty())
            return true;
        if(!reader) {
            buffer = std::make_unique<QBuffer>();
            buffer->setData(bytes);
            if(!buffer->open(QIODevice::ReadOnly)) {
                error = QStringLiteral("Cannot open captured animation bytes");
                return true;
            }
            reader = std::make_unique<QImageReader>(buffer.get(), format);
        }
        if(!countInitialized) {
            if(wasInterrupted(interrupted))
                return false;
            count = std::max(0, reader->imageCount());
            countInitialized = true;
        }
        // An interrupted scan keeps completed metadata and resumes here on the
        // next demand, rather than exposing defaults or repeating imageCount().
        if(wasInterrupted(interrupted))
            return false;
        loops = reader->loopCount();
        metadataInitialized = true;
        return !wasInterrupted(interrupted);
    }

    enum class Admission {
        Continue,
        Interrupted,
        Finished
    };

    Admission admitFrame(const std::function<bool()> &interrupted, AnimationDecodeResult &out) {
        if(maxFrameBytes >= 0) {
            const QSize size = reader->size();
            if(wasInterrupted(interrupted))
                return Admission::Interrupted;
            const QImage::Format imageFormat = reader->imageFormat();
            if(wasInterrupted(interrupted))
                return Admission::Interrupted;
            // Qt GIF's metadata scan can shrink a logical screen which its
            // pixel decoder retains. Keep the header's canvas in the bound.
            const QSize canvas = size.expandedTo(logicalScreenSize);
            const auto required = size.isEmpty() ? std::nullopt : outputBytes(canvas, imageFormat);
            if(!required) {
                error = QStringLiteral("Cannot bound animation frame allocation from codec metadata");
                out = failure(error);
                return Admission::Finished;
            }
            if(*required > maxFrameBytes) {
                error = QStringLiteral("Animation frame exceeds the output byte limit");
                out = failure(error);
                return Admission::Finished;
            }
            const bool admitted = !reserveOutput || reserveOutput(*required);
            if(wasInterrupted(interrupted))
                return Admission::Interrupted;
            if(!admitted) {
                error = QStringLiteral("Animation frame cannot fit alongside displayed pixels");
                out = failure(error);
                return Admission::Finished;
            }
        }
        // GIF canRead() may already decode pixels, so reserve/check before it.
        const bool readable = reader->canRead();
        if(wasInterrupted(interrupted))
            return Admission::Interrupted;
        if(!readable) {
            if(nextIndex > 0 && count == 0 && reader->error() == QImageReader::UnknownError) {
                // Some sequential plugins cannot advertise their count. A clean
                // canRead() exhaustion after actual frames is their EOF signal.
                ended = true;
                out = endOfStream();
                return Admission::Finished;
            }
            error = nextIndex == 0 ? QStringLiteral("Captured animation contains no readable frame")
                                   : QStringLiteral("Animation ended before advertised frame %1").arg(nextIndex);
            if(reader->error() != QImageReader::UnknownError)
                error += QStringLiteral(": ") + reader->errorString();
            out = failure(error);
            return Admission::Finished;
        }
        return Admission::Continue;
    }

    AnimationDecodeResult readNext(const std::function<bool()> &interrupted) {
        if(!initialize(interrupted))
            return {};
        if(!error.isEmpty())
            return failure(error);
        if(ended || (count > 0 && nextIndex >= count)) {
            ended = true;
            return endOfStream();
        }
        if(nextIndex > std::numeric_limits<int>::max()) {
            error = QStringLiteral("Animation frame index exceeds the supported range");
            return failure(error);
        }
        AnimationDecodeResult preflight;
        const Admission admission = admitFrame(interrupted, preflight);
        if(admission == Admission::Interrupted)
            return {};
        if(admission == Admission::Finished)
            return preflight;

        QImage image = reader->read();
        const int index = static_cast<int>(nextIndex);
        if(!image.isNull())
            ++nextIndex;
        if(wasInterrupted(interrupted))
            return {};
        // This metadata belongs to the frame just read. In particular, GIF's
        // canRead() parses ahead and must never sit between read() and delay.
        const int delay = reader->nextImageDelay();
        if(wasInterrupted(interrupted))
            return {};
        if(image.isNull()) {
            error = QStringLiteral("Cannot decode animation frame %1: %2").arg(index).arg(reader->errorString());
            return failure(error);
        }
        if(maxFrameBytes >= 0 && image.sizeInBytes() > maxFrameBytes) {
            error = QStringLiteral("Animation frame exceeds the output byte limit");
            return failure(error);
        }

        AnimationFrame frame;
        frame.image = std::make_shared<const QImage>(std::move(image));
        frame.index = index;
        frame.delayMs = delay >= 0 ? delay : 100;
        frame.terminal = count > 0 && nextIndex == count;
        AnimationDecodeResult result;
        result.frame = std::move(frame);
        return result;
    }
    const QByteArray bytes;
    const QByteArray format;
    const QSize logicalScreenSize;
    const std::thread::id caller;
    const qsizetype maxFrameBytes;
    const ReserveOutput reserveOutput;
    // Declaration order also makes implicit destruction release the codec first.
    std::unique_ptr<QBuffer> buffer;
    std::unique_ptr<QImageReader> reader;
    qint64 nextIndex = 0;
    int count = 0;
    int loops = 0;
    bool countInitialized = false;
    bool metadataInitialized = false;
    bool ended = false;
    QString error;
};

AnimationDecoder::AnimationDecoder(const AnimationSource &source, qsizetype maxFrameBytes, ReserveOutput reserveOutput)
    : m_impl(std::make_unique<Impl>(source, maxFrameBytes, std::move(reserveOutput))) {
}

AnimationDecoder::~AnimationDecoder() {
    m_impl->requireCaller();
}

AnimationDecodeResult AnimationDecoder::readNext(const std::function<bool()> &interrupted) {
    return m_impl->readNext(interrupted);
}

AnimationDecodeResult AnimationDecoder::seek(int index, const std::function<bool()> &interrupted) {
    m_impl->requireCaller();
    if(wasInterrupted(interrupted))
        return {};
    if(index < 0 || (m_impl->count > 0 && index >= m_impl->count))
        return failure(QStringLiteral("Animation frame index %1 is out of range").arg(index));

    // GIF jump APIs are unsupported, and other handlers can silently wrap.
    // Reopening the captured bytes and replaying establishes the requested
    // logical index without trusting a handler's currentImageNumber().
    if(!m_impl->reopen(interrupted))
        return {};
    if(m_impl->count > 0 && index >= m_impl->count)
        return failure(QStringLiteral("Animation frame index %1 is out of range").arg(index));
    for(int next = 0;; ++next) {
        auto result = m_impl->readNext(interrupted);
        if(!result.frame) {
            if(result.endOfStream)
                return failure(QStringLiteral("Animation ended before requested frame %1").arg(index));
            return result;
        }
        if(next == index)
            return result;
    }
}

int AnimationDecoder::frameCount() const {
    m_impl->initialize();
    return m_impl->count;
}

int AnimationDecoder::loopCount() const {
    m_impl->initialize();
    return m_impl->loops;
}
