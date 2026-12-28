#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/xccyrfr.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    using Mode_ = CompoundedOisObservationMode_::Value_;
    const Date_ START(2027, 1, 8), HOLIDAY(2027, 1, 11), TODAY(2027, 1, 12), FIRST(2027, 1, 13), SECOND(2027, 1, 18), END(2027, 1, 22);
    const DateTime_ VALUATION(TODAY, 10, 30);

    XccyRfrSwap_ Trade() {
        const Vector_<Date_> dates{START, FIRST, SECOND, END};
        XccyRfrSwap_ trade{XccyCashCollateral_(Ccy_("GBP"), "CASH"),
                           {Ccy_("USD"), 1.1e6, {"USD-ON", 11, 0}, DayBasis_("ACT_360"), {"US", {HOLIDAY}}, dates, 1},
                           {Ccy_("EUR"), 1.e6, {"EUR-ON", 11, 0}, DayBasis_("ACT_360"), {"EU", {}}, dates, 2},
                           .001};
        trade.finalNotionalExchange_ = true;
        trade.notionalMode_ = XccyNotionalMode_::Value_::MARK_TO_MARKET;
        trade.fxFixingTimes_ = {DateTime_(TODAY, 10), DateTime_(Date_(2027, 1, 15), 10)};
        return trade;
    }

    MarketFixingSnapshot_ History(const XccyRfrSwap_& trade) {
        const DateTime_ previous(START.AddDays(-1), 11), friday(START, 11);
        return MarketFixingSnapshot_({{FxIndexName(trade.Pair()), {{trade.fxFixingTimes_.front(), 1.09}}},
                                      {"USD-ON", {{previous, .031}, {friday, .036}}},
                                      {"EUR-ON", {{previous, .017}, {friday, .018}, {DateTime_(HOLIDAY, 11), .022}}}});
    }

    void ShowPayments(const XccyRfrResult_<AAD::Number_>& result) {
        Examples::Table_ table("XCCY RFR reset payments (None observation mode)",
                               {Examples::LeftCol("Date", 12), Examples::LeftCol("Currency", 8), Examples::LeftCol("Kind", 10),
                                Examples::RightCol("PV (USD)", 16)});
        for (const auto& payment : result.payments_) {
            const auto date = payment.date_;
            const auto kind = date == FIRST || date == SECOND ? "reset" : date == END ? "principal" : "interest";
            table.AddRow({Date::ToString(date).c_str(), payment.currency_.String(), kind, ExampleFloat(AAD::Value(payment.discountedAmount_), 6)});
        }
        table.Print();
    }

    void Price(XccyRfrSwap_ trade,
               const CompoundedOisObservationConvention_& rule,
               double expected,
               Examples::Table_* summary,
               std::vector<Examples::PerfRow_>* perf) {
        trade.domestic_.observation_ = trade.foreign_.observation_ = rule;
        const auto source = Script::DumpXccyRfrScriptJson(trade);
        const PreparedXccyRfr_ fast(Script::LoadXccyRfrScriptJson(source), VALUATION, History(trade));
        const Script::PreparedXccyRfrScript_ script(fast);

        double pvVal = 0., parBp = 0., spotRisk = 0., spreadRisk = 0.;
        const auto runAad = [&](bool showPayments) {
            using Number_ = AAD::Number_;
            AAD::RecordingScope_ tape;
            Number_ spot, spread;
            tape.RegisterInput(spot, 1.10);
            tape.RegisterInput(spread, trade.spread_);
            tape.StartRecording();
            const auto flat = [](const String_& ccy, double rate) {
                return Handle_<Tape::DiscountCurve_<Number_>>(new Tape::DiscountPWC_<Number_>("flat", ccy, {TODAY}, {Number_(rate)}));
            };
            XccyCashCurveBook_<Number_> book;
            book.AddDiscount(trade.collateral_, flat("USD", .04));
            book.AddDiscount(trade.collateral_, flat("EUR", .025));
            const XccyRfrMarket_<Number_> market{book.Bind(trade.collateral_, trade.Pair(), VALUATION, spot),
                                                 {{"USD-ON", flat("USD", .045)}, {"EUR-ON", flat("EUR", .027)}}};
            auto result = script.Evaluate(market, true, spread);
            const auto par = result.ParSpread();
            tape.FinishRecording();
            AAD::Adjoint(result.pv_) = 1.;
            tape.Reverse();

            REQUIRE(std::abs(AAD::Value(result.pv_) - expected) < 1.e-7, "Unexpected reset swap PV");
            REQUIRE(std::abs(AAD::AdjointValue(spread) - AAD::Value(result.spreadSensitivity_)) < 1.e-8, "Unexpected reset swap spread risk");
            if (showPayments)
                ShowPayments(result);
            pvVal = AAD::Value(result.pv_);
            parBp = AAD::Value(par) * 1.e4;
            spotRisk = AAD::AdjointValue(spot);
            spreadRisk = AAD::AdjointValue(spread) * 1.e-4;
        };
        runAad(rule.mode_ == Mode_::None);
        const double aadMs = Examples::MeasureMedianMs([&] { runAad(false); }, 1, 5);
        summary->AddRow({rule.mode_.String(), ExampleFloat(pvVal, 6), ExampleFloat(parBp, 6), ExampleFloat(spotRisk, 6),
                         ExampleFloat(spreadRisk, 6)});
        perf->push_back({std::string(rule.mode_.String()) + " reset AAD", AAD::CurrentEngine().c_str(), "2 inputs, compiled", aadMs, "median of 5"});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto trade = Trade();
    Examples::Table_ summary("XCCY RFR reset swap by observation mode",
                             {Examples::LeftCol("Mode", 18), Examples::RightCol("PV (USD)", 14), Examples::RightCol("Par (bp)", 12),
                              Examples::RightCol("Spot (USD/unit)", 16), Examples::RightCol("Spread (USD/bp)", 16)});
    std::vector<Examples::PerfRow_> perf;
    Price(trade, {Mode_::None}, -339.954642239, &summary, &perf);
    Price(trade, {Mode_::Lookback, 1, 0}, -288.739263950, &summary, &perf);
    Price(trade, {Mode_::ObservationShift, 1, 0}, -330.881749761, &summary, &perf);
    Price(trade, {Mode_::Lockout, 0, 1}, -328.444307840, &summary, &perf);
    summary.Print();
    Examples::PrintPerformanceTable(perf);
    return 0;
}
