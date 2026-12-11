#include "components/loadpolicycapture.h"
#include "gtest_qt.h"
#include <cmath>
#include <utility>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QApplication>

#include "core_test_helpers.h"
#include "gui/customwidgets/thumbnailmodel.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/directorymanager/enginebridge.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "gui/dialogs/settingsdialog.h"

class TestPresenter : public ::testing::Test {
  protected:
    void submitThumbnail(Thumbnailer &thumb, std::unique_ptr<ThumbnailerRunnable> job) {
        thumb.submitThumbnailJob(std::move(job));
    }
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    EngineBridge m_bridge;
    QString m_base, m_alpha, m_beta;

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
        m_base = QDir(m_home.path()).filePath("presenter");
        m_alpha = QDir(m_base).filePath("alpha");
        m_beta = QDir(m_base).filePath("beta");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        EXPECT_TRUE(QDir().mkpath(m_beta));
        writeImage(QDir(m_alpha).filePath("a.png"));
        writeImage(QDir(m_beta).filePath("b.png"));
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

namespace coretest {

// a strip that counts the two calls the presenter tests assert on, instead of
// inspecting thumbnails
class CountingStripProxy : public ThumbnailStrip {
  public:
    using ThumbnailStrip::ThumbnailStrip;
    void setThumbnail(int pos, std::shared_ptr<Thumbnail> thumb) override {
        ++thumbnailCalls;
        lastThumbnailPos = pos;
        ThumbnailStrip::setThumbnail(pos, thumb);
    }
    void setDragHover(int index) override {
        ++hoverCalls;
        ThumbnailStrip::setDragHover(index);
    }
    int thumbnailCalls = 0;
    int hoverCalls = 0;
    int lastThumbnailPos = -1;
};

} // namespace coretest

TEST_F(TestPresenter, directoryThumbnailsShareImageAcrossRowsAndRequests) {
    const int originalSize = settings->panelPreviewsSize();
    const auto restoreSize = qScopeGuard([&] {
        settings->setPanelPreviewsSize(originalSize);
    });
    settings->setPanelPreviewsSize(96);

    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    ASSERT_TRUE(model->setDirectory(m_base));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().isSettled(), 10000);
    const int alphaRow = model->listing().indexOfDir(m_alpha);
    const int betaRow = model->listing().indexOfDir(m_beta);
    ASSERT_GE(alphaRow, 0);
    ASSERT_GE(betaRow, 0);

    ThumbnailStrip view;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setShowDirs(true);
    presenter.setView(&view);
    presenter.setModel(model);
    auto *thumbnails = qobject_cast<ThumbnailModel *>(view.model());
    ASSERT_NE(thumbnails, nullptr);
    const int size = static_cast<int>(std::floor(view.thumbnailSize() * qApp->devicePixelRatio()));

    emit view.thumbnailsRequested({alphaRow, betaRow}, size, false, false);
    const auto alpha = thumbnails->rowAt(alphaRow).thumbnail;
    const auto beta = thumbnails->rowAt(betaRow).thumbnail;
    ASSERT_TRUE(alpha);
    ASSERT_TRUE(beta);
    ASSERT_TRUE(alpha->image());
    ASSERT_TRUE(beta->image());
    ASSERT_FALSE(alpha->image()->isNull());
    ASSERT_FALSE(beta->image()->isNull());
    EXPECT_EQ(alpha->name(), QStringLiteral("alpha"));
    EXPECT_EQ(beta->name(), QStringLiteral("beta"));
    EXPECT_EQ(alpha->size(), size);
    EXPECT_EQ(beta->size(), size);
    EXPECT_NE(alpha, beta);
    EXPECT_EQ(alpha->image(), beta->image());
    EXPECT_EQ(alpha->image()->constBits(), beta->image()->constBits());

