#include "animationplayback.h"
#include "components/animationsession.h"

#include <QImage>
#include <QPointer>
#include <limits>

AnimationPlayback::AnimationPlayback(FrameSink display, std::function<bool()> loopPlayback, QObject *parent)
    : QObject(parent), m_display(std::move(display)), m_loopPlayback(std::move(loopPlayback)),
      m_timer(new QTimer(this)) {
    m_timer->setSingleShot(true);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &AnimationPlayback::onAnimationTimer, Qt::UniqueConnection);
}

AnimationPlayback::~AnimationPlayback() {
    if(m_animation)
        m_animation->stop();
}

bool AnimationPlayback::initialize(std::shared_ptr<AnimationSession> animation) {
    QPointer<AnimationPlayback> guard(this);
    m_animation = std::move(animation);
    m_clock.start();
    m_generation = m_animation->generation();
    m_revision = m_animation->revision();
    m_frameIndex = 0;
    m_requestedFrame = 0;
    m_frameCount = m_animation->frameCount();
    m_frameDelayMs = qMax(1, m_animation->source()->firstDelayMs);
    m_remainingMs = m_frameDelayMs;
    m_frameShownMs = 0;
    m_pausedAtMs = 0;
    m_terminal = m_frameCount == 1;
    m_finished = false;
    connect(m_animation.get(), &AnimationSession::framesAvailable, this, &AnimationPlayback::onAnimationFramesAvailable,
            Qt::QueuedConnection);
    const auto session = m_animation;
    const quint64 revision = m_revision;
    if(!m_display(*session, *session->source()->firstFrame)) {
        if(!guard)
            return false;
        m_playing = true;
        failAnimation();
        return false;
    }
    if(!guard || m_animation != session || m_revision != revision)
        return false;
    emit durationChanged(m_frameCount);
    if(!guard || m_animation != session || m_revision != revision)
        return false;
    emit frameChanged(0);
    return guard && m_animation == session && m_revision == revision;
}

bool AnimationPlayback::detach() {
    m_timer->stop();
    const bool wasPlaying = m_playing;
    m_playing = false;
    if(m_animation) {
        disconnect(m_animation.get(), nullptr, this, nullptr);
        m_animation->stop();
        m_animation.reset();
    }
    m_seeking = false;
    m_finished = false;
    m_terminal = false;
    return wasPlaying;
}

void AnimationPlayback::start() {
    if(!m_animation || m_playing)
        return;
    const qint64 now = m_clock.elapsed();
    if(m_pausedAtMs >= 0) {
        // EOF may identify the current frame as terminal only after resuming.
        // Its full-duration clamp must count active display time, not pauses.
        m_frameShownMs += now - m_pausedAtMs;
        m_pausedAtMs = -1;
    }
    const auto animation = m_animation;
    const quint64 revision = m_revision;
    QPointer<AnimationPlayback> guard(this);
    m_deadlineMs = now + m_remainingMs;
    m_playing = true;
    emit pausedChanged(false);
    if(!guard || m_animation != animation || m_revision != revision || !m_playing)
        return;
    if(m_finished || !m_animation->error().isEmpty()) {
        const int frame = m_finished ? 0 : m_frameIndex;
        if(!seekAnimation(frame, false))
            stop();
        return;
    }
    if(!m_seeking && !m_terminal)
        m_animation->requestNext();
    scheduleAnimation();
}

void AnimationPlayback::stop() {
    if(!m_animation)
        return;
    m_timer->stop();
    if(m_playing) {
        m_pausedAtMs = m_clock.elapsed();
        m_remainingMs = qMax<qint64>(0, m_deadlineMs - m_pausedAtMs);
        m_playing = false;
        emit pausedChanged(true);
    }
}

void AnimationPlayback::pauseResume() {
    if(m_playing)
        stop();
    else
        start();
}

void AnimationPlayback::fail() {
    failAnimation();
}

void AnimationPlayback::tick() {
    onAnimationTimer();
}

void AnimationPlayback::scheduleAnimation() {
    if(!m_animation || !m_playing || m_seeking)
        return;
    const qint64 remaining = qMax<qint64>(0, m_deadlineMs - m_clock.elapsed());
    m_timer->start(static_cast<int>(qMin<qint64>(remaining, std::numeric_limits<int>::max())));
}

void AnimationPlayback::updateAnimationFrameCount() {
    const int count = m_animation->frameCount();
    if(count != m_frameCount) {
        m_frameCount = count;
        emit durationChanged(count);
    }
}

void AnimationPlayback::displayAnimationFrame(const AnimationFrame &frame, bool seekResult) {
    const auto animation = m_animation;
    const quint64 revision = m_revision;
    QPointer<AnimationPlayback> guard(this);
    if(!m_display(*m_animation, *frame.image)) {
        if(guard)
            failAnimation();
        return;
    }
    if(!guard)
        return;
    m_frameIndex = frame.index;
    m_requestedFrame = frame.index;
    m_frameDelayMs = qMax(1, frame.delayMs);
    m_frameShownMs = m_clock.elapsed();
    if(!m_playing)
        m_pausedAtMs = m_frameShownMs;
    m_terminal = frame.terminal;
    m_finished = false;
    if(seekResult && !m_seekKeepsDeadline)
        m_deadlineMs = m_frameShownMs + m_frameDelayMs;
    else
        m_deadlineMs += m_frameDelayMs;
    // Catch up late frames, but always give the terminal frame its full duration.
    if(m_terminal)
        m_deadlineMs = qMax(m_deadlineMs, m_frameShownMs + m_frameDelayMs);
    m_remainingMs = m_frameDelayMs;
    updateAnimationFrameCount();
    if(!guard || m_animation != animation || m_revision != revision)
        return;
    emit frameChanged(frame.index);
    if(!guard || m_animation != animation || m_revision != revision)
        return;
    if(!m_terminal)
        m_animation->requestNext();
}

