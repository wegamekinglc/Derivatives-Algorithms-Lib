#include <cmath>
#include <iostream>
#include <numeric>
#include <sstream>

#include <dal-public/src/calendar.hpp>
#include <dal-public/src/dupirerisk.hpp>
#include <dal-public/src/europeanpderisk.hpp>
#include <dal-public/src/global.hpp>
#include <dal-public/src/interp.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/src/storage.hpp>
#include <dal-public/src/value.hpp>
#include <dal/math/aad/forwardoverreverse.hpp>
#include <dal/model/dupirerisk.hpp>
#include <dal/model/ivs.hpp>
#include <dal/script/simulation.hpp>
#include <dal/script/visitor/debugger.hpp>
#include <dal/utilities/numerics.hpp>

namespace {
    bool CheckDebuggerTreeEncoding() {
        const std::string expected[] = {
            "\xe2\x94\x9c\xe2\x94\x80\xe2\x94\x80 \n\xe2\x94\x94\xe2\x94\x80\xe2\x94\x80 \n\xe2\x94\x82   \n    \n+\n"
            "\xe2\x88\x92\n\xc3\x97\n\xc3\xb7\n^\n\xe2\x88\x92\nln\nexp\n\xe2\x88\x9a\nmax\nmin\n=\n>\n"
            "\xe2\x89\xa5\n\xe2\x88\xa7\n\xe2\x88\xa8\n\xc2\xac\n\xe2\x8a\xa4\n\xe2\x8a\xa5\n\xe2\x86\x90\n\xe2\x87\x90\n"
            "\xe2\x96\xb6 \n\xe2\x96\xb7 \n? \n\xf0\x9f\x93\x85\n\xc2\xb7\n\xe2\x9f\xa8\n\xe2\x9f\xa9\n\xce\xb5\n",
            "|-- \n`-- \n|   \n    \n+\n-\n*\n/\n^\n-\nln\nexp\nsqrt\nmax\nmin\n=\n>\n>=\nand\nor\nnot\ntrue\nfalse\n<-\n<=\n> \n. \n? "
            "\n#\n@\n<\n>\neps\n"};
        for (const bool ascii : {false, true}) {
            const auto& style = Dal::Script::TreeStyle(ascii);
            std::ostringstream actual;
            for (const auto* symbol :
                 {style.tee,    style.elbow,  style.pipe, style.blank, style.plus,   style.minus,   style.times, style.over,  style.power,
                  style.negate, style.logS,   style.expS, style.sqrtS, style.maxS,   style.minS,    style.eqS,   style.gtS,   style.geS,
                  style.andS,   style.orS,    style.notS, style.trueS, style.falseS, style.assignS, style.paysS, style.thenS, style.elseS,
                  style.condS,  style.eventS, style.dotS, style.lAng,  style.rAng,   style.epsS})
                actual << symbol << '\n';
            if (actual.str() != expected[ascii]) {
                std::cerr << "Installed debugger tree symbol bytes differ; ascii=" << ascii << '\n';
                return false;
            }
        }
        return true;
    }

    bool CheckOwningEuropeanPdeBoundary() {
        Dal::EuropeanPdeRiskRequest_ request;
        request.settings_.gridPoints_ = 9;
        request.settings_.ordinarySteps_ = 8;
        request.numericPayloadBudgetBytes_ = 688;
        const auto resolved = Dal::ResolveEuropeanPdeSettings(request.settings_);
        if (resolved.spotIndex_ != 2 || request.settings_.spotIndex_)
            return false;
        const auto result = Dal::EvaluateEuropeanPdeRisk(request);
        return std::abs(result.prices_[0] - 4.153690693968586) < 1e-10 && std::abs(result.jacobian_(1, 2) - 0.8605082862555484) < 1e-9 &&
               result.transposeBackwardErrors_.Rows() == 10 && result.execution_.numericPayloadBytes_ == 688 &&
               result.method_ == "NativeAADFixedGridEuropeanTheta";
    }