    emit view.thumbnailsRequested({betaRow}, size, true, true);
    const auto requestedAgain = thumbnails->rowAt(betaRow).thumbnail;
    ASSERT_TRUE(requestedAgain);
    ASSERT_TRUE(requestedAgain->image());
    EXPECT_NE(requestedAgain, beta);
    EXPECT_EQ(requestedAgain->name(), QStringLiteral("beta"));
    EXPECT_EQ(requestedAgain->image(), alpha->image());
    EXPECT_EQ(requestedAgain->image()->constBits(), alpha->image()->constBits());
    EXPECT_EQ(thumbnails->rowAt(alphaRow).thumbnail, alpha);
}

TEST_F(TestPresenter, directoryThumbnailsRefreshImageForSizeAndIconColor) {
    const int originalSize = settings->panelPreviewsSize();
    const auto originalColors = settings->colorScheme();
    const auto restoreSettings = qScopeGuard([&] {
        settings->setPanelPreviewsSize(originalSize);
        settings->setColorScheme(originalColors);
    });
    settings->setPanelPreviewsSize(96);
    auto colors = originalColors;
    colors.icons = QColor(0x27, 0x6f, 0xab);
    settings->setColorScheme(colors);

    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    ASSERT_TRUE(model->setDirectory(m_base));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().isSettled(), 10000);
    const int alphaRow = model->listing().indexOfDir(m_alpha);
    const int betaRow = model->listing().indexOfDir(m_beta);
    ASSERT_GE(alphaRow, 0);
    ASSERT_GE(betaRow, 0);

    ThumbnailStrip view;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setShowDirs(true);
    presenter.setView(&view);
    presenter.setModel(model);
    auto *thumbnails = qobject_cast<ThumbnailModel *>(view.model());
    ASSERT_NE(thumbnails, nullptr);
    const auto requestedSize = [&] {
        return static_cast<int>(std::floor(view.thumbnailSize() * qApp->devicePixelRatio()));
    };
    const int firstSize = requestedSize();
    emit view.thumbnailsRequested({alphaRow, betaRow}, firstSize, false, false);
    const auto firstThumbnail = thumbnails->rowAt(alphaRow).thumbnail;
    ASSERT_TRUE(firstThumbnail);
    const auto firstImage = firstThumbnail->image();
    ASSERT_TRUE(firstImage);
    ASSERT_FALSE(firstImage->isNull());
    const QSize firstImageSize = firstImage->size();
    const QColor firstColor = colors.icons;
    EXPECT_EQ(firstImage->pixelColor(firstImage->width() / 2, firstImage->height() / 2), firstColor);

    settings->setPanelPreviewsSize(192);
    view.readSettings();
    const int largerSize = requestedSize();
    ASSERT_GT(largerSize, firstSize);
    emit view.thumbnailsRequested({alphaRow, betaRow}, largerSize, false, false);
    const auto largerThumbnail = thumbnails->rowAt(alphaRow).thumbnail;
    const auto largerBeta = thumbnails->rowAt(betaRow).thumbnail;
    ASSERT_TRUE(largerThumbnail);
    ASSERT_TRUE(largerBeta);
    const auto largerImage = largerThumbnail->image();
    ASSERT_TRUE(largerImage);
    ASSERT_FALSE(largerImage->isNull());
    EXPECT_EQ(largerThumbnail->name(), QStringLiteral("alpha"));
    EXPECT_EQ(largerBeta->name(), QStringLiteral("beta"));
    EXPECT_EQ(largerThumbnail->size(), largerSize);
    EXPECT_EQ(largerBeta->size(), largerSize);
    EXPECT_NE(largerThumbnail, largerBeta);
    EXPECT_NE(largerImage->constBits(), firstImage->constBits());
    EXPECT_GT(largerImage->width(), firstImageSize.width());
    EXPECT_GT(largerImage->height(), firstImageSize.height());
    EXPECT_EQ(largerImage, largerBeta->image());
    EXPECT_EQ(largerImage->pixelColor(largerImage->width() / 2, largerImage->height() / 2), firstColor);

    colors.icons = QColor(0xb4, 0x53, 0x2d);
    settings->setColorScheme(colors);
    emit view.thumbnailsRequested({alphaRow, betaRow}, largerSize, false, false);
    const auto recoloredThumbnail = thumbnails->rowAt(alphaRow).thumbnail;
    const auto recoloredBeta = thumbnails->rowAt(betaRow).thumbnail;
    ASSERT_TRUE(recoloredThumbnail);
    ASSERT_TRUE(recoloredBeta);
    const auto recoloredImage = recoloredThumbnail->image();
    ASSERT_TRUE(recoloredImage);
    ASSERT_FALSE(recoloredImage->isNull());
    EXPECT_EQ(recoloredThumbnail->name(), QStringLiteral("alpha"));
    EXPECT_EQ(recoloredBeta->name(), QStringLiteral("beta"));
    EXPECT_EQ(recoloredThumbnail->size(), largerSize);
    EXPECT_NE(recoloredThumbnail, recoloredBeta);
    EXPECT_EQ(recoloredImage, recoloredBeta->image());
    EXPECT_NE(recoloredImage->constBits(), largerImage->constBits());
    EXPECT_EQ(recoloredImage->size(), largerImage->size());
    EXPECT_EQ(recoloredImage->pixelColor(recoloredImage->width() / 2, recoloredImage->height() / 2), colors.icons);
    EXPECT_EQ(firstImage->size(), firstImageSize);
    EXPECT_EQ(firstImage->pixelColor(firstImage->width() / 2, firstImage->height() / 2), firstColor);
    EXPECT_EQ(largerImage->pixelColor(largerImage->width() / 2, largerImage->height() / 2), firstColor);
}

