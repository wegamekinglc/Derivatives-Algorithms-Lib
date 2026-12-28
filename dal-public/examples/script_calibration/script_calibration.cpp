#include <cmath>
#include <iostream>

#include <dal-public/src/calibrationinstrument.hpp>
#include <dal-public/src/global.hpp>
#include <dal/math/aad/engine.hpp>

#include "../../../dal-cpp/examples/exampletable.hpp"

int main() {
    using namespace Dal;
    InitGlobalData();
    const Date_ today(2026, 10, 21), maturity(2027, 10, 21);
    const Handle_<YCInstrument_> native(new Deposit_(today, maturity, .025, DayBasis_("ACT_360")));
    const auto instrument = NewDepositScriptInstrument(native, {"usd-deposit", Ccy_("USD"), 100., "USD.OIS", 1e-12});
    const auto quote = NewCalibrationMarketQuote("usd-1y", .035, CalibrationValueUnit_::Parse("Rate"));
    CurveInstrumentCalibrationSpec_ spec;
    spec.geometry_.today_ = today;
    spec.geometry_.ccy_ = "USD";
    spec.geometry_.knotDates_ = {today, maturity};
    spec.geometry_.parameterization_ = CurveParameterization_("LOG_DISCOUNT");
    spec.market_.routes_ = {{"USD.OIS"}};
    spec.valuation_.evaluationDate_ = today;
    spec.valuation_.fixings_.reset(new MarketFixingSnapshot_());
    spec.observations_ = {NewCalibrationObservation("fit-1y", instrument, "ParRate", quote, 1e-10)};
    const auto [fit, calMs] = Examples::TimedMedian([&] { return CalibrateCurveInstruments(spec); }, 1, 5);
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("matched-curve", today, "USD", {today, maturity}, {0., std::log((*fit.curve_)(today, maturity))}, {}, {}));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("deterministic", {today}, {0.}, {today}, {1.}));
    const Handle_<ModelData_> model(new GSRModelData_("matched-model", curve, volatility));
    CalibrationMonteCarloRequest_ request;
    request.measureId_ = "Price";
    request.valuation_ = spec.valuation_;
    request.sampling_ = {"PseudoRandom", 16, 2, 1024, "dal.mrg32-normal-paths/1"};
    request.simulation_.smooth_ = 0.;
    const auto [price, priceMs] = Examples::TimedMedian([&] { return ValueCalibrationInstrumentByMonteCarlo(instrument, model, request); }, 1, 5);
    const auto rebound = BindCalibrationInstrumentParameters(instrument, {{{"K", quote->Value(), quote->Unit()}}, {}});
    const auto [parPrice, parMs] = Examples::TimedMedian([&] { return ValueCalibrationInstrumentByMonteCarlo(rebound, model, request); }, 1, 5);
    REQUIRE(std::abs(parPrice.mean_) < 1e-8, "rebound Deposit must have zero PV on the calibrated curve");
    REQUIRE(std::abs(price.mean_ - parPrice.mean_) > .1, "fixed coupon must retain its original contract");
    Examples::Table_ table("Script deposit calibration and Monte Carlo pricing",
                           {Examples::LeftCol("Metric", 28), Examples::RightCol("Value", 18)});
    table.AddRow({"ParRate (decimal)", ExampleFloat(fit.modelMeasures_[0], 10)});
    table.AddRow({"Fixed K=0.025 Price:USD", ExampleFloat(price.mean_, 10)});
    table.AddRow({"Rebound K=0.035 Price:USD", ExampleFloat(parPrice.mean_, 10)});
    table.AddRow({"Quote risk available", fit.report_->QuoteRiskAvailable() ? "true" : "false"});
    table.Print();
    Examples::PrintPerformanceTable({{"Deposit curve calibration", AAD::CurrentEngine().c_str(), "1 quote", calMs, "median of 5"},
                                     {"MC pricing (fixed K=0.025)", "Script MC", "32 paths", priceMs, "median of 5"},
                                     {"MC pricing (rebound K=0.035)", "Script MC", "32 paths", parMs, "median of 5"}});
}
