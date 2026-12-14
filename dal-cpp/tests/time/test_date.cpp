//
// Created by Cheng Li on 2018/2/2.
//

#include <gtest/gtest.h>
#include <limits>
#include <dal/platform/strict.hpp>
#include <dal/time/date.hpp>
#include <dal/utilities/exceptions.hpp>

using Dal::Date_;
using namespace Dal::Date;


TEST(DateTest, TestNullDate) {
    Date_ dt;
    ASSERT_FALSE(dt.IsValid());
}

TEST(DateTest, TestWithYMDDate) {
    short yyyy = 2017;
    short mm = 12;
    short dd = 31;

    Date_ dt(yyyy, mm, dd);
    ASSERT_EQ(Year(dt), yyyy);
    ASSERT_EQ(Month(dt), mm);
    ASSERT_EQ(Day(dt), dd);
}

TEST(DateTest, TestDateCopy) {
    Date_ src(2017, 1, 1);
    Date_ dst(src);

    ASSERT_EQ(src, dst);
}

TEST(DateTest, TestDateCopyOperator) {
    Date_ src(2017, 1, 1);
    Date_ dst;
    dst = src;

    ASSERT_EQ(src, dst);
}

TEST(DateTest, TestDateAddDays) {
    Date_ src(2017, 1, 1);
    Date_ dst1 = src.AddDays(1);
    ASSERT_EQ(Date_(2017, 1, 2), dst1);

    Date_ dst2 = src.AddDays(-1);
    ASSERT_EQ(Date_(2016, 12, 31), dst2);
}

TEST(DateTest, TestDateSelfAdd) {
    Date_ src(2017, 1, 1);
    ++src;
    ASSERT_EQ(Date_(2017, 1, 2), src);
}

TEST(DateTest, TestDateSelfSub) {
    Date_ src(2017, 1, 1);
    --src;
    ASSERT_EQ(Date_(2016, 12, 31), src);
}

TEST(DateTest, TestDateUnEqual) {
    Date_ lhs(2018, 1, 1);
    Date_ rhs(2017, 1, 1);
    ASSERT_TRUE(lhs != rhs);
}

TEST(DateTest, TestDateLess) {
    Date_ lhs(2017, 12, 31);
    Date_ rhs(2018, 1, 1);
    ASSERT_TRUE(lhs < rhs);
}

TEST(DateTest, TestDateGreater) {
    Date_ lhs(2018, 1, 1);
    Date_ rhs(2017, 12, 31);
    ASSERT_TRUE(lhs > rhs);
}

TEST(DateTest, TestDateLessEqual) {
    Date_ lhs(2017, 12, 31);
    Date_ rhs(2018, 1, 1);
    ASSERT_TRUE(lhs <= rhs);
    ASSERT_TRUE(rhs <= rhs);
}

TEST(DateTest, TestDateGreaterEqual) {
    Date_ lhs(2018, 1, 1);
    Date_ rhs(2017, 12, 31);
    ASSERT_TRUE(lhs >= rhs);
    ASSERT_TRUE(rhs >= rhs);
}

TEST(DateTest, TestDateSub) {
    Date_ lhs(2016, 2, 28);
    Date_ rhs(2016, 3, 1);
    ASSERT_EQ(rhs - lhs, 2);

    lhs = Date_(2018, 2, 28);
    rhs = Date_(2018, 3, 1);
    ASSERT_EQ(rhs - lhs, 1);
}

TEST(DateTest, TestDateNumericValue) {
    Date_  src(2017, 1, 1);
    ASSERT_DOUBLE_EQ(NumericValueOf(src), 42736.);
}

TEST(DateTest, TestDayOfWeek) {
    Date_ src(2018, 2, 3);
    ASSERT_EQ(DayOfWeek(src), 6);

    src = Date_(2018, 2, 4);
    ASSERT_EQ(DayOfWeek(src), 0);
}

