#include "imageviewerv2.h"
#include "components/animationsession.h"
#include "utils/diagnostics.h"
#include <limits>
#include <QPointer>

namespace {
// Declare the lease first so that pixels are destroyed before their credit.
struct DisplayPixels {
    std::shared_ptr<void> lease;
    QPixmap pixmap;
};

qsizetype displayPixelBytes(int width, int height, int sourceDepth) {
    const qint64 depth = qMax(32, qMax(sourceDepth, QPixmap::defaultDepth()));
    const qint64 stride = ((static_cast<qint64>(width) * depth + 31) / 32) * 4;
    if(width <= 0 || height <= 0 || stride > std::numeric_limits<qsizetype>::max() / height)
        return -1;
    return static_cast<qsizetype>(stride * height);
}
} // namespace
#include "gui/customwidgets/wheelsource.h"

ImageViewerV2::ImageViewerV2(QWidget *parent)
    : QGraphicsView(parent), m_pixmap(nullptr), m_pixmapScaled(nullptr), m_animation(nullptr),
      m_transparencyGrid(false), m_expandImage(false), m_smoothAnimatedImages(true), m_smoothUpscaling(true),
      m_forceFastScale(false), m_loopPlayback(true), m_isFullscreen(false), m_scrollBarWorkaround(true),
      m_useFixedZoomLevels(false), m_trackpadDetection(true), m_mouseInteraction(MouseInteractionState::MOUSE_NONE),
      m_minScale(0.01f), m_maxScale(500.0f), m_fitWindowScale(0.125f), m_viewLock(LOCK_NONE),
      m_imageFitMode(FIT_WINDOW), m_scalingFilter(QI_FILTER_BILINEAR), m_imageFitModeDefault(FIT_WINDOW),
      m_scene(nullptr), m_checkboard(":res/icons/common/other/checkerboard.png") {
    setViewportUpdateMode(QGraphicsView::MinimalViewportUpdate);
    this->viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAcceptDrops(false);

    m_dpr = this->devicePixelRatioF();
    m_hs = horizontalScrollBar();
    m_vs = verticalScrollBar();

    m_scrollTimeLineY = new QTimeLine(1000, this);
    m_scrollTimeLineY->setEasingCurve(QEasingCurve::OutSine);
    m_scrollTimeLineY->setDuration(m_animationSpeed);
    m_scrollTimeLineY->setUpdateInterval(m_scrollUpdateRate);
    m_scrollTimeLineX = new QTimeLine(1000, this);
    m_scrollTimeLineX->setEasingCurve(QEasingCurve::OutSine);
    m_scrollTimeLineX->setDuration(m_animationSpeed);
    m_scrollTimeLineX->setUpdateInterval(m_scrollUpdateRate);
    connect(m_scrollTimeLineX, &QTimeLine::finished, this, &ImageViewerV2::onScrollTimelineFinished);
    connect(m_scrollTimeLineY, &QTimeLine::finished, this, &ImageViewerV2::onScrollTimelineFinished);

    m_animationTimer = new QTimer(this);
    m_animationTimer->setSingleShot(true);
    m_animationTimer->setTimerType(Qt::PreciseTimer);

    m_scaleTimer = new QTimer(this);
    m_scaleTimer->setSingleShot(true);
    m_scaleTimer->setInterval(80);

    m_zoomThreshold = static_cast<int>(m_dpr * 4.);

    m_pixmapItem.setTransformationMode(Qt::SmoothTransformation);
    m_pixmapItem.setScale(1.0f);
    m_pixmapItem.setOffset(10000, 10000);
    m_pixmapItem.setTransformOriginPoint(10000, 10000);
    m_pixmapItemScaled.setScale(1.0f);
    m_pixmapItemScaled.setOffset(10000, 10000);
    m_pixmapItemScaled.setTransformOriginPoint(10000, 10000);

    this->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    this->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_scene = new QGraphicsScene(this);
    m_scene->setSceneRect(0, 0, 200000, 200000);
    m_scene->setBackgroundBrush(QColor(60, 60, 103));
    m_scene->addItem(&m_pixmapItem);
    m_scene->addItem(&m_pixmapItemScaled);
    m_pixmapItemScaled.hide();

    this->setFrameShape(QFrame::NoFrame);
    this->setScene(m_scene);

    connect(m_scrollTimeLineX, &QTimeLine::frameChanged, this, &ImageViewerV2::scrollToX);
    connect(m_scrollTimeLineY, &QTimeLine::frameChanged, this, &ImageViewerV2::scrollToY);

    connect(m_animationTimer, &QTimer::timeout, this, &ImageViewerV2::onAnimationTimer, Qt::UniqueConnection);

    QObject::connect(m_scaleTimer, &QTimer::timeout, this, [this]() {
        this->requestScaling();
    });

    readSettings();
    connect(settings, &Settings::settingsChanged, this, &ImageViewerV2::readSettings);
}

ImageViewerV2::~ImageViewerV2() {
    if(m_animation)
        m_animation->stop();
}

// devicePixelRatioF() does not provide correct value on wayland until the first paint event occurs
// catch change event & do the needful
bool ImageViewerV2::eventFilter(QObject *o, QEvent *ev) {
    QPointer<ImageViewerV2> guard(this);
    if(ev->type() == QEvent::DevicePixelRatioChange) {
        onDPRChanged();
    }
    return !guard || QObject::eventFilter(o, ev);
}

void ImageViewerV2::onDPRChanged() {
    const qreal dpr = devicePixelRatioF();
    if(m_dpr == dpr)
        return;
    std::shared_ptr<void> lease;
    if(m_animation && m_pixmap) {
        const qsizetype bytes = displayPixelBytes(m_pixmap->width(), m_pixmap->height(), m_pixmap->depth());
        lease = bytes >= 0 ? m_animation->reserveDisplay(bytes) : nullptr;
        if(!lease) {
            failAnimation();
            return;
        }
    }
    m_dpr = dpr;
    m_zoomThreshold = static_cast<int>(m_dpr * 4.);
    if(m_pixmap) {
        // Changing DPR may detach the scene's implicit copy. Charge the new
        // backing before that happens and keep the old handle's credit alive.
        auto pixmap = std::make_unique<QPixmap>(*m_pixmap);
        updatePixmap(std::move(pixmap), std::move(lease));
        updateMinScale();
        if(!applyFitMode())
            return;
        QPointer<ImageViewerV2> guard(this);
        const quint64 contentRevision = m_contentRevision;
        requestScaling();
        if(guard && m_contentRevision == contentRevision)
            update();
    }
}