void AnimationPlayback::failAnimation() {
    // A failure ends active playback so the slideshow can advance. A manual
    // seek while paused only cancels the pending decode; it is not completion.
    if(m_playing)
        finishAnimation();
    else
        stop();
}

void AnimationPlayback::finishAnimation() {
    if(m_finished)
        return;
    const auto animation = m_animation;
    const quint64 revision = m_revision;
    QPointer<AnimationPlayback> guard(this);
    m_finished = true;
    stop();
    if(guard && m_animation == animation && m_revision == revision && m_finished)
        emit playbackFinished();
}

void AnimationPlayback::onAnimationFramesAvailable() {
    if(!m_animation)
        return;
    const auto animation = m_animation;
    const quint64 revision = m_revision;
    QPointer<AnimationPlayback> guard(this);
    updateAnimationFrameCount();
    if(!guard || m_animation != animation || m_revision != revision)
        return;
    if(m_seeking) {
        // Destroy the frame's local pixels before admitting another decode.
        std::shared_ptr<void> deliveryGuard;
        auto frame = m_animation->takeFrame(&deliveryGuard);
        if(frame && frame->generation == m_generation && frame->revision == m_revision) {
            m_seeking = false;
            if(frame->image && !frame->image->isNull())
                displayAnimationFrame(*frame, true);
            else
                failAnimation();
        } else if(!m_animation->error().isEmpty()) {
            m_seeking = false;
            failAnimation();
        }
    } else if(!m_animation->error().isEmpty()) {
        failAnimation();
    }
    // A prefetch notification never advances a frame before its deadline.
    if(guard && m_animation == animation && m_revision == revision)
        scheduleAnimation();
}

void AnimationPlayback::handleTerminalAnimation() {
    if(m_loopPlayback() && m_frameCount != 1) {
        if(!seekAnimation(0, true))
            stop();
    } else {
        finishAnimation();
    }
}

void AnimationPlayback::handleMissingAnimationFrame(const std::shared_ptr<AnimationSession> &animation,
                                                    quint64 revision, const QPointer<AnimationPlayback> &guard) {
    updateAnimationFrameCount();
    if(!guard || m_animation != animation || m_revision != revision)
        return;
    if(!m_animation->error().isEmpty()) {
        failAnimation();
    } else if(m_animation->atEnd()) {
        m_terminal = true;
        m_deadlineMs = qMax(m_deadlineMs, m_frameShownMs + m_frameDelayMs);
        scheduleAnimation();
    } else {
        // Keep the overdue deadline while the worker catches up.
        m_animation->requestNext();
    }
}

void AnimationPlayback::onAnimationTimer() {
    if(!m_animation || !m_playing || m_seeking)
        return;
    const auto animation = m_animation;
    const quint64 revision = m_revision;
    QPointer<AnimationPlayback> guard(this);
    constexpr int maxFramesPerCallback = 4;
    for(int advanced = 0; advanced < maxFramesPerCallback; ++advanced) {
        if(m_clock.elapsed() < m_deadlineMs) {
            scheduleAnimation();
            return;
        }
        if(m_terminal) {
            handleTerminalAnimation();
            return;
        }
        // Destroy the frame's local pixels before admitting another decode.
        std::shared_ptr<void> deliveryGuard;
        auto frame = m_animation->takeFrame(&deliveryGuard);
        if(!frame) {
            handleMissingAnimationFrame(animation, revision, guard);
            return;
        }
        if(frame->generation != m_generation || frame->revision != m_revision)
            continue;
        if(!frame->image || frame->image->isNull()) {
            failAnimation();
            return;
        }
        displayAnimationFrame(*frame, false);
        if(!guard || m_animation != animation || m_revision != revision || !m_playing)
            return;
    }
    scheduleAnimation();
}

bool AnimationPlayback::seekAnimation(int frame, bool keepDeadline) {
    if(!m_animation || frame < 0 || (m_frameCount > 0 && frame >= m_frameCount))
        return false;
    if(!m_animation->seek(frame))
        return false;
    m_timer->stop();
    m_seeking = true;
    m_seekKeepsDeadline = keepDeadline;
    m_requestedFrame = frame;
    m_generation = m_animation->generation();
    m_revision = m_animation->revision();
    return true;
}

void AnimationPlayback::nextFrame() {
    if(!m_animation)
        return;
    const int current = m_seeking ? m_requestedFrame : m_frameIndex;
    const int next = m_frameCount > 0 && current == m_frameCount - 1 ? 0 : current + 1;
    showFrame(next);
}

void AnimationPlayback::prevFrame() {
    if(!m_animation)
        return;
    const int current = m_seeking ? m_requestedFrame : m_frameIndex;
    if(current > 0)
        showFrame(current - 1);
    else if(m_frameCount > 0)
        showFrame(m_frameCount - 1);
}

bool AnimationPlayback::showFrame(int frame) {
    return seekAnimation(frame, false);
}
