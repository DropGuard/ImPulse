#include "gtest_qt.h"
#include <algorithm>
#include <cmath>
#include <utility>
#include <QSet>
#include <QSignalSpy>
#include <QApplication>
#include <QTimeLine>

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "gui/dialogs/settingsdialog.h"

class TestGrid : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    QString m_base;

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
        m_base = QDir(m_home.path()).filePath("grid");
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

TEST_F(TestGrid, navigationMovesByColumnsAndBack) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(25);
    grid.show();
    grid.select(0);

    grid.selectBelow();
    const int rowJump = coretest::lastSelection(grid); // = the column count
    EXPECT_TRUE(rowJump >= 1) << "selectBelow must leave the first row";
    grid.selectBelow();
    EXPECT_EQ(coretest::lastSelection(grid), rowJump * 2); // column-preserving on a regular row
    grid.selectAbove();
    EXPECT_EQ(coretest::lastSelection(grid), rowJump);
    grid.selectAbove();
    EXPECT_EQ(coretest::lastSelection(grid), 0);
    grid.selectAbove(); // first row: already at the top, stays
    EXPECT_EQ(coretest::lastSelection(grid), 0);
}

TEST_F(TestGrid, navigationRefusesToLeaveTheGridEdges) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(25);
    grid.show();
    grid.select(0);

    grid.selectAbove(); // first row: already at the top
    EXPECT_EQ(coretest::lastSelection(grid), 0);

    grid.select(24);    // the last item
    grid.selectBelow(); // last row: stays
    EXPECT_EQ(coretest::lastSelection(grid), 24);
    grid.selectNext(); // past the end: stays
    EXPECT_EQ(coretest::lastSelection(grid), 24);
    grid.selectPrev();
    EXPECT_EQ(coretest::lastSelection(grid), 23);
    grid.selectPrev();
    EXPECT_EQ(coretest::lastSelection(grid), 22);
    grid.select(0);
    grid.selectPrev(); // before the start: stays
    EXPECT_EQ(coretest::lastSelection(grid), 0);
}

TEST_F(TestGrid, navigationRestoresTheColumnOnIrregularRows) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(23); // 23 % cols != 0: the last row is short
    grid.show();
    grid.select(0);
    grid.selectBelow();
    const int cols = coretest::lastSelection(grid);
    // ASSERT: `cols` is the divisor two lines below, and an EXPECT would let a
    // zero column count through into a division by zero.
    ASSERT_TRUE(cols >= 2) << "this calibration needs at least two columns";
    // the last item of the second-to-last row: its column lies beyond the
    // short last row, so selectBelow clamps and the shifted-column logic
    // must remember the original column for selectAbove to restore it
    const int rows = 23 / cols + 1;
    const int orig = (rows - 2) * cols + (cols - 1);
    grid.select(orig);

    grid.selectBelow();
    EXPECT_TRUE(coretest::lastSelection(grid) != orig);
    grid.selectAbove();

    EXPECT_EQ(coretest::lastSelection(grid), orig); // the shifted column was restored
}

TEST_F(TestGrid, pageJumpsMoveFourRows) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(25);
    grid.show();
    grid.select(0);
    grid.selectBelow();
    const int cols = coretest::lastSelection(grid);
    grid.select(0); // pageDown jumps from lastSelected(): restart from the top

    grid.pageDown();
    EXPECT_EQ(coretest::lastSelection(grid), 4 * cols); // exactly four rows down
    grid.pageUp();
    EXPECT_EQ(coretest::lastSelection(grid), 0); // and exactly four rows back
}

TEST_F(TestGrid, zoomClampsToTheDocumentedLimits) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(4);
    grid.show();
    QSignalSpy spy(&grid, &FolderGridView::thumbnailSizeChanged);
    ASSERT_TRUE(spy.isValid()); // the spy is indexed below; a bad signal would crash it

    for(int i = 0; i < 20; ++i)
        grid.zoomIn();
    ASSERT_TRUE(spy.count() > 0); // guards the at(count() - 1) on the next line
    EXPECT_EQ(spy.at(spy.count() - 1).at(0).toInt(), grid.THUMBNAIL_SIZE_MAX);

    for(int i = 0; i < 40; ++i)
        grid.zoomOut();
    EXPECT_EQ(spy.at(spy.count() - 1).at(0).toInt(), grid.THUMBNAIL_SIZE_MIN);
}

