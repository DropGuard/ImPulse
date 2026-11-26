#pragma once

// The scheduling trail: one category per layer that decides whether work runs,
// is deferred, deduplicated, dropped or withheld. Off by default (QtInfoMsg),
// so production prints nothing and pays one category check per site.
//
//   QT_LOGGING_RULES="qimgv.sched.*.debug=true"   every layer
//   QT_LOGGING_RULES="qimgv.sched.nav.debug=true" one layer
//
// The test environment (TEST_ENV in src/tests/CMakeLists.txt) arms all of them
// with a message pattern carrying process time and thread id, so a test that
// fails once already holds the order of events that led there in its own
// output: ctest keeps every case's output, and verify-windows.sh brings the
// failing ones home. This is Qt's own logging, not a recorder of ours: the
// question it answers is "which decision dropped this request", which a
// sanitizer cannot see because nothing about it is a memory error.
//
// What gets a line: a decision with more than one outcome. What does not: the
// happy path of each job's body (decode times live in qimgv.perf.loader).

#include <QLoggingCategory>

Q_DECLARE_LOGGING_CATEGORY(lcSchedPool)   // qimgv.sched.pool: submit, pop, run, cancel-discard, drain
Q_DECLARE_LOGGING_CATEGORY(lcSchedLoader) // qimgv.sched.loader: dedup, flip window, stale result
Q_DECLARE_LOGGING_CATEGORY(lcSchedModel)  // qimgv.sched.model: withheld/stale frames, refused upgrades
Q_DECLARE_LOGGING_CATEGORY(lcSchedNav)    // qimgv.sched.nav: dwell scheduled / fired / superseded
