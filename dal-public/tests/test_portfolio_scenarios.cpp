#include <gtest/gtest.h>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/portfolioscenarios.hpp>
#include <dal-public/src/quotescenarios.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2025, 1, 15), END(2026, 1, 15);

    ScenarioPortfolio_ Portfolio() {
        ScenarioPortfolio_ result;
        result.market_.valuationTime_ = DateTime_(TODAY, 9);
        result.market_.resultCurrency_ = Ccy_("USD");
        result.market_.curveComponents_["usd"] = DiscountLogDFNew("usd", "USD", {TODAY, END}, {0.0, -0.02});
        RateLegConvention_ leg;
        leg.paymentFrequency_ = PeriodLength_("1M");
        leg.businessDayConvention_ = leg.paymentConvention_ = BizDayConvention_("Unadjusted");
        RateIndexConvention_ index;
        index.forecastTenor_ = leg.paymentFrequency_;
        const FixedFloatTradeTerms_ terms{100'000.0, 0.05, true, leg, leg, index, {"USD-1M", 11, 0}, "usd", "usd"};
        result.swaps_.push_back({"swap", RateInstrumentType_("IRS"), TODAY, Date_(2025, 1, 30), Date_(2025, 4, 30), Ccy_("USD"),
                                 IrsTradeTerms_{terms}});
        result.options_.push_back({"put", Ccy_("USD"), {OptionType_("PUT"), 100.0, {END}}, NewBSModelData("BS", 100.0, 0.2, 0.05, 0.0)});
        return result;
    }

    void CheckBatchPrices(int count, double strike, double vol, int daysToExpiry = 365) {
        SCOPED_TRACE(testing::Message() << "count=" << count << " vol=" << vol << " days=" << daysToExpiry);
        const Date_ today(2026, 1, 15);
        const auto expiry = today.AddDays(daysToExpiry);
        QuoteScenarioPortfolio_ book;
        auto& portfolio = book.positions_;
        portfolio.market_.valuationTime_ = DateTime_(today, 9);
        portfolio.market_.resultCurrency_ = Ccy_("USD");
        Vector_<ScenarioShift_> shifts;
        Vector_<QuoteShift_> quoteShifts;
        for (int i = 0; i < count; ++i) {
            const auto id = "opt" + String::FromInt(i);
            const auto model = NewBSModelData("BS", strike - 1.0, vol, 0.0, 0.0);
            portfolio.options_.push_back({id, Ccy_("USD"), {OptionType_(i % 2 ? "PUT" : "CALL"), strike, {expiry}}, model});
            const SpotShift_ shift{id, 1.0, 1.0};
            shifts.push_back(shift);
            quoteShifts.push_back(shift);
        }

        const auto check = [&](const auto& batch, const auto& single) {
            ASSERT_EQ(batch.size(), 2u);
            ASSERT_EQ(single.trades_.size(), portfolio.options_.size());
            ASSERT_EQ(batch[0].trades_.size(), single.trades_.size());
            for (size_t i = 0; i < single.trades_.size(); ++i) {
                SCOPED_TRACE(i);
                const auto& actual = batch[0].trades_[i];
                const auto& expected = single.trades_[i];
                ASSERT_TRUE(actual.value_) << actual.error_;
                ASSERT_TRUE(expected.value_) << expected.error_;
                ASSERT_NEAR(*actual.value_, *expected.value_, 1e-11);
            }
        };
        // A single scenario would bypass batch pricing.
        ASSERT_NO_FATAL_FAILURE(check(RevaluePortfolioBatch(portfolio, {shifts, {}}), RevaluePortfolio(portfolio, shifts)));
        ASSERT_NO_FATAL_FAILURE(check(RevaluePortfolioWithRefitBatch(book, {quoteShifts, {}}), RevaluePortfolioWithRefit(book, quoteShifts)));
    }
} // namespace