TEST_F(TestGrid, dragEnterAcceptsUnconditionally) {
    coretest::TestableFolderGridView grid;
    grid.resize(300, 300);
    grid.populate(1);
    grid.show();

    auto mime = std::make_unique<QMimeData>();
    mime->setUrls({QUrl::fromLocalFile("/tmp/whatever.png")});
    auto enter = coretest::dragEnterEventAt(QPoint(10, 10), Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
    grid.dragEnterEvent(&enter);
    EXPECT_TRUE(enter.isAccepted()) << "dragEnter rejected a drop the grid is built to accept";

    QMimeData plain;
    plain.setText("just text");
    auto plainEnter =
        coretest::dragEnterEventAt(QPoint(10, 10), Qt::CopyAction, &plain, Qt::LeftButton, Qt::NoModifier);
    grid.dragEnterEvent(&plainEnter);
    EXPECT_TRUE(plainEnter.isAccepted())
        << "the grid accepts without inspecting the mime — reporting is the drop's job";
}

TEST_F(TestGrid, dragMoveReportsTheHoveredThumbnailIndex) {
    coretest::TestableFolderGridView grid;
    grid.resize(300, 300);
    grid.populate(2);
    grid.show();
    QSignalSpy spy(&grid, &FolderGridView::draggedOver);
    ASSERT_TRUE(spy.isValid()); // the spy is read below; a bad signal would crash it

    const QPoint pos0 = coretest::dropPosOverThumbnail(grid, 0);
    const QPoint pos1 = coretest::dropPosOverThumbnail(grid, 1);
    EXPECT_TRUE(pos0 != pos1) << "the two thumbnails share a position — layout never ran";

    auto move0 = coretest::dragMoveEventAt(pos0, Qt::CopyAction, nullptr, Qt::LeftButton, Qt::NoModifier);
    grid.dragMoveEvent(&move0);
    EXPECT_EQ(spy.last().at(0).toInt(), 0);

    auto move1 = coretest::dragMoveEventAt(pos1, Qt::CopyAction, nullptr, Qt::LeftButton, Qt::NoModifier);
    grid.dragMoveEvent(&move1);
    EXPECT_EQ(spy.last().at(0).toInt(), 1);

    auto moveEmpty = coretest::dragMoveEventAt(QPoint(1, 1), Qt::CopyAction, nullptr, Qt::LeftButton, Qt::NoModifier);
    grid.dragMoveEvent(&moveEmpty);
    EXPECT_EQ(spy.last().at(0).toInt(), -1); // off-grid: the consumer learns "no target"
}

TEST_F(TestGrid, dragReportingSurvivesALeave) {
    coretest::TestableFolderGridView grid;
    grid.resize(300, 300);
    grid.populate(2);
    grid.show();
    QSignalSpy spy(&grid, &FolderGridView::draggedOver);
    ASSERT_TRUE(spy.isValid()); // the spy is read below; a bad signal would crash it

    const QPoint pos0 = coretest::dropPosOverThumbnail(grid, 0);
    auto move0 = coretest::dragMoveEventAt(pos0, Qt::CopyAction, nullptr, Qt::LeftButton, Qt::NoModifier);
    grid.dragMoveEvent(&move0);
    EXPECT_EQ(spy.last().at(0).toInt(), 0);

    QDragLeaveEvent leave;
    grid.dragLeaveEvent(&leave);
    EXPECT_TRUE(leave.isAccepted());

    // a new drag sequence after the leave reports from a clean slate
    auto move0again = coretest::dragMoveEventAt(pos0, Qt::CopyAction, nullptr, Qt::LeftButton, Qt::NoModifier);
    grid.dragMoveEvent(&move0again);
    EXPECT_EQ(spy.last().at(0).toInt(), 0);
}

TEST_F(TestGrid, dropOutsideAnyThumbnailReportsMinusOne) {
    coretest::TestableFolderGridView grid;
    grid.resize(300, 300);
    grid.populate(2);
    grid.show();
    QSignalSpy spy(&grid, &FolderGridView::droppedInto);
    ASSERT_TRUE(spy.isValid()); // the spy is read below; a bad signal would crash it

    auto mime = std::make_unique<QMimeData>();
    mime->setUrls({QUrl::fromLocalFile("/tmp/x.png")});
    QDropEvent drop(QPointF(1, 1), Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
    grid.dropEvent(&drop);

    EXPECT_EQ(spy.count(), 1);
    EXPECT_EQ(spy.at(0).at(2).toInt(), -1); // the consumer decides: nothing to highlight
}

TEST_F(TestGrid, dropReportsMimeSourceAndLandingIndex) {
    coretest::TestableFolderGridView grid;
    grid.resize(300, 300);
    grid.populate(2);
    grid.show();
    QSignalSpy spy(&grid, &FolderGridView::droppedInto);
    ASSERT_TRUE(spy.isValid()); // the spy is read below; a bad signal would crash it

    auto mime = std::make_unique<QMimeData>();
    const QList<QUrl> urls{QUrl::fromLocalFile("/tmp/dropped1.png"), QUrl::fromLocalFile("/tmp/dropped2.png")};
    mime->setUrls(urls);

    const QPoint pos1 = coretest::dropPosOverThumbnail(grid, 1);
    QDropEvent drop(QPointF(pos1), Qt::CopyAction, mime.get(), Qt::LeftButton | Qt::RightButton, Qt::NoModifier);
    grid.dropEvent(&drop);
    EXPECT_TRUE(drop.isAccepted());
    ASSERT_EQ(spy.count(), 1);                                         // guards the at(0) chain below
    EXPECT_EQ(spy.at(0).at(0).value<const QMimeData *>(), mime.get()); // payload passes through
    EXPECT_EQ(spy.at(0).at(1).value<QObject *>(), nullptr);            // no source (external drop)
    EXPECT_EQ(spy.at(0).at(2).toInt(), 1);                             // landed on thumbnail #1
    EXPECT_EQ(spy.at(0).at(0).value<const QMimeData *>()->urls(), urls);
}

namespace {
// a thumbnail the view accepts: setThumbnail drops any whose size is not the
// view's current request size
std::shared_ptr<Thumbnail> thumbnailFor(FolderGridView &grid, const QString &name) {
    const int size = static_cast<int>(std::floor(grid.thumbnailSize() * qApp->devicePixelRatio()));
    return std::make_shared<Thumbnail>(name, QString(), size, std::make_shared<QImage>(16, 16, QImage::Format_RGB32));
}

// every row named by any thumbnailsRequested the spy saw
QSet<int> requestedRows(const QSignalSpy &spy) {
    QSet<int> rows;
    for(const QList<QVariant> &call : spy) {
        const QList<int> batch = call.at(0).value<QList<int>>();
        for(const int row : batch)
            rows.insert(row);
    }
    return rows;
}

bool anyRequestForced(const QSignalSpy &spy) {
    for(const QList<QVariant> &call : spy)
        if(call.at(3).toBool())
            return true;
    return false;
}
} // namespace

// A listing diff moves rows, renames one and changes another's content. What
// the view asks for afterwards is the observable: a row that carried its
// thumbnail along is not asked for again, a row whose content changed is (and
// with force, or the cache would hand back the old pixels), a row new to the
// listing is, and the selection follows its rows.
TEST_F(TestGrid, aListingDiffReRequestsOnlyChangedAndNewRows) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(4);
    grid.show();
    for(int row = 0; row < 4; ++row)
        grid.setThumbnail(row, thumbnailFor(grid, QStringLiteral("file%1.png").arg(row)));
    grid.select(QList<int>{1, 2});
    QSignalSpy spy(&grid, &FolderGridView::thumbnailsRequested);
    ASSERT_TRUE(spy.isValid());
    grid.loadVisibleThumbnails();
    ASSERT_EQ(spy.count(), 0) << "a fully delivered listing still asked for thumbnails; the pin below would not "
                                 "tell a reused row from a re-requested one";

    // new 0 = old 2 (content changed), new 1 = old 3, new 2 = old 1 renamed, new 3 = new
    grid.applyRows({{2, {}, true}, {3}, {1, QStringLiteral("renamed.png")}, {-1}});
    grid.loadVisibleThumbnails();

    EXPECT_EQ(requestedRows(spy), (QSet<int>{0, 3}));
    EXPECT_TRUE(anyRequestForced(spy)) << "the content-changed row was asked for without force";
    QList<int> selection = grid.selection();
    std::sort(selection.begin(), selection.end());
    EXPECT_EQ(selection, (QList<int>{0, 2})) << "the selection did not follow its rows";
}

// The smooth-scroll frame used to repaint by running the whole event loop
// (qApp->processEvents()) from inside QTimeLine::frameChanged. Anything
// queued then ran nested inside a half-finished frame: a wheel event that
// replaces m_scrollTimeLine while the handler still has lines to run against
// it, a presenter diff that rebuilds the window mid-frame. A frame paints and
// returns; queued work runs after it, on the loop's own turn. The probe posts
// one queued call from inside each frame (the scrollbar's valueChanged fires
// inside centerOn) and records whether it ran before that frame's handler
// returned.
TEST_F(TestGrid, aSmoothScrollFrameRunsNoQueuedWorkInsideItself) {
    coretest::TestableFolderGridView grid;
    grid.resize(500, 600);
    grid.populate(2000);
    grid.show();

    QTimeLine *timeline = nullptr;
    bool inFrame = false;
    int posted = 0, ran = 0, ranInsideAFrame = 0;
    QObject::connect(grid.verticalScrollBar(), &QScrollBar::valueChanged, &grid, [&] {
        if(!timeline)
            return;
        inFrame = true;
        ++posted;
        QMetaObject::invokeMethod(
            &grid,
            [&] {
                ++ran;
                if(inFrame)
                    ++ranInsideAFrame;
            },
            Qt::QueuedConnection);
    });

    grid.scrollSmooth(-1500, 1.0, 1.0, false);
    const QList<QTimeLine *> timelines = grid.findChildren<QTimeLine *>();
    for(QTimeLine *candidate : timelines)
        if(candidate->state() == QTimeLine::Running)
            timeline = candidate;
    ASSERT_NE(timeline, nullptr) << "scrollSmooth started no timeline";
    // connected after the view's own handler, so this runs when that returns
    QObject::connect(timeline, &QTimeLine::frameChanged, &grid, [&] {
        inFrame = false;
    });

    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return timeline->state() == QTimeLine::NotRunning;
        },
        5000));
    QCoreApplication::processEvents(); // drain the last frame's post
    ASSERT_GT(posted, 0) << "no frame moved the scrollbar — this pin would pass vacuously";
    EXPECT_EQ(ran, posted);
    EXPECT_EQ(ranInsideAFrame, 0) << "queued work ran nested inside a scroll frame";
}

