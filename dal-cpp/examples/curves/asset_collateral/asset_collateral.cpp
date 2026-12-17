#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/assetcollateral.hpp>
#include <dal/storage/json.hpp>

#include "../../floatformat.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 11, 4), END(2027, 11, 4);

    template <class T_> Handle_<Tape::DiscountCurve_<T_>> Flat(const String_& name, const T_& rate) {
        return Handle_<Tape::DiscountCurve_<T_>>(new Tape::DiscountPWC_<T_>(name, "USD", {TODAY}, {rate}));
    }

    void Show(double gearing) {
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

        const double rate = gearing * .03 + .004;
        const double assetBp = AAD::AdjointValue(asset) * 1.e-4, directBp = AAD::AdjointValue(direct) * 1.e-4;
        const double delta = AAD::AdjointValue(ratio);
        for (double value : {native, script.Price(false), script.Price(true), AAD::Value(pv)})
            REQUIRE(std::abs(value - 1.e6 * std::exp(-rate)) < 1.e-6, "Unexpected collateralized value");
        REQUIRE(std::abs(assetBp + gearing * native * 1.e-4) < 1.e-7 && std::abs(directBp + native * 1.e-4) < 1.e-7 &&
                    std::abs(delta + .03 * native) < 1.e-6,
                "Unexpected collateral sensitivities");
        std::cout << std::setw(7) << ExampleFloat(gearing) << std::setw(12) << ExampleFloat(rate, 5) << std::setw(18) << ExampleFloat(native, 6)
                  << std::setw(16) << ExampleFloat(assetBp, 6) << std::setw(16) << ExampleFloat(directBp, 6) << std::setw(18)
                  << ExampleFloat(delta, 6) << '\n';
    }
} // namespace

int main() {
    RegisterAll_::Init();
    std::cout << "Gearing   Effective            PV USD    Asset USD/bp   Direct USD/bp     Gearing delta\n";
    for (double gearing : {0., 1., 1.05})
        Show(gearing);
}