TEST_F(TestPresenter, presenterSetViewTwiceKeepsTheFirstBinding) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    EXPECT_TRUE(model->setDirectory(m_alpha));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model->listing().fileCount() == 1;
        },
        10000));
    EXPECT_EQ(model->listing().fileCount(), 1);
    ThumbnailStrip first, second;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);

    presenter.setView(&first);
    presenter.setView(&second); // rejected: the binding is already live
    presenter.setModel(model);

    EXPECT_EQ(first.itemCount(), 1);
    EXPECT_EQ(second.itemCount(), 0) << "the second setView was rejected, not replaced";
}

TEST_F(TestPresenter, presenterDisconnectViewStopsForwardingAndAllowsRebinding) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    EXPECT_TRUE(model->setDirectory(m_alpha));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model->listing().fileCount() == 1;
        },
        10000));
    EXPECT_EQ(model->listing().fileCount(), 1);
    ThumbnailStrip first, second;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setView(&first);
    presenter.setModel(model);
    QSignalSpy activated(&presenter, &DirectoryPresenter::fileActivated);

    QMetaObject::invokeMethod(&first, "itemActivated", Q_ARG(int, 0));
    EXPECT_EQ(activated.count(), 1);

    presenter.disconnectView();
    QMetaObject::invokeMethod(&first, "itemActivated", Q_ARG(int, 0));
    EXPECT_EQ(activated.count(), 1); // the detached view no longer reaches us

    presenter.setView(&second); // rebinding was impossible before disconnectView
    presenter.setModel(model);
    EXPECT_EQ(second.itemCount(), 1) << "rebinding after disconnectView does not populate";
    QMetaObject::invokeMethod(&second, "itemActivated", Q_ARG(int, 0));
    EXPECT_EQ(activated.count(), 2);
    EXPECT_EQ(activated.at(1).at(0).toString(), QDir(m_alpha).filePath("a.png"));
}

