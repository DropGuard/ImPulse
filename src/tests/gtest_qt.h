#pragma once

// Use Qt Test for events and waits only. Its assertions report to QTest::qExec,
// so a failure under GoogleTest can return early and silently pass the case.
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

// Pump events until the condition holds or the deadline expires. Use ASSERT for
// prerequisites and EXPECT for independent observations. Keep the GoogleTest
// assertion last so callers can append context with <<. The switch guards else.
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
