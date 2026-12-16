#include <QApplication>
#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QLoggingCategory>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QEvent>

#include "appversion.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"
#include "utils/inputmap.h"
#include "utils/buildoptions.h"
#include "sharedresources.h"
#include "proxystyle.h"
#include "core.h"
#include "components/directorymanager/enginebridge.h"
#include "utils/stuff.h"
#include "utils/filelog.h"
#include "utils/stallwatch.h"

//------------------------------------------------------------------------------
void saveSettings() {
    delete settings;
}
//------------------------------------------------------------------------------
int main(int argc, char *argv[]) {
    startupMs(); // the clock's epoch: main entry, not exec

    // force some env variables

#ifdef _WIN32
    // if this is set by other app, platform plugin may fail to load
    // https://github.com/easymodo/qimgv/issues/410
    qputenv("QT_PLUGIN_PATH", "");
#endif

    // for hidpi testing
    //qputenv("QT_SCALE_FACTOR","1.5");
    //qputenv("QT_SCREEN_SCALE_FACTORS", "1;1.7");

    // do we still need this?
    qputenv("QT_AUTO_SCREEN_SCALE_FACTOR", "0");

    // hidpi rendering on windows still has artifacts
    // This disables it for scale factors < 1.75
    // In this case only fonts are scaled
#ifdef _WIN32
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::RoundPreferFloor);
#endif

    //qDebug() << qgetenv("QT_SCALE_FACTOR");
    //qDebug() << qgetenv("QT_SCREEN_SCALE_FACTORS");
    //qDebug() << qgetenv("QT_ENABLE_HIGHDPI_SCALING");

    // ImpulseApplication is QApplication plus the dev stall watchdog
    // (utils/stallwatch.h): off unless QIMGV_STALL_MS or QIMGV_DEBUG arms it
    ImpulseApplication a(argc, argv);
    QCoreApplication::setOrganizationName("ImPulse");
    QCoreApplication::setOrganizationDomain("github.com/DropGuard/ImPulse");
    QCoreApplication::setApplicationName("impulse");
    QCoreApplication::setApplicationVersion(appVersion.toString());

    // no ".desktop" suffix — Qt6 rejects it; the name is matched against the
    // icon theme and the session desktop either way
    QGuiApplication::setDesktopFileName(QCoreApplication::applicationName());
    QGuiApplication::setApplicationDisplayName("ImPulse");

    // Qt exits directly for help, version and parser errors. Handle those
    // before initializing styles, settings and their font caches.
    QCommandLineParser parser;
    QString appDescription = qApp->applicationName() + " - Fast and configurable image viewer.";
    appDescription.append("\nVersion: " + qApp->applicationVersion());
    appDescription.append("\nLicense: GNU GPLv3");
    parser.setApplicationDescription(appDescription);
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument("path", QCoreApplication::translate("main", "File or directory path."));
    parser.addOptions({
        {"build-options", QCoreApplication::translate("main", "Show build options.")},
    });
    parser.process(a);
    if(parser.isSet("build-options"))
        QCommandLineParser::showMessageAndExit(QCommandLineParser::MessageType::Information, buildOptionsText(), 0);

    // use some style workarounds
    a.setStyle(new ProxyStyle);
    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);

    // the engine crate's version is frozen Cargo metadata and carries no
    // information; the release version is the app's own
    qDebug() << "[impulse] version:" << appVersion.toString();

    // needed for mpv
#ifndef _MSC_VER
    setlocale(LC_NUMERIC, "C");
#endif

#ifdef __GLIBC__
    // default value of 128k causes memory fragmentation issues
    mallopt(M_MMAP_THRESHOLD, 64000);
#endif

    // use custom types in signals
    qRegisterMetaType<ScalerRequest>("ScalerRequest");
    qRegisterMetaType<std::shared_ptr<Image>>("std::shared_ptr<Image>");
    qRegisterMetaType<std::shared_ptr<Thumbnail>>("std::shared_ptr<Thumbnail>");
    // the log handler goes up before anything reads config: startup-window
    // warnings (the QSettings @Variant load screams among them) previously
    // reached only stderr and never landed in the session log
    FileLog::install(Settings::resolveCacheDir() + "/logs");
    if(!EngineBridge::installLogSink(FileLog::rustSink()))
        qWarning() << "Rust log sink unavailable, keeping the existing logger";
    // globals
    inputMap = InputMap::getInstance();
    settings = Settings::getInstance();
    // Qt stores this in a plain process-global int, even when called through
    // a reader instance. Set it before any decode workers start; settings
    // changes take effect at the next launch, never during a decode.
    QImageReader::setAllocationLimit(settings->memoryAllocationLimit());
    // Migration, not a property of being constructed. It used to live in the
    // Settings constructor, which made every `new Settings()` — tests included —
    // a potential deletion of the user's files, with an implicit contract that
    // the caller had redirected its HOME. One explicit call at startup says what
    // happens, once, where a reader can see it.
    Settings::retirePrivateThumbnailStores(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation));
    scriptManager = ScriptManager::getInstance();
    actionManager = ActionManager::getInstance();
    shrRes = SharedResources::getInstance();

    atexit(saveSettings);
    qDebug() << "[probe] message right after install";

    // -----------------------------------------------------------------------------

    Core core;

    if(parser.positionalArguments().count()) {
        qInfo() << "[startup] open submitted at" << startupMs() << "ms";
        core.loadPath(parser.positionalArguments().at(0));
    } else if(settings->defaultViewMode() == MODE_FOLDERVIEW)
        core.loadPath(QDir::homePath());

    // wait for event queue to catch up before showing window
    // this avoids white background flicker on windows (or not?)
    qApp->processEvents();

    core.finishStartup();
    return a.exec();
}
