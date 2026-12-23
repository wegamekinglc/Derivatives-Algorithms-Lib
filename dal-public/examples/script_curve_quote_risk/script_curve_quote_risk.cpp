#include <cmath>
#include <iostream>
#include <string>
#include <utility>

#include <dal-public/src/calibrationinstrument.hpp>
#include <dal-public/src/global.hpp>
#include <dal-public/src/scriptcurvequoterisk.hpp>
#include <dal/math/aad/engine.hpp>

#include "../../../dal-cpp/examples/exampletable.hpp"

using namespace Dal;

namespace {
    CurveInstrumentCalibrationSpec_ DepositSpec() {
        const Date_ today(2026, 10, 21), first(2027, 10, 21), last(2028, 10, 23);
        CurveInstrumentCalibrationSpec_ spec;
        spec.geometry_.today_ = today;
        spec.geometry_.ccy_ = "USD";
        spec.geometry_.knotDates_ = {today, first, last};
        spec.geometry_.parameterization_ = CurveParameterization_("LOG_DISCOUNT");
        spec.solver_.solveMode_ = CurveSolveMode_::Value_::EXACT;
        spec.market_.routes_ = {{"USD.OIS"}};
        spec.valuation_.evaluationDate_ = today;
        spec.valuation_.fixings_.reset(new MarketFixingSnapshot_());
        for (int i = 0; i < 2; ++i) {
            const String_ id = i == 0 ? "usd-1y" : "usd-2y";
            const Handle_<YCInstrument_> native(new Deposit_(today, i == 0 ? first : last, .025, DayBasis_("ACT_360")));
            const auto instrument = NewDepositScriptInstrument(native, {id, Ccy_("USD"), 100., "USD.OIS", 1e-12});
            const auto quote = NewCalibrationMarketQuote(id, .035 + .005 * i, CalibrationValueUnit_::Parse("Rate"));
            spec.observations_.push_back(NewCalibrationObservation(id, instrument, "ParRate", quote, 1e-12));
        }
        return spec;
    }

    void PrintCalibration(const CurveInstrumentCalibrationResult_& fit, const ScriptCurveQuoteRiskSnapshot_& snapshot) {
        Examples::Table_ cal("EXACT Deposit calibration (decimal rates, fixed K=0.025, notional=100 USD)",
                             {Examples::LeftCol("Quote ID", 12), Examples::RightCol("Market", 12), Examples::RightCol("Fitted", 12),
                              Examples::RightCol("Raw residual", 18)});
        for (size_t i = 0; i < snapshot.QuoteAxis().size(); ++i)
            cal.AddRow({snapshot.QuoteAxis()[i].id_.c_str(), ExampleFloat(snapshot.QuoteAxis()[i].value_, 6), ExampleFloat(fit.modelMeasures_[i], 6),
                        ExampleFloat(snapshot.Numerics().rawResiduals_[i])});
        cal.Print();

        Examples::Table_ params("Fitted native parameters", {Examples::LeftCol("Parameter", 40), Examples::RightCol("Value", 16)});
        for (const auto& parameter : snapshot.ParameterAxis())
            params.AddRow({parameter.id_.c_str(), ExampleFloat(*parameter.value_, 8)});
        params.Print();

        Examples::Table_ admit("Snapshot admission", {Examples::LeftCol("Check", 24), Examples::LeftCol("Value", 18)});
        admit.AddRow({"Structure valid", snapshot.StructureValid() ? "true" : "false"});
        admit.AddRow({"Mapping available", snapshot.MappingAvailable() ? "true" : "false"});
        admit.AddRow({"Reciprocal condition", ExampleFloat(*snapshot.Numerics().reciprocalCondition_, 8)});
        admit.AddRow({"Cached factorizations", std::to_string(snapshot.Numerics().factorizationCount_)});
        admit.Print();
    }

    void PrintDiagnostics(const ScriptCurveQuoteRiskResult_& result) {
        Examples::Table_ diag("Owning failure after inputs leave scope",
                              {Examples::LeftCol("Status", 12), Examples::LeftCol("Code", 42), Examples::LeftCol("Field / message", 32)});
        for (const auto& diagnostic : result.Diagnostics())
            diag.AddRow({result.Available() ? "Available" : "Unavailable", diagnostic.code_.c_str(),
                         std::string(diagnostic.field_.value_or("").c_str()) + " / " + diagnostic.message_.c_str()});
        diag.Print();
    }