void ImageViewerV2::readSettings() {
    const bool wasSmooth = m_smoothUpscaling;
    m_transparencyGrid = settings->transparencyGrid();
    m_smoothAnimatedImages = settings->smoothAnimatedImages();
    m_smoothUpscaling = settings->smoothUpscaling();
    if(wasSmooth != m_smoothUpscaling && currentScale() > 1.0f) {
        m_pixmapItem.setTransformationMode(selectTransformationMode());
        swapToOriginalPixmap();
    }
    m_expandImage = settings->expandImage();
    m_expandLimit = static_cast<float>(settings->expandLimit());
    if(m_expandLimit < 1.0f)
        m_expandLimit = m_maxScale;
    m_imageFitModeDefault = settings->imageFitMode();
    m_zoomStep = settings->zoomStep();
    m_focusIn1to1 = settings->focusPointIn1to1Mode();
    m_trackpadDetection = settings->trackpadDetection();
    m_useFixedZoomLevels = settings->useFixedZoomLevels();
    if(m_useFixedZoomLevels) {
        // zoomlevels are stored as a string, parse into list
        m_zoomLevels.clear();
        const auto levelsStr = settings->zoomLevels().split(',');
        for(const auto &i : levelsStr)
            m_zoomLevels.append(i.toFloat());
        std::sort(m_zoomLevels.begin(), m_zoomLevels.end());
    }
    // set bg color
    onFullscreenModeChanged(m_isFullscreen);
    updateMinScale();
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    setScalingFilter(settings->scalingFilter());
    if(guard && m_contentRevision == contentRevision)
        setFitMode(m_imageFitModeDefault);
}

void ImageViewerV2::onFullscreenModeChanged(bool mode) {
    QColor bgColor;
    m_isFullscreen = mode;
    if(mode) {
        bgColor = settings->colorScheme().background_fullscreen;
        bgColor.setAlphaF(1.0);
    } else {
        bgColor = settings->colorScheme().background;
        bgColor.setAlphaF(settings->backgroundOpacity());
    }
    m_scene->setBackgroundBrush(bgColor);
}

void ImageViewerV2::startAnimation() {
    if(!m_animation || m_animationPlaying)
        return;
    const qint64 now = m_animationClock.elapsed();
    if(m_animationPausedAtMs >= 0) {
        // EOF may identify the current frame as terminal only after resuming.
        // Its full-duration clamp must count active display time, not pauses.
        m_animationFrameShownMs += now - m_animationPausedAtMs;
        m_animationPausedAtMs = -1;
    }
    const auto animation = m_animation;
    const quint64 revision = m_animationRevision;
    QPointer<ImageViewerV2> guard(this);
    m_animationDeadlineMs = now + m_animationRemainingMs;
    m_animationPlaying = true;
    emit animationPaused(false);
    if(!guard || m_animation != animation || m_animationRevision != revision || !m_animationPlaying)
        return;
    if(m_animationFinished || !m_animation->error().isEmpty()) {
        const int frame = m_animationFinished ? 0 : m_animationFrameIndex;
        if(!seekAnimation(frame, false))
            stopAnimation();
        return;
    }
    if(!m_animationSeeking && !m_animationTerminal)
        m_animation->requestNext();
    scheduleAnimation();
}

void ImageViewerV2::stopAnimation() {
    if(!m_animation)
        return;
    m_animationTimer->stop();
    if(m_animationPlaying) {
        m_animationPausedAtMs = m_animationClock.elapsed();
        m_animationRemainingMs = qMax<qint64>(0, m_animationDeadlineMs - m_animationPausedAtMs);
        m_animationPlaying = false;
        emit animationPaused(true);
    }
}

void ImageViewerV2::pauseResume() {
    if(m_animationPlaying)
        stopAnimation();
    else
        startAnimation();
}

void ImageViewerV2::enableDrags() {
    m_dragsEnabled = true;
}

void ImageViewerV2::disableDrags() {
    m_dragsEnabled = false;
}

void ImageViewerV2::scheduleAnimation() {
    if(!m_animation || !m_animationPlaying || m_animationSeeking)
        return;
    const qint64 remaining = qMax<qint64>(0, m_animationDeadlineMs - m_animationClock.elapsed());
    m_animationTimer->start(static_cast<int>(qMin<qint64>(remaining, std::numeric_limits<int>::max())));
}

void ImageViewerV2::updateAnimationFrameCount() {
    const int count = m_animation->frameCount();
    if(count != m_animationFrameCount) {
        m_animationFrameCount = count;
        emit durationChanged(count);
    }
}

void ImageViewerV2::displayAnimationFrame(const AnimationFrame &frame, bool seekResult) {
    const auto animation = m_animation;
    const quint64 revision = m_animationRevision;
    QPointer<ImageViewerV2> guard(this);
    if(!updateAnimationPixmap(*frame.image)) {
        failAnimation();
        return;
    }
    m_animationFrameIndex = frame.index;
    m_animationRequestedFrame = frame.index;
    m_animationFrameDelayMs = qMax(1, frame.delayMs);
    m_animationFrameShownMs = m_animationClock.elapsed();
    if(!m_animationPlaying)
        m_animationPausedAtMs = m_animationFrameShownMs;
    m_animationTerminal = frame.terminal;
    m_animationFinished = false;
    if(seekResult && !m_animationSeekKeepsDeadline)
        m_animationDeadlineMs = m_animationFrameShownMs + m_animationFrameDelayMs;
    else
        m_animationDeadlineMs += m_animationFrameDelayMs;
    // Catch up late frames, but always give the terminal frame its full duration.
    if(m_animationTerminal)
        m_animationDeadlineMs = qMax(m_animationDeadlineMs, m_animationFrameShownMs + m_animationFrameDelayMs);
    m_animationRemainingMs = m_animationFrameDelayMs;
    updateAnimationFrameCount();
    if(!guard || m_animation != animation || m_animationRevision != revision)
        return;
    emit frameChanged(frame.index);
    if(!guard || m_animation != animation || m_animationRevision != revision)
        return;
    if(!m_animationTerminal)
        m_animation->requestNext();
}

void ImageViewerV2::failAnimation() {
    // A failure ends active playback so the slideshow can advance. A manual
    // seek while paused only cancels the pending decode; it is not completion.
    if(m_animationPlaying)
        finishAnimation();
    else
        stopAnimation();
}

void ImageViewerV2::finishAnimation() {
    if(m_animationFinished)
        return;
    const auto animation = m_animation;
    const quint64 revision = m_animationRevision;
    QPointer<ImageViewerV2> guard(this);
    m_animationFinished = true;
    stopAnimation();
    if(guard && m_animation == animation && m_animationRevision == revision && m_animationFinished)
        emit playbackFinished();
}

void ImageViewerV2::onAnimationFramesAvailable() {
    if(!m_animation)
        return;
    const auto animation = m_animation;
    const quint64 revision = m_animationRevision;
    QPointer<ImageViewerV2> guard(this);
    updateAnimationFrameCount();
    if(!guard || m_animation != animation || m_animationRevision != revision)
        return;
    if(m_animationSeeking) {
        // Destroy the frame's local pixels before admitting another decode.
        std::shared_ptr<void> deliveryGuard;
        auto frame = m_animation->takeFrame(&deliveryGuard);
        if(frame && frame->generation == m_animationGeneration && frame->revision == m_animationRevision) {
            m_animationSeeking = false;
            if(frame->image && !frame->image->isNull())
                displayAnimationFrame(*frame, true);
            else
                failAnimation();
        } else if(!m_animation->error().isEmpty()) {
            m_animationSeeking = false;
            failAnimation();
        }
    } else if(!m_animation->error().isEmpty()) {
        failAnimation();
    }
    // A prefetch notification never advances a frame before its deadline.
    if(guard && m_animation == animation && m_animationRevision == revision)
        scheduleAnimation();
}