TEST(PortfolioScenarioTest, TestRevalueInOrderAndReconcile) {
    const auto portfolio = Portfolio();
    const Vector_<ScenarioShift_> shifts = {SpotShift_{"put", 1.0, 10.0}, LogDiscountShift_{"usd", END, -0.01}, SpotShift_{"put", 0.8, 0.0}};
    const auto report = RevaluePortfolio(portfolio, shifts);
    ASSERT_FALSE(report.firstOrder_);
    ASSERT_FALSE(report.recalibrated_);
    ASSERT_FALSE(report.retrained_);
    ASSERT_EQ(report.steps_.size(), 3u);
    ASSERT_DOUBLE_EQ(report.steps_[1].before_, -0.02);
    ASSERT_DOUBLE_EQ(report.steps_[2].before_, 110.0);
    ASSERT_DOUBLE_EQ(report.steps_[2].after_, 88.0);
    ASSERT_EQ(report.trades_.size(), 2u);
    const auto& swap = report.trades_[0];
    const auto& option = report.trades_[1];
    ASSERT_TRUE(swap.change_) << swap.error_;
    ASSERT_TRUE(option.change_) << option.error_;
    auto bumped = portfolio.market_;
    bumped.curveComponents_["usd"] = DiscountLogDFNew("usd", "USD", {TODAY, END}, {0.0, -0.03});
    ASSERT_NEAR(*swap.value_, PriceRateTrade(portfolio.swaps_[0], bumped).pv_, 1e-9);
    ASSERT_DOUBLE_EQ(*swap.base_, PriceRateTrade(portfolio.swaps_[0], portfolio.market_).pv_);
    ASSERT_GT(*option.change_, 0.0);
    ASSERT_DOUBLE_EQ(report.changesByCurrency_.at("USD"), *swap.change_ + *option.change_);
    const auto replay = RevaluePortfolio(report.base_, {shifts[2], shifts[0]});
    ASSERT_DOUBLE_EQ(replay.steps_[1].after_, 90.0);
    ASSERT_LT(*replay.trades_[1].value_, *option.value_);
    ASSERT_DOUBLE_EQ(*replay.trades_[0].change_, 0.0);
}

TEST(PortfolioScenarioTest, TestFirstOrderMatchesSmallFullRevaluation) {
    const auto portfolio = Portfolio();
    const Vector_<ScenarioShift_> shifts = {SpotShift_{"put", 1.0, -1e-4}, LogDiscountShift_{"usd", END, -1e-7}};
    const auto estimate = EstimatePortfolioChange(portfolio, shifts);
    const auto full = RevaluePortfolio(portfolio, shifts);
    ASSERT_TRUE(estimate.firstOrder_);
    ASSERT_EQ(estimate.trades_.size(), 2u);
    for (size_t i = 0; i < 2; ++i) {
        ASSERT_TRUE(estimate.trades_[i].change_) << estimate.trades_[i].error_;
        ASSERT_TRUE(full.trades_[i].change_) << full.trades_[i].error_;
        ASSERT_NEAR(*estimate.trades_[i].change_, *full.trades_[i].change_, 1e-8);
    }
}

TEST(PortfolioScenarioTest, TestIsolateFailuresAndRejectInvalidShifts) {
    auto portfolio = Portfolio();
    portfolio.options_[0].currency_ = Ccy_("EUR");
    portfolio.swaps_[0].startDate_ = Date_(2024, 12, 30);
    const auto report = RevaluePortfolio(portfolio, {SpotShift_{"put", 0.95, 0.0}});
    ASSERT_FALSE(report.trades_[0].change_);
    ASSERT_FALSE(report.trades_[0].error_.empty());
    ASSERT_TRUE(report.trades_[1].change_);
    ASSERT_EQ(report.changesByCurrency_.count("USD"), 0u);
    ASSERT_EQ(report.changesByCurrency_.count("EUR"), 1u);
    portfolio.options_[0].currency_ = Ccy_("USD");
    ASSERT_TRUE(RevaluePortfolio(portfolio, {}).changesByCurrency_.empty());
    ASSERT_THROW((void)RevaluePortfolio(portfolio, {LogDiscountShift_{"usd", TODAY, 0.01}}), Exception_);
    ASSERT_THROW((void)RevaluePortfolio(portfolio, {SpotShift_{"unknown", 1.0, 0.01}}), Exception_);
    portfolio.options_[0].id_ = "swap";
    ASSERT_THROW((void)RevaluePortfolio(portfolio, {}), Exception_);
}

