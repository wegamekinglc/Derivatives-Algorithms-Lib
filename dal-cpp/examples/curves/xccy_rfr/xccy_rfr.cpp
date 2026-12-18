#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>

#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/xccyrfr.hpp>

#include "../../floatformat.hpp"

using namespace Dal;

namespace {
    void PrintObservations(const PreparedXccyRfr_& fast) {
        const auto& swap = fast.Trade();
        for (const auto& currency : {swap.domestic_.currency_, swap.foreign_.currency_})
            for (const auto& row : fast.Observations(currency))
                std::cout << row.fixingIndex_ << " " << Date::ToString(row.rateStart_) << " days " << (row.weightEnd_ - row.weightStart_)
                          << (row.historicalRequired_ ? " fixed" : " projected") << '\n';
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
    AAD::RecordingScope_ tape;
    const Vector_<> values{.04, .025, .045, .027, 1.1, swap.spread_};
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
    const auto native = fast.Evaluate(market);
    const auto tree = script.Evaluate(market, false);
    auto result = script.Evaluate(market, true, x[5]);
    const auto par = result.ParSpread();
    tape.FinishRecording();
    AAD::Adjoint(result.pv_) = 1.;
    tape.Reverse();

    // Friday runs through the Monday holiday only for USD. Both Tuesday rates still project.
    const double usd = (1. + .036 * 4. / 360.) * std::exp(.045 / 365.) - 1. + swap.spread_ * 5. / 360.;
    const double eur = (1. + .018 * 3. / 360.) * (1. + .022 / 360.) * std::exp(.027 / 365.) - 1.;
    const double reference = 1.1e6 * (eur * std::exp(-.025 * 3. / 365.) - usd * std::exp(-.04 * 2. / 365.));
    for (double pv : {AAD::Value(native.pv_), AAD::Value(tree.pv_), AAD::Value(result.pv_)})
        REQUIRE(std::abs(pv - reference) < 1.e-7, "Unexpected cross-currency RFR price");
    for (const auto& p : result.payments_)
        std::cout << Date::ToString(p.date_) << " " << p.currency_.String() << " leg PV in USD " << ExampleFloat(AAD::Value(p.discountedAmount_), 6)
                  << '\n';
    std::cout << "PV in USD " << ExampleFloat(AAD::Value(result.pv_), 6) << "\nPar spread in bp " << ExampleFloat(1.e4 * AAD::Value(par), 6) << '\n';
    const Vector_<String_> labels{"USD discount", "EUR discount", "USD-ON", "EUR-ON", "Spot", "Spread"};
    for (size_t i = 0; i < x.size(); ++i)
        std::cout << labels[i] << (i == 4 ? " USD/unit " : " USD/bp ") << ExampleFloat(AAD::AdjointValue(x[i]) * (i == 4 ? 1. : 1.e-4), 9) << '\n';
    return 0;
}
