// The cold open and the named open's lifecycle: the provisional frame, the
// landing that adopts or refuses it, the reveal that belongs to the first
// ready frame, and the row steps queued behind a landing. One subject - what
// happens between loadPath() and the first frame on screen - and the tests
// read it straight-line: right after the open, no event has run, so what
// already happened is provable without waiting. The real MainWindow is built
// under offscreen, as core_nav_tests does: the reveal is a window subject.

#include "gtest_qt.h"
#include <QtTest/qtestcase.h>
#include <QApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSet>
#include <QStringList>
#include <QThread>

#include "core.h"
#include "utils/diagnostics.h"
#include "components/actionmanager/actionmanager.h"
#include "utils/imagefactory.h" // UiDecodePermit: the decode guard the opens answer to
#include "gui/crop/croppanel.h" // CropPanel: the shownOnce probe
#include "core_test_helpers.h"
#include "manual_scheduler.h"
#include "testhelpers.h"

class TestColdOpen : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons; // the app's process-wide state, by construction
    QString m_base;

    // 8x8 red PNG via the shared factory
    void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }

    QString uniqueDir(const QString &tag) {
        const QString dir = QDir(m_base).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("cold");
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

// A cold open whose file does not decode must still show the window. The
// reveal was owned by the first READY frame alone; a failed load closed the
// view and announced itself, but never cleared the pending reveal, so the
// window main deliberately held back stayed hidden with the error in it.
TEST_F(TestColdOpen, coldOpenOfAnUndecodableFileStillRevealsTheWindow) {
    const QString dir = uniqueDir("coldbroken");
    const QString broken = QDir(dir).filePath("broken.png");
    {
        QFile file(broken);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write("this is not a png"), 0);
    }
    Core core;
    ASSERT_NE(core.mainWindow(), nullptr);
    ASSERT_FALSE(core.mainWindow()->isVisible());
    ASSERT_TRUE(core.loadPath(broken));
    ASSERT_TRUE(core.firstFramePending());
    core.finishStartup();
    EXPECT_FALSE(core.mainWindow()->isVisible());
    ASSERT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    EXPECT_TRUE(core.mainWindow()->isVisible()) << "the failed first load left the window hidden";
    EXPECT_EQ(core.currentFilePath(), broken);
}

TEST_F(TestColdOpen, anOpenFromTheActiveImageNotifyRetiresThePreviousFrameEffects) {
    const QString first = QDir(uniqueDir("notify-first")).filePath("first.png");
    const QString replacement = QDir(uniqueDir("notify-replacement")).filePath("replacement.png");
    writeImage(first);
    writeImage(replacement);
    ManualScheduler scheduler;
    coretest::FakeInteractions ui;
    coretest::RecordingView view;
    coretest::FakeOverlayHost overlays;
    Core::Deps deps;
    deps.scheduler = &scheduler;
    deps.headless = true;
    deps.ui = &ui;
    deps.view = &view;
    deps.overlays = &overlays;
    Core core(deps);
    bool redirected = false;
    QPropertyChangeHandler activeNotify(core.viewState().hasActiveImage, [&] {
        if(!core.viewState().hasActiveImage || redirected)
            return;
        redirected = true;
        EXPECT_EQ(view.showImageCalls, 0);
        EXPECT_TRUE(core.loadPath(replacement));
        EXPECT_TRUE(core.firstFramePending());
        EXPECT_TRUE(core.viewState().delayModel);
    });
    ASSERT_TRUE(core.loadPath(first));
    ASSERT_TRY_TRUE_TIMEOUT(redirected && core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), replacement);
    EXPECT_EQ(core.viewState().currentInfo.value().filePath, replacement);
    EXPECT_EQ(view.showImageCalls, 1) << "the retired first frame reached the view after its active notify";
    EXPECT_EQ(overlays.saveOverlayHides, 1);
    EXPECT_FALSE(core.firstFramePending());
    EXPECT_FALSE(core.viewState().delayModel);
}

// Opening a file is a navigation like any other: the tier-1 decode runs on
// the pool and the frame arrives as imageReady. It used to take the
// synchronous branch of loadFileIndex, a full-resolution decode on the UI
// thread for every open from the command line or a file manager.
TEST_F(TestColdOpen, openingAFileDecodesNothingOnTheUiThread) {
    const QString dir = uniqueDir("opennosync");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);
    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(a), 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), 0) << "the cold open decoded on the UI thread";
    // and a warm open in the same directory
    ASSERT_TRUE(core.loadPath(b));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(b), 10000);
    EXPECT_EQ(core.currentFilePath(), b);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), 0) << "the warm open decoded on the UI thread";
}

