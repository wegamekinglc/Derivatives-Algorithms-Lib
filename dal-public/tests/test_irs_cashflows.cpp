#include <gtest/gtest.h>

#include <cmath>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/curvepricing.hpp>
#include <dal/platform/initall.hpp>

namespace {
    Dal::RateTradeDefinition_ MonthlyIrs(bool payFixed = true) {
        using namespace Dal;
        RateLegConvention_ leg;
        leg.paymentFrequency_ = PeriodLength_("1M");
        leg.businessDayConvention_ = leg.paymentConvention_ = BizDayConvention_("Unadjusted");
        RateIndexConvention_ index;
        index.forecastTenor_ = leg.paymentFrequency_;
        const FixedFloatTradeTerms_ terms{100'000'000.0, 0.05, payFixed, leg, leg, index, {"USD-1M", 11, 0}, "usd", "usd"};
        return {"monthly",   RateInstrumentType_("IRS"), Date_(2025, 1, 15), Date_(2025, 1, 30), Date_(2025, 4, 30),
                Ccy_("USD"), IrsTradeTerms_{terms}};
    }

    Dal::RatePricingMarket_ MonthlyMarket(const Dal::DateTime_& valuation) {
        Dal::RatePricingMarket_ market;
        market.valuationTime_ = valuation;
        market.resultCurrency_ = Dal::Ccy_("EUR");
        market.curveComponents_["usd"] = Dal::DiscountLogDFNew("usd", "USD", {valuation.Date(), valuation.Date().AddDays(365)}, {0.0, -0.0205});
        return market;
    }
} // namespace

TEST(CurvePricingPublicTest, TestExplainIrsCashflowsAcrossFebruary) {
    using namespace Dal;
    const auto market = MonthlyMarket(DateTime_(Date_(2025, 1, 15), 9));
    const Date_ dates[] = {Date_(2025, 1, 30), Date_(2025, 2, 28), Date_(2025, 3, 30), Date_(2025, 4, 30)};
    const int offsets[] = {15, 44, 74, 105};
    for (const bool payFixed : {true, false}) {
        const auto trade = MonthlyIrs(payFixed);
        const auto rows = ExplainIrsCashflows(trade, market);
        ASSERT_EQ(rows.size(), 6u);
        double total = 0.0;
        for (int i = 0; i < 6; ++i) {
            const auto& row = rows[i];
            const int k = i % 3;
            const bool fixed = i < 3;
            const double accrual = (offsets[k + 1] - offsets[k]) / 365.0;
            const double df = std::exp(-0.0205 * offsets[k + 1] / 365.0);
            const double rate = fixed ? 0.05 : std::expm1(0.0205 * accrual) / accrual;
            const double amount = (fixed == payFixed ? -1.0 : 1.0) * 100'000'000.0 * rate * accrual;
            ASSERT_EQ(row.leg_, fixed ? "FIXED" : "FLOAT");
            ASSERT_EQ(row.period_, k + 1);
            ASSERT_EQ(row.currency_, Ccy_("USD"));
            ASSERT_EQ(row.unadjustedStart_, dates[k]);
            ASSERT_EQ(row.unadjustedEnd_, dates[k + 1]);
            ASSERT_EQ(row.accrualStart_, dates[k]);
            ASSERT_EQ(row.accrualEnd_, dates[k + 1]);
            ASSERT_EQ(row.paymentDate_, dates[k + 1]);
            ASSERT_FALSE(row.isStub_);
            ASSERT_DOUBLE_EQ(row.accrualFactor_, accrual);
            ASSERT_EQ(row.rateSource_, fixed ? "CONTRACT" : "PROJECTED");
            ASSERT_EQ(row.fixingTime_.has_value(), !fixed);
            if (!fixed)
                ASSERT_EQ(row.fixingTime_, DateTime_(dates[k], 11));
            ASSERT_NEAR(row.rate_.value(), rate, 1e-12);
            ASSERT_NEAR(row.amount_.value(), amount, 1e-7);
            ASSERT_NEAR(row.discountFactor_, df, 1e-14);
            ASSERT_NEAR(row.pv_.value(), amount * df, 1e-7);
            total += row.pv_.value();
        }
        const auto ordinary = PriceRateTrade(trade, market);
        const auto prepared = PreparedRateTrades_({trade}).Price(market);
        ASSERT_TRUE(ordinary.succeeded_) << ordinary.error_;
        ASSERT_TRUE(prepared[0].succeeded_) << prepared[0].error_;
        ASSERT_NEAR(total, ordinary.pv_, 1e-8);
        ASSERT_NEAR(total, prepared[0].pv_, 1e-8);
    }
}

