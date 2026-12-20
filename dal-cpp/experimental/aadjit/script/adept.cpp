#include <adept.h>

// DAL looks up these qualified functions when parsing the model and evaluator templates.
namespace Dal::AAD {
    inline double Value(const adept::adouble& x) { return x.value(); }
} // namespace Dal::AAD
namespace Dal {
    using adept::exp;
    using adept::log;
} // namespace Dal

#include <dal/math/random/sobol.hpp>

#include "contract.hpp"

namespace Dal::JitStudy::Mc {
    Engine_ MakeAdept(const Contract_& contract, const Inputs_& x, size_t) {
        return {[&contract, x](size_t first, size_t count, size_t) {
            adept::Stack stack;
            const auto& product = contract.product_;
            AAD::BlackScholes_<adept::adouble> model(x[0], x[1], x[2], x[3]);
            model.Allocate(product.TimeLine(), product.DefLine());
            auto state = product.BuildEvalState<adept::adouble>(contract.depth_, WIDTH);
            auto path = product.BuildScenario<adept::adouble>();
            auto rng = NewSobol(static_cast<int>(contract.steps_), 2048);
            rng->SkipNormalTo(first);
            Vector_<> draws(contract.steps_);
            Result_ sum{};
            // Amortize model initialization while bounding the size of each reverse sweep.
            constexpr size_t BLOCK = 64;
            for (size_t start = 0; start < count; start += BLOCK) {
                stack.new_recording();
                model.Init(product.TimeLine(), product.DefLine());
                adept::adouble total = 0.0;
                for (size_t i = start; i < std::min(start + BLOCK, count); ++i) {
                    rng->FillNormal(&draws);
                    model.GeneratePath(draws, path.get());
                    contract.program_.Evaluate(*path, state);
                    total += state.VarVals()[product.PayOffIdx()];
                }
                total.set_gradient(1.0);
                stack.compute_adjoint();
                sum[0] += total.value();
                for (size_t i = 0; i < x.size(); ++i)
                    sum[i + 1] += model.Parameters()[i]->get_gradient();
            }
            return Mean(sum, count);
        }};
    }
} // namespace Dal::JitStudy::Mc