// Big listings: what the view asks for, and what it shows, near a row far
// from the start. Pinned through the view's requests and geometry, not its
// internals, so they hold across view implementations.
TEST_F(TestGrid, aColdPopulateRequestsOnlyTheRowsNearTheViewport) {
    coretest::TestableFolderGridView grid;
    grid.resize(500, 600);
    const int big = 15413;
    QSignalSpy spy(&grid, &FolderGridView::thumbnailsRequested);
    ASSERT_TRUE(spy.isValid());
    grid.populate(big);
    grid.show();
    const QSet<int> requested = requestedRows(spy);
    ASSERT_TRUE(requested.contains(0)) << "the first row was never asked for; nothing near the viewport loaded";
    // the viewport (~4 rows x 3 cols) plus the preload band on both sides
    EXPECT_LT(requested.size(), 500) << "asked for thumbnails across the whole listing";
    EXPECT_EQ(grid.itemCount(), big);
}

TEST_F(TestGrid, focusingAFarRowScrollsItIntoTheViewportAndKeepsItSelected) {
    coretest::TestableFolderGridView grid;
    grid.resize(500, 600);
    grid.populate(15413);
    grid.show();
    // named farRow: windef.h defines `far` as an empty macro
    const int farRow = 15000;
    grid.select(farRow);
    grid.focusOn(farRow);
    EXPECT_NE(grid.verticalScrollBar()->value(), 0) << "focusOn a far row did not scroll";
    EXPECT_TRUE(grid.viewport()->rect().contains(grid.rowRect(farRow).center()))
        << "the focused row is not in the viewport";
    EXPECT_EQ(grid.selection(), (QList<int>{farRow}));
}

// A delivery to a row far outside the viewport lands safely, and the row has
// its thumbnail asked for once it is scrolled to. Today the far delivery is
// dropped and the scroll asks again (a cache hit). The Model/View migration
// keeps the delivery, and this pin flips with it to "not asked for again".
TEST_F(TestGrid, aFarRowIsAskedForOnceItIsScrolledTo) {
    coretest::TestableFolderGridView grid;
    grid.resize(500, 600);
    grid.populate(15413);
    grid.show();
    const int farRow = 15000;
    grid.setThumbnail(farRow, thumbnailFor(grid, QStringLiteral("far.png")));
    QSignalSpy spy(&grid, &FolderGridView::thumbnailsRequested);
    ASSERT_TRUE(spy.isValid());
    grid.focusOn(farRow);
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return requestedRows(spy).contains(farRow);
        },
        2000))
        << "the scrolled-to row was never asked for";
}