TEST(CurvePricingPublicTest, TestExplainIrsFixingAtValuationAndMissingHistory) {
    using namespace Dal;
    const auto trade = MonthlyIrs();
    const DateTime_ fixing(trade.startDate_, 11);
    auto market = MonthlyMarket(fixing);
    ASSERT_EQ(ExplainIrsCashflows(trade, market)[3].rateSource_, "PROJECTED");
    market.fixings_.reset(new MarketFixingSnapshot_({{"USD-1M", {{fixing, 0.0}}}}));
    for (const int hour : {10, 11, 12}) {
        market.valuationTime_ = DateTime_(trade.startDate_, hour);
        const auto rows = ExplainIrsCashflows(trade, market);
        ASSERT_EQ(rows.size(), 6u);
        ASSERT_EQ(rows[3].rateSource_, hour < 11 ? "PROJECTED" : "FIXING");
        if (hour >= 11) {
            ASSERT_EQ(rows[3].rate_, 0.0);
            ASSERT_EQ(rows[3].amount_, 0.0);
            ASSERT_EQ(rows[3].pv_, 0.0);
        }
        double total = 0.0;
        for (const auto& row : rows)
            total += row.pv_.value();
        ASSERT_NEAR(total, PriceRateTrade(trade, market).pv_, 1e-8);
        ASSERT_NEAR(total, PreparedRateTrades_({trade}).Price(market)[0].pv_, 1e-8);
    }

    market.valuationTime_ = DateTime_(Date_(2025, 3, 1), 9);
    const auto rows = ExplainIrsCashflows(trade, market);
    ASSERT_EQ(rows.size(), 4u);
    const auto& missing = rows[2];
    ASSERT_EQ(missing.leg_, "FLOAT");
    ASSERT_EQ(missing.period_, 2);
    ASSERT_EQ(missing.indexName_, "USD-1M");
    ASSERT_EQ(missing.fixingTime_, DateTime_(Date_(2025, 2, 28), 11));
    ASSERT_EQ(missing.rateSource_, "MISSING_HISTORICAL_FIXING");
    ASSERT_FALSE(missing.rate_);
    ASSERT_FALSE(missing.amount_);
    ASSERT_FALSE(missing.pv_);
    ASSERT_TRUE(rows[3].pv_);
    ASSERT_FALSE(PriceRateTrade(trade, market).succeeded_);
    ASSERT_FALSE(PreparedRateTrades_({trade}).Price(market)[0].succeeded_);
}