TEST(DateTest, TestIsWeekEnd) {
    Date_ src(2018, 2, 3);
    ASSERT_TRUE(IsWeekEnd(src));

    src = Date_(2018, 2, 5);
    ASSERT_FALSE(IsWeekEnd(src));

    src = Date_(2023, 5, 8);
    ASSERT_FALSE(IsWeekEnd(src));
}

TEST(DateTest, TestFromExcel) {
    int serial = 46435;
    auto src = FromExcel(serial);

    ASSERT_EQ(src, Date_(2027, 2, 17));
}

TEST(DateTest, TestToExcel) {
    Date_ src(2027, 2, 17);
    auto serial = ToExcel(src);

    ASSERT_EQ(serial, 46435);
}

TEST(DateTest, TestToString) {
    Date_ src(2017, 12, 3);
    auto str = ToString(src);

    ASSERT_EQ(str, "2017-12-03");
}

TEST(DateTest, TestDateMinimum) {
    const auto src = Minimum();
    ASSERT_EQ(src, Date_(1970, 1, 1));
}


TEST(DateTest, TestDateMaximum) {
    const auto src = Maximum();
    ASSERT_EQ(src, Date_(2149, 6, 5));
    ASSERT_TRUE(src.IsValid());
}

TEST(DateTest, TestEndOfMonth) {
    Date_ src(2016, 2, 28);
    ASSERT_EQ(EndOfMonth(src), Date_(2016, 2, 29));

    src = Date_(2018, 2, 28);
    ASSERT_EQ(EndOfMonth(src), Date_(2018, 2, 28));
}

TEST(DateTest, TestAddMonths) {
    Date_ src(2017, 2, 28);
    auto dst = AddMonths(src, 13);
    ASSERT_EQ(dst, Date_(2018, 3, 28));

    dst = AddMonths(src, -2);
    ASSERT_EQ(dst, Date_(2016, 12, 28));
}

TEST(DateTest, TestAddMonthsWithoutEOM) {
    Date_ src(2017, 2, 28);
    auto dst = AddMonths(src, 1);
    ASSERT_EQ(dst, Date_(2017, 3, 28));
}

TEST(DateTest, TestAddMonthsWithEOM) {
    Date_ src(2017, 2, 28);
    auto dst = AddMonths(src, 1, true);
    ASSERT_EQ(dst, Date_(2017, 3, 31));
}

TEST(DateTest, TestExcelRoundTripFarFuture) {
    // Regression test for ExcelDateFromYMD: years where (yy+4900) % 100 >= 34
    // (e.g. 2034-2099, 2134-2199, ...) previously produced a serial one day too small.
    // Verify that a representative far-future date round-trips correctly.
    const Date_ src(2076, 5, 5);
    const int serial = ToExcel(src);
    const Date_ roundTripped = FromExcel(serial);
    ASSERT_EQ(roundTripped, src);
    ASSERT_EQ(ToString(src), "2076-05-05");
}

TEST(DateTest, TestInvalidDayOfMonthThrows) {
    ASSERT_THROW(Date_(2023, 2, 30), Dal::Exception_);
    ASSERT_THROW(Date_(2023, 2, 29), Dal::Exception_);
    ASSERT_THROW(Date_(2023, 4, 31), Dal::Exception_);
    ASSERT_THROW(Date_(1900, 2, 29), Dal::Exception_);
    ASSERT_THROW(Date_(2100, 2, 29), Dal::Exception_);
}

TEST(DateTest, TestValidLeapDayDoesNotThrow) {
    ASSERT_NO_THROW(Date_(2024, 2, 29));
    ASSERT_NO_THROW(Date_(2000, 2, 29));
    ASSERT_EQ(Date_(2024, 2, 29).AddDays(1), Date_(2024, 3, 1));
}

TEST(DateTest, TestOutOfRangeYMDThrows) {
    ASSERT_THROW(Date_(2023, 13, 1), Dal::Exception_);
    ASSERT_THROW(Date_(2023, 0, 1), Dal::Exception_);
    ASSERT_THROW(Date_(2023, 1, 0), Dal::Exception_);
    ASSERT_THROW(Date_(2023, 1, 32), Dal::Exception_);
    ASSERT_THROW(Date_(1899, 12, 31), Dal::Exception_);
    ASSERT_THROW(Date_(2200, 1, 1), Dal::Exception_);
}

