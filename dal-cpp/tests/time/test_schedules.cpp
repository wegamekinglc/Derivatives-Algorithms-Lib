//
// Created by wegam on 2022/10/2.
//

#include <gtest/gtest.h>
#include <dal/platform/platform.hpp>

#include <dal/math/cell.hpp>
#include <dal/time/schedules.hpp>
#include <dal/time/holidays.hpp>
#include <dal/time/dateincrement.hpp>

using namespace Dal;

TEST(SchedulesTest, TestMonthlyRollRetainsAnchorAcrossFebruary) {
    const Date_ start(2025, 1, 30);
    const Date_ end(2025, 4, 30);
    const Schedule_ expected{start, Date_(2025, 2, 28), Date_(2025, 3, 30), end};
    for (const auto& rule : {DateGeneration_("Forward"), DateGeneration_("Backward")}) {
        ASSERT_EQ(MakeSchedule(start, end, PeriodLength_("1M"), Holidays::None(), rule, BizDayConvention_("Unadjusted")), expected);
        ASSERT_EQ(DateGenerate(start, end, Date::ParseIncrement("1M"), rule), expected);
    }
}

TEST(SchedulesTest, TestShortMonthlyStubsAreRecognizedAtEitherEnd) {
    const Date_ start(2025, 1, 28);
    const Date_ end(2025, 4, 30);
    const auto& none = Holidays::None();
    for (const auto& rule : {DateGeneration_("Forward"), DateGeneration_("Backward")}) {
        const auto periods = MakeSchedulePeriods(start, end, PeriodLength_("1M"), none, 0, none, 0, none, rule);
        ASSERT_EQ(periods.size(), 4U);
        for (size_t i = 0; i < periods.size(); ++i) {
            ASSERT_EQ(periods[i].isStub_, i == (rule == DateGeneration_::Value_::Forward ? 3U : 0U));
            ASSERT_EQ(periods[i].dayCountContext_->couponMonths_, 1);
        }
    }
}

TEST(SchedulesTest, TestClippedRegularRollResumesOriginalDayAndRetainsTenor) {
    const auto& none = Holidays::None();
    const auto periods = MakeSchedulePeriods(Date_(2023, 11, 30), Date_(2024, 5, 30), PeriodLength_("3M"), none);
    ASSERT_EQ(periods.size(), 2U);
    ASSERT_EQ(periods.front().unadjustedEnd_, Date_(2024, 2, 29));
    for (const auto& period : periods) {
        ASSERT_FALSE(period.isStub_);
        ASSERT_EQ(period.dayCountContext_->couponMonths_, 3);
    }
    const auto clipped = MakeSchedulePeriods(Date_(2024, 8, 30), Date_(2025, 2, 28), PeriodLength_("6M"), none);
    ASSERT_EQ(clipped.size(), 1U);
    ASSERT_FALSE(clipped.front().isStub_);
    ASSERT_EQ(clipped.front().dayCountContext_->couponMonths_, 6);
    const auto leap = DateGenerate(Date_(2024, 2, 29), Date_(2028, 2, 29), Date::ParseIncrement("1Y"));
    ASSERT_EQ(leap.size(), 5U);
    ASSERT_EQ(leap[1], Date_(2025, 2, 28));
    ASSERT_EQ(leap.back(), Date_(2028, 2, 29));
}

TEST(SchedulesTest, TestEndOfMonthDependsOnTheAnchorOnly) {
    const auto monthEnds = [](const Date_& start, const Date_& end, bool preserve) {
        return MakeSchedule(start, end, PeriodLength_("1M"), Holidays::None(), DateGeneration_("Forward"), BizDayConvention_("Unadjusted"), preserve);
    };
    const Date_ feb(2025, 2, 28);
    const Date_ apr(2025, 4, 30);
    ASSERT_EQ(monthEnds(feb, apr, true), Schedule_({feb, Date_(2025, 3, 31), apr}));
    ASSERT_EQ(monthEnds(feb, apr, false), Schedule_({feb, Date_(2025, 3, 28), Date_(2025, 4, 28), apr}));
    const Date_ jan(2025, 1, 30);
    ASSERT_EQ(monthEnds(jan, apr, true), Schedule_({jan, feb, Date_(2025, 3, 30), apr}));
}

