#include <adept.h>

#include "path.hpp"

namespace Dal::JitStudy::Extended {
    Mc::Engine_ MakeAdept(const Contract_& c, const Inputs_& x, size_t) {
        return {[&c, x](size_t first, size_t count, size_t) {
            auto rng = Draws(c, first);
            Vector_<> draws(c.steps_);
            adept::Stack stack;
            std::array<adept::adouble, 4> inputs;
            for (size_t i = 0; i < x.size(); ++i)
                inputs[i].set_value(x[i]);
            constexpr size_t BLOCK = 64;
            Result_ sum{};
            for (size_t start = 0; start < count; start += BLOCK) {
                stack.new_recording();
                const Path_<adept::adouble> path(c, inputs);
                adept::adouble total = 0.0;
                for (size_t i = start; i < std::min(start + BLOCK, count); ++i) {
                    rng->FillNormal(&draws);
                    total += path(&draws[0]);
                }
                total.set_gradient(1.0);
                stack.compute_adjoint();
                sum[0] += total.value();
                for (size_t i = 0; i < x.size(); ++i)
                    sum[i + 1] += inputs[i].get_gradient();
            }
            return Mean(sum, count);
        }};
    }
} // namespace Dal::JitStudy::Extended
