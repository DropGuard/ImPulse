// The pure components: the script manager, the shortcut builder and the input
// map, the theme store, and the scaler. Split out of machinery_tests.cpp,
// which had become the components grab-bag — its declared subject
// (randomizer, cache, DocumentInfo, thumbnailer accounting) covered nine of
// 34 tests, and these fourteen use the engine fixture only for its
// directories and file helpers, never for a listing.
#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "components/scriptmanager/scriptmanager.h"
#include "components/cache/thumbnailcache.h"
#include "components/workerpool/workerpool.h"
#include "components/scaler/scaler.h"
#include "components/scaler/scalerrequest.h"
#include "utils/inputmap.h"
#include "shortcutbuilder.h"
#include "themestore.h"

#include <QElapsedTimer>
#include <QImage>
#include <QKeySequence>
#include <QSignalSpy>
#include <QStandardPaths>

class TestComponents : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestComponents() : EngineStackFixture("components") {
    }
};

// A script whose program cannot start says so, naming the program. The old
// blocking path swallowed this behind a misspelled qDebug ("Unable not run");
// the detached start, now the only one, announces it.
TEST_F(TestComponents, scriptStartFailureIsAnnounced) {
    auto sm = ScriptManager::getInstance();
    QSignalSpy errored(sm, &ScriptManager::error);
    EXPECT_TRUE(errored.isValid());
    sm->addScript("no-such-tool", Script("qimgv-no-such-binary-42 --flag"));
    sm->runScript("no-such-tool", QString());
    ASSERT_TRY_EQ_TIMEOUT(errored.count(), 1, 5000);
    EXPECT_TRUE(errored.at(0).at(0).toString().contains("qimgv-no-such-binary-42"));
    sm->removeScript("no-such-tool");
}

// A script is started and left to run: runScript returns once the program is
// launched. The "Wait to finish" option used to hold the UI thread in
// waitForFinished for up to 10 s and then did nothing with the result - no
// reload, no status - so the wait bought a frozen window and nothing else. A
// file the script changes reaches the view through the engine's watcher.
TEST_F(TestComponents, scriptRunReturnsWithoutWaitingForTheProgram) {
    auto sm = ScriptManager::getInstance();
    QSignalSpy errored(sm, &ScriptManager::error);
    EXPECT_TRUE(errored.isValid());
    // a program that runs for about three seconds, spelled per platform and
    // probed rather than assumed
    const QString sleeper = !QStandardPaths::findExecutable(QStringLiteral("sleep")).isEmpty()
                                ? QStringLiteral("sleep 3")
                                : QStringLiteral("ping -n 4 127.0.0.1");
    sm->addScript("sleeper", Script(sleeper));
    QElapsedTimer t;
    t.start();
    sm->runScript("sleeper", QString());
    const qint64 ms = t.elapsed();
    sm->removeScript("sleeper");
    EXPECT_LT(ms, 1500) << "runScript waited " << ms << " ms for the program";
    coretest::drainEvents();
    EXPECT_EQ(errored.count(), 0) << "the sleeper failed to start - this pin would pass vacuously";
}

TEST_F(TestComponents, splitCommandLineKeepsQuotedArguments) {
    auto parts = ScriptManager::splitCommandLine(QString::fromUtf8(R"(cmd "two words" tail)"));
    EXPECT_EQ(parts.size(), 3);
    EXPECT_EQ(parts.at(1), QStringLiteral("two words"));
    EXPECT_EQ(parts.at(2), QStringLiteral("tail"));
}

TEST_F(TestComponents, processArgumentsSubstitutesTheFileTag) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/tagged.png", "png", QSize(8, 8)));
    QStringList cmd = {"tool", "%file%"};
    ScriptManager::processArguments(cmd, m_fixtureDir + "/tagged.png");
    // the substitution hands the file to a foreign tool, so the path
    // arrives in the platform's native separators; the comparison
    // normalizes them instead of pinning one spelling
    EXPECT_EQ(QDir::fromNativeSeparators(cmd.at(1)), m_fixtureDir + "/tagged.png");
}

