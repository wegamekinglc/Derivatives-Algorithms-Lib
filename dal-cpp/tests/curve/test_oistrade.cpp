#include <gtest/gtest.h>

#include <cmath>

#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/curvescript.hpp>
#include <dal/curve/oistradescript.hpp>
#include <dal/curve/piecewiseconstant.hpp>
#include <dal/curve/ratecashflowpricing.hpp>
#include <dal/curve/scriptcurvequoterisk.hpp>
#include <dal/curve/ycconst.hpp>

using namespace Dal;

namespace {
    const Date_ FRIDAY(2027, 1, 1), MONDAY(2027, 1, 4), TUESDAY(2027, 1, 5), WEDNESDAY(2027, 1, 6);
    const String_ INDEX = "USD-TEST-ON";
    const Ccy_ USD("USD");

    const Holidays_& Calendar() {
        static const auto value = [] {
            Holidays::AddCenter("OISTESTHOLIDAY", {MONDAY});
            return Holidays_("OISTESTHOLIDAY");
        }();
        return value;
    }
    RateTradeDefinition_ Trade(bool payFixed = true) {
        FixedFloatTradeTerms_ terms;
        terms.notional_ = 1.e6;
        terms.contractRate_ = .03;
        terms.payFixed_ = payFixed;
        terms.fixedLeg_.paymentFrequency_ = terms.floatLeg_.paymentFrequency_ = PeriodLength_("3M");
        terms.fixedLeg_.dayBasis_ = terms.floatLeg_.dayBasis_ = terms.floatIndex_.dayBasis_ = DayBasis_("ACT_360");
        terms.floatIndex_.fixingHolidays_ = Calendar();
        terms.fixingIdentity_ = {INDEX, 11, 0};
        terms.discountComponentKey_ = "discount";
        terms.forecastComponentKey_ = "forecast";
        return {"overnight", RateInstrumentType_("OIS"), FRIDAY, FRIDAY, WEDNESDAY, USD, OisTradeTerms_{terms}};
    }
    Handle_<DiscountCurve_> Flat(double rate) {
        return Handle_<DiscountCurve_>(NewDiscountPWC("flat", "USD", PiecewiseConstant_({WEDNESDAY}, {rate})));
    }
    RatePricingMarket_ Market(double f = .04, double d = .02) {
        RatePricingMarket_ market;
        market.valuationTime_ = DateTime_(TUESDAY, 10, 30);
        market.resultCurrency_ = USD;
        market.curveComponents_ = {{"forecast", Flat(f)}, {"discount", Flat(d)}};
        market.fixings_.reset(new MarketFixingSnapshot_({{INDEX, {{DateTime_(FRIDAY, 11, 0), .036}}}}));
        return market;
    }
    CurveScriptEvaluationResult_ ScriptValue(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const String_& key) {
        auto request = MakeOisTradeScriptRequest(trade, market, key);
        request.compoundedOis_ = LoadPreparedCompoundedOisJson(DumpPreparedCompoundedOisJson(request.compoundedOis_));
        const auto instrument = NewCompoundedOisScriptInstrument(request.compoundedOis_);
        request.derivativeMethod_ = CalibrationDerivative_::Value_::AAD;
        return EvaluateCurveScriptInstrument(LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(instrument)), request);
    }
    void AssertScriptRisk(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const String_& key) {
        const auto script = ScriptValue(trade, market, key);
        const auto risk = RateTradeNodeSensitivities(trade, market, key);
        ASSERT_TRUE(risk.eligible_);
        ASSERT_NEAR(script.values_[0], risk.pv_, 1.e-6);
        ASSERT_NEAR(script.nativePartials_(0, 0) * 1.e-4, risk.gradient_[0] * 1.e-4, 1.e-6);
    }
} // namespace

