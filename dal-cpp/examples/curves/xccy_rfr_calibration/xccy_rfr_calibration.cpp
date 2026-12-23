#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/curve/xccyrfrcalibration.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/xccyrfr.hpp>
#include <dal/time/dateutils.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2029, 1, 8), FIRST(2030, 1, 8), SECOND(2031, 1, 8), END(2032, 1, 8);
    const DateTime_ VALUATION(TODAY, 10);

    XccyRfrSwap_ Swap(const XccyCashCollateral_& csa, const Vector_<Date_>& dates, double spreadBp) {
        XccyRfrSwap_ trade{csa,
                           {Ccy_("USD"), 1.1e6, {"USD-ON", 11, 0}, DayBasis_("ACT_360"), {"US", {}}, dates},
                           {Ccy_("EUR"), 1.e6, {"EUR-ON", 11, 0}, DayBasis_("ACT_360"), {"EU", {}}, dates},
                           spreadBp * 1.e-4};
        trade.initialNotionalExchange_ = trade.finalNotionalExchange_ = true;
        return trade;
    }

    XccyRfrCalibrationSpec_ Market(bool switched) {
        const XccyCashCollateral_ usd(Ccy_("USD"), "USD-CASH"), gbp(Ccy_("GBP"), "GBP-CASH");
        const XccyCashSchedule_ schedule({{TODAY, FIRST, usd}, {FIRST, END, gbp}});
        const auto& route = switched ? schedule.Collateral() : usd;
        const auto flat = [](const String_& currency, double rate) {
            return Handle_<DiscountCurve_>(new Tape::DiscountPWC_<double>("flat", currency, {TODAY}, {rate}));
        };
        XccyRfrCalibrationSpec_ spec;
        spec.valuation_ = VALUATION;
        spec.fxSpot_ = 1.1;
        spec.projections_ = {{"USD-ON", flat("USD", .045)}, {"EUR-ON", flat("EUR", .027)}};
        spec.domesticDiscounts_ = {{usd, flat("USD", .04)}};
        if (switched)
            spec.domesticDiscounts_.emplace_back(gbp, flat("USD", .037));
        spec.instruments_ = {Swap(route, {TODAY, FIRST}, -20.61335399774157),
                             Swap(route, {TODAY, FIRST, SECOND}, switched ? -45.73402807022740 : -30.61257411941364),
                             Swap(route, {TODAY, FIRST, SECOND, END}, switched ? -62.50497343499992 : -42.35963373963165)};
        return spec;
    }

    PreparedXccyRfr_ Replay(const XccyRfrSwap_& trade) {
        const auto json = Script::DumpXccyRfrScriptJson(trade);
        return {Script::LoadXccyRfrScriptJson(json), VALUATION, MarketFixingSnapshot_()};
    }

    void ShowFit(const char* heading, const XccyRfrCalibrationSpec_& spec, const XccyRfrCalibrationResult_& fit) {
        Examples::Table_ table(heading,
                               {Examples::LeftCol("Pillar", 12), Examples::RightCol("Quote (bp)", 12), Examples::RightCol("Fitted (bp)", 12),
                                Examples::RightCol("EUR fwd (%)", 12), Examples::RightCol("Script PV (USD)", 16), Examples::LeftCol("Check", 6)});
        for (size_t i = 0; i < fit.Quotes().size(); ++i) {
            const Script::PreparedXccyRfrScript_ script(Replay(spec.instruments_[i]));
            const auto pv = script.Evaluate(fit.Market(), true).pv_;
            REQUIRE(std::abs(pv) < 1.e-6, "Nonzero RFR calibration instrument PV");
            table.AddRow({Date::ToString(fit.Pillars()[i]).c_str(), ExampleFloat(fit.Quotes()[i] * 1.e4, 6),
                          ExampleFloat(fit.ModelSpreads()[i] * 1.e4, 6), ExampleFloat(fit.Forwards()[i] * 100., 6), ExampleFloat(pv, 6), "OK"});
        }
        table.Print();
    }

    void ShowRisk(const char* scenario,
                  const PreparedXccyRfrCalibration_& calibration,
                  const XccyRfrCalibrationResult_& fit,
                  const XccyRfrSwap_& trade,
                  std::vector<Examples::PerfRow_>* perf) {
        const auto plan = Replay(trade);
        const Script::PreparedXccyRfrScript_ script(plan);
        const double native = plan.Evaluate(fit.Market()).pv_;
        const auto& quotes = fit.Quotes();
        Vector_<> bumps;
        const double step = 1.e-6;
        Examples::ScopedClock_ bumpClock;
        for (size_t i = 0; i < quotes.size(); ++i) {
            auto up = quotes, down = quotes;
            up[i] += step;
            down[i] -= step;
            const auto plus = calibration.Fit(up), minus = calibration.Fit(down);
            bumps.push_back((plan.Evaluate(plus.Market()).pv_ - plan.Evaluate(minus.Market()).pv_) * 1.e-4 / (2. * step));
        }
        const double bumpMs = bumpClock.ElapsedMs();

        double pvVal = 0.;
        std::vector<double> risks(quotes.size(), 0.);
        const auto runAad = [&] {
            AAD::RecordingScope_ tape;
            Vector_<AAD::Number_> inputs(quotes.size());
            for (size_t i = 0; i < quotes.size(); ++i)
                tape.RegisterInput(inputs[i], quotes[i]);
            tape.StartRecording();
            const auto active = fit.Record(&tape, inputs);
            auto pv = script.Evaluate(active.Market(), true).pv_;
            tape.FinishRecording();
            AAD::Adjoint(pv) = 1.;
            tape.Reverse();
            pvVal = AAD::Value(pv);
            for (size_t i = 0; i < quotes.size(); ++i)
                risks[i] = AAD::AdjointValue(inputs[i]) * 1.e-4;
        };
        const double aadMs = Examples::MeasureMedianMs(runAad, 1, 3);

        REQUIRE(std::abs(pvVal - native) < 1.e-6, "Replayed RFR PV differs from native PV");
        const std::string kind = trade.notionalMode_ == XccyNotionalMode_::Value_::FIXED ? "Fixed principal" : "Mark to market";
        const std::string title = kind + " (" + Date::ToString(trade.domestic_.boundaries_.front()).c_str() + " to " +
                                  Date::ToString(trade.domestic_.boundaries_.back()).c_str() + ", Native USD=" + ExampleFloat(native, 6) +
                                  ", Bytecode AAD USD=" + ExampleFloat(pvVal, 6) + ")";
        Examples::Table_ table(title, {Examples::LeftCol("Pillar", 12), Examples::RightCol("AAD (USD/bp)", 16),
                                       Examples::RightCol("Refit (USD/bp)", 16)});
        for (size_t i = 0; i < quotes.size(); ++i) {
            REQUIRE(std::abs(risks[i] - bumps[i]) < 1.e-6, "RFR quote risk differs from bump and refit");
            table.AddRow({Date::ToString(fit.Pillars()[i]).c_str(), ExampleFloat(risks[i], 6), ExampleFloat(bumps[i], 6)});
        }
        table.Print();
        perf->push_back({std::string(scenario) + " " + kind + " AAD", AAD::CurrentEngine().c_str(), "3 quotes", aadMs,
                         "vs " + Examples::FmtMs(bumpMs) + " ms bump-refit"});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    std::vector<Examples::PerfRow_> perf;
    for (bool switched : {false, true}) {
        const char* tag = switched ? "Switch 1Y" : "USD CSA";
        const auto spec = Market(switched);
        const PreparedXccyRfrCalibration_ calibration(spec);
        const auto [fit, fitMs] = Examples::TimedMedian([&] { return calibration.Fit(); }, 1, 3);
        perf.push_back({std::string(tag) + " calibration", AAD::CurrentEngine().c_str(), "3 pillars", fitMs, "median of 3"});
        ShowFit(switched ? "USD to GBP collateral switch at 1Y" : "USD cash collateral", spec, fit);
        const auto& route = spec.instruments_.front().collateral_;
        ShowRisk(tag, calibration, fit, Swap(route, {FIRST, SECOND, END}, 10.), &perf);
        auto reset = Swap(route, {Date_(2030, 7, 8), SECOND, Date_(2031, 7, 8)}, 10.);
        reset.notionalMode_ = XccyNotionalMode_::Value_::MARK_TO_MARKET;
        reset.fxFixingTimes_ = {DateTime_(SECOND.AddDays(-1), 10)};
        ShowRisk(tag, calibration, fit, reset, &perf);
    }
    Examples::PrintPerformanceTable(perf);
}