void ImageViewerV2::onAnimationTimer() {
    if(!m_animation || !m_animationPlaying || m_animationSeeking)
        return;
    const auto animation = m_animation;
    const quint64 revision = m_animationRevision;
    QPointer<ImageViewerV2> guard(this);
    constexpr int maxFramesPerCallback = 4;
    for(int advanced = 0; advanced < maxFramesPerCallback; ++advanced) {
        if(m_animationClock.elapsed() < m_animationDeadlineMs) {
            scheduleAnimation();
            return;
        }
        if(m_animationTerminal) {
            if(m_loopPlayback && m_animationFrameCount != 1) {
                if(!seekAnimation(0, true))
                    stopAnimation();
            } else {
                finishAnimation();
            }
            return;
        }
        // Destroy the frame's local pixels before admitting another decode.
        std::shared_ptr<void> deliveryGuard;
        auto frame = m_animation->takeFrame(&deliveryGuard);
        if(!frame) {
            updateAnimationFrameCount();
            if(!guard || m_animation != animation || m_animationRevision != revision)
                return;
            if(!m_animation->error().isEmpty()) {
                failAnimation();
            } else if(m_animation->atEnd()) {
                m_animationTerminal = true;
                m_animationDeadlineMs = qMax(m_animationDeadlineMs, m_animationFrameShownMs + m_animationFrameDelayMs);
                scheduleAnimation();
            } else {
                // Keep the overdue deadline while the worker catches up.
                m_animation->requestNext();
            }
            return;
        }
        if(frame->generation != m_animationGeneration || frame->revision != m_animationRevision)
            continue;
        if(!frame->image || frame->image->isNull()) {
            failAnimation();
            return;
        }
        displayAnimationFrame(*frame, false);
        if(!guard || m_animation != animation || m_animationRevision != revision || !m_animationPlaying)
            return;
    }
    scheduleAnimation();
}

bool ImageViewerV2::seekAnimation(int frame, bool keepDeadline) {
    if(!m_animation || frame < 0 || (m_animationFrameCount > 0 && frame >= m_animationFrameCount))
        return false;
    if(!m_animation->seek(frame))
        return false;
    m_animationTimer->stop();
    m_animationSeeking = true;
    m_animationSeekKeepsDeadline = keepDeadline;
    m_animationRequestedFrame = frame;
    m_animationGeneration = m_animation->generation();
    m_animationRevision = m_animation->revision();
    return true;
}

void ImageViewerV2::nextFrame() {
    if(!m_animation)
        return;
    const int current = m_animationSeeking ? m_animationRequestedFrame : m_animationFrameIndex;
    const int next = m_animationFrameCount > 0 && current == m_animationFrameCount - 1 ? 0 : current + 1;
    showAnimationFrame(next);
}

void ImageViewerV2::prevFrame() {
    if(!m_animation)
        return;
    const int current = m_animationSeeking ? m_animationRequestedFrame : m_animationFrameIndex;
    if(current > 0)
        showAnimationFrame(current - 1);
    else if(m_animationFrameCount > 0)
        showAnimationFrame(m_animationFrameCount - 1);
}

bool ImageViewerV2::showAnimationFrame(int frame) {
    return seekAnimation(frame, false);
}

void ImageViewerV2::updatePixmap(std::unique_ptr<QPixmap> newPixmap, std::shared_ptr<void> displayLease) {
    newPixmap->setDevicePixelRatio(m_dpr);
    auto pixels = std::make_shared<DisplayPixels>();
    pixels->lease = std::move(displayLease);
    pixels->pixmap = std::move(*newPixmap);
    // The old owner remains live until the scene releases its implicit copy.
    m_pixmapItem.setPixmap(pixels->pixmap);
    m_pixmap = std::shared_ptr<QPixmap>(pixels, &pixels->pixmap);
    m_pixmapItem.show();
    m_pixmapItem.update();
}

bool ImageViewerV2::updateAnimationPixmap(const QImage &image) {
    const qsizetype bytes = displayPixelBytes(image.width(), image.height(), image.depth());
    if(bytes < 0)
        return false;
    auto lease = m_animation->reserveDisplay(qMax(bytes, image.sizeInBytes()));
    if(!lease)
        return false;
    auto pixmap = std::make_unique<QPixmap>(QPixmap::fromImage(image));
    if(pixmap->isNull())
        return false;
    // Raster pixmaps may share the decoded image. Keep the displayed pixels
    // independent so their display credit accounts for all GUI-held output.
    pixmap->detach();
    updatePixmap(std::move(pixmap), std::move(lease));
    return true;
}

void ImageViewerV2::showAnimation(std::shared_ptr<AnimationSession> animation) {
    if(animation && animation->source() && animation->source()->firstFrame &&
       !animation->source()->firstFrame->isNull()) {
        QPointer<ImageViewerV2> resetGuard(this);
        const quint64 contentRevision = m_contentRevision + 1;
        reset();
        if(!resetGuard || m_contentRevision != contentRevision)
            return;
        m_animation = std::move(animation);
        m_animationClock.start();
        m_animationGeneration = m_animation->generation();
        m_animationRevision = m_animation->revision();
        m_animationFrameIndex = 0;
        m_animationRequestedFrame = 0;
        m_animationFrameCount = m_animation->frameCount();
        m_animationFrameDelayMs = qMax(1, m_animation->source()->firstDelayMs);
        m_animationRemainingMs = m_animationFrameDelayMs;
        m_animationFrameShownMs = 0;
        m_animationPausedAtMs = 0;
        m_animationTerminal = m_animationFrameCount == 1;
        m_animationFinished = false;
        connect(m_animation.get(), &AnimationSession::framesAvailable, this, &ImageViewerV2::onAnimationFramesAvailable,
                Qt::QueuedConnection);
        Qt::TransformationMode mode = m_smoothAnimatedImages ? Qt::SmoothTransformation : Qt::FastTransformation;
        m_pixmapItem.setTransformationMode(mode);
        const auto session = m_animation;
        const quint64 revision = m_animationRevision;
        QPointer<ImageViewerV2> guard(this);
        if(!updateAnimationPixmap(*session->source()->firstFrame)) {
            m_animationPlaying = true;
            failAnimation();
            return;
        }
        emit durationChanged(m_animationFrameCount);
        if(!guard || m_animation != session || m_animationRevision != revision)
            return;
        emit frameChanged(0);
        if(!guard || m_animation != session || m_animationRevision != revision)
            return;

        updateMinScale();
        if(m_imageFitMode.value() == FIT_FREE)
            m_imageFitMode = m_imageFitModeDefault;
        if(!guard || m_contentRevision != contentRevision)
            return;

        if(m_viewLock == LOCK_NONE) {
            if(!applyFitMode())
                return;
            // fit original declares "I am inspecting": the viewport follows
            // the user across switches instead of re-centering
            if(m_imageFitMode.value() == FIT_ORIGINAL)
                applySavedViewportPos();
        } else {
            m_imageFitMode = FIT_FREE;
            if(!guard || m_contentRevision != contentRevision || !fitFree(m_lockedScale))
                return;
            if(m_viewLock == LOCK_ALL)
                applySavedViewportPos();
        }
        if(m_animation != session || m_animationRevision != revision)
            return;
        startAnimation();
    }
}

