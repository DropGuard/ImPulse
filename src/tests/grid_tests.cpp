#include "gtest_qt.h"
#include <algorithm>
#include <functional>
#include <cmath>
#include <utility>
#include <QSet>
#include <QSignalSpy>
#include <QApplication>
#include <QPropertyAnimation>
#include <QScrollBar>
#include <QWheelEvent>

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

namespace {
// a viewport point no cell covers: the bottom-right corner of a grid whose
// rows end before it
QPoint emptySpot(const FolderGridView &grid) {
    return grid.viewport()->rect().bottomRight() - QPoint(2, 2);
}
} // namespace

namespace coretest {

// The synthesized drag events for drop tests. QDragMoveEvent/QDragEnterEvent
// grew QPointF constructors and deprecated the QPoint ones (marker:
// QT_DEPRECATED_SINCE(6, 16) — visible from any Qt that ships the header),
// while the apt Qt on ubuntu-26.04 predates the QPointF overload entirely.
// The two real toolchains this tree builds on, msys2 clang64's Qt 6.12 and
// ubuntu-26.04's apt Qt, sit on either side of that line, and each branch
// here compiles and runs on one of them. The cutoff is the oldest version
// measured to carry the QPointF overload: this tree's own 6.12.
inline QDragMoveEvent dragMoveEventAt(const QPoint &pos, Qt::DropActions actions, const QMimeData *data,
                                      Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    return QDragMoveEvent(QPointF(pos), actions, data, buttons, modifiers);
#else
    return QDragMoveEvent(pos, actions, data, buttons, modifiers);
#endif
}

inline QDragEnterEvent dragEnterEventAt(const QPoint &pos, Qt::DropActions actions, const QMimeData *data,
                                        Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    return QDragEnterEvent(QPointF(pos), actions, data, buttons, modifiers);
#else
    return QDragEnterEvent(pos, actions, data, buttons, modifiers);
#endif
}

} // namespace coretest

TEST_F(TestGrid, navigationMovesByColumnsAndBack) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(25);
    grid.show();
    grid.select(0);

    grid.selectBelow();
    const int rowJump = grid.currentRow(); // = the column count
    EXPECT_TRUE(rowJump >= 1) << "selectBelow must leave the first row";
    grid.selectBelow();
    EXPECT_EQ(grid.currentRow(), rowJump * 2); // column-preserving on a regular row
    grid.selectAbove();
    EXPECT_EQ(grid.currentRow(), rowJump);
    grid.selectAbove();
    EXPECT_EQ(grid.currentRow(), 0);
    grid.selectAbove(); // first row: already at the top, stays
    EXPECT_EQ(grid.currentRow(), 0);
}