    bool CheckMonteCarloSecondOrderBoundary() {
        Dal::Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = Dal::Date_(2026, 1, 2);
        const auto product = Dal::NewScriptProduct("installed-second-order", {Dal::Cell_("SCALE"), Dal::Cell_(Dal::Date_(2026, 1, 2))},
                                                   {"2", "pay PAYS SCALE * FIX(EQ[INSTALLED]) ^ 2"});
        Dal::Script::MonteCarloSettings_ settings;
        settings.secondOrderInputs_ = {"spot", "SCALE"};
        const auto result = Dal::ValueByMonteCarlo(product, Dal::NewBSModelData("installed-model", 10, 0.2, 0.03, 0.01), 1, valuation, settings);
        return std::abs(result.at("PV") - 200) < 1e-10 && std::abs(result.at("d_spot") - 40) < 1e-10 &&
               std::abs(result.at("d2_spot") - 4) < 1e-10 && std::abs(result.at("d2_SCALE")) < 1e-10;
    }

    bool CheckSmoothCurvature() {
        Dal::AAD::ForwardOverReverseRequest_ request;
        request.directions_ = Dal::Matrix_<>(1, 1, 1.0);
        const auto result = Dal::AAD::EvaluateForwardOverReverse(
            [](Dal::AAD::RecordingScope_*, const Dal::Vector_<Dal::AAD::ForwardOverReverseNumber_>& x) { return x[0] * x[0] * x[0] * x[0]; }, {2.0},
            request);
        return result.Value() == 16.0 && result.Gradient()[0] == 32.0 && result.HessianProducts()(0, 0) == 48.0 &&
               result.DirectionalDerivatives()[0] == 32.0 && result.Execution().reverseSweeps_ == 2;
    }

    class ConsumerIVS_ final : public Dal::AAD::IVS_ {
    public:
        explicit ConsumerIVS_(double rate = 0.0, double dividend = 0.0) : IVS_(100.0, rate, dividend) {}
        [[nodiscard]] double ImpliedVol(double, double) const override { return 0.2; }
    };

    bool CheckHybridPullback(const Dal::DupireCalibrationSnapshot_& calibration) {
        Dal::HybridSettings_ settings;
        settings.domesticCurrency_ = "USD";
        settings.components_ = {Dal::NewHybridLocalVolEquityData("equity", "EQ[INSTALLED]", "USD", "W_EQ", calibration.Spot(),
                                                                 calibration.DividendYield(), calibration.Surface(), 0.25),
                                Dal::NewHybridDeterministicRateData("rate", "USD", calibration.Rate())};
        settings.correlation_ = Dal::NewHybridConstantCorrelationData("correlation", {"W_EQ"}, Dal::Matrix_<>(1, 1, 1.0));
        const auto model = Dal::NewHybridModelData("installed-hybrid", settings);
        const auto product = Dal::NewScriptProduct("installed-quotes", {Dal::Cell_(Dal::Date_(2027, 9, 12))},
                                                   {"pay PAYS FIX(EQ[INSTALLED]) * FIX(EQ[INSTALLED]) / 100"});
        Dal::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = Dal::Date_(2026, 9, 12);
        const auto source = Dal::ValueByMonteCarloWithRisk(product, model, 257, {}, valuation);
        const auto convenience = Dal::NewDupireModelData("installed-hybrid", calibration, "EQ[INSTALLED]", "USD", "W_EQ", 0.25);
        const auto comparable = Dal::ValueByMonteCarloWithRisk(product, convenience, 257, {}, valuation);
        if (comparable.Values() != source.Values() || comparable.Jacobian().Rows() != source.Jacobian().Rows() ||
            comparable.Jacobian().Cols() != source.Jacobian().Cols() ||
            !std::equal(comparable.Jacobian().begin(), comparable.Jacobian().end(), source.Jacobian().begin()))
            return false;
        const auto extracted = Dal::ExtractDupireParameterAdjoints(source, calibration, "equity");
        const auto reference = Dal::PullbackDupireCalibration(calibration, extracted);
        const auto result = Dal::PullbackDupireScriptRisk(source, calibration, "equity");
        return extracted.adjoints_(0, 0) == source.Jacobian()(0, 2) && result.Valuation().Values()[0] == source.Values()[0] &&
               result.Method() == "NativeAADThenNativeAADCalibrationVJP" &&
               std::equal(reference.TotalAdjoints().begin(), reference.TotalAdjoints().end(), result.QuoteRisk().TotalAdjoints().begin());
    }

    bool CheckFlatConvenience(const Dal::DupireRiskInputs_& inputs) {
        const Dal::BSModelData_ model("flat", 100.0, 0.2, 0.05, 0.02);
        const auto actual = Dal::CalibrateDupireWithRisk(model, inputs);
        const auto expected = Dal::CalibrateDupireWithRisk(ConsumerIVS_(model.rate_, model.div_), inputs);
        return actual.Matches(expected) && actual.Rate() == 0.05 && actual.DividendYield() == 0.02;
    }

} // namespace