// display & initialize
void ImageViewerV2::showImage(std::unique_ptr<QPixmap> _pixmap) {
    QPointer<ImageViewerV2> resetGuard(this);
    const quint64 contentRevision = m_contentRevision + 1;
    reset();
    if(!resetGuard || m_contentRevision != contentRevision)
        return;
    if(_pixmap) {
        const auto install = Diagnostics::nowUs();
        m_pixmapItemScaled.hide();
        m_pixmap = std::move(_pixmap);
        m_pixmap->setDevicePixelRatio(m_dpr);
        m_pixmapItem.setPixmap(*m_pixmap);
        Diagnostics::record(Diagnostics::Metric::PixmapInstall, install);
        Qt::TransformationMode mode = Qt::SmoothTransformation;
        if(m_scalingFilter == QI_FILTER_NEAREST)
            mode = Qt::FastTransformation;
        m_pixmapItem.setTransformationMode(mode);
        m_pixmapItem.show();
        updateMinScale();

        if(m_imageFitMode.value() == FIT_FREE)
            m_imageFitMode = m_imageFitModeDefault;
        if(!resetGuard || m_contentRevision != contentRevision)
            return;

        if(m_viewLock == LOCK_NONE) {
            if(!applyFitMode())
                return;
            if(m_imageFitMode.value() == FIT_ORIGINAL)
                applySavedViewportPos();
        } else {
            m_imageFitMode = FIT_FREE;
            if(!resetGuard || m_contentRevision != contentRevision || !fitFree(m_lockedScale))
                return;
            if(m_viewLock == LOCK_ALL)
                applySavedViewportPos();
        }
        requestScaling();
        if(resetGuard && m_contentRevision == contentRevision)
            update();
    }
}

// reset state, remove image & stop animation
void ImageViewerV2::reset() {
    ++m_contentRevision;
    stopPosAnimation();
    m_animationTimer->stop();
    const bool wasPlaying = m_animationPlaying;
    m_animationPlaying = false;
    if(m_animation) {
        disconnect(m_animation.get(), nullptr, this, nullptr);
        m_animation->stop();
        m_animation.reset();
    }
    m_pixmapItemScaled.setPixmap(QPixmap());
    m_pixmapScaled.reset(nullptr);
    m_pixmapItem.setPixmap(QPixmap());
    m_pixmapItem.setScale(1.0f);
    m_pixmapItem.setOffset(10000, 10000);
    m_pixmap.reset();
    m_animationSeeking = false;
    m_animationFinished = false;
    m_animationTerminal = false;
    centerOn(10000, 10000);
    // when this view is not in focus this it won't update the background
    // so we force it here
    viewport()->update();
    // Emit only after teardown: slots may synchronously install new content.
    if(wasPlaying)
        emit animationPaused(true);
}

void ImageViewerV2::closeImage() {
    reset();
}

void ImageViewerV2::setScaledPixmap(std::unique_ptr<QPixmap> newFrame) {
    if(m_animation || !newFrame || newFrame->size() != scaledSizeR() * m_dpr)
        return;
    if(currentScale() > 1.0f && (!m_smoothUpscaling || !usesHighQualityResampling(m_scalingFilter)))
        return;
    m_pixmapScaled = std::move(newFrame);
    m_pixmapScaled->setDevicePixelRatio(m_dpr);
    m_pixmapItemScaled.setPixmap(*m_pixmapScaled);
    m_pixmapItem.hide();
    m_pixmapItemScaled.show();
}

bool ImageViewerV2::isDisplaying() const {
    return (m_pixmap != nullptr);
}

std::shared_ptr<const QPixmap> ImageViewerV2::currentPixmap() const {
    return m_pixmap;
}

void ImageViewerV2::scrollUp() {
    scroll(0, -m_defaultScrollDistance, true);
}

void ImageViewerV2::scrollDown() {
    scroll(0, m_defaultScrollDistance, true);
}

void ImageViewerV2::scrollLeft() {
    scroll(-m_defaultScrollDistance, 0, true);
}

void ImageViewerV2::scrollRight() {
    scroll(m_defaultScrollDistance, 0, true);
}

// temporary override till application restart
void ImageViewerV2::toggleTransparencyGrid() {
    m_transparencyGrid = !m_transparencyGrid;
    m_scene->update();
}

void ImageViewerV2::setScalingFilter(ScalingFilter filter) {
    if(m_scalingFilter == filter)
        return;
    m_scalingFilter = filter;
    m_pixmapItem.setTransformationMode(selectTransformationMode());
    if(m_scalingFilter == QI_FILTER_NEAREST || currentScale() > 1.0f)
        swapToOriginalPixmap();
    requestScaling();
}

void ImageViewerV2::setLoopPlayback(bool mode) {
    m_loopPlayback = mode;
}

void ImageViewerV2::setFilterNearest() {
    setScalingFilter(QI_FILTER_NEAREST);
}

void ImageViewerV2::setFilterBilinear() {
    setScalingFilter(QI_FILTER_BILINEAR);
}

// returns a mode based on current zoom level and a bunch of toggles
Qt::TransformationMode ImageViewerV2::selectTransformationMode() {
    Qt::TransformationMode mode = Qt::SmoothTransformation;
    if(m_forceFastScale) {
        mode = Qt::FastTransformation;
    } else if(m_animation) {
        if(!m_smoothAnimatedImages || (m_pixmapItem.scale() > 1.0f && !m_smoothUpscaling))
            mode = Qt::FastTransformation;
    } else {
        if((m_pixmapItem.scale() > 1.0f && !m_smoothUpscaling) || m_scalingFilter == QI_FILTER_NEAREST)
            mode = Qt::FastTransformation;
    }
    return mode;
}

void ImageViewerV2::setExpandImage(bool mode) {
    m_expandImage = mode;
    updateMinScale();
    if(applyFitMode())
        requestScaling();
}

void ImageViewerV2::show() {
    setMouseTracking(false);
    QPointer<ImageViewerV2> guard(this);
    QGraphicsView::show();
    if(guard)
        setMouseTracking(true);
}

void ImageViewerV2::hide() {
    setMouseTracking(false);
    QWidget::hide();
}

void ImageViewerV2::requestScaling() {
    // the emitter owns its timing: while hidden (cold open, folder view) the
    // request is suppressed at the source — the visible resize/show paths
    // re-request with fresh parameters when the surface is ready
    if(!isVisible())
        return;
    if(!m_pixmap || m_pixmapItem.scale() == 1.0f || (!m_smoothUpscaling && m_pixmapItem.scale() >= 1.0f) || m_animation)
        return;
    if(m_scaleTimer->isActive())
        m_scaleTimer->stop();
    // Avoid allocating an entire magnified frame when only a crop is visible.
    if(currentScale() < 1.0f || (usesHighQualityResampling(m_scalingFilter) && scaledImageFits()))
        emit scalingRequested(scaledSizeR() * m_dpr, m_scalingFilter);
}

bool ImageViewerV2::imageFits() const {
    if(!m_pixmap)
        return true;
    return (m_pixmap->width() <= (viewport()->width() * m_dpr) && m_pixmap->height() <= (viewport()->height() * m_dpr));
}

bool ImageViewerV2::scaledImageFits() const {
    if(!m_pixmap)
        return true;
    QSize sz = scaledSizeR();
    return (sz.width() <= viewport()->width() && sz.height() <= viewport()->height());
}

