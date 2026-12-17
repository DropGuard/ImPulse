#include "components/directorymanager/enginebridge.h"
#include "utils/filelog.h"
#include <QCoreApplication>
#include <QTimer>
#include <csignal>
#ifdef Q_OS_UNIX
#include <sys/resource.h>
#endif
#include <thread>
#include <vector>

// Separate process: leave the test framework's Qt handler untouched, and let
// the parent clean the directory only after the process-lifetime sink closes.
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const bool fatal = argc == 3 && QString::fromLocal8Bit(argv[2]) == QStringLiteral("--fatal-signal");
    if(argc != 2 && !fatal)
        return 1;
    const auto directory = app.arguments().at(1);
    if(!FileLog::install(directory) || !FileLog::install(directory))
        return 2;
    if(fatal) {
#ifdef Q_OS_UNIX
        const rlimit noCore{0, 0};
        setrlimit(RLIMIT_CORE, &noCore);
        std::raise(SIGSEGV);
#elif defined(Q_OS_WIN)
        volatile int *fault = nullptr;
        // cppcheck-suppress nullPointer
        *fault = 1; // Intentional: exercises the unhandled-exception filter.
#endif
        return 6;
    }
    if(!EngineBridge::installLogSink(FileLog::rustSink()))
        return 5;
    EngineBridge engine;
    QObject::connect(&engine, &EngineBridge::dirListed, &app, &QCoreApplication::quit);
    QTimer::singleShot(5000, &app, [] {
        QCoreApplication::exit(3);
    });
    if(!engine.openDir(directory, 0, false))
        return 4;
    std::vector<std::thread> writers;
    for(int worker = 0; worker < 4; ++worker) {
        writers.emplace_back([worker] {
            for(int row = 0; row < 25; ++row)
                QMessageLogger(nullptr, 0, nullptr, "handler.contract").info("record-%d-%d", worker, row);
        });
    }
    for(auto &writer : writers)
        writer.join();
    return app.exec();
}