TEST(PortfolioScenarioTest, TestBatchRevalueAndFirstOrderMatchPerScenarioAndIsolateErrors) {
    const auto portfolio = Portfolio();
    Vector_<Vector_<ScenarioShift_>> scenarios;
    for (int i = -4; i <= 4; ++i) {
        Vector_<ScenarioShift_> shifts;
        if (i != 0)
            shifts.push_back(SpotShift_{"put", 1.0 + 0.02 * i, 0.0});
        if (i % 2 == 0 && i != 0)
            shifts.push_back(LogDiscountShift_{"usd", END, -0.002 * i});
        scenarios.push_back(std::move(shifts));
    }

    ASSERT_TRUE(RevaluePortfolioBatch(portfolio, {}).empty());
    ASSERT_TRUE(EstimatePortfolioChangeBatch(portfolio, {}).empty());

    const auto batchFull = RevaluePortfolioBatch(portfolio, scenarios);
    const auto batchFirst = EstimatePortfolioChangeBatch(portfolio, scenarios);
    ASSERT_EQ(batchFull.size(), scenarios.size());
    ASSERT_EQ(batchFirst.size(), scenarios.size());

    for (size_t s = 0; s < scenarios.size(); ++s) {
        const auto refFull = RevaluePortfolio(portfolio, scenarios[s]);
        const auto refFirst = EstimatePortfolioChange(portfolio, scenarios[s]);
        ASSERT_EQ(batchFull[s].steps_.size(), refFull.steps_.size());
        ASSERT_EQ(batchFull[s].trades_.size(), refFull.trades_.size());
        ASSERT_EQ(batchFirst[s].trades_.size(), refFirst.trades_.size());
        for (size_t t = 0; t < refFull.trades_.size(); ++t) {
            ASSERT_TRUE(batchFull[s].trades_[t].change_);
            ASSERT_DOUBLE_EQ(*batchFull[s].trades_[t].base_, *refFull.trades_[t].base_);
            ASSERT_NEAR(*batchFull[s].trades_[t].value_, *refFull.trades_[t].value_, 1e-12);
            ASSERT_NEAR(*batchFull[s].trades_[t].change_, *refFull.trades_[t].change_, 1e-12);
            ASSERT_TRUE(batchFirst[s].trades_[t].change_);
            ASSERT_DOUBLE_EQ(*batchFirst[s].trades_[t].base_, *refFirst.trades_[t].base_);
            ASSERT_NEAR(*batchFirst[s].trades_[t].change_, *refFirst.trades_[t].change_, 1e-12);
        }
        ASSERT_NEAR(batchFull[s].changesByCurrency_.at("USD"), refFull.changesByCurrency_.at("USD"), 1e-12);
        ASSERT_NEAR(batchFirst[s].changesByCurrency_.at("USD"), refFirst.changesByCurrency_.at("USD"), 1e-12);
    }

    auto broken = portfolio;
    broken.options_[0].currency_ = Ccy_("EUR");
    broken.swaps_[0].startDate_ = Date_(2024, 12, 30);
    const Vector_<Vector_<ScenarioShift_>> errScenarios = {{SpotShift_{"put", 0.95, 0.0}}, {SpotShift_{"put", 1.05, 0.0}}};
    const auto brokenBatch = RevaluePortfolioBatch(broken, errScenarios);
    ASSERT_EQ(brokenBatch.size(), 2u);
    for (size_t s = 0; s < 2; ++s) {
        ASSERT_FALSE(brokenBatch[s].trades_[0].change_);
        ASSERT_FALSE(brokenBatch[s].trades_[0].error_.empty());
        ASSERT_TRUE(brokenBatch[s].trades_[1].change_);
        ASSERT_EQ(brokenBatch[s].changesByCurrency_.count("USD"), 0u);
        ASSERT_EQ(brokenBatch[s].changesByCurrency_.count("EUR"), 1u);
    }
    ASSERT_THROW((void)RevaluePortfolioBatch(portfolio, {{}, {SpotShift_{"unknown", 1.0, 0.01}}}), Exception_);
}

