// The full-pixels surface: what a requestFullPixels promise is, and every way
// it is kept, retired or refused — the queue behind edit/save, the own-save
// receipt that closes a held request, and the mirror catch-up and external
// change that cancel one. Split out of decode_tests.cpp, where 21 of these
// tests had accumulated under a fixture named for the two-tier decode
// pipeline; the pipeline itself (tiered decode, publication ordering, the
// flip window) stayed there, and the four snapshot-replay helpers and the
// own-save parameterization moved here with the only tests that use them.
//
// The subject is DirectoryModel's pixel protocol, not image decoding: nothing
// here asserts pixels on screen, and the decode tests' fixture does not
// submit a full-pixels request.

#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "pool_hold.h"

#include <atomic>
#include "components/workerpool/workerpool.h"
#include "components/loader/loader.h"
#include "utils/imagefactory.h"
#include <QSignalSpy>
#include <QSignalBlocker>
#include <QDateTime>
#include <QFile>
#include <QThread>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTimer>
#include "components/directorymanager/enginebridge.h"
#include "components/directorymodel.h"
#include "components/fileopsservice.h"

class TestPixelHandoff : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestPixelHandoff() : EngineStackFixture("pixel-handoff") {
    }
    EngineBridge m_bridge;

    static std::optional<EngineBridge::EngineEntry> engineEntryFor(EngineBridge &bridge, const QString &path) {
        EngineBridge::Snapshot snapshot;
        if(!bridge.readSnapshot(snapshot))
            return std::nullopt;
        for(const auto &entry : snapshot.files) {
            if(entry.path == path)
                return entry;
        }
        return std::nullopt;
    }

    static bool advanceFileSnapshot(EngineBridge::Snapshot &snapshot, const QString &path, qint64 mtimeMs,
                                    quint64 size) {
        for(auto &entry : snapshot.files) {
            if(entry.path != path)
                continue;
            ++snapshot.revision;
            ++entry.contentRevision;
            entry.mtimeMs = mtimeMs;
            entry.size = size;
            return true;
        }
        return false;
    }

    static bool replaceFileSnapshot(EngineBridge::Snapshot &snapshot, const QString &path, qint64 mtimeMs,
                                    quint64 size) {
        quint64 replacementId = 1;
        for(const auto &entry : snapshot.files) {
            if(entry.id >= replacementId)
                replacementId = entry.id + 1;
        }
        for(const auto &entry : snapshot.dirs) {
            if(entry.id >= replacementId)
                replacementId = entry.id + 1;
        }
        if(!advanceFileSnapshot(snapshot, path, mtimeMs, size))
            return false;
        for(auto &entry : snapshot.files) {
            if(entry.path == path) {
                entry.id = replacementId;
                entry.contentRevision = 1;
                return true;
            }
        }
        return false;
    }

    static bool writeStampedFile(const QString &path, const QByteArray &bytes, const QDateTime &modified) {
        QFile file(path);
        if(!file.open(QIODevice::ReadWrite | QIODevice::Truncate) || file.write(bytes) != bytes.size() || !file.flush())
            return false;
        return file.setFileTime(modified, QFileDevice::FileModificationTime);
    }

    // How the save's own commit reaches the listing. The engine keeps a row's
    // ID across an in-place replace on both platforms, so the own save is the
    // same row catching up to the saved stamp; a different row is not it.
    enum class OwnSavePublication {
        BeforeSaveCompletion,
        BeforePixelsDelivery,
        NewRowWithSavedStamp,
        LaterContentRevision,
        OriginalRowCatchup,
        DifferentBytes
    };
    void checkOwnSaveFullPixels(OwnSavePublication publication);
};

TEST_F(TestPixelHandoff, fullPixelsJobRunsOffUiAndBusyLastsThroughQueuedDelivery) {
    resetFixture();
    const QString path = m_fixtureDir + "/pixels.jpg";
    const QSize original = offscreenScreenPixels() * 2;
    ASSERT_TRUE(writeBigImage(path, "jpg", original));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    bool timerRan = false;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    QTimer::singleShot(0, &receiver, [&timerRan] {
        timerRan = true;
    });
    model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.documents().pixelsBusy()) << "the flight retired before its callback returned";
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        EXPECT_EQ(result.type, DocumentType::STATIC);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->size(), original);
        EXPECT_FALSE(result.edited);
    });

    EXPECT_TRUE(model.documents().pixelsBusy());
    EXPECT_FALSE(completed);
    ASSERT_TRY_TRUE_TIMEOUT(timerRan, 5000);
    EXPECT_FALSE(completed) << "a held worker did not hold the full-pixels result";
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy()) << "worker-idle preceded queued UI delivery";
    EXPECT_FALSE(completed);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.documents().pixelsBusy());
}

