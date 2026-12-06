// The runtime harness proves that timed-out replacement waits report the
// deadline, retain streamed context, and obey their fatal/non-fatal contract.
// QTest assertion poisoning is a separate compile-time check in gtest_qt.h.
#include "gtest_qt.h"
#include <gtest/gtest-spi.h>
#include <QTimer>
#include <QApplication>
#include <string>

namespace {
struct FailedWaitCase {
    const char *name;
    void (*run)(bool &);
    bool fatal;
    const char *context;
};

void expectTrueTimeout(bool &continued) {
    EXPECT_TRY_TRUE_TIMEOUT(false, 10) << "ctx-true";
    continued = true;
}
void expectEqTimeout(bool &continued) {
    EXPECT_TRY_EQ_TIMEOUT(1, 2, 10) << "ctx-eq";
    continued = true;
}
void assertTrueTimeout(bool &continued) {
    ASSERT_TRY_TRUE_TIMEOUT(false, 10) << "ctx-assert";
    continued = true;
}
void assertEqTimeout(bool &continued) {
    ASSERT_TRY_EQ_TIMEOUT(1, 2, 10) << "ctx-assert-eq";
    continued = true;
}
} // namespace

class HarnessFailedWait : public ::testing::TestWithParam<FailedWaitCase> {};

TEST_P(HarnessFailedWait, ReportsDeadlineContextAndFatality) {
    const auto &testCase = GetParam();
    ::testing::TestPartResultArray failures;
    bool continued = false;
    {
        ::testing::ScopedFakeTestPartResultReporter reporter(
            ::testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &failures);
        testCase.run(continued);
    }
    ASSERT_EQ(failures.size(), 1);
    const auto &failure = failures.GetTestPartResult(0);
    EXPECT_EQ(failure.type(),
              testCase.fatal ? ::testing::TestPartResult::kFatalFailure : ::testing::TestPartResult::kNonFatalFailure);
    const std::string message = failure.message();
    EXPECT_NE(message.find("timed out after"), std::string::npos);
    EXPECT_NE(message.find(testCase.context), std::string::npos);
    EXPECT_EQ(continued, !testCase.fatal);
}

INSTANTIATE_TEST_SUITE_P(Macros, HarnessFailedWait,
                         ::testing::Values(FailedWaitCase{"ExpectTrue", expectTrueTimeout, false, "ctx-true"},
                                           FailedWaitCase{"ExpectEq", expectEqTimeout, false, "ctx-eq"},
                                           FailedWaitCase{"AssertTrue", assertTrueTimeout, true, "ctx-assert"},
                                           FailedWaitCase{"AssertEq", assertEqTimeout, true, "ctx-assert-eq"}),
                         [](const ::testing::TestParamInfo<FailedWaitCase> &caseInfo) {
                             return caseInfo.param.name;
                         });

// One statement, safe under an unbraced if/else: the else must bind to the
// caller's if, not to an if inside the macro (gtest's own blocker shape).
TEST(HarnessSanity, aWaitIsOneStatementUnderAnUnbracedIfElse) {
    bool elseRan = false;
    const bool takeIf = false;
    if(takeIf)
        EXPECT_TRY_TRUE_TIMEOUT(true, 10) << "never";
    else
        elseRan = true;
    EXPECT_TRUE(elseRan) << "the caller's else bound to the macro's internals";
}

// The success path stays silent — otherwise every passing wait would be a
// failure, which is the opposite mistake and just as hard to notice.
TEST(HarnessSanity, ATRYTIMEOUTSucceedsWhenTheConditionHolds) {
    ASSERT_TRY_TRUE_TIMEOUT(true, 50);
    ASSERT_TRY_EQ_TIMEOUT(7, 7, 50);
    // and it really polls: the condition becomes true only on a later turn of
    // the event loop, which a single check would miss
    bool later = false;
    QObject context; // the 3-arg form: the lambda dies with its context
    QTimer::singleShot(20, &context, [&later] {
        later = true;
    });
    ASSERT_TRY_TRUE_TIMEOUT(later, 2000);
}
