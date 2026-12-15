#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>

class AnimationSession;
struct AnimationFrame;
class QImage;

// One viewer's animated-image playback: session ownership, frame pacing and
// the terminal/seek hand-over. Display pixels stay with the viewer through the
// sink callback; this object only asks for the frame and reports lifecycle.
class AnimationPlayback : public QObject {
    Q_OBJECT
  public:
    // Displays one decoded frame; false means the viewer could not reserve or
    // install its pixels and playback must fail.
    using FrameSink = std::function<bool(AnimationSession &, const QImage &)>;

    AnimationPlayback(FrameSink display, std::function<bool()> loopPlayback, QObject *parent = nullptr);
    ~AnimationPlayback() override;

    bool hasAnimation() const {
        return m_animation != nullptr;
    }
    const std::shared_ptr<AnimationSession> &session() const {
        return m_animation;
    }
    quint64 revision() const {
        return m_revision;
    }

    bool initialize(std::shared_ptr<AnimationSession> animation);
    // Stops and forgets the session; returns whether it was playing so the
    // viewer can emit its pause edge after tearing down the display.
    bool detach();
    void start();
    void stop();
    void pauseResume();
    void fail();
    // Test and timer-slot entry point; the playback timer calls this itself.
    void tick();
    void nextFrame();
    void prevFrame();
    bool showFrame(int frame);

  signals:
    void pausedChanged(bool paused);
    void frameChanged(int index);
    void durationChanged(int count);
    void playbackFinished();

  private:
    void scheduleAnimation();
    void updateAnimationFrameCount();
    void displayAnimationFrame(const AnimationFrame &frame, bool seekResult);
    void failAnimation();
    void finishAnimation();
    void onAnimationFramesAvailable();
    void handleTerminalAnimation();
    void handleMissingAnimationFrame(const std::shared_ptr<AnimationSession> &animation, quint64 revision,
                                     const QPointer<AnimationPlayback> &guard);
    void onAnimationTimer();
    bool seekAnimation(int frame, bool keepDeadline);

    FrameSink m_display;
    std::function<bool()> m_loopPlayback;
    std::shared_ptr<AnimationSession> m_animation;
    QElapsedTimer m_clock;
    qint64 m_deadlineMs = 0;
    qint64 m_remainingMs = 0;
    qint64 m_frameShownMs = 0;
    qint64 m_pausedAtMs = -1;
    quint64 m_generation = 0;
    quint64 m_revision = 0;
    int m_frameIndex = 0;
    int m_requestedFrame = 0;
    int m_frameCount = 0;
    int m_frameDelayMs = 100;
    bool m_playing = false;
    bool m_seeking = false;
    bool m_seekKeepsDeadline = false;
    bool m_terminal = false;
    bool m_finished = false;
    QTimer *m_timer;
};