// The file the user names is listed by its content, not its name: the engine
// reads its head past the extension whitelist (scan.rs, meta::sniff), so a
// renamed image opens cold, and warm too — a folder already open is reopened
// with the name, since only an open carries it to the engine.
TEST_F(TestColdOpen, aNamedImageWithAnUnlistedExtensionOpensByItsContent) {
    const QString dir = uniqueDir("namedsniff");
    const QString a = QDir(dir).filePath("a.png");
    writeImage(a);
    const QString coldPng = QDir(dir).filePath("cold.png");
    const QString warmPng = QDir(dir).filePath("warm.png");
    writeImage(coldPng);
    writeImage(warmPng);
    const QString cold = QDir(dir).filePath("cold.dat");
    const QString warm = QDir(dir).filePath("warm.dat");
    ASSERT_TRUE(QFile::rename(coldPng, cold));
    ASSERT_TRUE(QFile::rename(warmPng, warm));

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(cold));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(cold), 10000);
    EXPECT_EQ(core.currentFilePath(), cold);

    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == a, 10000);
    ASSERT_TRUE(core.loadPath(warm));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(warm), 10000);
    EXPECT_EQ(core.currentFilePath(), warm);
    EXPECT_EQ(overlayFake.errorCalls, 0) << qPrintable(overlayFake.lastError);
}

// The first frame of a named open no longer waits for enumeration: the decode
// is submitted while the engine is still scanning, and the landing adopts the
// row afterwards. Straight-line after the open, no event has been processed, so
// the landing provably has not happened and the decode provably has.
TEST_F(TestColdOpen, aColdOpenSubmitsTheFirstFrameBeforeTheListingLands) {
    const QString dir = uniqueDir("firstframe");
    const QString file = QDir(dir).filePath("first.png");
    writeImage(file);

    Core core;
    ASSERT_TRUE(core.loadPath(file));
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_FALSE(core.directoryModel()->listing().containsFile(file));
    EXPECT_FALSE(core.directoryModel()->listing().isSettled());
    EXPECT_TRUE(core.directoryModel()->loaderBusy()) << "the cold open waited for its listing";
    EXPECT_TRUE(core.firstFramePending());

    // the landing adopts: the row exists, the open completes, the frame stays
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(core.directoryModel()->listing().containsFile(file));
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_TRUE(core.directoryModel()->isLoaded(file));
}

// A refused name is retired, not merely hidden: the provisional path stops
// being current, nothing stays cached under it, and no load is left in flight.
TEST_F(TestColdOpen, aRefusedNamedOpenRetiresItsProvisionalFrame) {
    const QString dir = uniqueDir("refusednamed");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    EXPECT_EQ(core.currentFilePath(), txt); // provisional, from the open

    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(overlayFake.lastError.contains(txt));
    EXPECT_TRUE(core.currentFilePath().isEmpty()) << "the refused path stayed current";
    EXPECT_FALSE(core.directoryModel()->cachedImage(txt)) << "the refused frame stayed cached";
    EXPECT_EQ(core.directoryModel()->listing().indexOfFile(txt), -1);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(core.directoryModel()->loaderBusy()) << "a decode outlived the refusal";
}

// Opening the same file twice while its listing is in flight arms the same
// landing twice. The second arm must not mistake the first adoption's frame for
// an obsolete open and retire it.
TEST_F(TestColdOpen, aDuplicateColdOpenAdoptsTheSameFrameTwice) {
    const QString dir = uniqueDir("doubleopen");
    const QString file = QDir(dir).filePath("twice.png");
    writeImage(file);

    Core core;
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_TRUE(core.directoryModel()->listing().containsFile(file));
    EXPECT_TRUE(core.directoryModel()->isLoaded(file));
}

TEST_F(TestColdOpen, anOpenFromTheLoadedSignalSupersedesTheNamedLanding) {
    const QString dir = uniqueDir("supersededlanding");
    const QString first = QDir(dir).filePath("a.png");
    const QString chosen = QDir(dir).filePath("z.png");
    writeImage(first);
    writeImage(chosen);

    Core core;
    auto &listing = core.directoryModel()->listing();
    bool reopened = false;
    QObject::connect(&listing, &DirectoryManager::loaded, &core, [&](const QString &loaded) {
        if(loaded == dir && !reopened) {
            reopened = true;
            EXPECT_TRUE(core.loadPath(chosen));
        }
    });
    ASSERT_TRUE(core.loadPath(first));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(reopened);
    EXPECT_EQ(core.currentFilePath(), chosen);
    EXPECT_TRUE(core.directoryModel()->isLoaded(chosen));
}

