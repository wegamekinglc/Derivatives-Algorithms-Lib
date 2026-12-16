#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>

#include <dal/curve/curvescript.hpp>
#include <dal/curve/oistradescript.hpp>
#include <dal/curve/piecewiseconstant.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/platform/initall.hpp>

#include "../../floatformat.hpp"

using namespace Dal;

namespace {
    const Ccy_ USD("USD");
    const Date_ FRIDAY(2027, 1, 1), HOLIDAY(2027, 1, 4), TUESDAY(2027, 1, 5), PAYMENT(2027, 1, 6);

    RateTradeDefinition_ Trade() {
        Holidays::AddCenter("EXAMPLEON", {HOLIDAY});
        FixedFloatTradeTerms_ terms;
        terms.notional_ = 1.e6;
        terms.contractRate_ = .03;
        terms.payFixed_ = true;
        terms.fixedLeg_.paymentFrequency_ = terms.floatLeg_.paymentFrequency_ = PeriodLength_("3M");
        terms.fixedLeg_.dayBasis_ = terms.floatLeg_.dayBasis_ = terms.floatIndex_.dayBasis_ = DayBasis_("ACT_360");
        terms.floatIndex_.fixingHolidays_ = Holidays_("EXAMPLEON");
        terms.fixingIdentity_ = {"USD-EXAMPLE-ON", 11, 0};
        terms.discountComponentKey_ = "discount";
        terms.forecastComponentKey_ = "forecast";
        return {"holiday-ois", RateInstrumentType_("OIS"), FRIDAY, FRIDAY, PAYMENT, USD, OisTradeTerms_{terms}};
    }
    RatePricingMarket_ Market() {
        RatePricingMarket_ market;
        market.valuationTime_ = DateTime_(TUESDAY, 10, 30);
        market.resultCurrency_ = USD;
        market.curveComponents_["discount"] = Handle_<DiscountCurve_>(NewDiscountPWC("d", "USD", PiecewiseConstant_({PAYMENT}, {.02})));
        market.curveComponents_["forecast"] = Handle_<DiscountCurve_>(NewDiscountPWC("f", "USD", PiecewiseConstant_({PAYMENT}, {.04})));
        market.fixings_.reset(new MarketFixingSnapshot_({{"USD-EXAMPLE-ON", {{DateTime_(FRIDAY, 11, 0), .036}}}}));
        return market;
    }

    CurveScriptEvaluationResult_ Evaluate(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const String_& key) {
        auto request = MakeOisTradeScriptRequest(trade, market, key);
        request.derivativeMethod_ = CalibrationDerivative_::Value_::AAD;
        const auto instrument = NewCompoundedOisScriptInstrument(request.compoundedOis_);
        const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(instrument));
        const auto script = EvaluateCurveScriptInstrument(restored, request);
        const auto native = RateTradeNodeSensitivities(trade, market, key);
        REQUIRE(native.eligible_ && std::abs(native.pv_ - script.values_[0]) < 1.e-6, "Native and script PV mismatch");
        const double delta = script.nativePartials_(0, 0) * 1.e-4;
        REQUIRE(std::abs(native.gradient_[0] * 1.e-4 - delta) < 1.e-6, "AADET delta mismatch");
        std::cout << key.c_str() << " delta " << ExampleFloat(delta, 8) << " USD/bp\n";
        return script;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto trade = Trade();
    const auto market = Market();
    const auto native = PriceRateTrade(trade, market);
    REQUIRE(native.succeeded_ && native.requiredHistoricalFixings_.size() == 1, "Expected one published fixing");
    const auto result = Evaluate(trade, market, "forecast");
    Evaluate(trade, market, "discount");
    for (const auto& row : result.observations_)
        std::cout << Date::ToString(row.rateStart_).c_str() << " to " << Date::ToString(row.rateEnd_).c_str() << "   " << row.source_.c_str() << "   "
                  << ExampleFloat(100. * row.rate_.value(), 6) << "%   " << row.end_ - row.start_ << "/360\n";
    std::cout << "PV " << ExampleFloat(native.pv_, 6) << " USD   par " << ExampleFloat(100. * result.values_[1], 6) << "%\n";
}
