#pragma once

#include <functional>

#include <dal/protocol/cashflowexplanation.hpp>
#include <dal/script/amcsource.hpp>
#include <dal/script/lsmc.hpp>

namespace Dal {
    class ModelData_;

    namespace Script {
        struct SimResults_;

        struct AmcPvStats_ {
            Date_ date_;
            String_ stream_;
            size_t sourceRow_;
            Vector_<String_> features_;
            ExerciseRegression_ fit_;
            size_t nPricingPaths_ = 0;
            double estimateMean_ = 0.0;
            double realizedMean_ = 0.0;
            double rootMeanSquareError_ = 0.0;
        };

        void ValidateAmcPricingModel(const AmcSource_& source, const Handle_<ModelData_>& model, const Date_& evaluationDate);

        [[nodiscard]] CashflowExplanation_ ExplainCashflows(const ScriptProductData_& data,
                                                           const Handle_<ModelData_>& model,
                                                           size_t nPaths,
                                                           const ScriptValuationSettings_& valuation,
                                                           const MonteCarloSettings_& simulation = {});

        SimResults_ MCAmericanCashflowSimulation(const ScriptProductData_& data,
                                                 const AmcSource_& source,
                                                 const Handle_<ModelData_>& model,
                                                 size_t nPaths,
                                                 const ScriptValuationSettings_& valuation,
                                                 const MonteCarloSettings_& simulation,
                                                 const ScriptProductSettings_& contract = {},
                                                 LsmcDiagnostics_* diagnostics = nullptr,
                                                 Vector_<AmcPvStats_>* pvDiagnostics = nullptr,
                                                 const std::function<void(const PreparedScript_&)>& onPrepared = {});
    } // namespace Script
} // namespace Dal
