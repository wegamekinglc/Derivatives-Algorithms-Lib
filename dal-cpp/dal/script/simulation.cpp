//
// Created by wegam on 2022/11/6.
//

#include <dal/math/random/validation_internal.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/script/amc.hpp>
#include <dal/script/amcsource.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::Script {
    namespace Detail {
        SimulationObserver_*& SimulationObserver() {
            static thread_local SimulationObserver_* observer = nullptr;
            return observer;
        }
    } // namespace Detail

    SimResults_ MCCashflowSimulation(const ScriptProductData_& product,
                                     const Handle_<ModelData_>& modelData,
                                     size_t nPaths,
                                     const ScriptValuationSettings_& valuation,
                                     const MonteCarloSettings_& simulation,
                                     const ScriptProductSettings_& contract,
                                     LsmcDiagnostics_* diagnostics,
                                     Vector_<AmcPvStats_>* pvDiagnostics,
                                     const std::function<void(const PreparedScript_&)>& onPrepared) {
        const AAD::EngineScope_ selected(simulation.aadEngine_);
        const auto source = ParseAmcSource(product);
        REQUIRE2(source, "InvalidAmcSource: expected a STREAM declaration", ScriptError_);
        return MCAmericanCashflowSimulation(product, *source, modelData, nPaths, valuation, simulation, contract, diagnostics, pvDiagnostics,
                                            onPrepared);
    }

    std::unique_ptr<Random_>
    CreateRNG(const String_& method, size_t nDim, bool useBb, std::optional<uint64_t> scrambleKey, const String_& normalPrecision) {
        ValidateRNG(method);
        ValidateNormalPrecision(normalPrecision);
        REQUIRE2(!scrambleKey || method == "sobol", "InvalidSetting: a Sobol digital shift requires simulation.rsg_=sobol", ScriptError_);
        if (nDim == 0)
            return nullptr;
        std::unique_ptr<Random_> rsg;
        const bool precise = normalPrecision == "Precise";
        if (method == "sobol") {
            REQUIRE(nDim < 21201, "InvalidRandomInput: field=/n_dim; expected=integer in [0,21200]; actual=" + String_(std::to_string(nDim)));
            rsg = scrambleKey ? NewDigitallyShiftedSobol(static_cast<int>(nDim), 2048, *scrambleKey, precise, precise)
                              : NewSobol(static_cast<int>(nDim), 2048, precise, precise);
        } else if (method == "mrg32")
            rsg = New(RNGType_("MRG32"), 1024, nDim, precise);
        else if (method == "irn")
            rsg = New(RNGType_("IRN"), 1024, nDim, precise);
        else
            THROW("rng method is not known");

        if (useBb)
            return std::make_unique<BrownianBridge_>(std::move(rsg));
        return rsg;
    }
} // namespace Dal::Script
