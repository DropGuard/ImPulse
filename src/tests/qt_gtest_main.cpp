// Shared GoogleTest entry point. The OBJECT library makes another main a link
// error. Suite-wide setup can use ::testing::AddGlobalTestEnvironment.
//
// QApplication for every binary, including the ones that construct no widget:
// the action registry carries QActions, and QAction resolves its private-class
// factory through QGuiApplicationPrivate::self, so a bare QCoreApplication
// segfaults on the first action. QApplication is the superset; the offscreen
// platform keeps every run headless.
#include <QApplication>
#include <QLoggingCategory>

#include <gtest/gtest.h>

#include <cstdio>
#include <memory>

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    const bool diagnose = !qEnvironmentVariableIsEmpty("QIMGV_EXIT_DIAGNOSTICS");
    auto app = std::make_unique<QApplication>(argc, argv);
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
    const int result = RUN_ALL_TESTS();
    if(diagnose) {
        std::fputs("EXIT_DIAGNOSTIC tests_returned\nEXIT_DIAGNOSTIC application_destructor_begin\n", stderr);
        std::fflush(stderr);
    }
    app.reset();
    if(diagnose) {
        std::fputs("EXIT_DIAGNOSTIC application_destructor_complete\n", stderr);
        std::fflush(stderr);
    }
    return result;
}