TEST(SchedulesTest, TestScheduleStopsAtSupportedDateBounds) {
    const auto& none = Holidays::None();
    const BizDayConvention_ unadjusted("Unadjusted");
    const auto front = Date::Minimum();
    const auto back = Date::Maximum();
    for (const int day : {5, 6}) {
        const Date_ start(2149, 5, day);
        const auto periods = MakeSchedulePeriods(start, back, PeriodLength_("1M"), none, 0, none, 0, none, DateGeneration_("Forward"),
                                                 unadjusted, unadjusted);
        ASSERT_EQ(periods.size(), 1U);
        ASSERT_EQ(periods[0].unadjustedEnd_, back);
        ASSERT_EQ(periods[0].isStub_, day == 6);
        ASSERT_EQ(CouponMonths(start, back), 1);
    }
    const DateGeneration_ backward("Backward");
    ASSERT_EQ(DateGenerate(front, Date_(1970, 2, 1), Date::ParseIncrement("1M"), backward).size(), 2U);
    ASSERT_EQ(DateGenerate(front, front.AddDays(3), Date::ParseIncrement("1W"), backward).size(), 2U);
    ASSERT_EQ(DateGenerate(back.AddDays(-3), back, Date::ParseIncrement("1CD")).size(), 4U);
}

TEST(SchedulesTest, TestScheduleRequiresStrictProgressAndOrderedDates) {
    const Date_ start(2025, 1, 30);
    const Date_ end(2025, 4, 30);
    const auto monthly = Date::ParseIncrement("1M");
    ASSERT_THROW(DateGenerate(start, start, monthly), Exception_);
    ASSERT_THROW(DateGenerate(end, start, monthly), Exception_);
    ASSERT_THROW(DateGenerate(Date_(), end, monthly), Exception_);
    ASSERT_THROW(DateGenerate(start, end, {}), Exception_);
    ASSERT_THROW(DateGenerate(start, end, Date::ParseIncrement("0M")), Exception_);
    ASSERT_THROW(DateGenerate(start, end, Date::ParseIncrement("0CD"), DateGeneration_("Backward")), Exception_);
    ASSERT_THROW(DateGenerate(start, end, Date::ParseIncrement("EOM")), Exception_);
    ASSERT_EQ(Date::ParseIncrement("0M")->FwdFrom(start), start);
}

TEST(SchedulesTest, TestDateGenerate) {
    Date_ start(2021, 10, 1);
    Date_ maturity(2022, 10, 2);
    Handle_<Date::Increment_> tenor = Date::ParseIncrement("3M");

    auto calculated = DateGenerate(start, maturity, tenor, DateGeneration_("Forward"));
    ASSERT_EQ(calculated.size(), 6);
    Vector_<Date_> expected = {Date_(2021, 10, 1),
                               Date_(2022, 1, 1),
                               Date_(2022, 4, 1),
                               Date_(2022, 7, 1),
                               Date_(2022, 10, 1),
                               Date_(2022, 10, 2)};
    ASSERT_EQ(calculated, expected);

    calculated = DateGenerate(start, maturity, tenor, DateGeneration_("Backward"));
    ASSERT_EQ(calculated.size(), 6);
    expected = {Date_(2021, 10, 1),
                Date_(2021, 10, 2),
                Date_(2022, 1, 2),
                Date_(2022, 4, 2),
                Date_(2022, 7, 2),
                Date_(2022, 10, 2)};
    ASSERT_EQ(calculated, expected);
}

TEST(SchedulesTest, TestDayCountContextsSurviveScheduleDestructionAndCopies) {
    const auto retainContexts = []() {
        const auto periods =
            MakeSchedulePeriods(Date_(2024, 1, 31), Date_(2025, 3, 17), PeriodLength_("3M"), Holidays_(""), 2, Holidays_(""), 2, Holidays_(""),
                                DateGeneration_("Forward"), BizDayConvention_("ModifiedFollowing"), BizDayConvention_("ModifiedFollowing"), true);
        Vector_<Handle_<DayBasis::Context_>> contexts;
        for (const auto& period : periods)
            contexts.push_back(period.dayCountContext_);
        return contexts;
    };
    auto contexts = retainContexts();
    ASSERT_EQ(contexts.size(), 5);
    const auto first = contexts.front();
    const auto last = contexts.back();
    contexts.clear();
    ASSERT_FALSE(first->isLast_);
    ASSERT_EQ(first->nominalStart_, Date_(2024, 1, 31));
    ASSERT_EQ(first->nominalEnd_, Date_(2024, 4, 30));
    ASSERT_EQ(first->couponMonths_, 3);
    ASSERT_TRUE(last->isLast_);
    ASSERT_EQ(last->nominalEnd_, Date_(2025, 3, 17));
    ASSERT_NEAR(DayBasis_("ACT_365L")(first->nominalStart_, first->nominalEnd_, first.get()), 90.0 / 366.0, 1.0e-10);
}