TEST(CurvePricingPublicTest, TestExplainIrsFrontAndBackStubs) {
    using namespace Dal;
    auto trade = MonthlyIrs();
    trade.maturityDate_ = Date_(2025, 4, 17);
    auto& terms = std::get<IrsTradeTerms_>(trade.terms_);
    terms.value_.fixedLeg_.paymentFrequency_ = PeriodLength_("3M");
    const auto market = MonthlyMarket(DateTime_(trade.tradeDate_, 9));
    for (const bool backward : {true, false}) {
        terms.generation_ = DateGeneration_(backward ? "Backward" : "Forward");
        const auto rows = ExplainIrsCashflows(trade, market);
        ASSERT_EQ(rows.size(), 4u);
        ASSERT_TRUE(rows[0].isStub_);
        ASSERT_EQ(rows[1].isStub_, backward);
        ASSERT_FALSE(rows[2].isStub_);
        ASSERT_EQ(rows[3].isStub_, !backward);
        ASSERT_EQ(rows[1].unadjustedEnd_, Date_(2025, 2, backward ? 17 : 28));
        ASSERT_EQ(rows[3].unadjustedStart_, Date_(2025, 3, backward ? 17 : 30));
        double total = 0.0;
        for (const auto& row : rows)
            total += row.pv_.value();
        ASSERT_NEAR(total, PriceRateTrade(trade, market).pv_, 1e-8);
        ASSERT_NEAR(total, PreparedRateTrades_({trade}).Price(market)[0].pv_, 1e-8);
    }
}

TEST(CurvePricingPublicTest, TestExplainIrsLeapMonthEndAndHolidayLags) {
    using namespace Dal;
    RegisterAll_::Init();
    auto trade = MonthlyIrs();
    trade.tradeDate_ = Date_(2024, 2, 1);
    trade.startDate_ = Date_(2024, 2, 29);
    trade.maturityDate_ = Date_(2024, 4, 30);
    auto& terms = std::get<IrsTradeTerms_>(trade.terms_).value_;
    auto& leg = terms.floatLeg_;
    leg.endOfMonth_ = true;
    leg.accrualHolidays_ = leg.paymentHolidays_ = terms.floatIndex_.fixingHolidays_ = Holidays_("TARGET");
    leg.businessDayConvention_ = leg.paymentConvention_ = BizDayConvention_("Following");
    leg.paymentLag_ = terms.floatIndex_.fixingLag_ = 1;
    terms.fixedLeg_ = leg;
    const auto market = MonthlyMarket(DateTime_(trade.tradeDate_, 9));
    const auto rows = ExplainIrsCashflows(trade, market);
    ASSERT_EQ(rows.size(), 4u);
    ASSERT_FALSE(rows[2].isStub_);
    ASSERT_EQ(rows[2].unadjustedEnd_, Date_(2024, 3, 31));
    ASSERT_EQ(rows[2].accrualEnd_, Date_(2024, 4, 2));
    ASSERT_EQ(rows[2].paymentDate_, Date_(2024, 4, 3));
    ASSERT_EQ(rows[3].fixingTime_, DateTime_(Date_(2024, 3, 28), 11));
    ASSERT_EQ(rows[3].paymentDate_, Date_(2024, 5, 2));
    ASSERT_DOUBLE_EQ(rows[3].accrualFactor_, 28.0 / 365.0);
    ASSERT_NEAR(rows[3].discountFactor_, std::exp(-0.0205 * 91.0 / 365.0), 1e-14);
}

TEST(CurvePricingPublicTest, TestExplainIrsSettlementAndValidation) {
    using namespace Dal;
    auto trade = MonthlyIrs();
    auto market = MonthlyMarket(DateTime_(trade.maturityDate_, 12));
    const auto today = ExplainIrsCashflows(trade, market);
    ASSERT_EQ(today.size(), 2u);
    ASSERT_EQ(today[0].period_, 3);
    ASSERT_DOUBLE_EQ(today[0].discountFactor_, 1.0);
    market.valuationTime_ = DateTime_(trade.maturityDate_.AddDays(1));
    ASSERT_TRUE(ExplainIrsCashflows(trade, market).empty());
    trade.instrumentType_ = RateInstrumentType_("OIS");
    ASSERT_THROW(ExplainIrsCashflows(trade, market), Exception_);
    trade.instrumentType_ = RateInstrumentType_("IRS");
    trade.terms_ = OisTradeTerms_();
    ASSERT_THROW(ExplainIrsCashflows(trade, market), Exception_);
}
