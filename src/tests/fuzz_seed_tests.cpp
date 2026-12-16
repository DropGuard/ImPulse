#include "gtest_qt.h"
#include "components/directorymanager/enginebridge.h"
#include "engine_stack_fixture.h"
#include "utils/imagefactory.h"
#include <QColorSpace>
#include <QDir>
#include <QFile>

class TestFuzzSeeds : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestFuzzSeeds() : EngineStackFixture("fuzz-seeds") {
    }
};

TEST_F(TestFuzzSeeds, pngSeedsDecodeThroughProductionPath) {
    resetFixture();
    UiDecodePermit permit("test: fuzz seed replay");
    const QDir seeds(QString::fromUtf8(FUZZ_SEED_DIR) + "/png");
    const auto files = seeds.entryList({"*.png"}, QDir::Files, QDir::Name);
    ASSERT_FALSE(files.isEmpty());
    for(const QString &name : files) {
        const auto image = ImageFactory::createImage(seeds.filePath(name), false, loadPolicy());
        ASSERT_TRUE(image.has_value()) << qPrintable(name);
        ASSERT_TRUE(image && *image) << qPrintable(name);
        const auto pixels = (*image)->getImage();
        ASSERT_TRUE(pixels) << qPrintable(name);
        EXPECT_FALSE(pixels->isNull()) << qPrintable(name);
        EXPECT_GT(pixels->width(), 0) << qPrintable(name);
        EXPECT_GT(pixels->height(), 0) << qPrintable(name);
        if(name == "text.png") {
            EXPECT_EQ(pixels->text("Comment"), QStringLiteral("direct decode text"));
            EXPECT_EQ(pixels->text("XML:com.adobe.xmp"), QStringLiteral("<x/>"));
        } else if(name == "ztext.png") {
            EXPECT_EQ(pixels->text("Comment"), QStringLiteral("compressed text"));
        } else if(name == "metadata.png") {
            EXPECT_EQ(pixels->dotsPerMeterX(), 2835);
            EXPECT_EQ(pixels->dotsPerMeterY(), 2835);
            EXPECT_EQ(pixels->colorSpace(), QColorSpace(QColorSpace::SRgb));
        } else if(name == "indexed8.png") {
            EXPECT_EQ(pixels->format(), QImage::Format_Indexed8);
            EXPECT_EQ(pixels->colorTable().size(), 3);
        } else if(name == "interlaced.png" || name == "multi_idat.png") {
            EXPECT_EQ(pixels->size(), QSize(4, 4));
        }
    }
}

TEST_F(TestFuzzSeeds, listingSeedsParse) {
    const QDir seeds(QString::fromUtf8(FUZZ_SEED_DIR) + "/listing");
    const auto files = seeds.entryList({"*.bin"}, QDir::Files, QDir::Name);
    ASSERT_FALSE(files.isEmpty());
    for(const QString &name : files) {
        QFile file(seeds.filePath(name));
        ASSERT_TRUE(file.open(QIODevice::ReadOnly)) << qPrintable(name);
        EngineBridge::Snapshot snapshot;
        EXPECT_TRUE(EngineBridge::parseListing(file.readAll(), snapshot)) << qPrintable(name);
    }
}