TEST(OisTradeTest, TestOneFridayFixingCoversWeekendAndHoliday) {
    const auto market = Market();
    for (const bool payFixed : {true, false}) {
        const auto trade = Trade(payFixed);
        const auto plan = BuildRateCashflowPlan(trade, market);
        ASSERT_EQ(plan.requiredHistoricalFixings_.size(), 1U);
        ASSERT_EQ(plan.requiredHistoricalFixings_[0].fixingTime_, DateTime_(FRIDAY, 11, 0));
        const auto price = PriceRateTrade(trade, market);
        ASSERT_TRUE(price.succeeded_);
        ASSERT_EQ(price.requiredHistoricalFixings_.size(), 1U);
        const double sign = payFixed ? 1. : -1.;
        const double df = std::exp(-.02 / 365.), compound = (1. + .036 * 4. / 360.) * std::exp(.04 / 365.);
        const double pv = sign * 1.e6 * df * (compound - 1. - .03 * 5. / 360.);
        ASSERT_NEAR(price.pv_, pv, 1.e-6);
        const auto forecast = RateTradeNodeSensitivities(trade, market, "forecast");
        const auto discount = RateTradeNodeSensitivities(trade, market, "discount");
        ASSERT_TRUE(forecast.eligible_);
        ASSERT_TRUE(discount.eligible_);
        ASSERT_NEAR(forecast.gradient_[0] * 1.e-4, sign * 100. * df * compound / 365., 1.e-6);
        ASSERT_NEAR(discount.gradient_[0] * 1.e-4, -1.e-4 * pv / 365., 1.e-6);
        AssertScriptRisk(trade, market, "discount");
        AssertScriptRisk(trade, market, "forecast");
        const auto result = ScriptValue(trade, market, "forecast");
        ASSERT_EQ(result.observations_.size(), 2U);
        ASSERT_EQ(result.observations_[0].source_, "Historical");
        ASSERT_EQ(result.observations_[0].rateEnd_, TUESDAY);
        ASSERT_DOUBLE_EQ(result.observations_[0].accrual_, 4. / 360.);
        ASSERT_EQ(result.observations_[1].source_, "Projection");
        ASSERT_NEAR(result.values_[1], (compound - 1.) * 360. / 5., 1.e-12);
    }
}

TEST(OisTradeTest, TestExactPublicationTimeDoesNotReadAhead) {
    auto market = Market();
    auto history = market.fixings_->Values();
    const DateTime_ fixing(TUESDAY, 11, 0);
    history[INDEX][fixing] = .09;
    const auto trade = Trade();
    market.valuationTime_ = fixing;
    ASSERT_EQ(ScriptValue(trade, market, "forecast").observations_[1].source_, "Projection");
    market.fixings_.reset(new MarketFixingSnapshot_(history));
    market.valuationTime_ = DateTime_(TUESDAY, 10, 59);
    ASSERT_EQ(ScriptValue(trade, market, "forecast").observations_[1].source_, "Projection");
    market.valuationTime_ = fixing;
    const auto result = ScriptValue(trade, market, "forecast");
    ASSERT_EQ(result.observations_[1].source_, "Historical");
    ASSERT_DOUBLE_EQ(result.observations_[1].rate_.value(), .09);
    ASSERT_DOUBLE_EQ(result.nativePartials_(0, 0), 0.);
    AssertScriptRisk(trade, market, "forecast");
    market.valuationTime_ = DateTime_(TUESDAY, 11, 1);
    market.fixings_ = Market().fixings_;
    ASSERT_FALSE(PriceRateTrade(trade, market).succeeded_);
    ASSERT_THROW(ScriptValue(trade, market, "forecast"), CalibrationError_);
}

TEST(OisTradeTest, TestLookbackUsesOriginalAccrualAndShiftedForward) {
    auto trade = Trade();
    std::get<OisTradeTerms_>(trade.terms_).value_.floatIndex_.fixingLag_ = 1;
    auto market = Market();
    market.valuationTime_ = DateTime_(FRIDAY.AddDays(-1), 10, 30);
    const auto script = ScriptValue(trade, market, "forecast");
    ASSERT_EQ(script.observations_.size(), 2U);
    ASSERT_EQ(script.observations_[0].rateStart_, FRIDAY.AddDays(-1));
    ASSERT_EQ(script.observations_[0].rateEnd_, FRIDAY);
    ASSERT_EQ(script.observations_[1].rateStart_, FRIDAY);
    ASSERT_EQ(script.observations_[1].rateEnd_, TUESDAY);
    const double product = (1. + 4. * std::expm1(.04 / 365.)) * (1. + .25 * std::expm1(.04 * 4. / 365.));
    ASSERT_NEAR(script.values_[1], (product - 1.) * 360. / 5., 1.e-12);
    AssertScriptRisk(trade, market, "forecast");
    AssertScriptRisk(trade, market, "discount");
}