// The engine accepted the open and then failed its own scan: no landing will
// ever adopt the name, so the provisional frame is retired when the failure
// arrives. (The arrival itself is the engine's timing; the test drives the
// production signal, as the overlay tests drive loadFailed.)
TEST_F(TestColdOpen, anEngineOpenFailureRetiresTheProvisionalFrame) {
    const QString dir = uniqueDir("openfail");
    const QString file = QDir(dir).filePath("victim.png");
    writeImage(file);

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(file));
    EXPECT_EQ(core.currentFilePath(), file); // provisional

    emit core.directoryModel()->listing().loadingFailed(dir);
    EXPECT_TRUE(core.currentFilePath().isEmpty());
    EXPECT_FALSE(core.directoryModel()->isLoaded(file));
    EXPECT_TRUE(overlayFake.lastError.contains(dir)) << qPrintable(overlayFake.lastError);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
}

// A row step issued while the named open's row is still landing is queued, not
// run against the previous listing and not dropped. Straight-line after the
// open, the landing provably has not happened, so this is the window itself.
TEST_F(TestColdOpen, aRowStepIssuedDuringTheColdOpenRunsAtTheLanding) {
    const QString dir = uniqueDir("coldstep");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);

    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_EQ(core.currentFilePath(), a);
    ASSERT_FALSE(core.directoryModel()->listing().containsFile(a));
    actionManager->action("nextImage")->trigger();
    EXPECT_EQ(core.currentFilePath(), a) << "the step ran before its row existed";

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), b);
    EXPECT_TRUE(core.directoryModel()->isLoaded(b));
}

TEST_F(TestColdOpen, diagnosticsCaptureThePendingCommandBeforeTheGuiResumes) {
    const auto previous = qgetenv("QIMGV_DIAGNOSTICS");
    const auto restore = qScopeGuard([&] {
        if(previous.isNull())
            qunsetenv("QIMGV_DIAGNOSTICS");
        else
            qputenv("QIMGV_DIAGNOSTICS", previous);
    });
    qputenv("QIMGV_DIAGNOSTICS", "1");
    const QDir output(uniqueDir("diagnostics"));
    const QDir images(uniqueDir("private-images"));
    const auto first = images.filePath("first.png");
    const auto second = images.filePath("second.png");
    writeImage(first);
    writeImage(second);
    const auto read = [&](const QString &pattern) {
        const auto files = output.entryList({pattern}, QDir::Files, QDir::Time);
        if(files.isEmpty())
            return QJsonObject{};
        QFile file(output.filePath(files.front()));
        if(!file.open(QIODevice::ReadOnly))
            return QJsonObject{};
        const auto bytes = file.readAll();
        EXPECT_FALSE(bytes.contains("private-images"));
        EXPECT_FALSE(bytes.contains(".png"));
        return QJsonDocument::fromJson(bytes).object();
    };
    qint64 request = 0;
    {
        Diagnostics::Session session(output.path());
        Core core;
        ASSERT_TRUE(core.loadPath(first));
        core.nextImage();
        // Hold GUI delivery until the background recorder has published its
        // first capture. Qt event-pumping waits would release the command.
        QDeadlineTimer deadline(5000);
        while(output.entryList({"*.trace.json"}).isEmpty() && !deadline.hasExpired())
            QThread::msleep(10);
        ASSERT_EQ(core.currentFilePath(), first);
        const auto pendingDoc = read("*.trace.json");
        const auto pending = pendingDoc["traceEvents"].toArray();
        for(const auto &value : pending) {
            const auto row = value.toObject();
            const auto args = row["args"].toObject();
            if(row["name"] == "Navigation queue timeout")
                request = args["id"].toInteger();
        }
        ASSERT_GT(request, 0);
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == second, 10000);
        EXPECT_TRUE(core.directoryModel()->isLoaded(second));
    }
    const auto completedDoc = read("*.trace.json");
    const auto completed = completedDoc["traceEvents"].toArray();
    QSet<qint64> decodes;
    qint64 deliveredJob = 0;
    for(const auto &value : completed) {
        const auto row = value.toObject();
        const auto args = row["args"].toObject();
        if(row["name"] == "Image decode")
            decodes.insert(args["id"].toInteger());
        if(row["name"] == "View delivered" && args["id"].toInteger() == request)
            deliveredJob = args["job_id"].toInteger();
    }
    EXPECT_GT(deliveredJob, 0);
    EXPECT_TRUE(decodes.contains(deliveredJob));
    const auto summary = read("*.metrics.json");
    const auto latency = summary["latency"].toObject();
    const auto queueLatency = latency["Navigation queue"].toObject();
    const auto deliveryLatency = latency["Navigation delivery"].toObject();
    const auto events = summary["events"].toObject();
    EXPECT_EQ(queueLatency["slow"].toInt(), 1);
    EXPECT_EQ(deliveryLatency["count"].toInt(), 1);
    EXPECT_EQ(events["Navigation executing"].toInt(), 1);
    EXPECT_FALSE(Diagnostics::enabled());
}