TEST_F(TestPresenter, presenterUnsetModelKeepsTheViewBinding) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    EXPECT_TRUE(model->setDirectory(m_alpha));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model->listing().fileCount() == 1;
        },
        10000));
    EXPECT_EQ(model->listing().fileCount(), 1);
    ThumbnailStrip proxy;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setView(&proxy);
    proxy.show();
    presenter.setModel(model);

    presenter.unsetModel(); // detaches the model, keeps the view on purpose

    EXPECT_EQ(proxy.itemCount(), 1); // the binding survived the model swap
    auto model2 = std::make_shared<DirectoryModel>(pool, m_bridge);
    EXPECT_TRUE(model2->setDirectory(m_beta));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model2->listing().fileCount() == 1;
        },
        10000));
    EXPECT_EQ(model2->listing().fileCount(), 1);
    presenter.setModel(model2);
    EXPECT_EQ(proxy.itemCount(), 1) << "re-setting a model on a live binding must repopulate";
    QSignalSpy activated(&presenter, &DirectoryPresenter::fileActivated);
    emit proxy.itemActivated(0);
    ASSERT_EQ(activated.count(), 1);
    EXPECT_EQ(activated.first().first().toString(), QDir(m_beta).filePath("b.png"));
}

// The presenter's five view connections are compiled against the concrete
// proxy type (setView is a template: see directorypresenter.h), so a signal
// or slot that changed shape fails the build instead of silently disconnect
// at runtime — which is what the SIGNAL()/SLOT() strings this replaced used
// to allow. What a compiler cannot check is delivery: whether a signal the
// view really emits reaches the handler and produces the effect. The tests
// in this cluster pin delivery per endpoint — itemActivated both ways,
// draggedOut and droppedInto below.
// The presenter's two remaining string-based view connections. Neither has
// a signal at the far end — thumbnailsRequested drives the thumbnailer and
// the result comes back as a view *method call*, draggedOver reaches the
// view only while directories are listed — so both are pinned by following
// the call back into the view rather than by spying on a signal.
TEST_F(TestPresenter, presenterRoutesThumbnailsAndDragHoverToTheView) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    EXPECT_TRUE(model->setDirectory(m_alpha));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model->listing().fileCount() == 1;
        },
        10000));
    EXPECT_EQ(model->listing().fileCount(), 1);
    coretest::CountingStripProxy view;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setView(&view);
    view.show(); // materialize so the forwarding path is the real one
    presenter.setModel(model);

    // The strip requests thumbnails for itself once it materializes, and it
    // may ask more than once as rows arrive. Waiting for "at least one" and
    // then clearing the counter left any still-queued request to land after
    // the clear, so the count below read 2 instead of 1 — measured as a
    // failure only under ctest -j4, where the event queue is slower. Wait for
    // the count to STOP moving instead, then clear.
    {
        int lastSeen = -1;
        EXPECT_TRUE(QTest::qWaitFor(
            [&] {
                const bool stable = view.thumbnailCalls > 0 && view.thumbnailCalls == lastSeen;
                lastSeen = view.thumbnailCalls;
                return stable;
            },
            10000));
    }
    // anything the strip queued for itself is dispatched by now
    QCoreApplication::processEvents();
    view.thumbnailCalls = 0;
    view.lastThumbnailPos = -1;

    QMetaObject::invokeMethod(&view, "thumbnailsRequested", Q_ARG(QList<int>, {0}), Q_ARG(int, 128), Q_ARG(bool, true),
                              Q_ARG(bool, false));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return view.thumbnailCalls == 1;
        },
        10000));
    EXPECT_EQ(view.thumbnailCalls, 1);
    EXPECT_EQ(view.lastThumbnailPos, 0);

    // the draggedOver branch needs a directory index while dirs are shown,
    // and onDraggedOver skips anything already selected — populate selects
    // index 0, so the hover target is the second directory
    EXPECT_TRUE(QDir(m_alpha).mkpath("subdir"));
    EXPECT_TRUE(QDir(m_alpha).mkpath("subdir2"));
    presenter.setShowDirs(true);
    // the two new folders arrive through the engine's own watch; the
    // presenter syncs on the publication, so there is nothing to re-populate
    // by hand
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model->listing().dirCount() == 2;
        },
        10000));
    EXPECT_EQ(model->listing().dirCount(), 2);
    // onDraggedOver has three guards (model, selection, dirs-visible) and
    // a hover index that must name a directory: each is asserted right
    // before the invoke so a lost delivery names the guard it hit instead
    // of reporting a bare zero.
    EXPECT_TRUE(presenter.showDirs()) << "precondition broken: the presenter is in files-only mode";
    EXPECT_TRUE(model->listing().dirCount() > 1) << qPrintable(
        QStringLiteral("precondition broken: only %1 directories listed").arg(model->listing().dirCount()));
    EXPECT_TRUE(!view.selectedRows().contains(1))
        << "precondition broken: index 1 is selected, onDraggedOver returns early";

    QMetaObject::invokeMethod(&view, "draggedOver", Q_ARG(int, 1));
    EXPECT_TRUE(view.hoverCalls == 1) << qPrintable(
        QStringLiteral("setDragHover never reached the view (dirCount=%1, "
                       "showDirs=%2, selection=%3)")
            .arg(model->listing().dirCount())
            .arg(presenter.showDirs())
            .arg(view.selectedRows().isEmpty() ? QStringLiteral("empty")
                                               : QStringLiteral("%1").arg(view.selectedRows().at(0))));
}