TEST_F(TestPixelHandoff, cachedFullPixelsHitIsQueuedAndReturnsTheFullImage) {
    resetFixture();
    const QString path = m_fixtureDir + "/cached.jpg";
    const QSize original = offscreenScreenPixels() * 2;
    ASSERT_TRUE(writeBigImage(path, "jpg", original));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    model.load(path, false);
    ASSERT_TRY_TRUE_TIMEOUT(ready.count() == 1 && !model.loaderBusy(), 10000);

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QObject receiver;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.documents().pixelsBusy());
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->size(), original);
    });
    EXPECT_FALSE(completed) << "a cache hit must not call back inline";
    EXPECT_TRUE(model.documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.documents().pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPixelHandoff, draftFullPixelsSurviveAnExternalSourceChangeWithoutUiDecode) {
    resetFixture();
    const QString path = m_fixtureDir + "/draft.png";
    const QSize original(32, 20);
    ASSERT_TRUE(writeBigImage(path, "png", original));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    const quint64 beforeChange = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    ASSERT_TRY_TRUE_TIMEOUT(model.documents().hasEdit(path), 10000);

    QImage external(24, 12, QImage::Format_RGB32);
    external.fill(Qt::green);
    ASSERT_TRUE(external.save(path, "PNG"));
    QFile changed(path);
    ASSERT_TRUE(changed.open(QIODevice::ReadWrite));
    ASSERT_TRUE(changed.setFileTime(QDateTime::currentDateTime().addSecs(30), QFileDevice::FileModificationTime));
    changed.close();
    ASSERT_TRY_TRUE_TIMEOUT(
        model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision != beforeChange, 10000);

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QObject receiver;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.documents().pixelsBusy());
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        EXPECT_TRUE(result.edited);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->size(), original);
        EXPECT_EQ(result.pixels->pixelColor(0, 0), QColor(Qt::blue));
    });
    EXPECT_FALSE(completed) << "a draft hit must still deliver asynchronously";
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.documents().pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPixelHandoff, fullPixelsWaitsBehindEditAndSourceSave) {
    resetFixture();
    const QString path = m_fixtureDir + "/save-first.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    std::optional<DocumentOperations::SaveResult> saved;
    model.documents().saveFile(path, path, [&saved](DocumentOperations::SaveResult result) {
        saved = result;
    });
    EXPECT_TRUE(model.documents().editPending(path));
    EXPECT_FALSE(model.documents().savePending(path));

    QObject receiver;
    bool completed = false;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
        completed = true;
        EXPECT_TRUE(model.documents().pixelsBusy());
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, DocumentOperations::SaveResult::Saved);
        EXPECT_FALSE(model.documents().hasEdit(path));
        EXPECT_EQ(result.state, FullPixelsJob::State::Ready);
        EXPECT_EQ(result.path, path);
        ASSERT_NE(result.pixels, nullptr);
        EXPECT_EQ(result.pixels->pixelColor(0, 0), QColor(Qt::blue));
    });
    EXPECT_TRUE(model.documents().pixelsBusy());
    EXPECT_FALSE(completed);

    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(completed, 10000);
    EXPECT_FALSE(model.documents().pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPixelHandoff, aRetiredPixelInputDoesNotHideALaterSaveSourceConflict) {
    resetFixture();
    const QString path = m_fixtureDir + "/save-conflict-lineage.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
    ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(-120)));
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    bool publishedSave = false;
    bool firstSaved = false;
    bool externalChange = false;
    std::optional<DocumentOperations::SaveResult> secondSave;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    QObject::connect(&model, &DirectoryModel::imageReady, &model,
                     [&](std::shared_ptr<Image>, const QString &readyPath, bool) {
                         if(readyPath != path || publishedSave || !model.documents().savePending(path) ||
                            model.documents().hasEdit(path))
                             return;
                         publishedSave = true;
                         const QFileInfo info(path);
                         ASSERT_TRUE(advanceFileSnapshot(snapshot, path, info.lastModified().toMSecsSinceEpoch(),
                                                         static_cast<quint64>(info.size())));
                         DirectoryManagerTestPeer::publish(model.listing(), snapshot);
                     });
    QObject::connect(&model.documents(), &DocumentOperations::imageUpdated, &model, [&](const QString &changed) {
        if(changed != path || !firstSaved || externalChange || !model.documents().hasEdit(path))
            return;
        // landEdit emits before the dispatcher starts the following save. A
        // same-row external rewrite retires the earlier input, not the user's
        // draft or SaveJob's more precise SourceChanged result.
        externalChange = true;
        QImage replacement(16, 12, QImage::Format_RGB32);
        replacement.fill(Qt::green);
        ASSERT_TRUE(replacement.save(path, "PNG"));
        ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(60)));
        const QFileInfo info(path);
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, info.lastModified().toMSecsSinceEpoch(),
                                        static_cast<quint64>(info.size())));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
    });
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage result = *source;
        result.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(result));
    }));
    model.documents().saveFile(path, path, [&](DocumentOperations::SaveResult result) {
        EXPECT_EQ(result, DocumentOperations::SaveResult::Saved);
        firstSaved = true;
    });
    ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage result = *source;
        result.fill(Qt::red);
        return std::make_unique<const QImage>(std::move(result));
    }));
    model.documents().saveFile(path, path, [&](DocumentOperations::SaveResult result) {
        EXPECT_TRUE(model.documents().editBusy());
        secondSave = result;
    });
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(secondSave.has_value() && !model.documents().editBusy() && !model.loaderBusy(), 10000);
    EXPECT_TRUE(publishedSave);
    EXPECT_TRUE(firstSaved);
    EXPECT_TRUE(externalChange);
    EXPECT_EQ(*secondSave, DocumentOperations::SaveResult::SourceChanged);
    EXPECT_TRUE(model.documents().hasEdit(path));
    EXPECT_EQ(QImage(path).pixelColor(0, 0), QColor(Qt::green));
    const auto draft = model.cachedImage(path);
    ASSERT_TRUE(draft);
    EXPECT_EQ(draft->getImage()->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

void TestPixelHandoff::checkOwnSaveFullPixels(OwnSavePublication publication) {
    resetFixture();
    // The verdict table: one row per publication, stating what the request
    // must answer and the rule it enforces. Two scenarios deliver — the save's
    // own blue while the receipt stands, or the disk's current bytes when a
    // rewrite kept every stamp — and three refuse, each for its own reason.
    // Every assertion below reads its expectation here, so a failure names the
    // broken contract rather than a branch index.
    struct Verdict {
        Verdict(OwnSavePublication event, bool shouldDeliver, QColor expectedPixel, const char *reason)
            : publication(event), delivered(shouldDeliver), pixel(expectedPixel), why(reason) {
        }

        OwnSavePublication publication;
        bool delivered;
        QColor pixel; // the expected first pixel when delivered
        const char *why;
    };
    static const Verdict verdicts[] = {
        {OwnSavePublication::BeforeSaveCompletion, true, Qt::blue,
         "the receipt stands while the save is still landing: the read answers"},
        {OwnSavePublication::BeforePixelsDelivery, true, Qt::blue,
         "a stale mirror between worker and delivery still answers: freshness is re-checked at the delivery"},
        {OwnSavePublication::NewRowWithSavedStamp, false, QColor(), "a different row is never this save's output"},
        {OwnSavePublication::LaterContentRevision, false, QColor(),
         "a content revision after the handoff is terminal, stamps restored or not"},
        {OwnSavePublication::OriginalRowCatchup, false, QColor(),
         "the receipt closes once, consumed by the original row's exact-stamp catch-up; a later new row cannot reuse it"},
        {OwnSavePublication::DifferentBytes, true, Qt::green,
         "identity is stamps and rows, not bytes: an ordinary read delivers what the disk holds now"},
    };
    const auto verdictOf = [publication]() -> const Verdict & {
        for(const auto &v : verdicts)
            if(v.publication == publication)
                return v;
        qFatal("no verdict for the publication");
    };
    const Verdict &verdict = verdictOf();
    // The two delivered scenarios stage their world-change after the request
    // has started (the worker has read, or is between read and delivery); the
    // rest replay the mirror inside the save's redisplay.
    const bool publishAfterStart =
        publication == OwnSavePublication::BeforePixelsDelivery || publication == OwnSavePublication::DifferentBytes;
    const QString path = m_fixtureDir + "/own-save-handoff.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
    // The blocked mirror must describe the pre-save bytes even on a filesystem
    // whose clock can give two nearby writes the same modification time.
    ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(-120)));
    const qint64 originalMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();

    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    const int index = model.listing().indexOfFile(path);
    const quint64 originalId = model.listing().fileEntryAt(index).id;
    ASSERT_EQ(model.listing().fileEntryAt(index).mtimeMs, originalMs);

    // Both gates must die before model: an ASSERT_* returning early must not
    // leave its destructor waiting for a worker held by a still-live gate.
    testpool::PoolHold editHold(pool);
    std::optional<testpool::PoolHold> pixelsHold;
    ASSERT_TRY_TRUE_TIMEOUT(editHold.started(), 5000);
    QObject receiver;
    bool redisplayed = false;
    QDateTime savedModified;
    qint64 savedMs = 0;
    quint64 savedSize = 0;
    QByteArray savedBytes;
    std::optional<DocumentOperations::SaveResult> saved;
    std::optional<DocumentOperations::PixelResult> pixels;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    QObject::connect(&model, &DirectoryModel::imageReady, &receiver,
                     [&](std::shared_ptr<Image>, const QString &readyPath, bool scaled) {
                         if(readyPath != path || !model.documents().savePending(path) || redisplayed)
                             return;
                         redisplayed = true;
                         EXPECT_FALSE(scaled);
                         EXPECT_FALSE(saved.has_value());
                         EXPECT_FALSE(pixels.has_value());
                         EXPECT_FALSE(model.documents().hasEdit(path));
                         const QFileInfo savedFile(path);
                         savedModified = savedFile.lastModified();
                         savedMs = savedModified.toMSecsSinceEpoch();
                         savedSize = static_cast<quint64>(savedFile.size());
                         savedBytes = readTestFile(path);
                         ASSERT_NE(savedMs, originalMs);
                         ASSERT_EQ(static_cast<quint64>(savedBytes.size()), savedSize);

                         // Redisplay is inside finishSaveRefresh, before
                         // completeSave can submit the queued FullPixelsJob.
                         // Holding here also covers the redisplayed cache
                         // entry a request would otherwise be served from.
                         pixelsHold.emplace(pool);
                         // Submission is not a barrier: Qt may still be waking
                         // an idle worker when completeSave queues the read.
                         // Wait without pumping GUI delivery while this save
                         // callback still owns the handoff boundary.
                         QElapsedTimer holdStart;
                         holdStart.start();
                         while(!pixelsHold->started() && holdStart.elapsed() < 5000)
                             QThread::msleep(1);
                         ASSERT_TRUE(pixelsHold->started());
                         if(publishAfterStart)
                             return;
                         if(publication == OwnSavePublication::NewRowWithSavedStamp) {
                             ASSERT_TRUE(replaceFileSnapshot(snapshot, path, savedMs, savedSize));
                         } else {
                             ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
                         }
                         DirectoryManagerTestPeer::publish(model.listing(), snapshot);
                         EXPECT_TRUE(model.documents().savePending(path));
                         EXPECT_FALSE(saved.has_value());
                         EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, savedMs);
                     });

    ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    model.documents().saveFile(path, path, [&](DocumentOperations::SaveResult result) {
        EXPECT_TRUE(redisplayed);
        EXPECT_FALSE(pixels.has_value());
        saved = result;
    });
    EXPECT_TRUE(model.documents().editPending(path));
    EXPECT_FALSE(model.documents().savePending(path));
    model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
        pixels = std::move(result);
        EXPECT_TRUE(model.documents().pixelsBusy());
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, DocumentOperations::SaveResult::Saved);
        EXPECT_FALSE(model.documents().hasEdit(path));
        EXPECT_EQ(pixels->path, path);
    });
    EXPECT_TRUE(model.documents().pixelsBusy());
    EXPECT_FALSE(pixels.has_value());
    editHold.release();
    ASSERT_TRY_TRUE_TIMEOUT(saved.has_value(), 10000);
    ASSERT_EQ(*saved, DocumentOperations::SaveResult::Saved);
    ASSERT_TRUE(redisplayed);
    ASSERT_TRUE(pixelsHold.has_value());
    if(publication == OwnSavePublication::NewRowWithSavedStamp) {
        // Refused from the mirror alone, on the UI thread, before any worker
        // reads: the table's refusal rule, applied before the flight reaches
        // the pool at all.
        EXPECT_FALSE(pool.hasQueuedOrRunning<FullPixelsJob>(PoolOwner::FullPixels, [](const FullPixelsJob &) {
            return true;
        })) << verdict.why;
        ASSERT_TRY_TRUE_TIMEOUT(pixelsHold->started(), 5000);
        pixelsHold->release();
        ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled) << verdict.why;
        EXPECT_FALSE(pixels->pixels) << verdict.why;
        EXPECT_EQ(pixels->path, path);
        EXPECT_FALSE(model.documents().pixelsBusy());
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
        return;
    }
    ASSERT_TRY_TRUE_TIMEOUT(pixelsHold->started(), 5000);
    ASSERT_FALSE(pixels.has_value());
    EXPECT_TRUE(pool.hasQueuedOrRunning<FullPixelsJob>(PoolOwner::FullPixels, [](const FullPixelsJob &) {
        return true;
    })) << "the request is answered by a worker's read, including for cached redisplay pixels";
    const quint64 firstPublishedId = model.listing().fileEntryAt(index).id;
    if(publication == OwnSavePublication::NewRowWithSavedStamp)
        EXPECT_NE(firstPublishedId, originalId);
    else
        EXPECT_EQ(firstPublishedId, originalId);

    // The scenario: what the world does between the save landing and the
    // request being answered. Each case stages one incident-shaped fact; the
    // verdict table above owns what the request must then answer.
    switch(publication) {
    case OwnSavePublication::OriginalRowCatchup:
        // The row's exact-stamp catch-up seals the receipt. It is not a
        // permanent path exemption: a later new row with that stamp is not it.
        ASSERT_TRUE(replaceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_NE(model.listing().fileEntryAt(index).id, firstPublishedId);
        break;
    case OwnSavePublication::LaterContentRevision: {
        const quint64 handoffRevision = model.listing().fileEntryAt(index).contentRevision;
        ASSERT_TRUE(writeStampedFile(path, QByteArrayLiteral("later external bytes"), savedModified.addSecs(30)));
        const QFileInfo changed(path);
        ASSERT_NE(changed.lastModified().toMSecsSinceEpoch(), savedMs);
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, changed.lastModified().toMSecsSinceEpoch(),
                                        static_cast<quint64>(changed.size())));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        ASSERT_TRUE(writeStampedFile(path, savedBytes, savedModified));
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, firstPublishedId);
        EXPECT_GT(model.listing().fileEntryAt(index).contentRevision, handoffRevision);
        break;
    }
    case OwnSavePublication::DifferentBytes: {
        // The same row, the receipt's own stamp — different bytes. A receipt
        // is a stamp observation and the catch-up's read is an ordinary read,
        // so the request delivers what the disk holds now. The replacement is
        // a valid green image padded after IEND to exactly the saved size, so
        // every stamp still agrees and only the pixels differ.
        QImage greenImage(16, 12, QImage::Format_RGB32);
        greenImage.fill(Qt::green);
        const QString swapped = m_fixtureDir + "/swapped-green.png";
        ASSERT_TRUE(greenImage.save(swapped, "png"));
        QByteArray replacement = readTestFile(swapped);
        ASSERT_FALSE(replacement.isEmpty());
        ASSERT_LE(replacement.size(), static_cast<qsizetype>(savedSize)) << "the padding needs room";
        replacement += QByteArray(static_cast<qsizetype>(savedSize) - replacement.size(), '\0');
        ASSERT_TRUE(writeStampedFile(path, replacement, savedModified));
        // the same row, the saved stamp: identity is the stamps, not the bytes
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, originalId);
        break;
    }
    default: break;
    }
    EXPECT_EQ(QFileInfo(path).lastModified().toMSecsSinceEpoch(), savedMs);
    EXPECT_EQ(static_cast<quint64>(QFileInfo(path).size()), savedSize);

    pixelsHold->release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy());
    EXPECT_FALSE(pixels.has_value()) << "worker completion must not deliver inline";
    if(publication == OwnSavePublication::BeforePixelsDelivery) {
        // No event-loop turn between worker completion and this publication:
        // the flight started against a genuinely stale mirror of its row.
        ASSERT_EQ(model.listing().fileEntryAt(index).id, originalId);
        ASSERT_EQ(model.listing().fileEntryAt(index).mtimeMs, originalMs);
        ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, savedSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, originalId);
    }
    ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
    if(verdict.delivered) {
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Ready) << verdict.why;
        EXPECT_EQ(pixels->type, DocumentType::STATIC) << verdict.why;
        EXPECT_FALSE(pixels->edited) << verdict.why;
        ASSERT_NE(pixels->pixels, nullptr) << verdict.why;
        EXPECT_EQ(pixels->pixels->size(), QSize(16, 12)) << verdict.why;
        EXPECT_EQ(pixels->pixels->pixelColor(0, 0), verdict.pixel) << verdict.why;
    } else {
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled) << verdict.why;
        EXPECT_FALSE(pixels->pixels) << verdict.why;
    }
    EXPECT_EQ(pixels->path, path);
    EXPECT_FALSE(model.documents().pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPixelHandoff, ownSaveSnapshotBeforeSaverReportDefersReloadAndKeepsQueuedPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/own-save-before-report.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
    ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(-120)));
    const qint64 originalMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    const int index = model.listing().indexOfFile(path);
    const auto originalEntry = model.listing().fileEntryAt(index);
    ASSERT_EQ(originalEntry.mtimeMs, originalMs);
    ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    ASSERT_TRY_TRUE_TIMEOUT(model.documents().hasEdit(path) && !model.documents().editPending(path), 10000);
    const auto draft = model.cachedImage(path);
    ASSERT_TRUE(draft && draft->getImage());
    const QImage expected = draft->getImage()->convertToFormat(QImage::Format_ARGB32);
    QSignalSpy divergences(&model, &DirectoryModel::divergenceDetected);
    QSignalSpy modified(&model, &DirectoryModel::fileModified);
    QSignalSpy updated(&model.documents(), &DocumentOperations::imageUpdated);
    QSignalSpy ready(&model, &DirectoryModel::imageReady);
    QObject receiver;
    QStringList completions;
    std::optional<DocumentOperations::SaveResult> saved;
    std::optional<DocumentOperations::PixelResult> pixels;
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.documents().saveFile(path, path, [&](DocumentOperations::SaveResult result) {
        EXPECT_FALSE(pixels.has_value());
        saved = result;
        completions.append("save");
    });
    model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, DocumentOperations::SaveResult::Saved);
        pixels = std::move(result);
        completions.append("pixels");
    });
    ASSERT_TRUE(model.documents().savePending(path));
    hold.release();
    pool.waitForOwner(PoolOwner::Saver);

    // No GUI turn: the write is finished, but its receipt has not retired the
    // draft or moved the save from Writing to Refreshing.
    ASSERT_TRUE(model.documents().savePending(path));
    ASSERT_TRUE(model.documents().hasEdit(path));
    EXPECT_FALSE(saved.has_value());
    EXPECT_FALSE(pixels.has_value());
    const QFileInfo savedFile(path);
    const qint64 savedMs = savedFile.lastModified().toMSecsSinceEpoch();
    ASSERT_NE(savedMs, originalMs);
    ASSERT_EQ(QImage(path).convertToFormat(QImage::Format_ARGB32), expected);
    ASSERT_TRUE(advanceFileSnapshot(snapshot, path, savedMs, static_cast<quint64>(savedFile.size())));
    DirectoryManagerTestPeer::publish(model.listing(), snapshot);
    EXPECT_EQ(model.listing().fileEntryAt(index).id, originalEntry.id);
    EXPECT_GT(model.listing().fileEntryAt(index).contentRevision, originalEntry.contentRevision);
    EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, savedMs);
    EXPECT_TRUE(model.documents().savePending(path));
    EXPECT_TRUE(model.documents().hasEdit(path));
    EXPECT_EQ(model.cachedImage(path), draft);
    EXPECT_TRUE(model.documents().pixelsBusy());
    EXPECT_FALSE(model.loaderBusy());
    EXPECT_EQ(divergences.count(), 0);
    EXPECT_EQ(modified.count(), 0);
    EXPECT_EQ(updated.count(), 0);
    EXPECT_EQ(ready.count(), 0);
    EXPECT_TRUE(completions.isEmpty());

    ASSERT_TRY_TRUE_TIMEOUT(saved.has_value() && pixels.has_value() && !model.documents().editBusy() &&
                                !model.documents().pixelsBusy() && !model.loaderBusy(),
                            10000);
    EXPECT_EQ(completions, (QStringList{"save", "pixels"}));
    EXPECT_EQ(*saved, DocumentOperations::SaveResult::Saved);
    EXPECT_FALSE(model.documents().hasEdit(path));
    EXPECT_EQ(divergences.count(), 0);
    EXPECT_EQ(modified.count(), 0);
    EXPECT_EQ(updated.count(), 1);
    EXPECT_EQ(ready.count(), 1);
    EXPECT_EQ(pixels->state, FullPixelsJob::State::Ready);
    EXPECT_FALSE(pixels->edited);
    ASSERT_NE(pixels->pixels, nullptr);
    EXPECT_EQ(pixels->pixels->convertToFormat(QImage::Format_ARGB32), expected);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPixelHandoff, ownSaveCatchupBeforeSaveCompletionKeepsFullPixels) {
    checkOwnSaveFullPixels(OwnSavePublication::BeforeSaveCompletion);
}

