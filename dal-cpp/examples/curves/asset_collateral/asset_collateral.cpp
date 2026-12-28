#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/assetcollateral.hpp>
#include <dal/storage/json.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 11, 4), END(2027, 11, 4);

    template <class T_> Handle_<Tape::DiscountCurve_<T_>> Flat(const String_& name, const T_& rate) {
        return Handle_<Tape::DiscountCurve_<T_>>(new Tape::DiscountPWC_<T_>(name, "USD", {TODAY}, {rate}));
    }

    void Show(double gearing, Examples::Table_* table, double* aadMsTotal) {
        const AssetCollateral_ terms(Ccy_("USD"), "CSA1", "UST", gearing);
        const Tape::AssetCollateralCurve_<> curve("effective", terms, Flat("asset", .03), Flat("direct", .004));
        const double native = 1.e6 * curve(TODAY, END);
        const Handle_<Script::ScriptProductData_> source(
            new Script::ScriptProductData_("payment", {Cell_(TODAY.AddDays(90))}, {"pay PAYS 1000000 ON 2027-11-04"}));
        const auto json = JSON::WriteString(Script::AssetCollateralScript_("trade", terms, source));
        const auto trade = handle_cast<Script::AssetCollateralScript_>(JSON::ReadString(json, false));
        Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        const Script::PreparedAssetCollateralScript_ script(*trade, curve, valuation);

        double pvVal = 0.0, assetBp = 0.0, directBp = 0.0, delta = 0.0;
        const double ms = Examples::MeasureMedianMs(
            [&] {
                AAD::RecordingScope_ recording;
                AAD::Number_ asset, direct, ratio;
                recording.RegisterInput(asset, .03);
                recording.RegisterInput(direct, .004);
                recording.RegisterInput(ratio, gearing);
                recording.StartRecording();
                const Tape::AssetCollateralCurve_<AAD::Number_> active("risk", terms, Flat("asset", asset), Flat("direct", direct), ratio);
                auto pv = script.Price(active, true);
                recording.FinishRecording();
                AAD::Adjoint(pv) = 1.;
                recording.Reverse();
                pvVal = AAD::Value(pv);
                assetBp = AAD::AdjointValue(asset) * 1.e-4;
                directBp = AAD::AdjointValue(direct) * 1.e-4;
                delta = AAD::AdjointValue(ratio);
            },
            1, 5);
        *aadMsTotal += ms;

        const double rate = gearing * .03 + .004;
        for (double value : {native, script.Price(false), script.Price(true), pvVal})
            REQUIRE(std::abs(value - 1.e6 * std::exp(-rate)) < 1.e-6, "Unexpected collateralized value");
        REQUIRE(std::abs(assetBp + gearing * native * 1.e-4) < 1.e-7 && std::abs(directBp + native * 1.e-4) < 1.e-7 &&
                    std::abs(delta + .03 * native) < 1.e-6,
                "Unexpected collateral sensitivities");
        table->AddRow({Examples::FmtFixed(gearing, 2), Examples::FmtFixed(rate, 5), Examples::FmtFixed(native, 6), Examples::FmtFixed(assetBp, 6),
                       Examples::FmtFixed(directBp, 6), Examples::FmtFixed(delta, 6), Examples::FmtMs(ms)});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    Examples::Table_ table("Single-asset collateralized payment and AAD sensitivities",
                           {Examples::RightCol("Gearing", 8), Examples::RightCol("Effective", 10), Examples::RightCol("PV USD", 15),
                            Examples::RightCol("Asset USD/bp", 14), Examples::RightCol("Direct USD/bp", 14), Examples::RightCol("Gearing delta", 15),
                            Examples::RightCol("AAD (ms)", 10)});
    double aadMsTotal = 0.0;
    for (double gearing : {0., 1., 1.05})
        Show(gearing, &table, &aadMsTotal);
    table.Print(std::cout, true);
    Examples::PrintPerformanceTable({{"Script AAD (3 gearings)", AAD::CurrentEngine().c_str(), "3 evaluations", aadMsTotal, "sum of medians"}});
    return 0;
}