TEST(PortfolioScenarioTest, TestBatchBoundaries) {
    for (int count : {1, 3, 4, 5, 7, 8, 9})
        for (double vol : {0.0, 0.2})
            ASSERT_NO_FATAL_FAILURE(CheckBatchPrices(count, 100.0, vol));
}

TEST(PortfolioScenarioTest, TestSmallPositiveVolatility) {
    ASSERT_NO_FATAL_FAILURE(CheckBatchPrices(1, 100'000.0, 1e-14));
    ASSERT_NO_FATAL_FAILURE(CheckBatchPrices(9, 100'000.0, 1e-14));
}

TEST(PortfolioScenarioTest, TestSmallStandardDeviationAtShortExpiry) {
    ASSERT_NO_FATAL_FAILURE(CheckBatchPrices(9, 100'000.0, 1e-13, 1));
}

TEST(PortfolioScenarioTest, TestLargeBatchSimdOptionsMatchSingleScenario) {
    auto portfolio = Portfolio();
    portfolio.options_.push_back({"call_atm", Ccy_("USD"), {OptionType_("CALL"), 100.0, {END}}, NewBSModelData("BS", 100.0, 0.22, 0.05, 0.01)});
    portfolio.options_.push_back({"call_otm", Ccy_("USD"), {OptionType_("CALL"), 115.0, {TODAY.AddDays(180)}}, NewBSModelData("BS", 100.0, 0.28, 0.04, 0.0)});
    portfolio.options_.push_back({"put_itm", Ccy_("USD"), {OptionType_("PUT"), 110.0, {END}}, NewBSModelData("BS", 100.0, 0.18, 0.03, 0.02)});
    portfolio.options_.push_back({"put_zero_vol", Ccy_("USD"), {OptionType_("PUT"), 105.0, {END}}, NewBSModelData("BS", 100.0, 0.0, 0.05, 0.0)});

    Vector_<Vector_<ScenarioShift_>> scenarios;
    for (int s = 0; s < 24; ++s) {
        const double mult = 0.80 + 0.02 * s;
        Vector_<ScenarioShift_> shifts{
            SpotShift_{"put", mult, 0.0},
            SpotShift_{"call_atm", mult, 1.5},
            SpotShift_{"call_otm", mult, -1.0},
            SpotShift_{"put_itm", mult, 0.0},
            SpotShift_{"put_zero_vol", mult, 0.0},
        };
        if (s % 3 == 0)
            shifts.push_back(LogDiscountShift_{"usd", END, -0.001 * (s - 12)});
        scenarios.push_back(std::move(shifts));
    }

    const auto batch = RevaluePortfolioBatch(portfolio, scenarios);
    ASSERT_EQ(batch.size(), scenarios.size());
    for (size_t s = 0; s < scenarios.size(); ++s) {
        const auto single = RevaluePortfolio(portfolio, scenarios[s]);
        ASSERT_EQ(batch[s].trades_.size(), single.trades_.size());
        for (size_t t = 0; t < single.trades_.size(); ++t) {
            ASSERT_TRUE(batch[s].trades_[t].change_);
            ASSERT_NEAR(*batch[s].trades_[t].value_, *single.trades_[t].value_, 1e-11) << "s=" << s << " t=" << t;
            ASSERT_NEAR(*batch[s].trades_[t].change_, *single.trades_[t].change_, 1e-11) << "s=" << s << " t=" << t;
        }
        ASSERT_NEAR(batch[s].changesByCurrency_.at("USD"), single.changesByCurrency_.at("USD"), 1e-10) << "s=" << s;
    }
}
