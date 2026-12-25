#include "expectedcrash.h"
#include "threadcontracts.h"
#include <QCoreApplication>
#include <cstring>

int main(int argc, char **argv) {
    const bool requireApp = argc > 1 && std::strcmp(argv[1], "require") == 0;
    {
        QObject local;
        ThreadContract::requireOwner(&local, "before application");
        ThreadContract::requireApplication("single-threaded startup", true);
    }
    if(requireApp) {
        suppressExpectedCoreDump();
        ThreadContract::requireApplication("missing application");
    }
    {
        QCoreApplication app(argc, argv);
        ThreadContract::requireApplication("live application");
    }
    QObject local;
    ThreadContract::requireOwner(&local, "after application");
    ThreadContract::requireApplication("single-threaded teardown", true);
    return 0;
}