ScalingFilter ImageViewerV2::scalingFilter() const {
    return m_scalingFilter;
}

QWidget *ImageViewerV2::widget() {
    return this;
}

bool ImageViewerV2::hasAnimation() const {
    return (m_animation != nullptr);
}

//  Right button zooming / dragging logic
//  mouseMoveStartPos: stores the previous mouseMoveEvent() position,
//                     used to calculate delta.
//  mousePressPos: used to filter out accidental zoom events
//  mouseInteraction: tracks which action we are performing since the last mousePressEvent()
//
void ImageViewerV2::mousePressEvent(QMouseEvent *event) {
    if(!m_pixmap) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_mouseMoveStartPos = event->pos();
    m_mousePressPos = m_mouseMoveStartPos;
    if(event->button() & Qt::RightButton) {
        setZoomAnchor(event->pos());
    } else {
        QGraphicsView::mousePressEvent(event);
    }
}

void ImageViewerV2::mouseMoveEvent(QMouseEvent *event) {
    QWidget::mouseMoveEvent(event);
    if(!m_pixmap || m_mouseInteraction == MouseInteractionState::MOUSE_DRAG ||
       m_mouseInteraction == MouseInteractionState::MOUSE_WHEEL_ZOOM)
        return;

    if(event->buttons() & Qt::LeftButton) {
        // ---------------- DRAG / PAN -------------------
        // select which action to start
        if(m_mouseInteraction == MouseInteractionState::MOUSE_NONE) {
            if(scaledImageFits()) {
                if(m_dragsEnabled)
                    m_mouseInteraction = MouseInteractionState::MOUSE_DRAG_BEGIN;
            } else {
                m_mouseInteraction = MouseInteractionState::MOUSE_PAN;
                if(cursor().shape() != Qt::ClosedHandCursor)
                    setCursor(Qt::ClosedHandCursor);
            }
        }
        // emit a signal to start dnd; set flag to ignore further mouse move events
        if(m_mouseInteraction == MouseInteractionState::MOUSE_DRAG_BEGIN) {
            if((abs(m_mousePressPos.x() - event->pos().x()) > m_dragThreshold) ||
               abs(m_mousePressPos.y() - event->pos().y()) > m_dragThreshold) {
                m_mouseInteraction = MouseInteractionState::MOUSE_NONE;
                emit draggedOut();
            }
        }
        // panning
        if(m_mouseInteraction == MouseInteractionState::MOUSE_PAN) {
            mousePan(event);
        }
        return;
    } else if(event->buttons() & Qt::RightButton) {
        // ------------------- ZOOM ----------------------
        // filter out possible mouse jitter by ignoring low delta drags
        if(m_mouseInteraction == MouseInteractionState::MOUSE_ZOOM ||
           abs(m_mousePressPos.y() - event->pos().y()) > m_zoomThreshold / m_dpr) {
            if(cursor().shape() != Qt::SizeVerCursor) {
                setCursor(Qt::SizeVerCursor);
            }
            m_mouseInteraction = MouseInteractionState::MOUSE_ZOOM;
            // avoid visible lags by forcing fast scale for large viewport sizes
            // this value possibly needs tweaking
            if(viewport()->width() * viewport()->height() > m_largeViewportSize)
                m_forceFastScale = true;
            mouseMoveZoom(event);
        }
        return;
    } else {
        event->ignore();
    }
}

void ImageViewerV2::mouseReleaseEvent(QMouseEvent *event) {
    unsetCursor();
    if(m_forceFastScale) {
        m_forceFastScale = false;
        m_pixmapItem.setTransformationMode(selectTransformationMode());
    }
    if(!m_pixmap || m_mouseInteraction == MouseInteractionState::MOUSE_NONE) {
        QGraphicsView::mouseReleaseEvent(event);
        event->ignore();
    }
    m_mouseInteraction = MouseInteractionState::MOUSE_NONE;
}

// warning for future me:
// for some reason in qgraphicsview wheelEvent is followed by moveEvent (wtf?)
void ImageViewerV2::wheelEvent(QWheelEvent *event) {
    if(event->buttons() & Qt::RightButton) {
        event->accept();
        m_mouseInteraction = MOUSE_WHEEL_ZOOM;
        int angleDelta = event->angleDelta().ry();
        if(angleDelta > 0)
            zoomInCursor();
        else if(angleDelta < 0)
            zoomOutCursor();
    } else if(event->modifiers() == Qt::NoModifier) {
        QPoint pixelDelta = event->pixelDelta();
        QPoint angleDelta = event->angleDelta();
        const bool isWheel = !(m_trackpadDetection && isTouchpadScroll(*event));

        if(!isWheel) {
            event->accept();
            if(settings->imageScrolling() != ImageScrolling::SCROLL_NONE) {
                // scroll (high precision)
                stopPosAnimation();
                // one of these (pixel/angleDelta) may be multiplied by some scale value
                // we'll use whichever is larger
                int dx = abs(angleDelta.x()) > abs(pixelDelta.x()) ? angleDelta.x() : pixelDelta.x();
                int dy = abs(angleDelta.y()) > abs(pixelDelta.y()) ? angleDelta.y() : pixelDelta.y();
                m_hs->setValue(m_hs->value() - dx * m_trackpadScrollMultiplier);
                m_vs->setValue(m_vs->value() - dy * m_trackpadScrollMultiplier);
                centerIfNecessary();
                snapToEdges();
            }
        } else if(isWheel && settings->imageScrolling() == SCROLL_BY_TRACKPAD_AND_WHEEL) {
            // scroll by interval
            QRect imgRect = scaledRectR();
            // shift by 2px in case of img edge misalignment
            // todo: maybe even increase it to skip small distance scrolls?
            if((event->angleDelta().y() < 0 && imgRect.bottom() > height() + 2) ||
               (event->angleDelta().y() > 0 && imgRect.top() < -2)) {
                event->accept();
                scroll(0, -angleDelta.y() * m_wheelScrollMultiplier * settings->mouseScrollingSpeed(), true);
            } else {
                event->ignore(); // not scrollable; passthrough event
            }
        } else {
            event->ignore();
            QWidget::wheelEvent(event);
        }
        saveViewportPos();
    } else {
        event->ignore();
        QWidget::wheelEvent(event);
    }
}

void ImageViewerV2::showEvent(QShowEvent *event) {
    QGraphicsView::showEvent(event);
    // No wait for the size: show() has already activated the visible
    // parent's layout, so the viewer is at its final size here, and a size
    // the window manager hands over later (a window maximized on first show)
    // arrives as a resizeEvent - which the processEvents this used to run in
    // here never caught either (measured on offscreen, xcb and wayland). It
    // only ran every queued and input event nested inside the show.
    // the window-ready moment: whatever scaling was suppressed while hidden
    // is re-requested here with fresh parameters — this is "ready, then act"
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    if(m_pixmap)
        requestScaling();
    if(!guard || m_contentRevision != contentRevision)
        return;
    // reapply fitmode to fix viewport position; the saved viewport follows
    // so a show in the middle of an inspection does not re-center
    if(m_imageFitMode.value() == FIT_ORIGINAL && applyFitMode())
        applySavedViewportPos();
}

