// Shared widget fixtures. Keep suite-specific helpers in the suite.
#pragma once

#include <QtTest/QTest>
#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QDragMoveEvent>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QMap>
#include <QString>
#include <QEventLoop>
#include <QQueue>
#include <QTemporaryDir>
#include <QWidget>

#include "stack_test_helpers.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "settings.h"
#include "gui/iuserinteractions.h"
#include "gui/ioverlayhost.h"
#include "gui/icoreview.h"
#include "gui/icropsurface.h"
#include "gui/folderview/foldergridview.h"
#include "gui/panels/mainpanel/thumbnailstrip.h"
#include <QPainter>

namespace coretest {

// Replacement answers are consumed in order. An empty queue declines the operation.
class FakeInteractions : public IUserInteractions {
  public:
    QQueue<DialogResult> replaceAnswers;
    QList<QPair<QString, QString>> replaceArgs;
    int replaceCalls = 0;
    int confirmCalls = 0;
    bool confirmAnswer = true;

    bool showConfirmation(const QString &, const QString &) override {
        ++confirmCalls;
        return confirmAnswer;
    }
    void requestFileReplacement(const QString &src, const QString &dst, FileReplaceMode, bool,
                                std::function<void(DialogResult)> reply) override {
        ++replaceCalls;
        replaceArgs.append({src, dst});
        reply(replaceAnswers.isEmpty() ? DialogResult{} : replaceAnswers.dequeue());
    }
};

// Send through the window handle to exercise QShortcutMap. Widget events bypass it.
inline bool deliverWindowKey(QWidget *target, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QWindow *win = target->window()->windowHandle();
    if(!win)
        return false;
    QTest::keyClick(win, key, modifiers);
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    return true;
}

// ---- grid/test helpers shared by the widget-facing suites ----

// a scoped TestableFolderGridView for suites that drive the grid directly
class TestableFolderGridView : public FolderGridView {
  public:
    using FolderGridView::dragEnterEvent;
    using FolderGridView::dragLeaveEvent;
    using FolderGridView::dragMoveEvent;
    using FolderGridView::dropEvent;
    using FolderGridView::keyPressEvent;

    // Row bounds in viewport coordinates.
    QRect rowRect(int row) const {
        return visualRect(model()->index(row, 0));
    }
};

// a 16x8 with two colored halves: a solid square could never show a rotation
inline QString writeRectImage(const QString &path) {
    QImage img(16, 8, QImage::Format_RGB32);
    img.fill(Qt::red);
    QPainter p(&img);
    p.fillRect(8, 0, 8, 8, Qt::blue);
    p.end();
    if(!img.save(path, "png")) {
        qFatal("cannot encode %s", qPrintable(path));
    }
    return path;
}

// the viewport position over a given row, for synthesized drags and drops
inline QPoint dropPosOverThumbnail(const TestableFolderGridView &grid, int row) {
    return grid.rowRect(row).center();
}

// Capture the visible side effects of a headless Core.
class RecordingView : public ICoreView {
  public:
    int showImageCalls = 0;
    QSize lastImageSize;
    QImage::Format lastImageFormat = QImage::Format_Invalid;
    int showAnimationCalls = 0;
    int showVideoCalls = 0;
    int closeImageCalls = 0;
    int loopPlaybackRequests = 0;
    QList<bool> loopPlaybackValues;
    int scalingResults = 0;

    void showImage(std::shared_ptr<const QImage> image) override {
        showImageCalls++;
        lastImageSize = image ? image->size() : QSize();
        lastImageFormat = image ? image->format() : QImage::Format_Invalid;
    }
    void showAnimation(const std::shared_ptr<AnimationSession> &movie) override {
        Q_UNUSED(movie)
        showAnimationCalls++;
    }
    void showVideo(const QString &file) override {
        Q_UNUSED(file)
        showVideoCalls++;
    }
    void closeImage() override {
        closeImageCalls++;
    }
    void repaintView() override {
    }
    void setUpdatesEnabled(bool enabled) override {
        Q_UNUSED(enabled)
    }
    void showWindowDefault() override {
    }
    void toggleFullscreenInfoBar() override {
    }
    void setLoopPlayback(bool loop) override {
        loopPlaybackRequests++;
        loopPlaybackValues << loop;
    }
    void onSortingChanged(SortingMode mode) override {
        Q_UNUSED(mode)
    }
    void onScalingFinished(std::unique_ptr<const QImage> scaled) override {
        Q_UNUSED(scaled)
        scalingResults++;
    }
};

// The widget census: every live QWidget class and its count. `allWidgets` is
// Qt's own registry, so this sees children a destructor forgot.
inline QMap<QString, int> widgetClasses() {
    QMap<QString, int> counts;
    const QList<QWidget *> widgets = QApplication::allWidgets();
    for(QWidget *w : widgets)
        counts[QString::fromUtf8(w->metaObject()->className())]++;
    return counts;
}

// A scripted IOverlayHost: counts the calls and keeps the last arguments, so a
// test can watch where Core's messages land without owning the widget tree.
// The overlay->Core signal legs stay live -- a test emits them on the fake to
// drive Core exactly the way the real overlays do (saveRequested is the save
// prompt's save button, renameRequested is the rename overlay's confirm).
class FakeOverlayHost : public IOverlayHost {
  public:
    void setPendingSurfaces(bool pending) {
        if(m_pendingSurfaces == pending)
            return;
        m_pendingSurfaces = pending;
        emit pendingSurfaceChanged();
    }
    int messageCalls = 0;
    QString lastMessage;
    int successCalls = 0;
    QString lastSuccess;
    int errorCalls = 0;
    QString lastError;
    int saveOverlayShows = 0;
    int saveOverlayHides = 0;
    bool saving = false;
    int savingCalls = 0;
    int copyMenuTriggers = 0;
    int moveMenuTriggers = 0;
    int renameRequests = 0;
    QString lastRenameCurrent;

    void showMessage(const QString &text, int duration = 1500) override {
        Q_UNUSED(duration)
        messageCalls++;
        lastMessage = text;
    }
    void showMessageSuccess(const QString &text) override {
        successCalls++;
        lastSuccess = text;
    }
    void showWarning(const QString &text) override {
        lastMessage = text;
    }
    void showError(const QString &text) override {
        errorCalls++;
        lastError = text;
    }
    void showMessageDirectory(const QString &dirName) override {
        lastMessage = dirName;
    }
    void setExifInfo(const QMap<QString, QString> &exifInfo) override {
        Q_UNUSED(exifInfo)
    }
    void toggleRenameOverlay(const QString &currentName) override {
        renameRequests++;
        lastRenameCurrent = currentName;
    }
    void showSaveOverlay() override {
        saveOverlayShows++;
    }
    void hideSaveOverlay() override {
        saveOverlayHides++;
    }
    void setSaving(bool savingArg) override {
        saving = savingArg;
        savingCalls++;
    }
    void triggerCopyOverlay() override {
        copyMenuTriggers++;
    }
    void triggerMoveOverlay() override {
        moveMenuTriggers++;
    }
    void toggleImageInfoOverlay() override {
    }
    bool hasPendingSurface() const override {
        return m_pendingSurfaces;
    }

  private:
    bool m_pendingSurfaces = false;
};

} // namespace coretest