TEST_F(TestPresenter, presenterForwardsDragFromTheView) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    EXPECT_TRUE(model->setDirectory(m_alpha));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model->listing().fileCount() == 1;
        },
        10000));
    EXPECT_EQ(model->listing().fileCount(), 1);
    ThumbnailStrip proxy;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setView(&proxy);
    proxy.show(); // materialize so the forwarding path is the real one
    presenter.setModel(model);

    QSignalSpy out(&presenter, &DirectoryPresenter::draggedOut);
    QSignalSpy into(&presenter, &DirectoryPresenter::droppedInto);
    EXPECT_TRUE(out.isValid() && into.isValid());

    // view draggedOut() -> presenter onDraggedOut -> presenter draggedOut(paths)
    // Qt6 signals are public, so the forwarding chain is driven directly:
    // a by-name invoke would put the signature in a string for no service
    emit proxy.draggedOut();
    EXPECT_EQ(out.count(), 1);

    // view droppedInto(mime, source, index) -> presenter droppedInto(paths, dir)
    QMimeData data;
    data.setUrls({QUrl::fromLocalFile(QDir(m_alpha).filePath("a.png"))});
    emit proxy.droppedInto(&data, nullptr, 0);
    EXPECT_EQ(into.count(), 1);
}

// The presenter is the only place that turns an engine-side index — files
// and directories counted in separate lists, dirs first — into the view's
// single flat grid index. Nothing else checks that arithmetic, and a wrong
// offset is silent: the grid still splices, just one row away from the
// entry the event named. The events are emitted by hand because the
// contract under test is the translation, not the arrival — arrival and
// index provenance are pinned by the mirror-contract test.
TEST_F(TestPresenter, aSizeDrivenMoveKeepsSelectionAndActivationOnTheSameFile) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    const QDir dir(uniqueDir("size-reorder"));
    const QString selected = dir.filePath("a.png");
    const auto resize = [](const QString &path, qint64 size) {
        QFile file(path);
        return file.open(QIODevice::ReadWrite) && file.resize(size);
    };
    ASSERT_TRUE(dir.mkdir("folder"));
    ASSERT_TRUE(resize(selected, 10));
    ASSERT_TRUE(resize(dir.filePath("b.png"), 20));
    model->listing().setSortingMode(SORT_SIZE);
    EXPECT_TRUE(model->setDirectory(dir.path()));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().isSettled(), 10000);

    ThumbnailStrip view;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setShowDirs(true);
    presenter.setView(&view);
    presenter.setModel(model);
    presenter.selectAndFocus(selected);
    EXPECT_EQ(presenter.selectedPaths(), QList<QString>{selected});
    QSignalSpy activated(&presenter, &DirectoryPresenter::fileActivated);

    ASSERT_TRUE(resize(selected, 30));
    ASSERT_TRY_EQ_TIMEOUT(model->listing().indexOfFile(selected), 1, 10000);
    EXPECT_EQ(view.selectedRows(), QList<int>{2});
    EXPECT_EQ(presenter.selectedPaths(), QList<QString>{selected});
    emit view.itemActivated(2);
    ASSERT_EQ(activated.count(), 1);
    EXPECT_EQ(activated.at(0).at(0).toString(), selected);
}

