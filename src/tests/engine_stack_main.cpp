// The engine_stack family's one pre-run step, as a GoogleTest environment on
// the shared entry point (qt_gtest_main.cpp). Thirteen test classes share
// EngineStackFixture (a per-process temp tree, isolated HOME/XDG, the app's
// singletons); discovery, filtering and one-process-per-case are GoogleTest's.
//
// The step is the per-process temp-tree sweep: the engine holds inotify
// watches on these paths for the life of the process, so a watched directory
// must never be deleted out from under a running instance. Each process cleans
// its own tree and the leftovers of processes that are gone.
//
// An Environment's SetUp runs once, after InitGoogleTest and before the first
// test — the same point the old hand-written main swept at — and not at all
// for --gtest_list_tests, which runs no test and so needs no tree.
#include <QCoreApplication>
#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QFile>

#include <gtest/gtest.h>

namespace {

class EngineStackTree : public ::testing::Environment {
  public:
    void SetUp() override {
        const QString base =
            QStandardPaths::writableLocation(QStandardPaths::TempLocation) + "/qimgv-engine-stack-test";
        const QString mine = base + "/pid" + QString::number(QCoreApplication::applicationPid());
        QDir(mine).removeRecursively();
        QDir(base).mkpath(QFileInfo(mine).fileName());
        // The /proc sweep is the Linux idiom for "is that pid still alive", and
        // the probe is the filesystem itself: where /proc exists, dead orphans
        // are identified and swept; where it does not, sweeping would delete the
        // trees of LIVE processes, so only this process's own tree was
        // guaranteed clean above (the orphan dirs are per-pid and self-limiting
        // either way).
        if(QFile::exists(QStringLiteral("/proc/self"))) {
            const QStringList orphans = QDir(base).entryList(QStringList() << QStringLiteral("pid*"), QDir::Dirs);
            for(const QString &stale : orphans)
                if(!QFile::exists(QStringLiteral("/proc/%1").arg(stale.mid(3))))
                    QDir(base + "/" + stale).removeRecursively();
        }
    }
};

::testing::Environment *registerEngineStackTree() noexcept {
    try {
        return ::testing::AddGlobalTestEnvironment(new EngineStackTree);
    } catch(...) {
        qFatal("Could not register engine_stack test environment");
    }
}

// GoogleTest owns the pointer from here on.
[[maybe_unused]] const ::testing::Environment *const engineStackTree = registerEngineStackTree();

} // namespace
