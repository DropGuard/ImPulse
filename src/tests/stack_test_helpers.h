// The model-level half of the shared test helpers: what a suite needs that
// links the layers up to the model and no widget. engine_stack_tests is one;
// core_test_helpers.h includes this header and adds the widget-facing half.
//
// Split out when each layer became its own include root: engine_stack_fixture.h
// included core_test_helpers.h for AppSingletons, drainEvents and the
// capability probes, and with it the widget tree's headers, which a suite that
// links no widget code cannot see any more. Same rule as there: a helper used
// by one suite stays in that suite.
#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "settings.h"
#include "sharedresources.h"
#include "utils/fileoperations.h"
#include "utils/inputmap.h"

namespace coretest {

// ---- the crash-burst guard ---------------------------------------------------
//
// The fork harness streams a FULL core through systemd-coredump for every
// abnormally-exiting child — the nav_-null incident crash-looped ~80 slots,
// each writing its whole memory image (ProcessSizeMax defaults to 32G), and
// that write-through was most of the suite's 512-871 s. Two guards:
//
// setChildCoreLimit(): each slot child caps its own RLIMIT_CORE — the burst's
// write-through is bounded, and the notes-first core layout keeps backtraces
// intact under truncation. QIMGV_TEST_CORE_UNLIMITED removes the cap when a
// fresh crash needs the full image. The cap's design assumption is that crash
// evidence lives in stacks and notes; a diagnosis-driven abort (a test that
// aborts on a shortfall to name a live lock or a lost delivery) needs the
// heap itself — thread stacks sit in mappings the truncation drops first, so
// such hunts run with the variable set (2026-11-19: the 64MB core of a 2.2GB
// process named no frame, the unlimited one named the whole picture).
//
// The parent-side burst counter lives in each main's loop: three consecutive
// abnormal slots abort the rest — a fixture-wide failure carries no new
// evidence per slot, and twenty identical reds carry less than three.

// The process-wide singletons a GUI suite needs, initialized by construction.
//
// Why a member and not an initTestCase line:
//
// The list used to be copied into every suite's initTestCase, and the copies had
// already diverged in spirit: core_nav and gui_widgets listed all six,
// engine_stack_fixture listed only `settings`. They agreed by luck, not by
// construction. The cost of the luck running out is a segfault inside whatever
// constructor dereferenced the missing one — when this suite was first split and
// scriptManager was left out, SettingsDialog::readScripts() crashed twelve tests.
//
// The first fix was an explicit initAppSingletons() call plus a verify pass that
// asserted the pointers were non-null. Both were wrong. getInstance() allocates
// on first call and never returns null, so those six asserts were tautologies
// that could not fail for any reason this codebase can produce; the seventh,
// checking the application identity, was tautological too — IsolatedHome, a
// member a few lines above, sets it. A check that cannot fail is a comment with
// the cost of a test.
//
// A constructor cannot be forgotten the way a call can: omitting the member
// leaves the singletons null and the very first use crashes at its own line,
// which is the honest failure. Suites declare `AppSingletons singletons;` once.
//
// The order mirrors main.cpp, the only place the production sequence is written
// down, so a singleton added to the app is added here once.
class AppSingletons {
  public:
    AppSingletons() {
        inputMap = InputMap::getInstance();
        settings = Settings::getInstance();
        scriptManager = ScriptManager::getInstance();
        actionManager = ActionManager::getInstance();
        shrRes = SharedResources::getInstance();
    }