TEST_F(TestPixelHandoff, ownSaveCatchupBeforeQueuedDeliveryKeepsFullPixels) {
    checkOwnSaveFullPixels(OwnSavePublication::BeforePixelsDelivery);
}

TEST_F(TestPixelHandoff, aNewRowWithTheSavedStampIsNotTheOwnSave) {
    checkOwnSaveFullPixels(OwnSavePublication::NewRowWithSavedStamp);
}

TEST_F(TestPixelHandoff, ownSaveHandoffCannotAuthorizeALaterContentRevisionEvenAfterRestoringItsStamp) {
    checkOwnSaveFullPixels(OwnSavePublication::LaterContentRevision);
}

TEST_F(TestPixelHandoff, ownSaveReceiptClosesWhenTheOriginalRowPublishesTheSavedStamp) {
    checkOwnSaveFullPixels(OwnSavePublication::OriginalRowCatchup);
}

TEST_F(TestPixelHandoff, aSameStampRewriteDuringTheCatchupIsAnOrdinaryReread) {
    checkOwnSaveFullPixels(OwnSavePublication::DifferentBytes);
}

TEST_F(TestPixelHandoff, saveAsAndFailedSavesCannotAuthorizeANewSourceRow) {
    for(const auto expected : {DocumentOperations::SaveResult::Saved, DocumentOperations::SaveResult::Failed,
                               DocumentOperations::SaveResult::SourceChanged}) {
        SCOPED_TRACE(static_cast<int>(expected));
        resetFixture();
        const bool sourceChanged = expected == DocumentOperations::SaveResult::SourceChanged;
        const QString path = m_fixtureDir + "/non-replacing-save.png";
        const QString destination =
            sourceChanged ? path
                          : m_fixtureDir + (expected == DocumentOperations::SaveResult::Failed ? "/output.no-encoder"
                                                                                               : "/output.png");
        ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
        const QFileInfo original(path);
        const auto originalMs = original.lastModified().toMSecsSinceEpoch();
        const auto originalSize = static_cast<quint64>(original.size());
        EngineBridge bridge;
        WorkerPool pool(1);
        DirectoryModel model(pool, bridge);
        ASSERT_TRUE(model.setDirectory(m_fixtureDir));
        ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
        QSignalBlocker notifications(&bridge);
        EngineBridge::Snapshot snapshot;
        ASSERT_TRUE(bridge.readSnapshot(snapshot));
        const int index = model.listing().indexOfFile(path);
        const auto originalId = model.listing().fileEntryAt(index).id;
        ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
            QImage edited = *source;
            edited.fill(Qt::blue);
            return std::make_unique<const QImage>(std::move(edited));
        }));
        ASSERT_TRY_TRUE_TIMEOUT(!model.documents().editBusy(), 10000);
        ASSERT_TRUE(model.documents().hasEdit(path));
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        QObject receiver;
        std::optional<DocumentOperations::SaveResult> saved;
        std::optional<DocumentOperations::PixelResult> pixels;
        const auto uiDecodes = UiDecodePermit::unpermittedDecodes();
        model.documents().saveFile(path, destination, [&](DocumentOperations::SaveResult result) {
            saved = result;
        });
        ASSERT_TRUE(model.documents().savePending(path));
        model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
            EXPECT_TRUE(model.documents().pixelsBusy());
            ASSERT_TRUE(saved.has_value());
            pixels = std::move(result);
        });
        ASSERT_TRUE(replaceFileSnapshot(snapshot, path, originalMs, originalSize));
        DirectoryManagerTestPeer::publish(model.listing(), snapshot);
        ASSERT_NE(model.listing().fileEntryAt(index).id, originalId);
        if(sourceChanged) {
            ASSERT_EQ(writeTestFile(path, QByteArrayLiteral("external replacement")), path);
        }
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, expected);
        EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled);
        EXPECT_FALSE(pixels->pixels);
        EXPECT_EQ(pixels->path, path);
        EXPECT_FALSE(model.documents().pixelsBusy());
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    }
}