TEST(OisTradeTest, TestWrongHourAndUnboundComponentsFailClosed) {
    const auto trade = Trade();
    auto market = Market();
    market.fixings_.reset(new MarketFixingSnapshot_({{INDEX, {{DateTime_(FRIDAY, 10, 59), .036}}}}));
    ASSERT_FALSE(PriceRateTrade(trade, market).succeeded_);
    ASSERT_THROW(ScriptValue(trade, market, "forecast"), CalibrationError_);
    market = Market();
    market.resultCurrency_ = Ccy_("EUR");
    ASSERT_THROW(MakeOisTradeScriptRequest(trade, market, "forecast"), Exception_);
    market = Market();
    market.curveComponents_.erase("discount");
    ASSERT_THROW(MakeOisTradeScriptRequest(trade, market, "forecast"), Exception_);
}

TEST(OisTradeTest, TestZeroRateAnchorIsNotAFreeParameter) {
    const auto definition = MakeCurveDefinition("zero", "USD", CurveParameterization_::Value_::ZERO_RATE, LogDfScheme_::Value_::LOG_LINEAR,
                                                {WEDNESDAY}, TUESDAY, DayBasis_("ACT_365F"));
    auto market = Market();
    market.curveComponents_["forecast"] = Handle_<DiscountCurve_>(BuildDiscountCurveT<double>(definition, {.04}));
    const auto trade = Trade();
    const auto request = MakeOisTradeScriptRequest(trade, market, "forecast");
    ASSERT_EQ(request.geometry_.knotDates_.size(), 1U);
    ASSERT_EQ(request.geometry_.knotDates_[0], WEDNESDAY);
    ASSERT_EQ(request.parameters_.size(), 1U);
    AssertScriptRisk(trade, market, "forecast");
}

TEST(OisTradeTest, TestClippedCouponProjectsTheCompleteBusinessInterval) {
    auto trade = Trade();
    trade.startDate_ = FRIDAY.AddDays(1);
    auto& terms = std::get<OisTradeTerms_>(trade.terms_).value_;
    terms.fixedLeg_.businessDayConvention_ = terms.floatLeg_.businessDayConvention_ = BizDayConvention_("Unadjusted");
    auto market = Market();
    market.valuationTime_ = DateTime_(FRIDAY, 10, 0);
    const auto result = ScriptValue(trade, market, "forecast");
    ASSERT_EQ(result.observations_.size(), 2U);
    ASSERT_EQ(result.observations_[0].start_, trade.startDate_);
    ASSERT_EQ(result.observations_[0].rateStart_, FRIDAY);
    ASSERT_DOUBLE_EQ(result.observations_[0].accrual_, 3. / 360.);
    ASSERT_DOUBLE_EQ(result.observations_[0].rateAccrual_, 4. / 360.);
    const double accrued = (1. + .75 * std::expm1(.04 * 4. / 365.)) * std::exp(.04 / 365.) - 1.;
    ASSERT_NEAR(result.values_[1], accrued * 360. / 4., 1.e-12);
    AssertScriptRisk(trade, market, "forecast");
    terms.floatIndex_.fixingLag_ = 1;
    ASSERT_THROW(MakeOisTradeScriptRequest(trade, market, "forecast"), CalibrationError_);
}

TEST(OisTradeTest, TestWorkingSaturdayHasItsOwnFixing) {
    static const auto calendar = [] {
        Holidays::AddCenter("OISTESTSATURDAY", {MONDAY}, {FRIDAY.AddDays(1)});
        return Holidays_("OISTESTSATURDAY");
    }();
    auto trade = Trade();
    std::get<OisTradeTerms_>(trade.terms_).value_.floatIndex_.fixingHolidays_ = calendar;
    auto market = Market();
    const auto plan = BuildRateCashflowPlan(trade, market);
    ASSERT_EQ(plan.requiredHistoricalFixings_.size(), 2U);
    ASSERT_EQ(plan.requiredHistoricalFixings_[1].fixingTime_, DateTime_(FRIDAY.AddDays(1), 11, 0));
    ASSERT_FALSE(PriceRateTrade(trade, market).succeeded_);
    auto history = market.fixings_->Values();
    history[INDEX][DateTime_(FRIDAY.AddDays(1), 11, 0)] = -.01;
    market.fixings_.reset(new MarketFixingSnapshot_(history));
    const auto result = ScriptValue(trade, market, "forecast");
    ASSERT_EQ(result.observations_.size(), 3U);
    ASSERT_DOUBLE_EQ(result.observations_[1].rate_.value(), -.01);
    ASSERT_DOUBLE_EQ(result.observations_[1].accrual_, 3. / 360.);
    AssertScriptRisk(trade, market, "forecast");
}

