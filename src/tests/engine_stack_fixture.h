// Engine stack integration tests. This is the layer that has no Rust-side
// coverage (it is Qt event-loop behavior) and no other test -- it exists because
// bridge debugging by printf/strace was the slowest iteration loop in the project.
//
// Ownership rule: business semantics live in Rust tests; this suite owns the
// Qt-side integration -- async delivery through the event loop, signal ordering,
// rescan convergence.
//
// Suites that use an engine own their bridge. Temporary slots survive resets
// and are removed with the isolated home after bridges and worker pools stop.
#pragma once

#include "components/loadpolicycapture.h"
#include <cstring>
#include <utility>

#include <QDeadlineTimer> // the convergence deadline in assertMirrorMatchesEngineExport
#include <QtEndian>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QImageIOHandler>
#include <QPainter>
#include <QRegularExpression>
#include <QScreen>
#include <QStandardPaths>
#include "components/directorymanager/directorymanager.h"
#include "components/directorymanager/enginebridge.h"
#include "components/scaler/scaler.h"
#include "components/scaler/scalerrequest.h"
#include "components/directorymodel.h"
#include "components/cache/cache.h"
#include "components/thumbnailer/thumbnailer.h"
#include "sourcecontainers/documentinfo.h"
#include "sourcecontainers/image.h"
#include "utils/folderend.h"
#include "utils/imagelib.h"
#include "utils/filelog.h"
#include "utils/imagefactory.h"
#include "utils/randomizer.h"
#include "stack_test_helpers.h"
#include "testhelpers.h"
#include "qimgv_engine.h"

#include "directorymanager_test_peer.h"

class EngineStackFixture {
  public:
    explicit EngineStackFixture(const QString &domain) : m_fixtureBase(QDir(m_home.path()).filePath(domain)) {
        if(!QDir().mkpath(m_fixtureBase))
            qFatal("cannot create the fixture root: %s", qPrintable(m_fixtureBase));
        qRegisterMetaType<std::shared_ptr<Image>>("std::shared_ptr<Image>");
        qRegisterMetaType<ScalerRequest>("ScalerRequest");
    }

    // qFatal, not an assertion macro: this fixture is compiled into suites on
    // both frameworks, and QVERIFY reports to a QTest result object that gtest
    // never reads (silent green). A fixture that cannot write its own files has
    // no test to report into — stop, loudly, with the path named.
    void makeFile(const QString &name) {
        writeTestFile(m_fixtureDir + "/" + name, "x");
    }

    // Each slot gets a fresh directory without deleting and recreating a path
    // that this fixture's bridge may still be watching.
    void resetFixture() {
        QTemporaryDir slot(m_fixtureBase + "/slot-XXXXXX");
        if(!slot.isValid())
            qFatal("fixture cannot create a directory under %s", qPrintable(m_fixtureBase));
        m_fixtureDir = slot.path();
        // Keep old slots while a watcher may still use them; m_home removes
        // the entire tree after the suite's bridges and worker pools stop.
        slot.setAutoRemove(false);
        makeFile("img1.jpg");
        makeFile("img2.jpg");
        makeFile("img10.jpg");
        makeFile("skip.txt");
        if(!QDir(m_fixtureDir).mkdir("subdir"))
            qFatal("fixture cannot create %s/subdir", qPrintable(m_fixtureDir));
    }

    // the load environment for factory calls: tests run on their own thread,
    // so capturing from settings here is the legal side of R4's line
    LoadPolicy loadPolicy() const {
        return captureLoadPolicy();
    }

    QSize offscreenScreenPixels() {
        QScreen *screen = QApplication::primaryScreen();
        Q_ASSERT(screen != nullptr); // the offscreen platform always provides one
        return screen->size() * screen->devicePixelRatio();
    }

    bool writeBigImage(const QString &path, const QString &format, const QSize &size) {
        return makeImageFile(path, size, format.toStdString().c_str());
    }

    std::shared_ptr<Image> spyImage(const QSignalSpy &spy, int row) {
        return spy.at(row).at(0).value<std::shared_ptr<Image>>();
    }

    // Open and wait until the listing the bridge reports belongs to this
    // directory. The engine keeps serving its previous listing until the new
    // scan lands, so a count alone can be satisfied by an earlier open on the
    // same bridge.
    void openListed(EngineBridge &bridge, const QString &dir, int sortMode = 0, bool hidden = false) {
        QSignalSpy listed(&bridge, &EngineBridge::dirListed);
        if(!bridge.openDir(dir, sortMode, hidden))
            qFatal("openListed: engine refused %s", qPrintable(dir));
        if(bridge.listedDirectory() != dir && !listed.wait(10000))
            qFatal("openListed: %s never listed (last: %s)", qPrintable(dir), qPrintable(bridge.listedDirectory()));
        if(bridge.listedDirectory() != dir)
            qFatal("openListed: listed %s, wanted %s", qPrintable(bridge.listedDirectory()), qPrintable(dir));
    }