TEST_F(TestPixelHandoff, aSameStampNewRowWithoutOwnSaveCancelsFullPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/unowned-row-replacement.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(16, 12)));
    const QFileInfo captured(path);
    const qint64 capturedMs = captured.lastModified().toMSecsSinceEpoch();
    const quint64 capturedSize = static_cast<quint64>(captured.size());
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    const int index = model.listing().indexOfFile(path);
    const quint64 originalId = model.listing().fileEntryAt(index).id;
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QObject receiver;
    std::optional<DocumentOperations::PixelResult> pixels;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    model.documents().requestFullPixels(path, &receiver, [&](DocumentOperations::PixelResult result) {
        EXPECT_TRUE(model.documents().pixelsBusy());
        pixels = std::move(result);
    });
    ASSERT_TRUE(replaceFileSnapshot(snapshot, path, capturedMs, capturedSize));
    DirectoryManagerTestPeer::publish(model.listing(), snapshot);
    EXPECT_NE(model.listing().fileEntryAt(index).id, originalId);
    EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, capturedMs);
    EXPECT_EQ(model.listing().fileEntryAt(index).size, capturedSize);
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value(), 10000);
    EXPECT_EQ(pixels->state, FullPixelsJob::State::Cancelled);
    EXPECT_FALSE(pixels->pixels);
    EXPECT_EQ(pixels->path, path);
    EXPECT_FALSE(model.documents().pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPixelHandoff, aFullPixelsRequestCancelsWhenTheDirectoryEpochChanges) {
    resetFixture();
    const QString path = m_fixtureDir + "/epoch-pixels.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    std::optional<DocumentOperations::PixelResult> result;
    model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
        result = std::move(value);
    });
    ASSERT_TRUE(model.setDirectory(m_fixtureDir + "/subdir"));
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.documents().pixelsBusy());
}