TEST_F(TestColdOpen, mixedRelativeCommandsKeepTheirOrderAcrossColdAndDirectoryLandings) {
    settings->setFolderEndAction(FOLDER_END_GOTO_ADJACENT);
    const QString parent = uniqueDir("coldmixed");
    const QString alpha = QDir(parent).filePath("alpha");
    const QString beta = QDir(parent).filePath("beta");
    ASSERT_TRUE(QDir().mkpath(alpha));
    ASSERT_TRUE(QDir().mkpath(beta));
    const QString firstAlpha = QDir(alpha).filePath("a.png");
    const QString lastAlpha = QDir(alpha).filePath("z.png");
    const QString firstBeta = QDir(beta).filePath("b.png");
    const QString middleBeta = QDir(beta).filePath("m.png");
    const QString lastBeta = QDir(beta).filePath("z.png");
    for(const auto &path : {firstAlpha, lastAlpha, firstBeta, middleBeta, lastBeta})
        writeImage(path);

    Core core;
    QStringList landings;
    QPropertyChangeHandler pathNotify(core.viewState().currentFilePath, [&] {
        const QString path = core.currentFilePath();
        if(!path.isEmpty())
            landings << path;
    });
    ASSERT_TRUE(core.loadPath(firstAlpha));
    ASSERT_NE(core.directoryModel(), nullptr);
    ASSERT_FALSE(core.directoryModel()->listing().containsFile(firstAlpha));
    core.nextImage();         // A/z after the cold name becomes a row
    core.nextImage();         // enter B, whose first row must land before the jump
    core.jumpToLast();        // B/z
    core.prevDirectory(true); // A/z, with a last-row landing
    core.jumpToFirst();       // A/a
    core.nextDirectory();     // B/b
    core.jumpToLast();        // B/z
    core.prevImage();         // B/m
    EXPECT_EQ(core.currentFilePath(), firstAlpha);
    EXPECT_EQ(landings, QStringList{firstAlpha});
    ASSERT_FALSE(core.isSettled());

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    // Observe production path publications, including every queued command's
    // landing. The final three commands alone reach the same end point.
    const QStringList expected{firstAlpha, lastAlpha, firstBeta, lastBeta,  lastAlpha,
                               firstAlpha, firstBeta, lastBeta,  middleBeta};
    EXPECT_EQ(landings, expected);
    EXPECT_EQ(core.currentFilePath(), middleBeta);
    EXPECT_EQ(core.directoryModel()->listing().directoryPath(), beta);
    EXPECT_TRUE(core.directoryModel()->isLoaded(middleBeta));
}

// A queued step is retired with the name it waited on: a refusal has no rows
// to step to.
TEST_F(TestColdOpen, aRowStepWaitingOnARefusedNameIsRetired) {
    const QString dir = uniqueDir("coldretire");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    actionManager->action("nextImage")->trigger();

    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(core.currentFilePath().isEmpty()) << "the retired step landed on a row anyway";
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
}

TEST_F(TestColdOpen, startupWithoutANamedFileShowsTheWindow) {
    Core core;
    ASSERT_NE(core.mainWindow(), nullptr);
    ASSERT_FALSE(core.mainWindow()->isVisible());
    ASSERT_FALSE(core.firstFramePending());

    core.finishStartup();

    EXPECT_TRUE(core.mainWindow()->isVisible());
    EXPECT_FALSE(core.firstFramePending());
}

// 14a61f7a armed the cold open to the listing landing but left main's
// unconditional showGui in place: the window appeared empty first and the
// image arrived after. The reveal belongs to the first ready frame.
TEST_F(TestColdOpen, coldOpenKeepsTheWindowHiddenUntilTheFirstFrame) {
    QString dir = QDir(m_base).filePath("waitfirst");
    ASSERT_TRUE(QDir().mkpath(dir));
    QStringList files;
    for(const char *n : {"one", "two"}) {
        const QString path = QDir(dir).filePath(QString(n) + ".png");
        writeImage(path);
        files << path;
    }

    Core core;
    ASSERT_NE(core.mainWindow(), nullptr);
    ASSERT_FALSE(core.mainWindow()->isVisible());
    ASSERT_TRUE(core.loadPath(files.at(0)));
    ASSERT_TRUE(core.firstFramePending());
    core.finishStartup();
    EXPECT_FALSE(core.mainWindow()->isVisible());

    ASSERT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    EXPECT_TRUE(core.mainWindow()->isVisible());
    EXPECT_EQ(core.currentFilePath(), files.at(0));
    // the heavy panels arrive with the window's own first show (shownOnce,
    // not a timer): crop panel existence is the probe — it is built in
    // setupFullUi and nowhere else
    EXPECT_TRY_TRUE_TIMEOUT(core.mainWindow()->findChild<CropPanel *>(), 10000);
}
