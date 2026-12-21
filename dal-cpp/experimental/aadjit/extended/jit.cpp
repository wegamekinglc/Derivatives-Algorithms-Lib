#include "../jit.hpp"
#include "path.hpp"

namespace Dal::JitStudy::Extended {
    using ReplayStudy::Scalar_;
    template <> Scalar_ Greater(const Scalar_& a, const Scalar_& b) { return Apply(ReplayStudy::Op_::SCRIPT_MAX, a, b.Operand()); }
    template <> Scalar_ Lesser(const Scalar_& a, const Scalar_& b) { return Apply(ReplayStudy::Op_::SCRIPT_MIN, a, b.Operand()); }
    template <> Scalar_ Constant(const Scalar_& a, double x) { return Leaf(a.graph_, a.frame_, x); }

    Mc::Engine_ MakeJit(const Contract_& c, const Inputs_& x, size_t workers) {
        auto jit = std::make_shared<Jit_>(c.steps_, workers, [&](const auto& inputs, const auto& z) { return Path_<Scalar_>(c, inputs)(z.data()); });
        return {[&c, jit, x](size_t first, size_t count, size_t worker) {
                    auto rng = Draws(c, first);
                    Vector_<> draws(c.steps_);
                    return jit->EvaluateBatches(x, count, worker, [&](size_t, size_t lanes, auto* packs) {
                        for (size_t lane = 0; lane < lanes; ++lane) {
                            rng->FillNormal(&draws);
                            for (size_t i = 0; i < c.steps_; ++i)
                                packs[i][lane] = draws[i];
                        }
                        for (size_t lane = lanes; lane < 4; ++lane)
                            for (size_t i = 0; i < c.steps_; ++i)
                                packs[i][lane] = packs[i][0];
                    });
                },
                jit->Memory(), jit->EmitNs()};
    }
} // namespace Dal::JitStudy::Extended