// ShortcutBuilder had no coverage at all; these pin the event-to-sequence
// mapping against the hardcoded default input map (Ctrl, WheelUp/Down,
// the button names, and the double-click / RMB-release quirks).
TEST_F(TestComponents, shortcutBuilderMapsLettersAndModifiers) {
    inputMap = InputMap::getInstance();
    QKeyEvent xKey(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QString("x"));
    EXPECT_EQ(ShortcutBuilder::fromEvent(&xKey), QStringLiteral("X"));
    QKeyEvent ctrlX(QEvent::KeyPress, Qt::Key_X, Qt::ControlModifier, QString("x"));
    EXPECT_EQ(ShortcutBuilder::fromEvent(&ctrlX), QStringLiteral("Ctrl+X"));
    // a modifier alone is not a shortcut
    QKeyEvent ctrlOnly(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&ctrlOnly), QString());
}

TEST_F(TestComponents, shortcutBuilderMapsWheelDirection) {
    inputMap = InputMap::getInstance();
    QWheelEvent down(QPointF(8, 8), QPointF(8, 8), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                     Qt::NoScrollPhase, false);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&down), QStringLiteral("WheelDown"));
    QWheelEvent up(QPointF(8, 8), QPointF(8, 8), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                   Qt::NoScrollPhase, false);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&up), QStringLiteral("WheelUp"));
}

TEST_F(TestComponents, shortcutBuilderMapsMouseButtonsWithTheirQuirks) {
    inputMap = InputMap::getInstance();
    QMouseEvent lmb(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(1, 1), Qt::LeftButton, Qt::LeftButton,
                    Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&lmb), QStringLiteral("LMB"));
    QMouseEvent rmbRelease(QEvent::MouseButtonRelease, QPointF(1, 1), QPointF(1, 1), Qt::RightButton, Qt::RightButton,
                           Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&rmbRelease), QStringLiteral("RMB"));
    // RMB is recognized on release only — a press is deliberately ignored
    QMouseEvent rmbPress(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(1, 1), Qt::RightButton, Qt::RightButton,
                         Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&rmbPress), QString());
    QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(1, 1), QPointF(1, 1), Qt::LeftButton, Qt::LeftButton,
                    Qt::NoModifier);
    EXPECT_EQ(ShortcutBuilder::fromEvent(&dbl), QStringLiteral("LMB_DoubleClick"));
}

// The keyboard dispatch is QShortcutMap's, and the projection can only
// claim tokens QKeySequence::fromString understands — a name outside Qt's
// table would sit in the keymap editor, render on a binding, and do
// nothing. This sweep keeps the vocabulary inside Qt's: every keyboard
// name the platform's scancode table can produce must parse.
TEST_F(TestComponents, everyInputMapNameIsQtParseable) {
    inputMap = InputMap::getInstance();
    const QMap<quint32, QString> keyTable = inputMap->keys();
    EXPECT_TRUE(keyTable.size() > 50) << "the scancode table came back nearly empty, the sweep proves nothing";

    QStringList unparseable;
    for(auto it = keyTable.constBegin(); it != keyTable.constEnd(); ++it) {
        const QString &name = it.value();
        if(QKeySequence::fromString(name).count() == 0)
            unparseable << name;
    }
    EXPECT_TRUE(unparseable.isEmpty()) << qPrintable(
        QStringLiteral("InputMap names outside Qt's vocabulary (") + QString::number(keyTable.size()) +
        QStringLiteral(" names checked):\n  ") + unparseable.join(QStringLiteral("\n  ")));
}

// ThemeStore resolves every scheme with a valid tid and derived contrast
// variants; the base colors are the table defaults verbatim.
TEST_F(TestComponents, themeStoreSchemesResolveTheirBaseColors) {
    auto black = ThemeStore::colorScheme(COLORS_BLACK);
    EXPECT_EQ(black.tid, static_cast<int>(COLORS_BLACK));
    EXPECT_EQ(black.background, QColor(QString::fromUtf8("#000000")));
    EXPECT_EQ(black.text, QColor(QString::fromUtf8("#b0b0b0")));
    EXPECT_TRUE(black.text_hc.isValid() && black.text_hc != black.text);
    EXPECT_TRUE(black.button.isValid());

    auto light = ThemeStore::colorScheme(COLORS_LIGHT);
    EXPECT_EQ(light.tid, static_cast<int>(COLORS_LIGHT));
    EXPECT_EQ(light.folderview_topbar, QColor(QString::fromUtf8("#ffffff")));
    EXPECT_TRUE(light.text_hc.isValid() && light.text_hc != light.text);

    auto darkblue = ThemeStore::colorScheme(COLORS_DARKBLUE);
    EXPECT_EQ(darkblue.background, QColor(QString::fromUtf8("#18191a")));
    EXPECT_EQ(darkblue.accent, QColor(QString::fromUtf8("#336ca5")));

    // the system scheme rides the platform palette, but the tid is its own
    auto system = ThemeStore::colorScheme(COLORS_SYSTEM);
    EXPECT_EQ(system.tid, static_cast<int>(COLORS_SYSTEM));
    EXPECT_TRUE(system.widget.isValid());
}

