#pragma once

#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/statistics.hpp>

#include "workload.hpp"

namespace Dal::JitStudy {
    class Aadet_ {
        size_t steps_;
        AAD::Tape_* tape_ = AAD::Tape();

    public:
        explicit Aadet_(size_t steps) : steps_(CheckSteps(steps)) {}
        ~Aadet_() { Clear(*tape_); }
        Aadet_(const Aadet_&) = delete;
        Aadet_& operator=(const Aadet_&) = delete;

        Result_ Evaluate(const Inputs_& inputs, const std::vector<double>& shocks) {
            const AAD::EngineScope_ selected("AADET");
            const size_t count = Paths(steps_, shocks);
            Rewind(*tape_);
            std::array<AAD::Number_, 4> x;
            for (size_t i = 0; i < inputs.size(); ++i)
                RegisterIndependent(x[i], inputs[i]);
            NewRecording(*tape_);
            const auto model = Prepare(x, steps_);
            Mark(*tape_);
            Result_ sum{};
            for (size_t p = 0; p < count; ++p) {
                RewindToMark(*tape_);
                auto pv = Payoff(model, shocks.data() + p * steps_, steps_);
                Adjoint(pv) = 1.0;
                PropagateToMark(*tape_);
                sum[0] += Value(pv);
            }
            PropagateMarkToStart(*tape_);
            for (size_t i = 0; i < inputs.size(); ++i)
                sum[1 + i] = Adjoint(x[i]);
            return Mean(sum, count);
        }

        [[nodiscard]] Memory_ Memory() const {
            const auto stats = MeasureTape(*tape_);
            return {stats.occupiedBytes_, stats.capacityBytes_, 0};
        }
    };
} // namespace Dal::JitStudy
