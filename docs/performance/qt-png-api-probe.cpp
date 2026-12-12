// Standalone public-Qt API experiment. Does not alter production decoding.
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QColorSpace>
#include <QTextStream>
#include <algorithm>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if(argc < 2) return 2;
    QFile input(QString::fromLocal8Bit(argv[1]));
    if(!input.open(QIODevice::ReadOnly)) return 3;
    const QByteArray bytes = input.readAll();
    const bool profile = argc > 2 && QByteArray(argv[2]) == "profile";
    const QStringList variants = profile ? QStringList{"current_reader"}
                                        : QStringList{"current_reader", "explicit_format_only", "from_data"};
    QImage expected;
    QJsonArray samples;
    for(int repeat = 0; repeat < (profile ? 16 : 9); ++repeat) {
        for(int step = 0; step < variants.size(); ++step) {
            const QString variant = variants.at((step + repeat) % variants.size());
            QImage image;
            QElapsedTimer timer;
            timer.start();
            bool ok = false;
            if(variant == "from_data") {
                ok = image.loadFromData(bytes, "png");
            } else {
                QBuffer buffer;
                buffer.setData(bytes);
                buffer.open(QIODevice::ReadOnly);
                QImageReader reader(&buffer, "png");
                if(variant == "explicit_format_only")
                    reader.setAutoDetectImageFormat(false);
                const QSize originalSize = reader.size();
                ok = reader.read(&image) && image.size() == originalSize;
            }
            const double elapsed = double(timer.nsecsElapsed()) / 1e6;
            if(!ok || image.isNull()) return 4;
            if(expected.isNull()) expected = image;
            bool sameTexts = image.textKeys() == expected.textKeys();
            for(const QString &key : expected.textKeys())
                sameTexts = sameTexts && image.text(key) == expected.text(key);
            if(image != expected || image.colorSpace() != expected.colorSpace()
               || !sameTexts || image.offset() != expected.offset()
               || image.dotsPerMeterX() != expected.dotsPerMeterX()
               || image.dotsPerMeterY() != expected.dotsPerMeterY()) return 5;
            samples.append(QJsonObject{{"variant", variant}, {"repeat", repeat}, {"reader_ms", elapsed}});
        }
    }
    const QJsonObject report{{"qt", qVersion()}, {"input_sha256", QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())},
                             {"input_bytes", bytes.size()}, {"width", expected.width()}, {"height", expected.height()},
                             {"format", expected.format()}, {"same_pixels_and_metadata", true}, {"samples", samples}};
    QTextStream(stdout) << QJsonDocument(report).toJson();
}