TEST_F(TestPixelHandoff, aFullPixelsRequestCancelsAfterItsRowIsRenamed) {
    resetFixture();
    const QString path = m_fixtureDir + "/row-pixels.png";
    const QString renamed = m_fixtureDir + "/renamed-pixels.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    std::optional<DocumentOperations::PixelResult> result;
    model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
        result = std::move(value);
    });
    // Keep the decode queued while the independent file-operation worker commits.
    WorkerPool renamePool(1);
    FileOpsService service(renamePool);
    QSignalSpy finished(&service, &FileOpsService::finished);
    const auto renameId = service.startRename(path, "renamed-pixels.png");
    ASSERT_NE(renameId, 0U);
    ASSERT_TRY_EQ_TIMEOUT(finished.count(), 1, 10000);
    EXPECT_EQ(finished.at(0).at(0).toULongLong(), renameId);
    const auto summary = qvariant_cast<FileOpsService::Summary>(finished.at(0).at(1));
    ASSERT_EQ(summary.succeeded, 1U);
    EXPECT_EQ(summary.failed, 0U);
    EXPECT_FALSE(summary.cancelled);
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(renamed) && !model.listing().containsFile(path), 10000);

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path) << "the request followed the rename instead of its original path";
    EXPECT_FALSE(model.documents().pixelsBusy());
}