int main() {
    if (!CheckDebuggerTreeEncoding())
        return 18;
    if (!CheckOwningEuropeanPdeBoundary())
        return 17;
    if (!CheckSmoothCurvature())
        return 1;
    Dal::InitGlobalData(1);
    const auto product = Dal::NewScriptProduct("installed-risk", {Dal::Cell_(Dal::Date_(2026, 9, 22))}, {"pay PAYS SPOT()"});
    const auto model = Dal::NewBSModelData("installed-model", 100.0, 0.0, 0.0, 0.0);
    Dal::ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = Dal::Date_(2026, 9, 12);
    Dal::Script::RiskRequest_ request;
    request.inputs_ = Dal::Vector_<Dal::String_>{"model:0"};
    const auto risk = Dal::ValueByMonteCarloWithRisk(product, model, 1, request, valuation);
    const auto reference = Dal::ValueByMonteCarlo(product, model, 1, valuation, Dal::DefaultRiskMonteCarloSettings());
    if (risk.Values()[0] != reference.at("PV") || risk.Jacobian()(0, 0) != reference.at("d_spot") || std::abs(risk.Values()[0] - 100.0) > 1e-10 ||
        std::abs(risk.Jacobian()(0, 0) - 1.0) > 1e-10 || risk.InputAxis()[0].id_ != "model:0")
        return 6;
    const ConsumerIVS_ ivs;
    const Dal::DupireRiskInputs_ inputs{{90.0, 110.0}, {0.5, 1.0}, Dal::Matrix_<>(2, 2, 0.0), {80.0, 100.0, 120.0}, 10.0, {0.5, 1.0}, 0.5};
    const auto calibration = Dal::CalibrateDupireWithRisk(ivs, inputs);
    const auto& vols = calibration.Surface()->vols_;
    const auto quoteRisk =
        Dal::PullbackDupireCalibration(calibration, Dal::DupireParameterAdjoints_{calibration, Dal::Matrix_<>(vols.Rows(), vols.Cols(), 1.0)});
    const double nodes = static_cast<double>(vols.Rows() * vols.Cols());
    const double parallelQuoteRisk = std::accumulate(quoteRisk.TotalAdjoints().begin(), quoteRisk.TotalAdjoints().end(), 0.0);
    if (std::abs(parallelQuoteRisk - nodes) > 3e-5 * nodes || quoteRisk.Unit() != "decimal-vol" || quoteRisk.TotalAdjoints().Rows() != 2 ||
        quoteRisk.TotalAdjoints().Cols() != 2)
        return 7;
    if (!CheckHybridPullback(calibration))
        return 8;
    if (!CheckFlatConvenience(inputs))
        return 9;
    if (!CheckMonteCarloSecondOrderBoundary())
        return 14;
    const auto merton = Dal::NewMertonIVS(100.0, 0.2, 0.08, -0.1, 0.15);
    const Dal::AAD::MertonIVS_ mertonReference(100.0, 0.2, 0.08, -0.1, 0.15);
    if (merton.ImpliedVol(105.0, 0.4) != mertonReference.ImpliedVol(105.0, 0.4))
        return 10;
    const Dal::Date_ start(2026, 1, 1);
    if (start.AddDays(1) - start != 1)
        return 1;

    const Dal::Vector_<> x{0.0, 1.0};
    const Dal::Vector_<> y{1.0, 3.0};
    if (Dal::Accumulate(y) != 4.0 || Dal::InnerProduct(x, y) != 3.0)
        return 5;
    const auto interp = Dal::Interp1NewLinear("installed-consumer", x, y);
    if (interp.IsEmpty() || Dal::Interp1Get(interp, {0.5})[0] != 2.0)
        return 2;

    const Dal::Holidays_ holidays("");
    if (Dal::NextBusinessDay(holidays, Dal::Date_(2026, 1, 31)) != Dal::Date_(2026, 2, 2))
        return 3;

    const auto payload = Dal::WriteObjectJson(*interp);
    const auto restored = Dal::handle_cast<Dal::Interp1_>(Dal::ReadObjectJson(payload.data(), payload.size()));
    return restored.IsEmpty() || Dal::Interp1Get(restored, {0.5})[0] != 2.0 ? 4 : 0;
}
