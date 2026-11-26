// The one entry point of every GoogleTest binary in this tree.
//
// Fifteen binaries used to carry their own copy of the same five lines
// (offscreen platform, the application object, InitGoogleTest, RUN_ALL_TESTS),
// and two of them grew a different application type or a pre-run step on the
// side. Test-wide setup therefore had no home: arming a logging category or a
// watchdog for "every test" meant editing fifteen files and hoping none was
// missed. It lives here now, once (the scheduling trail below is the first
// such setup); the OBJECT library it is built as
// makes a second gtest main a link error.
//
// A binary that needs work before its tests run registers a
// ::testing::Environment at namespace scope
// (`const auto *env = ::testing::AddGlobalTestEnvironment(new X);`), which is
// GoogleTest's documented hook for a shared main. engine_stack_main.cpp is the
// example.
//
// QApplication for every binary, including the ones that construct no widget:
// the action registry carries QActions, and QAction resolves its private-class
// factory through QGuiApplicationPrivate::self, so a bare QCoreApplication
// segfaults on the first action. QApplication is the superset; the offscreen
// platform keeps every run headless.
#include <QApplication>
#include <QLoggingCategory>

#include <gtest/gtest.h>

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    // The scheduling trail (utils/schedlog.h), on in every test, with process
    // time and thread id: a case that fails once already holds the order of
    // its decisions in its own output, so the first failure is diagnosable and
    // a stress loop is not the instrument. QT_LOGGING_RULES and
    // QT_MESSAGE_PATTERN still override both, by Qt's own precedence. The
    // pattern changes how a line prints, never what a message handler
    // receives, so tests that capture warnings see the same text.
    QLoggingCategory::setFilterRules(QStringLiteral("qimgv.sched.*.debug=true"));
    qSetMessagePattern(QStringLiteral("%{time process} t%{threadid} %{if-category}%{category}: %{endif}%{message}"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
