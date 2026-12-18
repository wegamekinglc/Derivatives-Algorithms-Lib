#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/xccyrfrcalibration.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/xccyrfr.hpp>
#include <dal/time/dateutils.hpp>

#include "../../floatformat.hpp"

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

    void ShowFit(const XccyRfrCalibrationSpec_& spec, const XccyRfrCalibrationResult_& fit) {
        std::cout << "Pillar        Quote bp    Fitted bp    EUR fwd %     Script PV USD    Check\n" << std::string(75, '-') << '\n';
        for (size_t i = 0; i < fit.Quotes().size(); ++i) {
            const Script::PreparedXccyRfrScript_ script(Replay(spec.instruments_[i]));
            const auto pv = script.Evaluate(fit.Market(), true).pv_;
            REQUIRE(std::abs(pv) < 1.e-6, "Nonzero RFR calibration instrument PV");
            std::cout << Date::ToString(fit.Pillars()[i]) << std::setw(13) << ExampleFloat(fit.Quotes()[i] * 1.e4, 6) << std::setw(13)
                      << ExampleFloat(fit.ModelSpreads()[i] * 1.e4, 6) << std::setw(13) << ExampleFloat(fit.Forwards()[i] * 100., 6) << std::setw(18)
                      << ExampleFloat(pv, 6) << "       OK\n";
        }
    }

    void ShowRisk(const PreparedXccyRfrCalibration_& calibration, const XccyRfrCalibrationResult_& fit, const XccyRfrSwap_& trade) {
        const auto plan = Replay(trade);
        const Script::PreparedXccyRfrScript_ script(plan);
        const double native = plan.Evaluate(fit.Market()).pv_;
        const auto& quotes = fit.Quotes();
        Vector_<> bumps;
        const double step = 1.e-6;
        for (size_t i = 0; i < quotes.size(); ++i) {
            auto up = quotes, down = quotes;
            up[i] += step;
            down[i] -= step;
            const auto plus = calibration.Fit(up), minus = calibration.Fit(down);
            bumps.push_back((plan.Evaluate(plus.Market()).pv_ - plan.Evaluate(minus.Market()).pv_) * 1.e-4 / (2. * step));
        }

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

        REQUIRE(std::abs(AAD::Value(pv) - native) < 1.e-6, "Replayed RFR PV differs from native PV");
        std::cout << (trade.notionalMode_ == XccyNotionalMode_::Value_::FIXED ? "\nFixed principal    " : "\nMark to market     ")
                  << Date::ToString(trade.domestic_.boundaries_.front()) << " to " << Date::ToString(trade.domestic_.boundaries_.back())
                  << "    Native USD " << ExampleFloat(native, 6) << "    Bytecode AADET USD " << ExampleFloat(AAD::Value(pv), 6) << '\n'
                  << "Pillar                AADET USD/bp            Refit USD/bp\n"
                  << std::string(58, '-') << '\n';
        for (size_t i = 0; i < quotes.size(); ++i) {
            const double risk = AAD::AdjointValue(inputs[i]) * 1.e-4;
            REQUIRE(std::abs(risk - bumps[i]) < 1.e-6, "RFR quote risk differs from bump and refit");
            std::cout << Date::ToString(fit.Pillars()[i]) << std::setw(24) << ExampleFloat(risk, 6) << std::setw(24) << ExampleFloat(bumps[i], 6)
                      << '\n';
        }
    }
} // namespace

int main() {
    RegisterAll_::Init();
    for (bool switched : {false, true}) {
        const auto spec = Market(switched);
        const PreparedXccyRfrCalibration_ calibration(spec);
        const auto fit = calibration.Fit();
        std::cout << (switched ? "\nUSD to GBP collateral switch at 1Y\n" : "\nUSD cash collateral\n");
        ShowFit(spec, fit);
        const auto& route = spec.instruments_.front().collateral_;
        ShowRisk(calibration, fit, Swap(route, {FIRST, SECOND, END}, 10.));
        auto reset = Swap(route, {Date_(2030, 7, 8), SECOND, Date_(2031, 7, 8)}, 10.);
        reset.notionalMode_ = XccyNotionalMode_::Value_::MARK_TO_MARKET;
        reset.fxFixingTimes_ = {DateTime_(SECOND.AddDays(-1), 10)};
        ShowRisk(calibration, fit, reset);
    }
}