    void PrintRisk(const ScriptCurveQuoteRiskResult_& result) {
        if (!result.Available()) {
            PrintDiagnostics(result);
            return;
        }
        Examples::Table_ pvTable("Fixed-contract Price and AAD risk through calibration",
                                 {Examples::LeftCol("Contract", 16), Examples::LeftCol("Method", 30), Examples::LeftCol("Currency", 8),
                                  Examples::RightCol("Signed PV", 16)});
        pvTable.AddRow({"usd-1y K=0.025", result.Method().c_str(), result.Currency().String(), ExampleFloat(result.PV(), 8)});
        pvTable.Print();

        Examples::Table_ buckets("Quote buckets in requested order",
                                 {Examples::RightCol("Ordinal", 7), Examples::LeftCol("Quote ID", 12), Examples::LeftCol("Convention", 12),
                                  Examples::RightCol("dPV/dDecimalQuote", 18), Examples::RightCol("DV01 (USD, +1bp)", 18)});
        for (size_t i = 0; i < result.Axes().quotes_.size(); ++i) {
            const auto& quote = result.Axes().quotes_[i];
            buckets.AddRow({std::to_string(quote.ordinal_), quote.id_.c_str(), quote.convention_.id_.String(),
                            ExampleFloat(result.RawSensitivity()[i], 8), ExampleFloat(result.DV01()[i], 8)});
        }
        buckets.Print();
    }
} // namespace

int main() {
    InitGlobalData();
    double calMs = 0.0, riskMs = 0.0;
    const auto [price, rejected] = [&] {
        const auto spec = DepositSpec();
        const auto [fit, cMs] = Examples::TimedMedian([&] { return CalibrateCurveInstruments(spec); }, 1, 5);
        calMs = cMs;
        const ScriptCurveQuoteRiskAccuracy_ accuracy{{1e-12, 1e-12}, 1e-10, 1e-12};
        const auto snapshot = NewScriptCurveQuoteRiskSnapshot(fit, accuracy);
        if (!snapshot.RiskAvailable()) {
            for (const auto& diagnostic : snapshot.Diagnostics())
                std::cerr << diagnostic.code_ << ": " << diagnostic.message_ << '\n';
            THROW("Deposit snapshot did not pass explicit numerical admission");
        }
        PrintCalibration(fit, snapshot);
        const auto instrument = spec.observations_[0]->Instrument();
        const auto [value, rMs] = Examples::TimedMedian(
            [&] { return ValueCalibrationInstrumentWithQuoteRisk(instrument, snapshot, spec, {{"usd-2y", "usd-1y"}}); }, 1, 5);
        riskMs = rMs;
        ScriptCurveQuoteRiskRequest_ liveRequest;
        liveRequest.liveQuotePayoff_ = true;
        return std::make_pair(value, ValueCalibrationInstrumentWithQuoteRisk(instrument, snapshot, spec, liveRequest));
    }();
    PrintRisk(price);
    REQUIRE(price.Available(), "fixed-contract Price risk must be available");
    const double accrual = 365. / 360., denominator = 1. + .035 * accrual;
    REQUIRE(std::abs(price.PV() - (-100. + 100. * (1. + .025 * accrual) / denominator)) < 1e-10, "fixed-coupon Deposit PV mismatch");
    REQUIRE(price.Axes().quotes_[0].id_ == "usd-2y" && price.Axes().quotes_[0].ordinal_ == 1, "requested order must retain quote ordinals");
    REQUIRE(std::abs(price.RawSensitivity()[0]) < 1e-10, "later quote must not move the first Deposit PV");
    const double expected = -100. * (1. + .025 * accrual) * accrual / (denominator * denominator);
    REQUIRE(std::abs(price.RawSensitivity()[1] - expected) < 1e-8, "fixed-coupon Deposit quote sensitivity mismatch");
    for (size_t i = 0; i < price.DV01().size(); ++i)
        REQUIRE(price.DV01()[i] == price.RawSensitivity()[i] * 1e-4, "DV01 must scale decimal quote risk once");
    REQUIRE(!rejected.Available() && !rejected.Diagnostics().empty(), "live quote payoff must retain a rejection diagnostic");
    REQUIRE(rejected.Diagnostics()[0].code_ == "ScriptCurveQuoteRiskLiveQuoteUnsupported", "unexpected live quote rejection");
    PrintDiagnostics(rejected);
    Examples::PrintPerformanceTable({{"Deposit calibration", AAD::CurrentEngine().c_str(), "2 quotes", calMs, "median of 5"},
                                     {"Quote-risk valuation", AAD::CurrentEngine().c_str(), "2 quote buckets", riskMs, "median of 5"}});
}
