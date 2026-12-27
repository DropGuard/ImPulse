#include "mpvwidget.h"
#include <stdexcept>

static void wakeup(void *ctx) {
    QMetaObject::invokeMethod(static_cast<MpvWidget *>(ctx), "mpvEvents", Qt::QueuedConnection);
}

static void *get_proc_address(void *ctx, const char *name) {
    Q_UNUSED(ctx);
    QOpenGLContext *glctx = QOpenGLContext::currentContext();
    if(!glctx)
        return nullptr;
    return reinterpret_cast<void *>(glctx->getProcAddress(QByteArray(name)));
}

MpvWidget::MpvWidget(QWidget *parent, Qt::WindowFlags f) : QOpenGLWidget(parent, f) {
    m_mpv = mpv_create();
    if(!m_mpv)
        throw std::runtime_error("could not create mpv context");

    this->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    //mpv_set_option_string(mpv, "terminal", "yes");
    //mpv_set_option_string(mpv, "msg-level", "all=v");
    mpv_set_option_string(m_mpv, "vo", "libmpv");
    // ffmpeg's ff_cuda_check (libavutil/cuda_check.h) formats CUDA failures
    // with uninitialized err_name/err_string when cuGetErrorName itself fails:
    // the error *report* strlen()s stack garbage and segfaults (observed on
    // cuvid decoder teardown). mpv filters log level before formatting, so
    // keeping ffmpeg output at fatal removes the crash path; nothing here
    // consumes mpv log messages anyway.
    mpv_set_option_string(m_mpv, "msg-level", "ffmpeg=fatal");

    if(mpv_initialize(m_mpv) < 0)
        throw std::runtime_error("could not initialize mpv context");

    // nvdec instead of auto: auto's probe order (vd_lavc hwdec_autoprobe_info)
    // tries vulkan before nvdec; the decoder-side vulkan candidate creates its
    // own AVHWDevice and inside an active NVIDIA GL process that enumeration
    // segfaults in the driver's vk_icdNegotiateLoaderICDInterfaceVersion.
    // Non-NVIDIA GPUs fall back to software decoding.
    mpv::qt::set_property(m_mpv, "hwdec", "nvdec");

    //mpv::qt::set_property(mpv, "video-unscaled", "downscale-big");

    // Loop video
    setRepeat(true);

    // Unmute
    setMuted(false);

    mpv_observe_property(m_mpv, 0, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, 0, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, 0, "pause", MPV_FORMAT_FLAG);
    mpv_set_wakeup_callback(m_mpv, wakeup, this);
}

MpvWidget::~MpvWidget() {
    // Two callbacks were registered with a raw `this` as their void* ctx, and
    // neither is revoked by the Qt parent tree or by a QObject destructor:
    //   mpv_set_wakeup_callback(...)            — MpvWidget's constructor
    //   mpv_render_context_set_update_callback(...) — MpvWidget::initializeGL()
    // mpv_render_context_free() guarantees no further update callback, and
    // mpv_terminate_destroy() wakes and joins the mpv core so wakeup cannot be
    // in progress after it returns. The render context must therefore go first
    // and both must go before this object's Qt half dies — reorder them, or
    // delete either call, and libmpv is left holding a pointer to a freed
    // widget on a thread nothing in this process synchronizes with.
    // This ordering is not covered by any instrument the repo has: the plugin
    // is a MODULE loaded at runtime and no test target links it, so neither
    // sanitizer tree ever constructs an MpvWidget.
    makeCurrent();
    if(m_mpv_gl)
        mpv_render_context_free(m_mpv_gl);
    mpv_terminate_destroy(m_mpv);
}

void MpvWidget::command(const QVariant &params) {
    mpv::qt::command(m_mpv, params);
}

void MpvWidget::setProperty(const QString &name, const QVariant &value) {
    mpv::qt::set_property(m_mpv, name, value);
}

QVariant MpvWidget::getProperty(const QString &name) const {
    return mpv::qt::get_property(m_mpv, name);
}

void MpvWidget::setOption(const QString &name, const QVariant &value) {
    mpv::qt::set_property(m_mpv, name, value);
}

