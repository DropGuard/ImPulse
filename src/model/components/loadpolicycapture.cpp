#include "loadpolicycapture.h"

#include "settings.h"
#include <QGuiApplication>
#include <QScreen>
#include <QThread>

LoadPolicy captureLoadPolicy() {
    if(!qGuiApp || QThread::currentThread() != qGuiApp->thread())
        qFatal("captureLoadPolicy() must run on the GUI thread");
    LoadPolicy policy;
    policy.jxlAnimation = settings->jxlAnimation();
    policy.videoPlayback = settings->videoPlayback();
    policy.videoFormats = settings->videoFormats();
    policy.mpvBinary = settings->mpvBinary();
    policy.tmpDir = settings->tmpDir();
    policy.devicePixelRatio = qGuiApp->devicePixelRatio();
    if(const auto *screen = QGuiApplication::primaryScreen())
        policy.scaledDecodeSize = screen->size() * screen->devicePixelRatio();
    return policy;
}