TEST(DateTest, TestSupportedRangeEdges) {
    ASSERT_THROW(Date_(1969, 12, 31), Dal::Exception_);
    ASSERT_THROW(Date_(1965, 6, 30), Dal::Exception_);
    ASSERT_NO_THROW(Date_(1970, 1, 1));
    ASSERT_EQ(Date_(1970, 1, 1), Minimum());

    ASSERT_NO_THROW(Date_(2149, 5, 22));
    ASSERT_NO_THROW(Date_(2149, 6, 5));
    ASSERT_THROW(Date_(2149, 6, 6), Dal::Exception_);
    ASSERT_THROW(Date_(2149, 7, 1), Dal::Exception_);
    ASSERT_THROW(Date_(2160, 1, 1), Dal::Exception_);
    ASSERT_EQ(ToString(Date_(2149, 6, 5)), "2149-06-05");
}

TEST(DateTest, TestInvalidDateArithmeticRejects) {
    Date_ invalid;
    ASSERT_FALSE(invalid.IsValid());
    ASSERT_THROW((void)invalid.AddDays(1), Dal::Exception_);
    ASSERT_THROW(++invalid, Dal::Exception_);
    ASSERT_THROW(--invalid, Dal::Exception_);
}

TEST(DateTest, TestAddDaysRejectsOverflow) {
    ASSERT_THROW((void)Minimum().AddDays(-1), Dal::Exception_);
    ASSERT_THROW((void)Minimum().AddDays(-2), Dal::Exception_);
    ASSERT_THROW((void)Maximum().AddDays(1), Dal::Exception_);
    ASSERT_THROW((void)Minimum().AddDays(65535), Dal::Exception_);
    ASSERT_THROW((void)Date_(2024, 1, 1).AddDays(std::numeric_limits<int>::max()), Dal::Exception_);
    ASSERT_THROW((void)Date_(2024, 1, 1).AddDays(std::numeric_limits<int>::min()), Dal::Exception_);

    ASSERT_EQ(Minimum().AddDays(65534), Maximum());
    ASSERT_EQ(Maximum().AddDays(-65534), Minimum());
    ASSERT_EQ(Date_(2024, 1, 1).AddDays(0), Date_(2024, 1, 1));
}

TEST(DateTest, TestIncrementDecrementRejectOverflow) {
    auto last = Maximum();
    ASSERT_THROW(++last, Dal::Exception_);
    ASSERT_EQ(last, Maximum());

    auto first = Minimum();
    ASSERT_THROW(--first, Dal::Exception_);
    ASSERT_EQ(first, Minimum());

    auto beforeLast = Date_(2149, 6, 4);
    ASSERT_EQ(++beforeLast, Maximum());
    auto afterFirst = Date_(1970, 1, 2);
    ASSERT_EQ(--afterFirst, Minimum());
}

TEST(DateTest, TestEndOfMonthAtUpperBound) {
    ASSERT_EQ(EndOfMonth(Date_(2149, 5, 10)), Date_(2149, 5, 31));
    ASSERT_THROW(EndOfMonth(Date_(2149, 6, 1)), Dal::Exception_);
    ASSERT_EQ(EndOfMonth(Date_(2024, 12, 15)), Date_(2024, 12, 31));
}

TEST(DateTest, TestDaysInMonth) {
    ASSERT_EQ(DaysInMonth(2024, 2), 29);
    ASSERT_EQ(DaysInMonth(2023, 2), 28);
    ASSERT_EQ(DaysInMonth(2100, 2), 28);
    ASSERT_EQ(DaysInMonth(2000, 2), 29);
    ASSERT_EQ(DaysInMonth(2149, 6), 30);
    ASSERT_EQ(DaysInMonth(2023, 12), 31);
    ASSERT_THROW(DaysInMonth(2023, 0), Dal::Exception_);
    ASSERT_THROW(DaysInMonth(2023, 13), Dal::Exception_);
}