void MpvWidget::initializeGL() {
    mpv_opengl_init_params gl_init_params{};
    gl_init_params.get_proc_address = get_proc_address;
    mpv_render_param params[]{{MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_OPENGL)},
                              {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init_params},
                              {MPV_RENDER_PARAM_INVALID, nullptr}};

    if(mpv_render_context_create(&m_mpv_gl, m_mpv, params) < 0)
        throw std::runtime_error("failed to initialize mpv GL context");
    mpv_render_context_set_update_callback(m_mpv_gl, MpvWidget::on_update, reinterpret_cast<void *>(this));
}

void MpvWidget::paintGL() {
    mpv_opengl_fbo mpfbo{static_cast<int>(defaultFramebufferObject()), width(), height(), 0};
    int flip_y{1};

    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_OPENGL_FBO, &mpfbo}, {MPV_RENDER_PARAM_FLIP_Y, &flip_y}, {MPV_RENDER_PARAM_INVALID, nullptr}};
    // See render_gl.h on what OpenGL environment mpv expects, and
    // other API details.
    mpv_render_context_render(m_mpv_gl, params);
}

void MpvWidget::mpvEvents() {
    // Process all events, until the event queue is empty.
    while(m_mpv) {
        mpv_event *event = mpv_wait_event(m_mpv, 0);
        if(event->event_id == MPV_EVENT_NONE) {
            break;
        }
        handle_mpv_event(event);
    }
}

void MpvWidget::handle_mpv_event(mpv_event *event) {
    switch(event->event_id) {
    case MPV_EVENT_PROPERTY_CHANGE: {
        mpv_event_property *prop = reinterpret_cast<mpv_event_property *>(event->data);
        if(strcmp(prop->name, "time-pos") == 0) {
            if(prop->format == MPV_FORMAT_DOUBLE) {
                double time = *reinterpret_cast<double *>(prop->data);
                emit positionChanged(static_cast<int>(time));
            }
        } else if(strcmp(prop->name, "duration") == 0) {
            if(prop->format == MPV_FORMAT_DOUBLE) {
                double time = *reinterpret_cast<double *>(prop->data);
                emit durationChanged(static_cast<int>(time));
            } else if(prop->format == MPV_FORMAT_NONE) {
                emit playbackFinished();
            }
        } else if(strcmp(prop->name, "pause") == 0) {
            int mode = *reinterpret_cast<int *>(prop->data);
            emit videoPaused(mode == 1);
        }
        break;
    }
    default:;
        // Ignore uninteresting or unknown events.
    }
}

// Make Qt invoke mpv_render_context_render() to draw a new/updated video frame.
void MpvWidget::maybeUpdate() {
    // If the Qt window is not visible, Qt's update() will just skip rendering.
    // This confuses mpv's render API, and may lead to small occasional
    // freezes due to video rendering timing out.
    // Handle this by manually redrawing.
    // Note: Qt doesn't seem to provide a way to query whether update() will
    //       be skipped, and the following code still fails when e.g. switching
    //       to a different workspace with a reparenting window manager.
    if(window()->isMinimized()) {
        makeCurrent();
        paintGL();
        context()->swapBuffers(context()->surface());
        doneCurrent();
    } else {
        update();
    }
}

void MpvWidget::on_update(void *ctx) {
    QMetaObject::invokeMethod(static_cast<MpvWidget *>(ctx), "maybeUpdate");
}

void MpvWidget::setMuted(bool mode) {
    if(mode)
        mpv::qt::set_property(m_mpv, "mute", "yes");
    else
        mpv::qt::set_property(m_mpv, "mute", "no");
}

bool MpvWidget::muted() {
    return mpv::qt::get_property_variant(m_mpv, "mute").toBool();
}

int MpvWidget::volume() {
    return mpv::qt::get_property_variant(m_mpv, "volume").toInt();
}

void MpvWidget::setVolume(int vol) {
    vol = qBound(0, vol, 100);
    mpv::qt::set_property_variant(m_mpv, "volume", vol);
}

void MpvWidget::setRepeat(bool mode) {
    if(mode)
        mpv::qt::set_property(m_mpv, "loop-file", "inf");
    else
        mpv::qt::set_property(m_mpv, "loop-file", "no");
}
