#pragma once

#include <functional>
#include <limits>
#include <optional>

#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/linearsolveaccuracy.hpp>
#include <dal/math/optimization/implicitroot.hpp>

namespace Dal::AAD {
    struct ImplicitRootDiagnostics_ {
        Vector_<> residuals_;
        ImplicitRootAccuracyPolicy_ policy_;
        double reciprocalConditionInfinity_ = 0.0;
    };

    struct CheckedImplicitRootResult_ {
        Vector_<Number_> parameters_;
        ImplicitRootDiagnostics_ diagnostics_;
        SolveAccuracyEvent_ event_;
    };

    [[nodiscard]] CheckedImplicitRootResult_ ImplicitRootWithAccuracy(RecordingScope_* recording,
                                                                      const ImplicitRootEquation_& equation,
                                                                      const Vector_<>& candidate,
                                                                      const Vector_<Number_>& inputs,
                                                                      const ImplicitRootAccuracyPolicy_& policy,
                                                                      double relativePivotTolerance = 64.0 * std::numeric_limits<double>::epsilon());

    // Records a templated C++ residual system F(theta, inputs) once via Jit::RecordScope_ and
    // evaluates residuals plus batched 4-row SIMD Jacobians (dF/dtheta, dF/dinputs) with lock-free
    // const Evaluate(). Falls back cleanly to graph-scalar or AADET evaluation when JIT is disabled
    // or a runtime guard triggers.
    class CompiledImplicitRootEquation_ final : public ImplicitRootEquation_ {
    public:
        using JitResidualFn_ =
            std::function<Vector_<Jit::RecordNumber_>(const Vector_<Jit::RecordNumber_>&, const Vector_<Jit::RecordNumber_>&)>;
        using AadResidualFn_ = std::function<Vector_<Number_>(const Vector_<Number_>&, const Vector_<Number_>&)>;

        CompiledImplicitRootEquation_(const Vector_<>& sampleParameters,
                                      const Vector_<>& sampleInputs,
                                      JitResidualFn_ jitFn,
                                      AadResidualFn_ aadFn);

        [[nodiscard]] ImplicitRootEvaluation_ Evaluate(const Vector_<>& parameters, const Vector_<>& inputs) const override;
        [[nodiscard]] bool Compiled() const noexcept { return kernel_.has_value(); }
        [[nodiscard]] size_t CodeBytes() const noexcept { return kernel_ ? kernel_->codeBytes_ : 0U; }
        [[nodiscard]] bool CacheHit() const noexcept { return kernel_ && kernel_->cacheHit_; }
        [[nodiscard]] const String_& FallbackReason() const noexcept { return fallbackReason_; }

    private:
        size_t parameterCount_ = 0;
        size_t inputCount_ = 0;
        std::optional<Jit::Graph_> graph_;
        std::optional<Jit::Kernel_> kernel_;
        String_ fallbackReason_;
        AadResidualFn_ aadFn_;

        [[nodiscard]] ImplicitRootEvaluation_ EvaluateJit(const Vector_<>& parameters, const Vector_<>& inputs) const;
        [[nodiscard]] ImplicitRootEvaluation_ EvaluateGraphScalar(const Vector_<>& parameters, const Vector_<>& inputs) const;
        [[nodiscard]] ImplicitRootEvaluation_ EvaluateAad(const Vector_<>& parameters, const Vector_<>& inputs) const;
        [[nodiscard]] ImplicitRootEvaluation_ EvaluateFallback(const Vector_<>& parameters, const Vector_<>& inputs) const;
    };

    template <class ResidualFn_>
    [[nodiscard]] CompiledImplicitRootEquation_
    MakeCompiledImplicitRootEquation(const Vector_<>& sampleParameters, const Vector_<>& sampleInputs, ResidualFn_ fn) {
        return CompiledImplicitRootEquation_(
            sampleParameters, sampleInputs,
            [fn](const Vector_<Jit::RecordNumber_>& theta, const Vector_<Jit::RecordNumber_>& inputs) { return fn(theta, inputs); },
            [fn](const Vector_<Number_>& theta, const Vector_<Number_>& inputs) { return fn(theta, inputs); });
    }
} // namespace Dal::AAD