TEST_F(TestPixelHandoff, aContentRevisionChangeInvalidatesPixelsEvenWhenDiskStampReturns) {
    resetFixture();
    const QString path = m_fixtureDir + "/revision-pixels.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));
    QFileInfo initial(path);
    const QDateTime originalModified = initial.lastModified();
    const qint64 originalSize = initial.size();
    const QByteArray originalBytes = readTestFile(path);

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    const quint64 originalRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    QObject receiver;
    std::optional<DocumentOperations::PixelResult> result;
    model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
        result = std::move(value);
    });

    QImage changed(30, 20, QImage::Format_RGB32);
    changed.fill(Qt::green);
    ASSERT_TRUE(changed.save(path, "PNG"));
    QFile changedFile(path);
    ASSERT_TRUE(changedFile.open(QIODevice::ReadWrite));
    ASSERT_TRUE(changedFile.setFileTime(originalModified.addSecs(30), QFileDevice::FileModificationTime));
    changedFile.close();
    ASSERT_TRY_TRUE_TIMEOUT(
        model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision != originalRevision, 10000);
    const quint64 changedRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;

    ASSERT_EQ(writeTestFile(path, originalBytes), path);
    QFile restored(path);
    ASSERT_TRUE(restored.open(QIODevice::ReadWrite));
    ASSERT_TRUE(restored.setFileTime(originalModified, QFileDevice::FileModificationTime));
    restored.close();
    ASSERT_TRY_TRUE_TIMEOUT(
        model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision != changedRevision, 10000);
    QFileInfo finalInfo(path);
    ASSERT_EQ(finalInfo.size(), originalSize);
    ASSERT_TRUE(finalInfo.lastModified() == originalModified);

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.documents().pixelsBusy());
}