TEST(SchedulesTest, TestMakeScheduleWithHolidays) {
    Date_ start(2021, 10, 1);
    Cell_ maturity = Cell_(Date_(2022, 10, 1));
    Holidays_ hols(Holidays::None());
    Handle_<Date::Increment_> tenor = Date::ParseIncrement("3M");

    auto calculated = MakeSchedule(start, maturity, hols, tenor);
    ASSERT_EQ(calculated.size(), 5);
    Vector_<Date_> expected = {Date_(2021, 10, 1),
                               Date_(2022, 1, 3),
                               Date_(2022, 4, 1),
                               Date_(2022, 7, 1),
                               Date_(2022, 10, 3)};
    ASSERT_EQ(calculated, expected);
}

TEST(SchedulesTest, TestMakeScheduleSupportsModifiedFollowing) {
    const Date_ start(2024, 8, 30);
    const Date_ maturity(2025, 2, 28);
    const Holidays_ hols(Holidays::None());

    const auto calculated = MakeSchedule(start,
                                         maturity,
                                         PeriodLength_("1M"),
                                         hols,
                                         DateGeneration_("Forward"),
                                         BizDayConvention_("ModifiedFollowing"));
    Vector_<Date_> expected = {
        Date_(2024, 8, 30),
        Date_(2024, 9, 30),
        Date_(2024, 10, 30),
        Date_(2024, 11, 29),
        Date_(2024, 12, 30),
        Date_(2025, 1, 30),
        Date_(2025, 2, 28),
    };
    ASSERT_EQ(calculated, expected);
    ASSERT_EQ(calculated[3], Date_(2024, 11, 29));
}

TEST(SchedulesTest, TestAdjustSupportsPreceding) {
    const Holidays_ hols(Holidays::None());
    ASSERT_EQ(Holidays::Adjust(hols, Date_(2024, 12, 1), BizDayConvention_("Preceding")),
              Date_(2024, 11, 29));
}

TEST(SchedulesTest, TestBizDayConventionPreservesExistingOrdinals) {
    ASSERT_EQ(static_cast<int>(BizDayConvention_::Value_::ModifiedFollowing), 2);
    ASSERT_EQ(static_cast<int>(BizDayConvention_::Value_::Preceding), 3);
}

TEST(SchedulesTest, TestMakeSchedulePeriodsBuildsFixingPaymentAndDayCountContext) {
    const Date_ start(2024, 1, 31);
    const Date_ maturity(2024, 7, 31);
    const Holidays_ hols(Holidays::None());
    const auto periods = MakeSchedulePeriods(start,
                                             maturity,
                                             PeriodLength_("3M"),
                                             hols,
                                             2,
                                             hols,
                                             2,
                                             hols,
                                             DateGeneration_("Forward"),
                                             BizDayConvention_("ModifiedFollowing"),
                                             BizDayConvention_("ModifiedFollowing"),
                                             true);
    ASSERT_EQ(periods.size(), 2);
    ASSERT_EQ(periods.front().accrualStart_, Date_(2024, 1, 31));
    ASSERT_EQ(periods.front().accrualEnd_, Date_(2024, 4, 30));
    ASSERT_EQ(periods.front().fixingDate_, Date_(2024, 1, 29));
    ASSERT_EQ(periods.front().paymentDate_, Date_(2024, 5, 2));
    ASSERT_FALSE(periods.front().isStub_);
    ASSERT_TRUE(periods.front().dayCountContext_);
    ASSERT_EQ(periods.front().dayCountContext_->nominalStart_, Date_(2024, 1, 31));
    ASSERT_EQ(periods.front().dayCountContext_->nominalEnd_, Date_(2024, 4, 30));
    ASSERT_EQ(periods.front().dayCountContext_->couponMonths_, 3);
}