TEST_F(TestPresenter, aRenameFollowsTheSelectionEvenInAnUnshownView) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    const QDir dir(uniqueDir("proxyrename"));
    writeImage(dir.filePath("a.png"));
    writeImage(dir.filePath("b.png"));
    writeImage(dir.filePath("c.png"));
    EXPECT_TRUE(model->setDirectory(dir.path()));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().isSettled(), 10000);

    ThumbnailStrip view;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setView(&view);
    presenter.setModel(model);
    const QString original = dir.filePath("a.png");
    const QString renamed = dir.filePath("z.png");
    EXPECT_EQ(presenter.selectedPaths(), QList<QString>{original});
    const quint64 originalId = model->listing().fileEntryAt(0).id;

    EXPECT_TRUE(QFile::rename(original, renamed));
    ASSERT_TRY_EQ_TIMEOUT(model->listing().indexOfFile(renamed), 2, 10000);
    EXPECT_EQ(model->listing().fileEntryAt(2).id, originalId);
    EXPECT_EQ(presenter.selectedPaths(), QList<QString>{renamed});
}

TEST_F(TestPresenter, disconnectViewAfterTheViewDiedIsSafe) {
    WorkerPool pool(2);
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    {
        auto *proxy = new ThumbnailStrip();
        presenter.setView(proxy);
        delete proxy; // the view dies while the presenter lives
    }
    presenter.disconnectView(); // must not reach the freed sender
    // and rebinding to a fresh view still works afterwards
    ThumbnailStrip second;
    presenter.setView(&second);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    EXPECT_TRUE(model->setDirectory(m_alpha));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return model->listing().fileCount() == 1;
        },
        10000));
    EXPECT_EQ(model->listing().fileCount(), 1);
    presenter.setModel(model);
    QSignalSpy activated(&presenter, &DirectoryPresenter::fileActivated);
    EXPECT_TRUE(activated.isValid());
    QMetaObject::invokeMethod(&second, "itemActivated", Q_ARG(int, 0));
    EXPECT_EQ(activated.count(), 1);
}

// Where the keyboard is and what is selected are two answers. Deselecting
// everything leaves the current row where it was, and a command reading "the
// selected path" then gets none.
TEST_F(TestPresenter, aCurrentRowThatIsNotSelectedNamesNoPath) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    const QDir dir(uniqueDir("currentpath"));
    writeImage(dir.filePath("a.png"));
    writeImage(dir.filePath("b.png"));
    EXPECT_TRUE(model->setDirectory(dir.path()));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().isSettled(), 10000);

    ThumbnailStrip view;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setView(&view);
    presenter.setModel(model);
    view.select(1);
    EXPECT_EQ(presenter.currentPath(), dir.filePath("b.png"));

    view.select(QList<int>{});
    EXPECT_EQ(view.currentRow(), 1) << "deselecting moved the keyboard";
    EXPECT_TRUE(view.selectedRows().isEmpty());
    EXPECT_TRUE(presenter.currentPath().isEmpty()) << "a deselected current row still named a path";
    EXPECT_TRUE(presenter.selectedPaths().isEmpty());
}

namespace {

struct ThumbnailCompletionGate {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
    bool timedOut = false;
};

class DelayedThumbnailJob : public ThumbnailerRunnable {
  public:
    DelayedThumbnailJob(const QString &path, int size, const LoadPolicy &policy, ThumbnailCompletionGate &gate)
        : ThumbnailerRunnable(nullptr, path, size, false, true, policy), m_gate(gate) {
    }
    void run() override {
        {
            std::unique_lock<std::mutex> lock(m_gate.mutex);
            m_gate.entered = true;
            m_gate.changed.notify_all();
            m_gate.timedOut = !m_gate.changed.wait_for(lock, std::chrono::seconds(10), [this] {
                return m_gate.released;
            });
        }
        ThumbnailerRunnable::run();
    }