TEST_F(TestPixelHandoff, aDeadFullPixelsReceiverGetsNoCallbackAndDoesNotKeepTheModelBusy) {
    resetFixture();
    const QString path = m_fixtureDir + "/dead-receiver.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(24, 16)));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    auto receiver = std::make_unique<QObject>();
    bool called = false;
    model.documents().requestFullPixels(path, receiver.get(), [&called](DocumentOperations::PixelResult) {
        called = true;
    });
    EXPECT_TRUE(model.documents().pixelsBusy());
    receiver.reset();

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy()) << "the queued report has not retired yet";
    ASSERT_TRY_TRUE_TIMEOUT(!model.documents().pixelsBusy(), 10000);
    EXPECT_FALSE(called);
}

TEST_F(TestPixelHandoff, aLateMirrorCatchupToTheCapturedStampDoesNotCancelDecodeFailure) {
    resetFixture();
    const QString path = m_fixtureDir + "/late-mirror.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));

    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    const int index = model.listing().indexOfFile(path);
    const quint64 originalRevision = model.listing().fileEntryAt(index).contentRevision;
    EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, QFileInfo(path).lastModified().toMSecsSinceEpoch());
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    // Let the engine observe two writes while its UI mirror remains old. The
    // next publication must jump revisions; this is not a timing-dependent batch.
    QSignalBlocker notifications(&bridge);
    const auto firstTime = QDateTime::currentDateTime().addSecs(30);
    ASSERT_TRUE(writeStampedFile(path, QByteArrayLiteral("first broken image"), firstTime));
    const qint64 firstMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto entry = engineEntryFor(bridge, path);
                                return entry && entry->contentRevision > originalRevision && entry->mtimeMs == firstMs;
                            })(),
                            10000);
    const auto intermediateEntry = engineEntryFor(bridge, path);
    ASSERT_TRUE(intermediateEntry.has_value());
    const quint64 intermediateRevision = intermediateEntry->contentRevision;
    ASSERT_TRUE(writeStampedFile(path, QByteArrayLiteral("final broken image bytes"), firstTime.addSecs(30)));
    const qint64 finalMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto entry = engineEntryFor(bridge, path);
                                return entry && entry->contentRevision > intermediateRevision &&
                                       entry->mtimeMs == finalMs;
                            })(),
                            10000);
    const auto finalEntry = engineEntryFor(bridge, path);
    ASSERT_TRUE(finalEntry.has_value());
    const quint64 finalRevision = finalEntry->contentRevision;

    QObject receiver;
    std::optional<DocumentOperations::PixelResult> result;
    model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
        result = std::move(value);
    });
    ASSERT_EQ(model.listing().fileEntryAt(index).contentRevision, originalRevision);
    notifications.unblock();
    ASSERT_TRUE(QMetaObject::invokeMethod(&bridge, "listingChanged", Qt::DirectConnection));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileEntryAt(index).contentRevision, finalRevision, 10000);
    EXPECT_GE(finalRevision - originalRevision, 2);
    EXPECT_EQ(model.listing().fileEntryAt(index).mtimeMs, finalMs) << "the mirror lost the exact engine timestamp";

    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Failed)
        << "a row catching up to the request's captured disk stamp is not a later rewrite";
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.documents().pixelsBusy());
}

TEST_F(TestPixelHandoff, aLateIntermediateMirrorNoticeDoesNotCancelCapturedFullPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/intermediate-mirror.png";
    for(const bool catchupBeforeDelivery : {false, true}) {
        SCOPED_TRACE(catchupBeforeDelivery);
        ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));
        EngineBridge bridge;
        WorkerPool pool(1);
        DirectoryModel model(pool, bridge);
        ASSERT_TRUE(model.setDirectory(m_fixtureDir));
        ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
        QSignalBlocker notifications(&bridge);
        EngineBridge::Snapshot intermediate;
        ASSERT_TRUE(bridge.readSnapshot(intermediate));
        const int index = model.listing().indexOfFile(path);
        const quint64 entryId = model.listing().fileEntryAt(index).id;
        const quint64 initialRevision = model.listing().fileEntryAt(index).contentRevision;
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

        // The write is complete before the command. Replay the older truncate
        // notice afterwards, with no dependence on when the real watcher runs.
        ASSERT_TRUE(writeBigImage(path, "png", QSize(48, 24)));
        ASSERT_TRUE(writeStampedFile(path, readTestFile(path), QDateTime::currentDateTime().addSecs(30)));
        const QFileInfo captured(path);
        const qint64 capturedMs = captured.lastModified().toMSecsSinceEpoch();
        QObject receiver;
        std::optional<DocumentOperations::PixelResult> result;
        model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
            result = std::move(value);
        });
        ASSERT_TRUE(advanceFileSnapshot(intermediate, path, capturedMs - 1000, 0));
        DirectoryManagerTestPeer::publish(model.listing(), intermediate);
        EXPECT_EQ(model.listing().fileEntryAt(index).id, entryId);
        EXPECT_GT(model.listing().fileEntryAt(index).contentRevision, initialRevision);
        EXPECT_EQ(model.listing().fileEntryAt(index).size, 0u);
        EXPECT_EQ(QFileInfo(path).size(), captured.size());
        EXPECT_TRUE(model.documents().pixelsBusy());
        EXPECT_FALSE(result.has_value());

        auto finalSnapshot = intermediate;
        ASSERT_TRUE(advanceFileSnapshot(finalSnapshot, path, capturedMs, static_cast<quint64>(captured.size())));
        if(catchupBeforeDelivery)
            DirectoryManagerTestPeer::publish(model.listing(), finalSnapshot);
        hold.release();
        pool.waitForOwner(PoolOwner::FullPixels);
        EXPECT_TRUE(model.documents().pixelsBusy());
        ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
        EXPECT_EQ(result->state, FullPixelsJob::State::Ready);
        ASSERT_TRUE(result->pixels);
        EXPECT_EQ(result->pixels->size(), QSize(48, 24));
        EXPECT_EQ(result->path, path);
        EXPECT_FALSE(model.documents().pixelsBusy());
        if(!catchupBeforeDelivery)
            DirectoryManagerTestPeer::publish(model.listing(), finalSnapshot);
    }
}