void ImageViewerV2::drawBackground(QPainter *painter, const QRectF &rect) {
    QGraphicsView::drawBackground(painter, rect);
    if(!isDisplaying() || !m_transparencyGrid || !m_pixmap->hasAlphaChannel())
        return;
    painter->drawTiledPixmap(m_pixmapItem.sceneBoundingRect(), m_checkboard);
}

// simple pan behavior (cursor stops at the screen edges)
inline void ImageViewerV2::mousePan(QMouseEvent *event) {
    if(scaledImageFits())
        return;
    m_mouseMoveStartPos -= event->pos();
    scroll(m_mouseMoveStartPos.x(), m_mouseMoveStartPos.y(), false);
    m_mouseMoveStartPos = event->pos();
    saveViewportPos();
}

//  zooming while the right button is pressed
//  note: on reaching min zoom level the fitMode is set to FIT_WINDOW;
//        mid-zoom it is set to FIT_FREE.
//        FIT_FREE mode does not persist when changing images.
inline void ImageViewerV2::mouseMoveZoom(QMouseEvent *event) {
    float stepMultiplier = 0.003f; // this one feels ok
    int currentPos = event->pos().y();
    int moveDistance = m_mouseMoveStartPos.y() - currentPos;
    float newScale = currentScale() * (1.0f + stepMultiplier * moveDistance * m_dpr);
    m_mouseMoveStartPos = event->pos();
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    m_imageFitMode = FIT_FREE;
    if(!guard || m_contentRevision != contentRevision || !zoomAnchored(newScale))
        return;
    centerIfNecessary();
    snapToEdges();
    if(m_pixmapItem.scale() == m_fitWindowScale)
        m_imageFitMode = FIT_WINDOW;
}

// scale at which current image fills the window
void ImageViewerV2::updateFitWindowScale() {
    float scaleFitX = static_cast<float>(viewport()->width()) * m_dpr / m_pixmap->width();
    float scaleFitY = static_cast<float>(viewport()->height()) * m_dpr / m_pixmap->height();
    if(scaleFitX < scaleFitY) {
        m_fitWindowScale = scaleFitX;
    } else {
        m_fitWindowScale = scaleFitY;
    }
    if(m_expandImage && m_fitWindowScale > m_expandLimit)
        m_fitWindowScale = m_expandLimit;
}

void ImageViewerV2::updateMinScale() {
    if(!m_pixmap)
        return;
    updateFitWindowScale();
    if(settings->unlockMinZoom()) {
        if(!m_pixmap->isNull())
            m_minScale = qMax(10. / m_pixmap->width(), 10. / m_pixmap->height());
        else
            m_minScale = 1.0f;
    } else {
        if(imageFits())
            m_minScale = 1.0f;
        else
            m_minScale = m_fitWindowScale;
    }
    if(m_viewLock != LOCK_NONE && m_lockedScale < m_minScale)
        m_minScale = m_lockedScale;
}

bool ImageViewerV2::fitWidth() {
    if(!m_pixmap)
        return true;
    float scaleX = static_cast<float>(viewport()->width()) * m_dpr / m_pixmap->width();
    if(!m_expandImage && scaleX > 1.0f)
        scaleX = 1.0f;
    if(scaleX > m_expandLimit)
        scaleX = m_expandLimit;
    if(currentScale() != scaleX) {
        swapToOriginalPixmap();
        if(!doZoom(scaleX))
            return false;
    }
    centerIfNecessary();
    // just center somewhere at the top then do snap
    if(scaledSizeR().height() > viewport()->height()) {
        QPointF centerTarget = mapToScene(viewport()->rect()).boundingRect().center();
        centerTarget.setY(0);
        centerOn(centerTarget);
    }
    snapToEdges();
    return true;
}

bool ImageViewerV2::fitWindow() {
    if(!m_pixmap)
        return true;
    if(imageFits() && !m_expandImage) {
        return fitNormal();
    } else {
        if(currentScale() != m_fitWindowScale) {
            swapToOriginalPixmap();
            if(!doZoom(m_fitWindowScale))
                return false;
        }
        // There's either a qt bug or I am misusing something.
        // First call to scrollbar->setValue() produces wrong results
        // - unless when called from eventloop
        if(m_scrollBarWorkaround) {
            m_scrollBarWorkaround = false;
            const quint64 contentRevision = m_contentRevision;
            QTimer::singleShot(0, this, [this, contentRevision] {
                if(m_contentRevision == contentRevision)
                    centerOnPixmap();
            });
        } else {
            centerOnPixmap();
        }
    }
    return true;
}

bool ImageViewerV2::fitNormal() {
    return fitFree(1.0f);
}

bool ImageViewerV2::fitFree(float scale) {
    if(!m_pixmap)
        return true;
    if(m_focusIn1to1 == FOCUS_TOP) {
        if(!doZoom(scale))
            return false;
        centerIfNecessary();
        if(scaledSizeR().height() > viewport()->height()) {
            QPointF centerTarget = m_pixmapItem.sceneBoundingRect().center();
            centerTarget.setY(0);
            centerOn(centerTarget);
        }
        snapToEdges();
    } else {
        if(m_focusIn1to1 == FOCUS_CENTER)
            setZoomAnchor(viewport()->rect().center());
        else
            setZoomAnchor(mapFromGlobal(cursor().pos()));
        if(!zoomAnchored(scale))
            return false;
        centerIfNecessary();
        snapToEdges();
    }
    return true;
}

bool ImageViewerV2::applyFitMode() {
    switch(m_imageFitMode.value()) {
    case FIT_ORIGINAL: return fitNormal();
    case FIT_WIDTH: return fitWidth();
    case FIT_WINDOW: return fitWindow();
    default: return true;
    }
}

// public, sends scale request
void ImageViewerV2::setFitMode(ImageFitMode newMode) {
    if(m_scaleTimer->isActive())
        m_scaleTimer->stop();
    stopPosAnimation();
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    m_imageFitMode = newMode;
    if(!guard || m_contentRevision != contentRevision || !applyFitMode())
        return;
    requestScaling();
}

// public, sends scale request
void ImageViewerV2::setFitOriginal() {
    setFitMode(FIT_ORIGINAL);
}

// public, sends scale request
void ImageViewerV2::setFitWidth() {
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    setFitMode(FIT_WIDTH);
    if(guard && m_contentRevision == contentRevision)
        requestScaling();
}

// public, sends scale request
void ImageViewerV2::setFitWindow() {
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    setFitMode(FIT_WINDOW);
    if(guard && m_contentRevision == contentRevision)
        requestScaling();
}

void ImageViewerV2::resizeEvent(QResizeEvent *event) {
    QGraphicsView::resizeEvent(event);
    // reset this so we won't generate unnecessary drag'n'drop event
    m_mousePressPos = mapFromGlobal(cursor().pos());
    // Qt emits some unnecessary resizeEvents on startup
    // so we try to ignore them
    if(parentWidget()->isVisible()) {
        stopPosAnimation();
        updateMinScale();
        if(m_imageFitMode.value() == FIT_FREE || m_imageFitMode.value() == FIT_ORIGINAL) {
            centerIfNecessary();
            snapToEdges();
        } else if(!applyFitMode()) {
            return;
        }
        update();
        if(m_scaleTimer->isActive())
            m_scaleTimer->stop();
        m_scaleTimer->start();
        saveViewportPos();
    }
}

