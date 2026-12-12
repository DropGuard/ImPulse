#include "utils/filelog.h"
#include <QCoreApplication>
#include <thread>
#include <vector>

// Separate process: leave the test framework's Qt handler untouched, and let
// the parent clean the directory only after the process-lifetime sink closes.
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if(argc != 2)
        return 1;
    const auto directory = app.arguments().at(1);
    if(!FileLog::install(directory) || !FileLog::install(directory))
        return 2;
    std::vector<std::thread> writers;
    for(int worker = 0; worker < 4; ++worker) {
        writers.emplace_back([worker] {
            for(int row = 0; row < 25; ++row)
                QMessageLogger(nullptr, 0, nullptr, "handler.contract").info("record-%d-%d", worker, row);
        });
    }
    for(auto &writer : writers)
        writer.join();
    return 0;
}
