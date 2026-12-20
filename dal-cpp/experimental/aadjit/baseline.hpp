#pragma once

#include <adept.h>

#include "workload.hpp"

namespace Dal::JitStudy {
    class Adept_ {
        size_t steps_;
        adept::Stack stack_;
        std::array<adept::adouble, 4> inputs_;

    public:
        explicit Adept_(size_t steps) : steps_(CheckSteps(steps)) {}

        Result_ Evaluate(const Inputs_& inputs, const std::vector<double>& shocks) {
            const size_t count = Paths(steps_, shocks);
            for (size_t i = 0; i < inputs.size(); ++i)
                inputs_[i].set_value(inputs[i]);
            Result_ sum{};
            for (size_t p = 0; p < count; ++p) {
                stack_.new_recording();
                const auto model = Prepare(inputs_, steps_);
                auto pv = Payoff(model, shocks.data() + p * steps_, steps_);
                pv.set_gradient(1.0);
                stack_.compute_adjoint();
                sum[0] += pv.value();
                for (size_t i = 0; i < inputs.size(); ++i)
                    sum[1 + i] += inputs_[i].get_gradient();
            }
            return Mean(sum, count);
        }

        [[nodiscard]] Memory_ Memory() const {
            const size_t reserved = stack_.n_allocated_statements() * 2 * sizeof(adept::uIndex) +
                                    stack_.n_allocated_operations() * (sizeof(adept::Real) + sizeof(adept::uIndex)) +
                                    stack_.n_allocated_gradients() * sizeof(adept::Real);
            return {stack_.memory(), reserved, 0};
        }
    };
} // namespace Dal::JitStudy