TEST_F(TestPixelHandoff, aDiskChangeDuringMirrorCatchupPermanentlyCancelsFullPixels) {
    resetFixture();
    const QString path = m_fixtureDir + "/disk-change-during-catchup.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot intermediate;
    ASSERT_TRUE(bridge.readSnapshot(intermediate));
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);

    const QByteArray capturedBytes("captured broken image");
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, QDateTime::currentDateTime().addSecs(30)));
    const QFileInfo captured(path);
    const qint64 capturedMs = captured.lastModified().toMSecsSinceEpoch();
    QObject receiver;
    std::optional<DocumentOperations::PixelResult> result;
    model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
        result = std::move(value);
    });

    // Even before the mirror catches up, an observed change to the captured
    // disk is terminal. Restoring its bytes and stamp cannot revive the flight.
    ASSERT_TRUE(
        writeStampedFile(path, QByteArrayLiteral("different later bytes"), captured.lastModified().addSecs(30)));
    ASSERT_TRUE(advanceFileSnapshot(intermediate, path, capturedMs - 1000, 0));
    DirectoryManagerTestPeer::publish(model.listing(), intermediate);
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, captured.lastModified()));
    auto finalSnapshot = intermediate;
    ASSERT_TRUE(advanceFileSnapshot(finalSnapshot, path, capturedMs, static_cast<quint64>(captured.size())));
    DirectoryManagerTestPeer::publish(model.listing(), std::move(finalSnapshot));
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_FALSE(result->pixels);
    EXPECT_FALSE(model.documents().pixelsBusy());
}

TEST_F(TestPixelHandoff, aLaterContentChangeCannotReuseTheMirrorCatchupEvenAfterRestoringItsStamp) {
    resetFixture();
    const QString path = m_fixtureDir + "/catchup-then-rewrite.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));
    EngineBridge bridge;
    WorkerPool pool(1);
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path) && model.listing().isSettled(), 10000);
    const quint64 originalRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QSignalBlocker notifications(&bridge);
    const QByteArray capturedBytes("captured broken image");
    const auto capturedTime = QDateTime::currentDateTime().addSecs(30);
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, capturedTime));
    const qint64 capturedMs = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto entry = engineEntryFor(bridge, path);
                                return entry && entry->contentRevision > originalRevision &&
                                       entry->mtimeMs == capturedMs;
                            })(),
                            10000);
    const auto capturedEntry = engineEntryFor(bridge, path);
    ASSERT_TRUE(capturedEntry.has_value());

    QObject receiver;
    std::optional<DocumentOperations::PixelResult> result;
    model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
        result = std::move(value);
    });
    notifications.unblock();
    ASSERT_TRUE(QMetaObject::invokeMethod(&bridge, "listingChanged", Qt::DirectConnection));
    ASSERT_TRY_EQ_TIMEOUT(model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision,
                          capturedEntry->contentRevision, 10000);

    // A real later change is observed after catch-up. Restoring the request's
    // bytes, size and timestamp must not make that old snapshot valid again.
    ASSERT_TRUE(
        writeStampedFile(path, QByteArrayLiteral("later, different broken image bytes"), capturedTime.addSecs(30)));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision !=
                                capturedEntry->contentRevision,
                            10000);
    const quint64 changedRevision = model.listing().fileEntryAt(model.listing().indexOfFile(path)).contentRevision;
    ASSERT_TRUE(writeStampedFile(path, capturedBytes, QDateTime::fromMSecsSinceEpoch(capturedMs)));
    ASSERT_TRY_TRUE_TIMEOUT(([&] {
                                const auto &entry = model.listing().fileEntryAt(model.listing().indexOfFile(path));
                                return entry.contentRevision != changedRevision && entry.mtimeMs == capturedMs &&
                                       entry.size == static_cast<quint64>(capturedBytes.size());
                            })(),
                            10000);
    EXPECT_EQ(QFileInfo(path).lastModified().toMSecsSinceEpoch(), capturedMs);
    EXPECT_EQ(QFileInfo(path).size(), capturedBytes.size());
    hold.release();
    pool.waitForOwner(PoolOwner::FullPixels);
    EXPECT_TRUE(model.documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_FALSE(model.documents().pixelsBusy());
}

TEST_F(TestPixelHandoff, discardingADraftBeforeQueuedPixelsDeliveryCancelsTheSnapshot) {
    resetFixture();
    const QString path = m_fixtureDir + "/discard-draft.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(32, 20)));

    WorkerPool pool(1);
    DirectoryModel model(pool, m_bridge);
    ASSERT_TRUE(model.setDirectory(m_fixtureDir));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(path), 10000);
    ASSERT_TRUE(model.documents().editImage(path, [](std::shared_ptr<const QImage> source) {
        QImage edited = *source;
        edited.fill(Qt::blue);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    ASSERT_TRY_TRUE_TIMEOUT(model.documents().hasEdit(path), 10000);

    QObject receiver;
    std::optional<DocumentOperations::PixelResult> result;
    model.documents().requestFullPixels(path, &receiver, [&result](DocumentOperations::PixelResult value) {
        result = std::move(value);
    });
    EXPECT_TRUE(model.documents().pixelsBusy());
    model.documents().discardEdit(path);
    EXPECT_FALSE(model.documents().hasEdit(path));
    EXPECT_TRUE(model.documents().pixelsBusy()) << "the request remains in flight until its queued result is delivered";

    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_EQ(result->state, FullPixelsJob::State::Cancelled);
    EXPECT_EQ(result->path, path);
    EXPECT_FALSE(model.documents().pixelsBusy());
}
