#pragma once

// The GoogleTest half of the test suite's vocabulary.
//
// Qt6::Test stays linked — QSignalSpy, QTest::qWait, qWaitForWindowExposed and
// keyClick have no gtest equivalent — but its ASSERTION macros must never be
// used in a gtest translation unit. That is not a style rule:
//
//   QVERIFY / QCOMPARE / QTRY_* / QFAIL write their verdict to QTest's own
//   result object, which only exists inside QTest::qExec. Under a gtest main
//   that object is absent, so a failing QVERIFY reports nothing and executes
//   a bare `return;` — which in a TEST_F body is an ordinary return, and gtest
//   records the case as PASSED.
//
// Measured, not assumed: QVERIFY(false), QTRY_VERIFY_WITH_TIMEOUT(false, 200)
// and QTest::qFail(...) each printed [ OK ] and exited 0 inside a TEST_F.
//
// The poison below makes that class of silent green a compile error. It is the
// only mechanism here that cannot be forgotten: a file that includes <QTest>
// for its tools and then reaches for an assertion dies at compile time, with
// the macro named.
// The specific headers, not the module: clazy's no-module-include names the
// module form, and only these facilities are used here (qWaitFor and
// qWaitForWindow* live in qtestcase.h, the input synthesis in the other two).
#include <QtTest/qtestcase.h>
#include <QtTest/qtestkeyboard.h>
#include <QtTest/qtestmouse.h>

#undef QVERIFY
#undef QVERIFY2
#undef QCOMPARE
#undef QFAIL
#undef QSKIP
#undef QEXPECT_FAIL
#undef QTRY_VERIFY
#undef QTRY_VERIFY2
#undef QTRY_COMPARE
#undef QTRY_VERIFY_WITH_TIMEOUT
#undef QTRY_VERIFY2_WITH_TIMEOUT
#undef QTRY_COMPARE_WITH_TIMEOUT

#pragma GCC poison QVERIFY QVERIFY2 QCOMPARE QFAIL QSKIP QEXPECT_FAIL QTRY_VERIFY QTRY_VERIFY2 QTRY_COMPARE QTRY_VERIFY_WITH_TIMEOUT QTRY_VERIFY2_WITH_TIMEOUT QTRY_COMPARE_WITH_TIMEOUT

#include <gtest/gtest.h>

#include <QString>
#include <ostream>

// QString has no operator<< for std::ostream, so a bare EXPECT_EQ on one prints
// "N-byte object" — the one value a failing comparison most needs to show.
inline void PrintTo(const QString &s, std::ostream *os) {
    *os << '"' << s.toStdString() << '"';
}

// The asynchronous vocabulary, in gtest terms. QTest::qWaitFor pumps the event
// loop until the predicate holds or the deadline expires and returns whether it
// did — unlike QTRY_*, it reports nothing on its own, so the assertion is ours.
//
// ASSERT_* rather than EXPECT_*: a timed-out wait means the state the rest of
// the test observes never arrived, so continuing would assert against whatever
// happened to be there.
// Each macro is ONE statement that ends in the gtest assertion itself, so a
// caller streams context onto it exactly as onto EXPECT_TRUE:
//
//   EXPECT_TRY_TRUE_TIMEOUT(selection().count() == 2, 10000) << "precondition broken";
//
// The do/while(false) form these had could not take a message, and that is
// why 80 waits were hand-expanded into a block with a `qt_test_held` flag and
// a generic "the condition did not hold" string instead. The leading switch is
// gtest's own dangling-else blocker (GTEST_AMBIGUOUS_ELSE_BLOCKER_); the
// if-with-initializer scopes the wait's result to the statement.
#define QIMGV_TRY_WAIT_(cond, timeout_ms)                                                                              \
    QTest::qWaitFor(                                                                                                   \
        [&]() {                                                                                                        \
            return bool(cond);                                                                                         \
        },                                                                                                             \
        (timeout_ms))

#define ASSERT_TRY_TRUE_TIMEOUT(expr, timeout_ms)                                                                      \
    switch(0)                                                                                                          \
    case 0:                                                                                                            \
    default:                                                                                                           \
        if(const bool _qt_ok = QIMGV_TRY_WAIT_(expr, timeout_ms); false) {                                             \
        } else                                                                                                         \
            ASSERT_TRUE(_qt_ok) << "timed out after " << (timeout_ms) << "ms waiting for: " #expr "; "

#define ASSERT_TRY_TRUE(expr) ASSERT_TRY_TRUE_TIMEOUT(expr, 5000)

// Polls equality, then asserts the settled value: the wait alone cannot say
// WHICH side was wrong, and the comparison is what a failure needs to show.
#define ASSERT_TRY_EQ_TIMEOUT(actual, expected, timeout_ms)                                                            \
    switch(0)                                                                                                          \
    case 0:                                                                                                            \
    default:                                                                                                           \
        if((void)QIMGV_TRY_WAIT_((actual) == (expected), timeout_ms); false) {                                         \
        } else                                                                                                         \
            ASSERT_EQ((actual), (expected)) << "timed out after " << (timeout_ms) << "ms; "

#define ASSERT_TRY_EQ(actual, expected) ASSERT_TRY_EQ_TIMEOUT(actual, expected, 5000)

// The non-fatal twins, for a wait whose failure the test can still learn from.
#define EXPECT_TRY_TRUE_TIMEOUT(expr, timeout_ms)                                                                      \
    switch(0)                                                                                                          \
    case 0:                                                                                                            \
    default:                                                                                                           \
        if(const bool _qt_ok = QIMGV_TRY_WAIT_(expr, timeout_ms); false) {                                             \
        } else                                                                                                         \
            EXPECT_TRUE(_qt_ok) << "timed out after " << (timeout_ms) << "ms waiting for: " #expr "; "

#define EXPECT_TRY_EQ_TIMEOUT(actual, expected, timeout_ms)                                                            \
    switch(0)                                                                                                          \
    case 0:                                                                                                            \
    default:                                                                                                           \
        if((void)QIMGV_TRY_WAIT_((actual) == (expected), timeout_ms); false) {                                         \
        } else                                                                                                         \
            EXPECT_EQ((actual), (expected)) << "timed out after " << (timeout_ms) << "ms; "