// The scale pipeline is: worker thread computes the image, its finished signal
// crosses into the Scaler's thread queued, and onTaskFinish delivers
// scalingFinished from there. If the payload has no metatype, Qt drops the call
// with a warning that scrolls past in the log and the viewer simply never gets
// a result — silently, with no crash and every symbol still resolving.
TEST_F(TestComponents, scaledResultSurvivesTheQueuedHop) {
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/real.png", "png", orig));
    auto image = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    EXPECT_TRUE(image->getImage()->size() == orig);

    Cache cache;
    WorkerPool pool(2);
    Scaler scaler(&cache, pool);
    int delivered = 0;
    std::shared_ptr<const QImage> result;
    QObject::connect(&scaler, &Scaler::scalingFinished, &scaler, [&](std::shared_ptr<const QImage> pix, ScalerRequest) {
        result = pix;
        ++delivered;
    });
    scaler.requestScaled(ScalerRequest(image, QSize(32, 32), m_fixtureDir + "/real.png", QI_FILTER_BILINEAR, true));
    ASSERT_TRY_EQ_TIMEOUT(delivered, 1, 10000);
    EXPECT_EQ(result->size(), QSize(32, 32));
}

// The delivery is synchronous and lands at a settled point in the state
// machine — running is false and the buffers are consumed by the time the
// emit fires — so a consumer that re-requests from inside its own delivery
// must land on the clean !running path. The queued self-hop this used to go
// through deferred the delivery one loop turn as a shield for a re-entrancy
// point that was already safe; this pin guards the assumption the removal
// made.
TEST_F(TestComponents, aReentrantRequestFromTheDeliveryCallbackLands) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/first.png", "png", QSize(64, 64)));
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/second.png", "png", QSize(64, 64)));
    auto first = *ImageFactory::createImage(m_fixtureDir + "/first.png", false, loadPolicy());
    auto second = *ImageFactory::createImage(m_fixtureDir + "/second.png", false, loadPolicy());

    Cache cache;
    WorkerPool pool(2);
    Scaler scaler(&cache, pool);
    QSet<QString> delivered;
    QObject::connect(&scaler, &Scaler::scalingFinished, &scaler, [&](std::shared_ptr<const QImage>, ScalerRequest req) {
        delivered.insert(req.path);
        if(req.path == m_fixtureDir + "/first.png")
            scaler.requestScaled(
                ScalerRequest(second, QSize(32, 32), m_fixtureDir + "/second.png", QI_FILTER_BILINEAR, true));
    });
    scaler.requestScaled(ScalerRequest(first, QSize(32, 32), m_fixtureDir + "/first.png", QI_FILTER_BILINEAR, true));
    ASSERT_TRY_EQ_TIMEOUT(int(delivered.count()), 2, 10000);
    EXPECT_TRUE(delivered.contains(m_fixtureDir + "/second.png"));
}

// The equality relation Scaler::startRequest guards its buffer with, pinned
// field by field: both requests differ only in the setting the worker reads
// to choose NEAREST-versus-filter scaling, so they are different work and
// must not be interchangeable. path is deliberately on the "does not change
// the result" side — it identifies the file the result is for.
TEST_F(TestComponents, scalerRequestEqualityCoversEverythingThatChangesTheResult) {
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/real.png", "png", orig));
    auto image = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    const QString p = m_fixtureDir + "/real.png";

    ScalerRequest base(image, QSize(32, 32), p, QI_FILTER_BILINEAR, true);
    EXPECT_TRUE(!(base == ScalerRequest(image, QSize(32, 32), p, QI_FILTER_BILINEAR, false)))
        << "requests that scale differently compare equal: the buffered one would be dropped";
    EXPECT_TRUE(!(base == ScalerRequest(image, QSize(40, 32), p, QI_FILTER_BILINEAR, true))); // size
    EXPECT_TRUE(!(base == ScalerRequest(image, QSize(32, 32), p, QI_FILTER_NEAREST, true)));  // filter
    auto other = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    EXPECT_TRUE(!(base == ScalerRequest(other, QSize(32, 32), p, QI_FILTER_BILINEAR, true))); // image
    EXPECT_TRUE(base == ScalerRequest(image, QSize(32, 32), m_fixtureDir + "/other.png", QI_FILTER_BILINEAR,
                                      true)); // path only
}

