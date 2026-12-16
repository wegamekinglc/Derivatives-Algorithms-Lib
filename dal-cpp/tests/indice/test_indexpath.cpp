//
// Created by wegam on 2024/1/19.
//

#include <gtest/gtest.h>
#include <dal/indice/indexpath.hpp>
#include <dal/utilities/exceptions.hpp>
#include <limits>

using namespace Dal;

TEST(IndexTest, TestIndexPathHistorical) {
    IndexPathHistorical_ index_path;
    std::map<DateTime_, double> fixings;
    DateTime_ dt(Date_(2024, 1, 18), 0.5);
    fixings[dt] = 1.0;
    index_path.fixings_ = fixings;

    ASSERT_NEAR(index_path.FixInRangeProb(dt, std::make_pair<double, double>(0.0, 2.0), 0.0), 1.0, 1e-4);
    ASSERT_NEAR(index_path.FixInRangeProb(dt, std::make_pair<double, double>(3.0, 4.0), 0.0), 0.0, 1e-4);
}

TEST(IndexTest, TestHistoricalExtremaUseOnlyScheduledFixings) {
    const Date_ date(2024, 1, 18);
    const DateTime_ first(date, 10), second(date.AddDays(1), 10), end(date.AddDays(2), 10);
    const IndexPathHistorical_ history({{first, 60.0}, {DateTime_(date, 12), 1000.0}, {second, 40.0}, {end, -10.0}});
    const IndexPath_& path = history;

    ASSERT_DOUBLE_EQ(60.0, path.Extremum(true, first, end, 1.0, {0.0, 100.0}));
    ASSERT_DOUBLE_EQ(40.0, path.Extremum(false, first, end, 1.0, {0.0, 100.0}));
    ASSERT_DOUBLE_EQ(55.0, path.Extremum(true, first, end, 1.0, {45.0, 55.0}));
    ASSERT_DOUBLE_EQ(45.0, path.Extremum(false, first, end, 1.0, {45.0, 55.0}));
    ASSERT_DOUBLE_EQ(1.0, path.AllInRangeProb(first, end, {40.0, 60.0}, 1.0, 0.0));
    ASSERT_THROW((void)path.IndexPath_::Extremum(true, first, end, 1.0, {0.0, 100.0}), Exception_);
}

TEST(IndexTest, TestHistoricalMissingObservationsIncludingWeekends) {
    const DateTime_ friday(Date_(2024, 1, 19)), monday(Date_(2024, 1, 22)), end(Date_(2024, 1, 23));
    const IndexPathHistorical_ history({{friday, 60.0}, {monday, 40.0}});
    const IndexPathHistorical_ empty;

    ASSERT_THROW((void)empty.Extremum(false, friday, end, 1.0, {0.0, 100.0}), Exception_);
    ASSERT_THROW((void)empty.AllInRangeProb(friday, end, {0.0, 100.0}, 1.0, 0.0), Exception_);
    ASSERT_THROW((void)history.Extremum(true, friday, end, 1.0, {0.0, 100.0}), Exception_);
    ASSERT_THROW((void)history.FixInRangeProb(DateTime_(Date_(2024, 1, 20)), {0.0, 100.0}, 0.0), Exception_);
    ASSERT_THROW((void)history.AllInRangeProb(friday, end, {0.0, 50.0}, 1.0, 0.0), Exception_);
    ASSERT_DOUBLE_EQ(40.0, history.Extremum(false, friday, end, 3.0, {0.0, 100.0}));
}

TEST(IndexTest, TestHistoricalIntradayGridAndInvalidWindows) {
    const DateTime_ start(Date::Maximum()), noon(Date::Maximum(), 12), end(Date::Maximum(), 18);
    const IndexPathHistorical_ history({{start, -1.0}, {noon, -5.0}});

    ASSERT_DOUBLE_EQ(-1.0, history.Extremum(true, start, end, 0.5, {-10.0, 0.0}));
    ASSERT_DOUBLE_EQ(0.25, history.AllInRangeProb(start, end, {-4.0, -2.0}, 0.5, 2.0));
    ASSERT_THROW((void)history.Extremum(true, noon, noon, 1.0, {0.0, 1.0}), Exception_);
    ASSERT_THROW((void)history.AllInRangeProb(end, noon, {0.0, 1.0}, 1.0, 0.0), Exception_);
    ASSERT_THROW((void)history.Extremum(true, start, end, 0.0, {0.0, 1.0}), Exception_);
    ASSERT_THROW((void)history.Extremum(true, noon, end, 1e-300, {0.0, 1.0}), Exception_);
    ASSERT_THROW((void)history.Extremum(true, noon, end, 1.0, {1.0, 0.0}), Exception_);
    ASSERT_THROW((void)history.AllInRangeProb(start, end, {0.0, 1.0}, std::numeric_limits<double>::infinity(), 0.0), Exception_);
    const IndexPathHistorical_ invalid({{start, std::numeric_limits<double>::quiet_NaN()}});
    ASSERT_THROW((void)invalid.Extremum(true, start, end, 1.0, {0.0, 1.0}), Exception_);
}
