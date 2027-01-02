#pragma once

#include <cstddef>
#include <optional>

#include <dal/indice/fixingsnapshot.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/base.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/netting.hpp>
#include <dal/script/event.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/settings.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    // Specification to bridge ANY DAL payoff script (ScriptProductData_ — autocallables, TARNs, barriers,
    // snowballs, range accruals, equity/IR/FX hybrids) into the xVA netting engine via out-of-sample AMC regression.
    struct ScriptExoticSpec_ {
        String_ tradeId_;
        String_ nettingSetId_;
        Handle_<Script::ScriptProductData_> product_;
        Script::ScriptValuationSettings_ valuationSettings_;
        Script::ScriptProductSettings_ contractSettings_;
        Handle_<MarketFixingSnapshot_> fixingSnapshot_;
        // Optional script state variable names (e.g. "alive", "accrued", "knockedIn") included as regression features.
        Vector_<String_> stateVariableFeatures_;
        // True = our bank receives script payoff (long); false = counterparty receives script payoff (short).
        bool isLong_ = true;
        int basisDegree_ = 2;
        size_t trainingPaths_ = 8192;
        int trainingSeedOffset_ = 13579;
        String_ trainingRsg_ = "rqmc";

        void Validate() const;
    };

    struct ScriptAmcDiagnostics_ {
        String_ tradeId_;
        double t0Pv_ = 0.0;
        double t0PvStdError_ = 0.0;
        size_t trainingPaths_ = 0;
        size_t pricingPaths_ = 0;
        Vector_<Date_> observationDates_;
        Vector_<> meanPredictedMtm_;
        Vector_<> meanRealizedMtm_;
        Vector_<> outOfSampleRmse_;
    };

    struct ScriptExoticExposureResult_ {
        TradeExposureChunk_ exposure_;
        PortfolioXvaResult_ xva_;
        ScriptAmcDiagnostics_ diagnostics_;
    };

    struct PortfolioWithScriptExoticsResult_ {
        PortfolioXvaResult_ xva_;
        Vector_<ScriptAmcDiagnostics_> scriptDiagnostics_;
    };

    // Evaluates pathwise conditional MTM exposure and xVA for a single arbitrary DAL payoff script under any
    // ModelData_ supported by ModelFactory (BlackScholes, LocalVol/Dupire, GSR, MultiFactorGSR, Hybrid, XccyGaussian).
    [[nodiscard]] ScriptExoticExposureResult_ EvaluateScriptExoticExposure(const Handle_<ModelData_>& model,
                                                                           const ScriptExoticSpec_& spec,
                                                                           const XvaEvaluationConfig_& config);

    // Evaluates a portfolio of arbitrary DAL payoff scripts sharing identical pricing paths and ScenarioIdentity_,
    // netting across trades and applying bilateral CSA, MPOR, and unilateral/bilateral CVA/DVA.
    [[nodiscard]] PortfolioWithScriptExoticsResult_ EvaluatePortfolioWithScriptExoticsXva(const Handle_<ModelData_>& model,
                                                                                          const Vector_<ScriptExoticSpec_>& scripts,
                                                                                          const XvaEvaluationConfig_& config);
} // namespace Dal::Xva
