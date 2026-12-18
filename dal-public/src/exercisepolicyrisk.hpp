#pragma once

#include <functional>

#include <dal-public/src/value.hpp>

namespace Dal {
    struct ExerciseInputs_ {
        Handle_<ScriptProductData_> product_;
        Handle_<ModelData_> model_;
    };

    struct ExerciseBump_ {
        String_ input_;
        double step_;
    };

    struct ExercisePolicyRequest_ {
        ExerciseInputs_ inputs_;
        int paths_ = 65536;
        ScriptValuationSettings_ valuation_;
        MonteCarloSettings_ simulation_;
        Vector_<ExerciseBump_> bumps_;
        std::function<ExerciseInputs_(const std::map<String_, double>&)> rebuild_;
    };

    struct ExercisePolicyRisk_ {
        Script::RiskCoordinate_ axis_;
        double frozen_, policy_, retrained_;
    };

    struct ExerciseDifference_ {
        ExerciseBump_ bump_;
        double lowerPrice_, upperPrice_, gradient_;
    };

    struct ExercisePolicyReport_ {
        double hardPrice_, smoothPrice_;
        Vector_<ExercisePolicyRisk_> risks_;
        Vector_<ExerciseDifference_> differences_;
        Matrix_<> hessian_;
        Script::RiskResultProvenance_ provenance_;
    };

    [[nodiscard]] ExercisePolicyReport_ AnalyzeExercisePolicy(const ExercisePolicyRequest_& request);
} // namespace Dal