    // The folder before/after `dir` in its parent, as the engine publishes it:
    // opens `dir` on `dm` and waits for the neighbours, which are read after
    // the listing. A marker string instead of a path says which wait failed.
    static QString siblingOf(DirectoryManager &dm, const QString &dir, bool forward) {
        if(!dm.setDirectory(dir))
            return QStringLiteral("<open refused>");
        if(!QTest::qWaitFor(
               [&dm] {
                   return dm.siblingsKnown();
               },
               10000))
            return QStringLiteral("<neighbours never arrived>");
        return dm.adjacentDirectory(forward);
    }

    // "and nothing else arrives" needs a bound, not a sleep: the loader keeps a
    // path in its task table until the reply has been delivered on this thread,
    // so an idle loader means no queued loadFinished is still on its way. The
    // sleeps this replaces (600ms "a second tier would have arrived by now")
    // passed by luck whenever the machine was fast and failed by luck otherwise.
    void waitLoaderIdle(DirectoryModel &model) {
        // qWaitFor, not QTRY_VERIFY: the macro's failure path reports to QTest's
        // result object, which does not exist under gtest — it would time out
        // and say nothing. This fixture serves suites on both frameworks.
        if(!QTest::qWaitFor(
               [&] {
                   return !model.loaderBusy();
               },
               10000))
            qFatal("waitLoaderIdle: the loader never went idle");
    }

    // THE mirror contract, as a predicate: the mirror's vectors are the engine's
    // export, order included — same entries, same positions. Tells whether they
    // agree and, when they do not, names the disagreement, because a count that
    // differs says "the mirror is wrong", which is not actionable, while the two
    // lists say which entry the mirror never heard about.
    // One snapshot, named. The export carries the listing version it was taken
    // at, and the mirror reports the version it has applied; equal means the
    // rows being compared are that export's rows. A resync landing between the
    // two reads makes the numbers differ, which reads as "not settled yet" and
    // lets the caller's retry loop wait — there is no window to guess about and
    // no need to compare two exports byte for byte.
    bool mirrorMatchesEngineExport(EngineBridge &bridge, DirectoryManager &dm, QString &diff) {
        EngineBridge::Snapshot snapshot;
        if(!bridge.readSnapshot(snapshot)) {
            diff = QStringLiteral("snapshot export failed");
            return false;
        }
        if(dm.appliedRevision() != snapshot.revision) {
            diff = QStringLiteral("the mirror is at revision %1, the engine at %2")
                       .arg(dm.appliedRevision())
                       .arg(snapshot.revision);
            return false;
        }
        const auto &files = snapshot.files;
        const auto &dirs = snapshot.dirs;
        auto joinNames = [](const std::vector<EngineBridge::EngineEntry> &entries) {
            QStringList out;
            for(const auto &e : entries)
                out << e.name;
            return out.join(QLatin1Char(' '));
        };
        auto joinMirrorFileNames = [&dm]() {
            QStringList out;
            for(unsigned long i = 0; i < dm.fileCount(); ++i)
                out << dm.fileNameAt(int(i));
            return out.join(QLatin1Char(' '));
        };
        auto fail = [&](const QString &what) {
            diff = QStringLiteral("%1 — engine: %2 files [%3] / mirror: %4 files [%5]")
                       .arg(what)
                       .arg(int(files.size()))
                       .arg(joinNames(files))
                       .arg(int(dm.fileCount()))
                       .arg(joinMirrorFileNames());
            return false;
        };
        if(files.size() != dm.fileCount())
            return fail(QStringLiteral("file count"));
        if(dirs.size() != dm.dirCount())
            return fail(QStringLiteral("dir count"));
        for(size_t i = 0; i < files.size(); ++i) {
            if(dm.filePathAt(static_cast<int>(i)) != files[i].path)
                return fail(QStringLiteral("file row %1").arg(int(i)));
        }
        for(size_t i = 0; i < dirs.size(); ++i) {
            if(dm.dirPathAt(static_cast<int>(i)) != dirs[i].path)
                return fail(QStringLiteral("dir row %1").arg(int(i)));
        }
        return true;
    }

    // Convergence is the moment the contract speaks about, so this waits for it.
    // The pump that moves an event from the engine's queue into the mirror's
    // vectors runs on the Qt event loop, and isSettled() says nothing about that
    // queue — it reports the mirrored directory, the applied sort and the absence
    // of a resync — so a pull taken the instant it turns true compares the
    // engine's now against the mirror's then. Any check that a mutation *did not*
    // produce some event needs that wait to mean anything, and a mirror that stops
    // projecting the engine still fails, after the deadline, with both listings in
    // the message.
    void assertMirrorMatchesEngineExport(EngineBridge &bridge, DirectoryManager &dm) {
        QString diff;
        bool agrees = mirrorMatchesEngineExport(bridge, dm, diff);
        QDeadlineTimer deadline(10000);
        while(!agrees && !deadline.hasExpired()) {
            QTest::qWait(20);
            agrees = mirrorMatchesEngineExport(bridge, dm, diff);
        }
        if(!agrees)
            qFatal("mirror disagrees with the engine listing:\n%s", qPrintable(diff));
    }

  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    QString m_fixtureBase;
    QString m_fixtureDir;
};
