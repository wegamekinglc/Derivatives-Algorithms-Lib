#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/curve/curvescript.hpp>
#include <dal/curve/oistradescript.hpp>
#include <dal/curve/piecewiseconstant.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"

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

    CurveScriptEvaluationResult_ Evaluate(const RateTradeDefinition_& trade,
                                          const RatePricingMarket_& market,
                                          const String_& key,
                                          Examples::Table_* deltaTable,
                                          std::vector<Examples::PerfRow_>* perf) {
        auto request = MakeOisTradeScriptRequest(trade, market, key);
        request.derivativeMethod_ = CalibrationDerivative_::Value_::AAD;
        const auto instrument = NewCompoundedOisScriptInstrument(request.compoundedOis_);
        const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(instrument));
        const auto [script, scriptMs] = Examples::TimedMedian([&] { return EvaluateCurveScriptInstrument(restored, request); }, 1, 5);
        const auto [native, nativeMs] = Examples::TimedMedian([&] { return RateTradeNodeSensitivities(trade, market, key); }, 1, 5);
        REQUIRE(native.eligible_ && std::abs(native.pv_ - script.values_[0]) < 1.e-6, "Native and script PV mismatch");
        const double scriptDelta = script.nativePartials_(0, 0) * 1.e-4;
        const double nativeDelta = native.gradient_[0] * 1.e-4;
        REQUIRE(std::abs(nativeDelta - scriptDelta) < 1.e-6, "AAD delta mismatch");
        deltaTable->AddRow({key.c_str(), ExampleFloat(scriptDelta, 8), ExampleFloat(nativeDelta, 8),
                            Examples::FmtSci(std::abs(scriptDelta - nativeDelta), 2)});
        perf->push_back({"Script AAD (" + std::string(key.c_str()) + ")", AAD::CurrentEngine().c_str(), "OIS trade", scriptMs, "median of 5"});
        perf->push_back({"Native AAD (" + std::string(key.c_str()) + ")", AAD::CurrentEngine().c_str(), "OIS trade", nativeMs, "median of 5"});
        return script;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto trade = Trade();
    const auto market = Market();
    const auto native = PriceRateTrade(trade, market);
    REQUIRE(native.succeeded_ && native.requiredHistoricalFixings_.size() == 1, "Expected one published fixing");

    Examples::Table_ deltaTable("OIS trade AAD sensitivities (USD/bp)",
                                {Examples::LeftCol("Curve key", 14), Examples::RightCol("Script AAD", 16), Examples::RightCol("Native AAD", 16),
                                 Examples::RightCol("Abs diff", 12)});
    std::vector<Examples::PerfRow_> perf;
    const auto result = Evaluate(trade, market, "forecast", &deltaTable, &perf);
    Evaluate(trade, market, "discount", &deltaTable, &perf);

    Examples::Table_ obsTable("Compounded OIS observation schedule (PV=" + ExampleFloat(native.pv_, 6) + " USD, par=" +
                                  ExampleFloat(100. * result.values_[1], 6) + "%)",
                              {Examples::LeftCol("Rate start", 12), Examples::LeftCol("Rate end", 12), Examples::LeftCol("Source", 12),
                               Examples::RightCol("Rate (%)", 12), Examples::RightCol("Weight", 10)});
    for (const auto& row : result.observations_)
        obsTable.AddRow({Date::ToString(row.rateStart_).c_str(), Date::ToString(row.rateEnd_).c_str(), row.source_.c_str(),
                         ExampleFloat(100. * row.rate_.value(), 6), std::to_string(row.end_ - row.start_) + "/360"});
    obsTable.Print(std::cout, true);
    deltaTable.Print();
    Examples::PrintPerformanceTable(perf);
    return 0;
}
