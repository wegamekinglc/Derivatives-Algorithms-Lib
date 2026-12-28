#pragma once

#include <cstddef>
#include <functional>

#include <dal/math/vectors.hpp>
#include <dal/script/portfoliobatch.hpp>

namespace Dal::Script::Detail {
    struct JitPortfolioSelection_ {
        const PreparedPortfolio_& portfolio_;
        size_t group_;
        const Vector_<PortfolioBatchOutput_>& outputs_;
        const Vector_<size_t>& tradePositions_;
        const Vector_<size_t>& outputEvaluators_;
        const Vector_<double>& weights_;
        const PortfolioInputColumns_* modelInputs_;
        const PortfolioGradientSelection_* gradients_;
        AadExecution_* execution_;
    };

    bool TryJitPortfolioPassiveBatches(
        const JitPortfolioSelection_& selection,
        const std::function<void(const std::function<PortfolioWeightedBatchResult_(const PathBatch_&)>&)>& consume);

    bool TryJitPortfolioWeightedBatches(
        const JitPortfolioSelection_& selection,
        const std::function<void(const std::function<PortfolioWeightedBatchResult_(const PathBatch_&)>&)>& consume);

    bool TryJitPortfolioJacobianBatches(
        const JitPortfolioSelection_& selection,
        size_t width,
        const std::function<void(const std::function<PortfolioJacobianBatchResult_(const PathBatch_&)>&)>& consume);
} // namespace Dal::Script::Detail
