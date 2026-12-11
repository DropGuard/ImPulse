#include "gtest_qt.h"
#include "utils/pngoutput.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <future>

namespace {
QImage pixels(QRgb color = qRgb(20, 40, 60)) {
    QImage image(4, 3, QImage::Format_RGB32);
    image.fill(color);
    return image;
}

QStringList filesIn(const QString &directory) {
    return QDir(directory).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}
} // namespace

TEST(PngOutputTests, temporaryFileLivesUntilTheLastConsumerAndKeepsItsPixels) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto image = pixels();
    auto first = PngOutput::temporaryPng(image, directory.path(), 80);
    ASSERT_TRUE(first);
    const QString path = first->path();
    EXPECT_EQ(QImage(path, "png"), image);
    auto last = first;
    first.reset();
    EXPECT_TRUE(QFile::exists(path));
    last.reset();
    EXPECT_FALSE(QFile::exists(path));
    EXPECT_TRUE(filesIn(directory.path()).isEmpty());
}

TEST(PngOutputTests, newFileSurvivesItsReceiptAndRefusesCollisions) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath("export.PNG");
    auto image = pixels();
    image.setText(QStringLiteral("Description"), QStringLiteral("impulse-draft:/source.jpg"));
    image.setText(QStringLiteral("Author"), QStringLiteral("author"));
    auto artifact = PngOutput::newPng(image, path);
    ASSERT_TRUE(artifact);
    EXPECT_EQ(artifact->path(), path);
    artifact.reset();
    const QImage output(path, "png");
    ASSERT_FALSE(output.isNull());
    EXPECT_EQ(output.pixel(0, 0), image.pixel(0, 0));
    EXPECT_TRUE(output.text(QStringLiteral("Description")).isEmpty());
    EXPECT_EQ(output.text(QStringLiteral("Author")), QStringLiteral("author"));
    EXPECT_FALSE(PngOutput::newPng(pixels(qRgb(255, 0, 0)), path));
    EXPECT_EQ(QImage(path, "png"), output);
    const QString folder = directory.filePath("folder.png");
    ASSERT_TRUE(QDir().mkdir(folder));
    EXPECT_FALSE(PngOutput::newPng(image, folder));
    EXPECT_TRUE(QFileInfo(folder).isDir());
    EXPECT_FALSE(PngOutput::newPng(image, directory.filePath("export.jpg")));
    EXPECT_EQ(filesIn(directory.path()), QStringList({"export.PNG", "folder.png"}));
}

TEST(PngOutputTests, failedEncodingAndMissingDirectoriesLeaveNoOutput) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    EXPECT_FALSE(PngOutput::temporaryPng(QImage(), directory.path(), 80));
    EXPECT_FALSE(PngOutput::newPng(QImage(), directory.filePath("null.png")));
    EXPECT_FALSE(PngOutput::temporaryPng(pixels(), directory.filePath("missing"), 80));
    EXPECT_FALSE(PngOutput::newPng(pixels(), directory.filePath("missing/export.png")));
    EXPECT_TRUE(filesIn(directory.path()).isEmpty());
}

#ifndef Q_OS_WIN
TEST(PngOutputTests, refusesExistingAndDanglingSymbolicLinks) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString target = directory.filePath("target.png");
    ASSERT_TRUE(PngOutput::newPng(pixels(), target));
    const QString link = directory.filePath("link.png");
    ASSERT_TRUE(QFile::link(target, link));
    EXPECT_FALSE(PngOutput::newPng(pixels(qRgb(255, 0, 0)), link));
    EXPECT_TRUE(QFileInfo(link).isSymLink());
    EXPECT_EQ(QImage(target, "png"), pixels());
    ASSERT_TRUE(QFile::remove(target));
    ASSERT_TRUE(QFileInfo(link).isSymLink());
    EXPECT_FALSE(PngOutput::newPng(pixels(), link));
    EXPECT_TRUE(QFileInfo(link).isSymLink());
    EXPECT_FALSE(QFile::exists(target));
    EXPECT_EQ(filesIn(directory.path()), QStringList({"link.png"}));
}
#endif

TEST(PngOutputTests, concurrentPublishersCannotReplaceTheWinnersOutput) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath("winner.png");
    std::promise<void> start;
    const auto ready = start.get_future().share();
    const auto publish = [path, ready](QRgb color) {
        ready.wait();
        return PngOutput::newPng(pixels(color), path);
    };
    auto red = std::async(std::launch::async, publish, qRgb(255, 0, 0));
    auto blue = std::async(std::launch::async, publish, qRgb(0, 0, 255));
    start.set_value();
    const auto redResult = red.get();
    const auto blueResult = blue.get();
    ASSERT_NE(bool(redResult), bool(blueResult));
    EXPECT_EQ(QImage(path, "png").pixel(0, 0), redResult ? qRgb(255, 0, 0) : qRgb(0, 0, 255));
    EXPECT_EQ(filesIn(directory.path()), QStringList({"winner.png"}));
}