void ImageViewerV2::centerOnPixmap() {
    auto imgRect = m_pixmapItem.sceneBoundingRect();
    auto vport = mapToScene(viewport()->geometry()).boundingRect();
    m_hs->setValue(m_pixmapItem.offset().x() - static_cast<int>((vport.width() - imgRect.width()) / 2));
    m_vs->setValue(m_pixmapItem.offset().y() - static_cast<int>((vport.height() - imgRect.height()) / 2));
}

void ImageViewerV2::stopPosAnimation() {
    if(m_scrollTimeLineX->state() == QTimeLine::Running)
        m_scrollTimeLineX->stop();
    if(m_scrollTimeLineY->state() == QTimeLine::Running)
        m_scrollTimeLineY->stop();
}

inline void ImageViewerV2::scroll(int dx, int dy, bool smooth) {
    if(smooth) {
        scrollSmooth(dx, dy);
    } else {
        scrollPrecise(dx, dy);
    }
}

void ImageViewerV2::scrollSmooth(int dx, int dy) {
    if(dx) {
        bool redirect = false;
        int currentXPos = m_hs->value();
        int newEndFrame = currentXPos + static_cast<int>(dx);
        if((newEndFrame < currentXPos && currentXPos < m_scrollTimeLineX->endFrame()) ||
           (newEndFrame > currentXPos && currentXPos > m_scrollTimeLineX->endFrame())) {
            redirect = true;
        }
        if(m_scrollTimeLineX->state() == QTimeLine::Running) {
            int oldEndFrame = m_scrollTimeLineX->endFrame();
            //if(oldEndFrame == currentYPos)
            //    createScrollTimeLine();
            if(!redirect)
                newEndFrame = oldEndFrame + static_cast<int>(dx);
        }
        m_scrollTimeLineX->stop();
        m_scrollTimeLineX->setFrameRange(currentXPos, newEndFrame);
        m_scrollTimeLineX->start();
    }
    if(dy) {
        bool redirect = false;
        int currentYPos = m_vs->value();
        int newEndFrame = currentYPos + static_cast<int>(dy);
        if((newEndFrame < currentYPos && currentYPos < m_scrollTimeLineY->endFrame()) ||
           (newEndFrame > currentYPos && currentYPos > m_scrollTimeLineY->endFrame())) {
            redirect = true;
        }
        if(m_scrollTimeLineY->state() == QTimeLine::Running) {
            int oldEndFrame = m_scrollTimeLineY->endFrame();
            //if(oldEndFrame == currentYPos)
            //    createScrollTimeLine();
            if(!redirect)
                newEndFrame = oldEndFrame + static_cast<int>(dy);
        }
        m_scrollTimeLineY->stop();
        m_scrollTimeLineY->setFrameRange(currentYPos, newEndFrame);
        m_scrollTimeLineY->start();
    }
    saveViewportPos();
}

void ImageViewerV2::scrollPrecise(int dx, int dy) {
    stopPosAnimation();
    m_hs->setValue(m_hs->value() + dx);
    m_vs->setValue(m_vs->value() + dy);
    centerIfNecessary();
    snapToEdges();
    saveViewportPos();
}

// used by scrollTimeLine: paint this frame now, and only paint it. The
// processEvents this used to run executed every queued and input event nested
// inside a half-finished frame (a wheel event restarting this very timeline).
// repaint() is synchronous and runs no event loop.
void ImageViewerV2::scrollToX(int x) {
    m_hs->setValue(x);
    centerIfNecessary();
    snapToEdges();
    viewport()->repaint();
}

// used by scrollTimeLine: paint this frame now, and only paint it. The
// processEvents this used to run executed every queued and input event nested
// inside a half-finished frame (a wheel event restarting this very timeline).
// repaint() is synchronous and runs no event loop.
void ImageViewerV2::scrollToY(int y) {
    m_vs->setValue(y);
    centerIfNecessary();
    snapToEdges();
    viewport()->repaint();
}

void ImageViewerV2::onScrollTimelineFinished() {
    saveViewportPos();
}

void ImageViewerV2::swapToOriginalPixmap() {
    if(!m_pixmap || !m_pixmapItemScaled.isVisible())
        return;
    m_pixmapItemScaled.hide();
    m_pixmapItemScaled.setPixmap(QPixmap());
    m_pixmapScaled.reset(nullptr);
    m_pixmapItem.show();
}

void ImageViewerV2::setZoomAnchor(QPoint viewportPos) {
    m_zoomAnchor = QPair<QPointF, QPoint>(m_pixmapItem.mapFromScene(mapToScene(viewportPos)), viewportPos);
}

bool ImageViewerV2::zoomAnchored(float newScale) {
    if(currentScale() != newScale) {
        QPointF vportCenter = mapToScene(viewport()->geometry()).boundingRect().center();
        if(!doZoom(newScale))
            return false;
        // calculate shift to adjust viewport center
        // we do this in viewport coordinates to avoid any rounding errors
        QPointF diff = m_zoomAnchor.second - mapFromScene(m_pixmapItem.mapToScene(m_zoomAnchor.first));
        centerOn(vportCenter - diff);
        QPointer<ImageViewerV2> guard(this);
        const quint64 contentRevision = m_contentRevision;
        requestScaling();
        return guard && m_contentRevision == contentRevision;
    }
    return true;
}

// zoom in around viewport center
void ImageViewerV2::zoomIn() {
    doZoomIn(false);
}

// zoom in around cursor if its inside window
void ImageViewerV2::zoomInCursor() {
    doZoomIn(true);
}

void ImageViewerV2::doZoomIn(bool atCursor) {
    if(atCursor && underMouse())
        setZoomAnchor(mapFromGlobal(cursor().pos()));
    else
        setZoomAnchor(viewport()->rect().center());
    float newScale = currentScale() * (1.0f + m_zoomStep);
    if(m_useFixedZoomLevels && m_zoomLevels.count()) {
        if(currentScale() < m_zoomLevels.first()) {
            newScale = qMin(currentScale() * (1.0f + m_zoomStep), m_zoomLevels.first());
        } else if(currentScale() >= m_zoomLevels.last()) {
            newScale = currentScale() * (1.0f + m_zoomStep);
        } else {
            for(int i = 0; i < m_zoomLevels.count(); i++) {
                float level = m_zoomLevels.at(i);
                if(currentScale() < level) {
                    newScale = level;
                    break;
                }
            }
        }
    }
    if(!zoomAnchored(newScale))
        return;
    centerIfNecessary();
    snapToEdges();
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    m_imageFitMode = FIT_FREE;
    if(guard && m_contentRevision == contentRevision && m_pixmapItem.scale() == m_fitWindowScale)
        m_imageFitMode = FIT_WINDOW;
}

// zoom out around viewport center
void ImageViewerV2::zoomOut() {
    doZoomOut(false);
}

// zoom out around cursor if its inside window
void ImageViewerV2::zoomOutCursor() {
    doZoomOut(true);
}

