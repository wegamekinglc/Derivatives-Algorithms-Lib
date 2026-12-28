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
    void PrintObservations(const PreparedXccyRfr_& fast) {
        const auto& swap = fast.Trade();
        Examples::Table_ table("XCCY RFR daily observation schedule",
                               {Examples::LeftCol("Index", 10), Examples::LeftCol("Rate start", 12), Examples::RightCol("Weight days", 11),
                                Examples::LeftCol("Status", 10)});
        for (const auto& currency : {swap.domestic_.currency_, swap.foreign_.currency_})
            for (const auto& row : fast.Observations(currency))
                table.AddRow({row.fixingIndex_.c_str(), Date::ToString(row.rateStart_).c_str(), std::to_string(row.weightEnd_ - row.weightStart_),
                              row.historicalRequired_ ? "fixed" : "projected"});
        table.Print();
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const Date_ friday(2027, 1, 8), monday(2027, 1, 11), tuesday(2027, 1, 12), end(2027, 1, 13);
    const DateTime_ valuation(tuesday, 10, 30);
    const XccyCashCollateral_ csa(Ccy_("GBP"), "CASH");
    const XccyRfrSwap_ swap{csa,
                            {Ccy_("USD"), 1.1e6, {"USD-ON", 11, 0}, DayBasis_("ACT_360"), {"US", {monday}}, {friday, end}, 1},
                            {Ccy_("EUR"), 1.e6, {"EUR-ON", 11, 0}, DayBasis_("ACT_360"), {"EU", {}}, {friday, end}, 2},
                            .001};
    const MarketFixingSnapshot_ history(
        {{"USD-ON", {{DateTime_(friday, 11, 0), .036}}}, {"EUR-ON", {{DateTime_(friday, 11, 0), .018}, {DateTime_(monday, 11, 0), .022}}}});
    const auto json = Script::DumpXccyRfrScriptJson(swap);
    const PreparedXccyRfr_ fast(Script::LoadXccyRfrScriptJson(json), valuation, history);
    const Script::PreparedXccyRfrScript_ script(fast);
    PrintObservations(fast);

    using Number_ = AAD::Number_;
    const Vector_<> values{.04, .025, .045, .027, 1.1, swap.spread_};
    const auto runAad = [&](bool verifyAll, std::vector<double>* outAdjoints, double* outPv, double* outPar,
                            Examples::Table_* payTable) {
        AAD::RecordingScope_ tape;
        Vector_<Number_> x(values.size());
        for (size_t i = 0; i < x.size(); ++i)
            tape.RegisterInput(x[i], values[i]);
        tape.StartRecording();
        const auto flat = [&](const String_& ccy, const Number_& rate) {
            return Handle_<Tape::DiscountCurve_<Number_>>(new Tape::DiscountPWC_<Number_>("flat", ccy, {tuesday}, {rate}));
        };
        XccyCashCurveBook_<Number_> book;
        book.AddDiscount(csa, flat("USD", x[0]));
        book.AddDiscount(csa, flat("EUR", x[1]));
        const XccyRfrMarket_<Number_> market{book.Bind(csa, swap.Pair(), valuation, x[4]),
                                             {{"USD-ON", flat("USD", x[2])}, {"EUR-ON", flat("EUR", x[3])}}};
        Number_ nativePv(0.), treePv(0.);
        if (verifyAll) {
            nativePv = fast.Evaluate(market).pv_;
            treePv = script.Evaluate(market, false).pv_;
        }
        auto result = script.Evaluate(market, true, x[5]);
        const auto par = result.ParSpread();
        tape.FinishRecording();
        AAD::Adjoint(result.pv_) = 1.;
        tape.Reverse();
        if (verifyAll) {
            // Friday runs through the Monday holiday only for USD. Both Tuesday rates still project.
            const double usd = (1. + .036 * 4. / 360.) * std::exp(.045 / 365.) - 1. + swap.spread_ * 5. / 360.;
            const double eur = (1. + .018 * 3. / 360.) * (1. + .022 / 360.) * std::exp(.027 / 365.) - 1.;
            const double reference = 1.1e6 * (eur * std::exp(-.025 * 3. / 365.) - usd * std::exp(-.04 * 2. / 365.));
            for (double pv : {AAD::Value(nativePv), AAD::Value(treePv), AAD::Value(result.pv_)})
                REQUIRE(std::abs(pv - reference) < 1.e-7, "Unexpected cross-currency RFR price");
            for (const auto& p : result.payments_)
                payTable->AddRow({Date::ToString(p.date_).c_str(), p.currency_.String(), ExampleFloat(AAD::Value(p.discountedAmount_), 6)});
            *outPv = AAD::Value(result.pv_);
            *outPar = 1.e4 * AAD::Value(par);
            outAdjoints->resize(x.size());
            for (size_t i = 0; i < x.size(); ++i)
                (*outAdjoints)[i] = AAD::AdjointValue(x[i]) * (i == 4 ? 1. : 1.e-4);
        }
    };
    Examples::Table_ payTable("Leg payments (discounted USD)",
                              {Examples::LeftCol("Date", 12), Examples::LeftCol("Currency", 8), Examples::RightCol("PV (USD)", 16)});
    std::vector<double> adjoints;
    double pvVal = 0., parBp = 0.;
    runAad(true, &adjoints, &pvVal, &parBp, &payTable);
    const double aadMs = Examples::MeasureMedianMs([&] { runAad(false, nullptr, nullptr, nullptr, nullptr); }, 1, 5);
    payTable.AddRow({"Total", "USD", ExampleFloat(pvVal, 6)});
    payTable.Print();
    std::cout << "Par spread: " << ExampleFloat(parBp, 6) << " bp\n";

    const Vector_<String_> labels{"USD discount", "EUR discount", "USD-ON", "EUR-ON", "Spot", "Spread"};
    Examples::Table_ riskTable("XCCY RFR AAD sensitivities",
                               {Examples::LeftCol("Risk factor", 16), Examples::LeftCol("Unit", 10), Examples::RightCol("Sensitivity", 18)});
    for (size_t i = 0; i < labels.size(); ++i)
        riskTable.AddRow({labels[i].c_str(), i == 4 ? "USD/unit" : "USD/bp", ExampleFloat(adjoints[i], 9)});
    riskTable.Print();
    Examples::PrintPerformanceTable({{"XCCY RFR script AAD", AAD::CurrentEngine().c_str(), "6 inputs, compiled script", aadMs, "median of 5"}});
    return 0;
}