  private:
    ThumbnailCompletionGate &m_gate;
};

} // namespace

TEST_F(TestPresenter, replacementThumbnailSurvivesAnOlderCanceledCompletion) {
    WorkerPool pool(2);
    auto model = std::make_shared<DirectoryModel>(pool, m_bridge);
    ASSERT_TRUE(model->setDirectory(m_alpha));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().isSettled(), 10000);
    const QString path = QDir(m_alpha).filePath("a.png");
    ThumbnailStrip view;
    Thumbnailer thumbnailer(pool);
    DirectoryPresenter presenter(thumbnailer);
    presenter.setView(&view);
    presenter.setModel(model);
    auto *thumbnails = qobject_cast<ThumbnailModel *>(view.model());
    ASSERT_NE(thumbnails, nullptr);
    pool.waitForOwner(PoolOwner::Thumbnailer);
    thumbnailer.clearTasks();
    coretest::drainEvents();
    thumbnails->unloadAll();

    ThumbnailCompletionGate gate;
    auto release = qScopeGuard([&] {
        {
            std::lock_guard<std::mutex> lock(gate.mutex);
            gate.released = true;
            gate.changed.notify_all();
        }
        pool.waitForOwner(PoolOwner::Thumbnailer);
    });
    const int size = static_cast<int>(std::floor(view.thumbnailSize() * qApp->devicePixelRatio()));
    auto job = std::make_unique<DelayedThumbnailJob>(path, size, captureLoadPolicy(), gate);
    QSignalSpy oldReport(job.get(), &ThumbnailerRunnable::taskEnd);
    QSignalSpy ready(&thumbnailer, &Thumbnailer::thumbnailReady);
    submitThumbnail(thumbnailer, std::move(job));
    {
        std::unique_lock<std::mutex> lock(gate.mutex);
        ASSERT_TRUE(gate.changed.wait_for(lock, std::chrono::seconds(10), [&] {
            return gate.entered;
        }));
    }
    thumbnailer.clearTasks();
    const int before = ThumbnailerRunnable::constructionCount().load();
    thumbnailer.getThumbnailAsync(path, size, false, true);
    EXPECT_EQ(ThumbnailerRunnable::constructionCount().load(), before + 1)
        << "the canceled running job must not deduplicate its replacement";
    // Worker one is still held: only the replacement on worker two can arrive.
    ASSERT_TRY_EQ_TIMEOUT(ready.count(), 1, 10000);
    ASSERT_EQ(oldReport.count(), 0);
    ASSERT_TRUE(thumbnails->isLoaded(0));
    const auto replacement = thumbnails->rowAt(0).thumbnail;
    ASSERT_NE(replacement, nullptr);
    ASSERT_NE(replacement->image(), nullptr);
    ASSERT_FALSE(replacement->image()->isNull());
    ASSERT_FALSE(thumbnails->rowAt(0).pixmap.isNull());
    EXPECT_NE(replacement->info(), QStringLiteral("error"));
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.released = true;
        gate.changed.notify_all();
    }
    pool.waitForOwner(PoolOwner::Thumbnailer);
    coretest::drainEvents();
    ASSERT_EQ(oldReport.count(), 1);
    const auto canceled = qvariant_cast<std::shared_ptr<Thumbnail>>(oldReport.at(0).at(0));
    ASSERT_NE(canceled, nullptr);
    EXPECT_EQ(canceled->info(), QStringLiteral("error"));
    EXPECT_EQ(ready.count(), 1);
    EXPECT_TRUE(thumbnails->isLoaded(0));
    EXPECT_EQ(thumbnails->rowAt(0).thumbnail, replacement);
    EXPECT_FALSE(thumbnails->rowAt(0).pixmap.isNull());
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        EXPECT_FALSE(gate.timedOut);
    }
}