TEST_F(TestComponents, threeSynchronousRequestsHandOffExactlyTwice) {
    // The Scaler decides "a task is in flight" at the moment it hands the
    // request to the pool. It used to learn it from the pool instead, through
    // a DirectConnection that set `running` on the worker thread — so until
    // that thread woke up, every request looked like the first one, and each
    // of them re-used the single ScalerRunnable object and overwrote the
    // request of the task already queued. Those extra hand-offs all happen
    // synchronously, before this test returns control to the event loop, so
    // what is delivered is deterministic: the buffered result, once.
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/a.png", "png", orig));
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/b.png", "png", orig));
    auto a = *ImageFactory::createImage(m_fixtureDir + "/a.png", false, loadPolicy());
    auto b = *ImageFactory::createImage(m_fixtureDir + "/b.png", false, loadPolicy());

    Cache cache;
    cache.insert(a);
    cache.insert(b);
    WorkerPool pool(2);
    Scaler scaler(&cache, pool);
    int delivered = 0;
    QSize gotSize;
    QString gotPath;
    QObject::connect(&scaler, &Scaler::scalingFinished, &scaler,
                     [&](std::shared_ptr<const QImage> pix, const ScalerRequest &req) {
                         ++delivered;
                         gotSize = pix->size();
                         gotPath = req.path;
                     });

    scaler.requestScaled(ScalerRequest(a, QSize(32, 32), m_fixtureDir + "/a.png", QI_FILTER_BILINEAR, true));
    scaler.requestScaled(ScalerRequest(b, QSize(40, 20), m_fixtureDir + "/b.png", QI_FILTER_BILINEAR, true));
    scaler.requestScaled(ScalerRequest(b, QSize(48, 24), m_fixtureDir + "/b.png", QI_FILTER_BILINEAR, true));

    ASSERT_TRY_EQ_TIMEOUT(delivered, 1, 10000);
    EXPECT_EQ(gotSize, QSize(48, 24)); // the last request, not the first
    EXPECT_EQ(gotPath, m_fixtureDir + "/b.png");
    // the middle request (40x20) must never have been scaled and delivered:
    // every hand-off is synchronous above, so nothing can arrive later:
    // drain the queue and require it stayed empty
    coretest::drainEvents();
    EXPECT_EQ(delivered, 1);
}

// Ownership used to be the bug here: the runnable was the one object the
// Scaler created and nobody owned (autoDelete(false), no destructor), so
// every Scaler that ever scaled something left it behind, still holding
// its last ScalerRequest and through it the decoded image. The pool owns
// its jobs outright now — submit() transfers, run() returning is the
// pool's deletion point on the worker thread — and this pin stays to
// prove the Scaler leaves nothing behind: once it is dead, the image's
// refcount is back to the caller's copy alone.
TEST_F(TestComponents, destroyingTheScalerReleasesTheImageItWasHolding) {
    resetFixture();
    const QSize orig(64, 64);
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/real.png", "png", orig));
    auto image = *ImageFactory::createImage(m_fixtureDir + "/real.png", false, loadPolicy());
    EXPECT_EQ(image.use_count(), 1L);

    {
        Cache cache;
        EXPECT_TRUE(cache.insert(image));
        WorkerPool pool(2);
        Scaler scaler(&cache, pool);
        int delivered = 0;
        QObject::connect(&scaler, &Scaler::scalingFinished, &scaler, [&](std::shared_ptr<const QImage>, ScalerRequest) {
            ++delivered;
        });
        scaler.requestScaled(ScalerRequest(image, QSize(32, 32), m_fixtureDir + "/real.png", QI_FILTER_BILINEAR, true));
        ASSERT_TRY_EQ_TIMEOUT(delivered, 1, 10000);
    }

    // the result travels through a queued hop, which copies the request into
    // a posted event; drain that queue before blaming a holder
    coretest::drainEvents();
    EXPECT_TRUE(image.use_count() == 1) << "a destroyed Scaler still holds its last request, and the image inside it";
}