TEST(OisTradeTest, TestSharedComponentRiskMatchesFullRepricing) {
    auto trade = Trade();
    std::get<OisTradeTerms_>(trade.terms_).value_.discountComponentKey_ = "forecast";
    const auto market = Market();
    const auto result = ScriptValue(trade, market, "forecast");
    const auto up = PriceRateTrade(trade, Market(.04001));
    const auto down = PriceRateTrade(trade, Market(.03999));
    ASSERT_TRUE(up.succeeded_ && down.succeeded_);
    ASSERT_NEAR(result.nativePartials_(0, 0) * 1.e-4, (up.pv_ - down.pv_) * 5., 1.e-6);
    AssertScriptRisk(trade, market, "forecast");
    ASSERT_THROW(MakeOisTradeScriptRequest(trade, market, "discount"), Exception_);
}

TEST(OisTradeTest, TestNonpositiveGrowthCannotBePriced) {
    auto market = Market();
    market.fixings_.reset(new MarketFixingSnapshot_({{INDEX, {{DateTime_(FRIDAY, 11, 0), -91.}}}}));
    const auto trade = Trade();
    ASSERT_THROW(ScriptValue(trade, market, "forecast"), CalibrationError_);
    ASSERT_FALSE(PriceRateTrade(trade, market).succeeded_);
    ASSERT_FALSE(RateTradeNodeSensitivities(trade, market, "forecast").eligible_);
}

TEST(OisTradeTest, TestMixedCouponQuoteRiskMatchesRefitsAndFixedAnnuity) {
    const auto trade = Trade();
    const auto request = MakeOisTradeScriptRequest(trade, Market(), "forecast");
    const auto instrument = NewCompoundedOisScriptInstrument(request.compoundedOis_);
    const double par = ((1. + .036 * 4. / 360.) * std::exp(.04 / 365.) - 1.) * 360. / 5.;
    CurveInstrumentCalibrationSpec_ spec;
    spec.geometry_ = request.geometry_;
    spec.market_ = request.market_;
    spec.valuation_ = request.valuation_;
    spec.compoundedOis_ = {request.compoundedOis_};
    CurveInstrumentCalibrationOptions_ options;
    options.jacobianMode_ = CalibrationDerivative_::Value_::AAD;
    const auto fit = [&](double value) {
        const auto quote = NewCalibrationMarketQuote("ois", value, CalibrationValueUnit_::Parse("Rate"));
        spec.observations_ = {NewCalibrationObservation("rate", instrument, "ParRate", quote, 1.e-12)};
        return CalibrateCurveInstruments(spec, options);
    };
    const auto calibrated = fit(par);
    ASSERT_NEAR(calibrated.parameters_[0], .04, 1.e-10);
    const auto snapshot = NewScriptCurveQuoteRiskSnapshot(calibrated, {{1.e-12}, 1.e-10, 1.e-12});
    const auto result = ValueCalibrationInstrumentWithQuoteRisk(instrument, snapshot, spec);
    ASSERT_TRUE(result.Available());
    ASSERT_NEAR(result.DV01()[0], 100. * 5. / 360. * std::exp(-.02 / 365.), 1.e-6);
    const double up = PriceRateTrade(trade, Market(fit(par + 1.e-5).parameters_[0])).pv_;
    const double down = PriceRateTrade(trade, Market(fit(par - 1.e-5).parameters_[0])).pv_;
    ASSERT_NEAR(result.DV01()[0], (up - down) * 5., 1.e-6);
}