    // Deliberately not a destructor that nuls the globals: the suites are
    // process-lifetime objects and the singletons are the app's, not the test's.
    // Putting them back would be a claim that a suite can hand a working
    // process to the next one, and nothing here does.
    AppSingletons(const AppSingletons &) = delete;
    AppSingletons &operator=(const AppSingletons &) = delete;
};

// Deliver everything already queued, then stop. This is the honest form of
// "give the event loop a chance", as opposed to a fixed qWait: it does not
// assert that some amount of wall-clock time was enough, and it cannot pass
// early just because the machine was fast. What it does NOT do is wait for
// something that has not been queued yet -- a wait for a future event is a
// QTRY_* on a condition, not a sleep.
inline void drainEvents(int rounds = 3) {
    // three rounds, because a handler that queues another event needs a second
    // pass to see it; past that the queue is either empty or waiting on
    // something this helper cannot see
    for(int i = 0; i < rounds; ++i)
        QCoreApplication::processEvents(QEventLoop::AllEvents);
}

// ---- capability probes: premises the ENVIRONMENT grants, not the compile target ----

// A test's premise can be refused by the host it runs on: root ignores
// permission bits, ACL storage has none to set, symlink creation needs
// privilege, a /tmp mount hosts no trash. These probes are EMPIRICAL on
// purpose — each one attempts the premise on a throwaway and reports what
// the host actually did — because the fact they measure is the host's
// behavior, not its platform name: a Windows box in Developer Mode creates
// real symlinks, and root can sit under a Q_OS_UNIX too. A compile-time
// branch here would answer for a machine it never saw.
//
// ok=true means the premise is stageable; !ok carries the skip reason the
// caller raises in its own vocabulary (GTEST_SKIP here), the way
// deliverWindowKey returns false for the caller to report.
struct Capability {
    bool ok = false;
    QString reason;
};

inline std::filesystem::path nativePath(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::u8path(path.toUtf8().constData());
#endif
}

struct CrossDeviceTempDir {
    std::unique_ptr<QTemporaryDir> directory;
    QString reason;
};

// Observe the entry itself, including directories and links, without following
// its final symlink. A native rename preserves this identity.
inline std::optional<std::pair<quint64, quint64>> entryIdentity(const QString &path) {
#ifdef Q_OS_WIN
    const std::wstring native = nativePath(path).wstring();
    const HANDLE handle =
        CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if(handle == INVALID_HANDLE_VALUE)
        return std::nullopt;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(handle, &info) != 0;
    CloseHandle(handle);
    if(!ok)
        return std::nullopt;
    const quint64 index = (quint64(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    return std::pair<quint64, quint64>{info.dwVolumeSerialNumber, index};
#else
    struct stat info{};
    const std::filesystem::path native = nativePath(path);
    if(::lstat(native.c_str(), &info) != 0)
        return std::nullopt;
    return std::pair<quint64, quint64>{quint64(info.st_dev), quint64(info.st_ino)};
#endif
}

// Find a writable second filesystem, proving EXDEV with a native rename rather
// than inferring it from a mount name or from Qt's copy-capable rename.
inline CrossDeviceTempDir crossDeviceTempDir(const QString &sourceDirectory) {
    QTemporaryDir sourceProbe(QDir(sourceDirectory).filePath(QStringLiteral("cross-device-source-XXXXXX")));
    if(!sourceProbe.isValid())
        return {nullptr, QStringLiteral("could not stage the cross-device source probe")};
    QStringList candidates{qEnvironmentVariable("QIMGV_TEST_CROSS_DEVICE_DIR"), QStringLiteral("/dev/shm"),
                           QDir::tempPath()};
    const auto volumes = QStorageInfo::mountedVolumes();
    for(const QStorageInfo &storage : volumes) {
        if(storage.isReady() && !storage.isReadOnly())
            candidates.append(storage.rootPath());
    }
    candidates.removeDuplicates();
    int probeIndex = 0;
    for(const QString &base : std::as_const(candidates)) {
        if(base.isEmpty() || !QDir(base).exists())
            continue;
        auto destination = std::make_unique<QTemporaryDir>(QDir(base).filePath(QStringLiteral("impulse-exdev-XXXXXX")));
        if(!destination->isValid())
            continue;
        const QString from = sourceProbe.filePath(QStringLiteral("probe-%1").arg(probeIndex++));
        const QString to = destination->filePath(QStringLiteral("probe"));
        QFile probe(from);
        if(!probe.open(QIODevice::WriteOnly))
            return {nullptr, QStringLiteral("could not write the cross-device source probe")};
        probe.close();
        std::error_code error;
        std::filesystem::rename(nativePath(from), nativePath(to), error);
        if(error == std::errc::cross_device_link)
            return {std::move(destination), {}};
        if(!error) {
            QFile::remove(to);
            continue;
        }
        QFile::remove(from);
    }
    return {nullptr, QStringLiteral("no writable second filesystem returns a cross-device rename error")};
}

// The premise "a directory that refuses file creation". The probe stages
// 0x5555 on a throwaway and tries to create inside — and the WRITE is the
// only verdict, because Qt's setPermissions can answer true while the
// storage underneath maps the request to nothing.
inline Capability unwritableDirectories() {
    QTemporaryDir probe;
    if(!probe.isValid())
        return {false, QStringLiteral("no writable temp dir to probe permission bits in")};
    const QString dir = probe.filePath(QStringLiteral("ro"));
    if(!QDir().mkpath(dir))
        return {false, QStringLiteral("could not stage the permission-bit probe directory")};
    QFile::setPermissions(dir, QFile::Permissions(0x5555));
    const bool writable = QFile(dir + QStringLiteral("/probe.txt")).open(QIODevice::WriteOnly);
    QFile::setPermissions(dir, QFile::Permissions(0x7555));
    if(writable)
        return {false, QStringLiteral("permission bits cannot make a destination unwritable here (root ignores them; "
                                      "ACL storage has none)")};
    return {true, QString()};
}

// The premise "a file that refuses reopen-for-write". The read-only
// attribute refuses it on Windows; a 0600 file refuses it on POSIX; root
// reopens either — hence empirical, same as unwritableDirectories.
inline Capability readOnlyFiles() {
    QTemporaryDir probe;
    if(!probe.isValid())
        return {false, QStringLiteral("no writable temp dir to probe the read-only premise in")};
    const QString file = probe.filePath(QStringLiteral("ro.txt"));
    if(!QFile(file).open(QIODevice::WriteOnly))
        return {false, QStringLiteral("could not stage the read-only probe file")};
    QFile::setPermissions(file, QFile::Permissions(0x0400)); // ReadOwner
    const bool reopenable = QFile(file).open(QIODevice::WriteOnly);
    QFile::setPermissions(file, QFile::Permissions(0x0644));
    if(reopenable)
        return {false, QStringLiteral("permission bits cannot make a file read-only here (root ignores them)")};
    return {true, QString()};
}

// The premise "explicit permission bits are stored and read back": the
// private-store pins ask chmod semantics of the filesystem, and ACL storage
// answers flat 0666 for everything. Set-and-read-back is the honest
// question.
inline Capability modeBits() {
    QTemporaryDir probe;
    if(!probe.isValid())
        return {false, QStringLiteral("no writable temp dir to probe mode bits in")};
    const QString file = probe.filePath(QStringLiteral("bits.txt"));
    if(!QFile(file).open(QIODevice::WriteOnly))
        return {false, QStringLiteral("could not stage the mode-bit probe file")};
    const QFile::Permissions want = QFile::ReadOwner | QFile::WriteOwner;
    QFile::setPermissions(file, want);
    // POSIX chmod answers in BOTH representations Qt offers (Owner and its
    // User alias), so the read-back is compared with the alias bits stripped
    // — comparing raw equality would fail on the very platform the premise
    // holds on.
    const QFile::Permissions userAlias = QFile::ReadUser | QFile::WriteUser | QFile::ExeUser;
    if((QFileInfo(file).permissions() & ~userAlias) != want)
        return {false, QStringLiteral("mode bits are a POSIX fact; this store answers through ACLs")};
    return {true, QString()};
}

// The premise "moveToTrash succeeds on this mount": the trash is selected
// on the SOURCE's filesystem (top-level .Trash-<uid>, freedesktop spec), so
// whether the success path is runnable depends on the mount topology. The
// probe file is consumed by the probe itself — a success trashes it.
inline Capability trashOnThisMount(const QString &baseDir) {
    const QString probeFile = baseDir + QStringLiteral("/trash-capability-probe.txt");
    if(!QFile(probeFile).open(QIODevice::WriteOnly))
        return {false, QStringLiteral("could not stage the trash probe file in ") + baseDir};
    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::moveToTrash(probeFile, result);
    if(result != FileOpResult::SUCCESS)
        return {false, QStringLiteral("moveToTrash unavailable on this filesystem topology (no writable top-level "
                                      "trash for the fixture mount)")};
    return {true, QString()};
}

// Skip reasons stated once: four symlink skips lived in two binaries, two of
// them byte-identical, and the strings drifted the way duplicated strings
// do. The symlink sites keep their on-fixture probe (the link they create IS
// the fixture) and share only the wording.
inline constexpr const char *kSymlinkPrivilegeSkip =
    "cannot create real symlinks here (no privilege; Developer Mode off?)";

} // namespace coretest