void ImageViewerV2::doZoomOut(bool atCursor) {
    if(atCursor && underMouse())
        setZoomAnchor(mapFromGlobal(cursor().pos()));
    else
        setZoomAnchor(viewport()->rect().center());
    float newScale = currentScale() * (1.0f - m_zoomStep);
    if(m_useFixedZoomLevels && m_zoomLevels.count()) {
        if(currentScale() > m_zoomLevels.last()) {
            newScale = qMax(m_zoomLevels.last(), currentScale() * (1.0f - m_zoomStep));
        } else if(currentScale() <= m_zoomLevels.first()) {
            newScale = currentScale() * (1.0f - m_zoomStep);
        } else {
            for(int i = m_zoomLevels.count() - 1; i >= 0; i--) {
                float level = m_zoomLevels.at(i);
                if(currentScale() > level) {
                    newScale = level;
                    break;
                }
            }
        }
    }
    if(!zoomAnchored(newScale))
        return;
    centerIfNecessary();
    snapToEdges();
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    m_imageFitMode = FIT_FREE;
    if(guard && m_contentRevision == contentRevision && m_pixmapItem.scale() == m_fitWindowScale)
        m_imageFitMode = FIT_WINDOW;
}

void ImageViewerV2::toggleLockZoom() {
    if(!isDisplaying())
        return;
    if(m_viewLock != LOCK_ZOOM) {
        m_viewLock = LOCK_ZOOM;
        lockZoom();
    } else {
        m_viewLock = LOCK_NONE;
    }
}

bool ImageViewerV2::lockZoomEnabled() {
    return (m_viewLock == LOCK_ZOOM);
}

void ImageViewerV2::lockZoom() {
    m_lockedScale = m_pixmapItem.scale();
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    m_imageFitMode = FIT_FREE;
    if(guard && m_contentRevision == contentRevision)
        saveViewportPos();
}

void ImageViewerV2::toggleLockView() {
    if(!isDisplaying())
        return;
    if(m_viewLock != LOCK_ALL) {
        m_viewLock = LOCK_ALL;
        QPointer<ImageViewerV2> guard(this);
        const quint64 contentRevision = m_contentRevision;
        lockZoom();
        if(guard && m_contentRevision == contentRevision)
            saveViewportPos();
    } else {
        m_viewLock = LOCK_NONE;
    }
}

bool ImageViewerV2::lockViewEnabled() {
    return (m_viewLock == LOCK_ALL);
}

// savedViewportPos is [0...1][0...1]
// values are where viewport center is on the image
void ImageViewerV2::saveViewportPos() {
    // the position persists for LOCK_ALL, and for fit original: the mode
    // itself declares "I am inspecting", so the viewport follows the user
    // across image switches until they leave the mode
    if(m_viewLock != LOCK_ALL && m_imageFitMode.value() != FIT_ORIGINAL)
        return;
    QGraphicsPixmapItem *item = &m_pixmapItem;
    QPointF sceneCenter = mapToScene(viewport()->rect().center()) + QPointF(1, 1);
    auto itemRect = item->sceneBoundingRect();
    m_savedViewportPos.setX(qBound(qreal(0), (sceneCenter.x() - itemRect.left()) / itemRect.width(), qreal(1)));
    m_savedViewportPos.setY(qBound(qreal(0), (sceneCenter.y() - itemRect.top()) / itemRect.height(), qreal(1)));
}

void ImageViewerV2::applySavedViewportPos() {
    QGraphicsPixmapItem *item = &m_pixmapItem;
    auto itemRect = item->sceneBoundingRect();
    QPointF newScenePos;
    newScenePos.setX(itemRect.left() + itemRect.width() * m_savedViewportPos.x());
    newScenePos.setY(itemRect.top() + itemRect.height() * m_savedViewportPos.y());
    centerOn(newScenePos);
    centerIfNecessary();
    snapToEdges();
}

void ImageViewerV2::centerIfNecessary() {
    if(!m_pixmap)
        return;
    QSize sz = scaledSizeR();
    auto imgRect = m_pixmapItem.sceneBoundingRect();
    auto vport = mapToScene(viewport()->geometry()).boundingRect();
    if(sz.width() <= viewport()->width())
        m_hs->setValue(m_pixmapItem.offset().x() - static_cast<int>((vport.width() - imgRect.width()) / 2));
    if(sz.height() <= viewport()->height())
        m_vs->setValue(m_pixmapItem.offset().y() - static_cast<int>((vport.height() - imgRect.height()) / 2));
}

void ImageViewerV2::snapToEdges() {
    QRect imgRect = scaledRectR();
    // current vport center
    QPointF centerTarget = mapToScene(viewport()->rect()).boundingRect().center();
    qreal xShift = 0;
    qreal yShift = 0;
    if(imgRect.width() > width()) {
        if(imgRect.left() > 0)
            xShift = imgRect.left();
        else if(imgRect.right() < width())
            xShift = imgRect.right() - width();
    }
    if(imgRect.height() > height()) {
        if(imgRect.top() > 0)
            yShift = imgRect.top();
        else if(imgRect.bottom() < height())
            yShift = imgRect.bottom() - height();
    }
    centerOn(centerTarget + QPointF(xShift, yShift));
}

bool ImageViewerV2::doZoom(float newScale) {
    if(!m_pixmap)
        return true;
    newScale = qBound(m_minScale, newScale, 500.0f);
    // fix scene position to integer values
    auto tl = m_pixmapItem.sceneBoundingRect().topLeft().toPoint();
    m_pixmapItem.setOffset(tl);
    m_pixmapItem.setScale(newScale);

    m_pixmapItem.setTransformationMode(selectTransformationMode());
    swapToOriginalPixmap();
    QPointer<ImageViewerV2> guard(this);
    const quint64 contentRevision = m_contentRevision;
    emit scaleChanged(newScale);
    return guard && m_contentRevision == contentRevision;
}

ImageFitMode ImageViewerV2::fitMode() const {
    return m_imageFitMode.value();
}

// rounds a point in scene coordinates so it stays on the same spot on viewport
QPointF ImageViewerV2::sceneRoundPos(QPointF scenePoint) const {
    return mapToScene(mapFromScene(scenePoint));
}

// rounds a rect in scene coordinates so it stays on the same spot on viewport
// the result is what's actually drawn on screen (incl. size)
QRectF ImageViewerV2::sceneRoundRect(QRectF sceneRect) const {
    return QRectF(sceneRoundPos(sceneRect.topLeft()), sceneRect.size());
}

// size as it appears on screen (rounded)
QSize ImageViewerV2::scaledSizeR() const {
    if(!m_pixmap)
        return QSize(0, 0);
    QRectF pixmapSceneRect = m_pixmapItem.mapRectToScene(m_pixmapItem.boundingRect());
    return sceneRoundRect(pixmapSceneRect).size().toSize();
}

// in viewport coords (rounded up)
QRect ImageViewerV2::scaledRectR() const {
    QRectF pixmapSceneRect = m_pixmapItem.mapRectToScene(m_pixmapItem.boundingRect());
    return QRect(mapFromScene(pixmapSceneRect.topLeft()), mapFromScene(pixmapSceneRect.bottomRight()));
}

float ImageViewerV2::currentScale() const {
    return m_pixmapItem.scale();
}

QSize ImageViewerV2::sourceSize() const {
    if(!m_pixmap)
        return QSize(0, 0);
    return m_pixmap->size();
}