TEST_F(TestGrid, navigationRefusesToLeaveTheGridEdges) {
    FolderGridView grid;
    grid.resize(500, 600);
    grid.populate(25);
    grid.show();
    grid.select(0);

    grid.selectAbove(); // first row: already at the top
    EXPECT_EQ(grid.currentRow(), 0);

    grid.select(24);    // the last item
    grid.selectBelow(); // last row: stays
    EXPECT_EQ(grid.currentRow(), 24);
    grid.selectNext(); // past the end: stays
    EXPECT_EQ(grid.currentRow(), 24);
    grid.selectPrev();
    EXPECT_EQ(grid.currentRow(), 23);
    grid.selectPrev();
    EXPECT_EQ(grid.currentRow(), 22);
    grid.select(0);
    grid.selectPrev(); // before the start: stays
    EXPECT_EQ(grid.currentRow(), 0);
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

    auto moveEmpty =
        coretest::dragMoveEventAt(emptySpot(grid), Qt::CopyAction, nullptr, Qt::LeftButton, Qt::NoModifier);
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
    QDropEvent drop(QPointF(emptySpot(grid)), Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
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
    QList<int> selection = grid.selectedRows();
    std::sort(selection.begin(), selection.end());
    EXPECT_EQ(selection, (QList<int>{0, 2})) << "the selection did not follow its rows";
}

namespace {
// Runs every timer event inside a bracket the test can see: `before` runs just
// before the event is delivered, and `depth` is nonzero while it is. An
// animation frame is a timer event, so work that runs while depth > 0 ran
// nested inside one.
class TimerBracket : public QObject {
  public:
    std::function<void()> before;
    int depth = 0;

  protected:
    bool eventFilter(QObject *receiver, QEvent *event) override {
        if(event->type() != QEvent::Timer || depth > 0)
            return false;
        ++depth;
        if(before)
            before();
        receiver->event(event);
        --depth;
        return true;
    }
};
} // namespace

// A smooth-scroll frame moves the scroll bar and returns; queued work runs
// after it, on the loop's own turn. The QTimeLine this replaced once ran the
// whole event loop from inside each frame, so a wheel event or a listing diff
// ran nested inside a half-finished frame.
//
// The probe posts one queued call just before each timer event (an animation
// frame is one) and counts the calls that run before that event returns. A
// call posted between frames would be delivered between frames however the
// frame behaves, so the post has to land inside the frame's own bracket.
TEST_F(TestGrid, aSmoothScrollFrameRunsNoQueuedWorkInsideItself) {
    settings->setEnableSmoothScroll(true);
    settings->setTrackpadDetection(true);
    settings->setMouseScrollingSpeed(1.0f);
    coretest::TestableFolderGridView grid;
    grid.resize(500, 600);
    grid.populate(2000);
    grid.show();

    // ten whole notches in one event: a wheel, animated
    const QPointF pos = grid.viewport()->rect().center();
    QWheelEvent wheel(pos, grid.viewport()->mapToGlobal(pos), QPoint(), QPoint(0, -1200), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(grid.viewport(), &wheel);
    QPropertyAnimation *animation = nullptr;
    const QList<QPropertyAnimation *> animations = grid.findChildren<QPropertyAnimation *>();
    for(QPropertyAnimation *candidate : animations)
        if(candidate->state() == QAbstractAnimation::Running)
            animation = candidate;
    ASSERT_NE(animation, nullptr) << "the wheel notches started no animation";

    TimerBracket bracket;
    int posted = 0, ran = 0, ranInsideAFrame = 0;
    const int start = grid.verticalScrollBar()->value();
    bracket.before = [&] {
        if(animation->state() != QAbstractAnimation::Running)
            return;
        ++posted;
        QMetaObject::invokeMethod(
            &grid,
            [&] {
                ++ran;
                if(bracket.depth > 0)
                    ++ranInsideAFrame;
            },
            Qt::QueuedConnection);
    };
    qApp->installEventFilter(&bracket);
    const bool stopped = QTest::qWaitFor(
        [&] {
            return animation->state() == QAbstractAnimation::Stopped;
        },
        5000);
    qApp->removeEventFilter(&bracket);
    QCoreApplication::processEvents(); // drain the last post
    ASSERT_TRUE(stopped);
    ASSERT_NE(grid.verticalScrollBar()->value(), start) << "the animation never moved the scroll bar";
    ASSERT_GT(posted, 1) << "too few frames ran; this pin would pass vacuously";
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
    EXPECT_EQ(grid.selectedRows(), (QList<int>{farRow}));
}

// A thumbnail delivered for a row far outside the viewport is kept: once the
// row is scrolled to, it is drawn from the model and not asked for again.
TEST_F(TestGrid, aFarRowsDeliveryIsKeptAndNotAskedForAgain) {
    coretest::TestableFolderGridView grid;
    grid.resize(500, 600);
    grid.populate(15413);
    grid.show();
    const int farRow = 15000;
    grid.setThumbnail(farRow, thumbnailFor(grid, QStringLiteral("far.png")));
    QSignalSpy spy(&grid, &FolderGridView::thumbnailsRequested);
    ASSERT_TRUE(spy.isValid());
    grid.focusOn(farRow);
    QTest::qWait(250); // past the delayed load
    const QSet<int> requested = requestedRows(spy);
    ASSERT_FALSE(requested.isEmpty()) << "nothing near the far row was asked for; the pin below would pass vacuously";
    EXPECT_FALSE(requested.contains(farRow)) << "the delivered far row was asked for again";
}
