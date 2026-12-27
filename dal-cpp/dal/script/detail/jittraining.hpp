#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include <dal/math/vectors.hpp>
#include <dal/model/base.hpp>
#include <dal/script/detail/traininggaussians.hpp>
#include <dal/script/simulation.hpp>
#include <dal/script/visitor/compiler.hpp>
#include <dal/script/visitor/evalstate.hpp>

namespace Dal::Script::Detail {
    inline uint64_t LsmcScrambleKey(bool pricing, int seed, size_t replicate = 0) {
        return (static_cast<uint64_t>(pricing) << 63) | (static_cast<uint64_t>(seed) << 32) | static_cast<uint64_t>(replicate);
    }

    struct JitLsmcTrainingRequest_ {
        const PreparedScript_& prepared_;
        const AAD::Model_<double>& model_;
        const ModelData_* modelData_;
        const ScriptCompiled_* compiled_;
        const Vector_<size_t>& eventToPays_;
        const Vector_<size_t>& eventToExercise_;
        const Vector_<size_t>& paysEventIds_;
        size_t exerciseDayCount_;
        bool anyConditional_;
        const BatchPlan_& batchPlan_;
        size_t pathOffset_;
        std::optional<uint64_t> scrambleKey_;
        const Vector_<>* constValues_;
        TrainingGaussians_* gaussians_;
        size_t gaussianOffset_;
        LsmcRows_* pays_;
        LsmcRows_* xByDay_;
        LsmcRows_* hByDay_;
        LsmcRows_* discountByEvent_;
    };

    struct JitLsmcValueRequest_ {
        const PreparedScript_& prepared_;
        const AAD::Model_<double>& model_;
        const ModelData_& modelData_;
        const ScriptCompiled_* compiled_;
        const JitExercise_& exercise_;
        const Vector_<>* constValues_;
        size_t nPaths_;
        double* value_;
    };

    struct JitLsmcHardReplayRequest_ {
        const PreparedScript_& prepared_;
        const AAD::Model_<double>& model_;
        const ModelData_* modelData_;
        const ScriptCompiled_* compiled_;
        const Vector_<size_t>& eventToExercise_;
        const Vector_<ExerciseRegression_>& regressions_;
        bool anyConditional_;
        const BatchPlan_& batchPlan_;
        size_t pricingOffset_;
        std::optional<uint64_t> scrambleKey_;
        double* sumOut_;
        double* sumSqOut_;
        Vector_<size_t>* exerciseCountsOut_;
        AadExecution_* execution_ = nullptr;
    };

    bool TryJitLsmcTraining(const JitLsmcTrainingRequest_& request);
    bool TryJitSecondOrder(const ScriptProduct_& product,
                           const PreparedScript_* prepared,
                           const AAD::Model_<double>& model,
                           const ModelData_& data,
                           const ScriptCompiled_* program,
                           const AADBatchSettings_& settings,
                           const std::vector<size_t>& secondOrderCols,
                           SimResults_* result,
                           const JitExercise_* exercise);
    bool TryJitLsmcValue(const JitLsmcValueRequest_& request);
    bool TryJitLsmcHardReplay(const JitLsmcHardReplayRequest_& request);
} // namespace Dal::Script::Detail
