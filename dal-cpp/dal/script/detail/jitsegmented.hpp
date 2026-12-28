#pragma once

#include <cstddef>
#include <memory>

#include <dal/math/random/base.hpp>
#include <dal/math/vectors.hpp>
#include <dal/script/segmentedmontecarlo.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::Script::Detail {
    struct SegmentedJitWorkspace_ {
        virtual ~SegmentedJitWorkspace_() = default;
    };

    struct SegmentedJitKernel_ {
        virtual ~SegmentedJitKernel_() = default;
        [[nodiscard]] virtual std::unique_ptr<SegmentedJitWorkspace_> CreateWorkspace() const = 0;
        virtual bool EvaluateBatch(const PathBatch_& batch,
                                   Random_* random,
                                   Vector_<>* gaussian,
                                   SegmentedJitWorkspace_* workspace,
                                   double* valueOut,
                                   Vector_<>* gradientOut) const = 0;
        [[nodiscard]] virtual size_t TapeBytes() const = 0;
        [[nodiscard]] virtual size_t CheckpointBytes() const = 0;
    };

    [[nodiscard]] std::shared_ptr<const SegmentedJitKernel_> TryCompileSegmentedJit(const PreparedScript_& prepared,
                                                                                    const Vector_<>& parameters,
                                                                                    const SegmentedMonteCarloSettings_& settings);
} // namespace Dal::Script::Detail
