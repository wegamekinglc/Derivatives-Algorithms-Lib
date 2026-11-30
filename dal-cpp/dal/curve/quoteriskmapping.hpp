#pragma once

#include <cmath>

#include <dal/curve/quoteriskprovenance.hpp>
#include <dal/math/matrix/linearsolveaccuracy.hpp>
#include <dal/math/matrix/matrixarithmetic.hpp>

namespace Dal {
    struct StagedQuoteRiskBlock_ {
        const CheckedLinearSolve_ factor_;
        const Matrix_<> baseJacobian_;
        const Vector_<int> residualRowByInput_;

        StagedQuoteRiskBlock_(const SquareMatrix_<>& jacobian, Matrix_<> baseJacobian, const Vector_<int>& residualRowByInput);
    };

    struct StagedQuoteRiskResponse_ {
        Vector_<> sensitivities_;
        Vector_<> transposeBackwardErrors_;
        String_ unavailableReason_;
    };

    [[nodiscard]] StagedQuoteRiskResponse_ MapStagedQuoteRisk(const StagedMultiCurveCalibrationRecord_& record, const Vector_<>& gradient);
    [[nodiscard]] size_t StagedQuoteRiskFactorizationCount();
} // namespace Dal

namespace Dal::RateQuoteRiskInternal {
    template <class C_>
    void ForEachQuoteAdjoint(const RateQuoteRiskProvenance_& provenance,
                             const Vector_<>& gradient,
                             C_ consume,
                             const char* nonFiniteReason = "QUOTE_RISK_NON_FINITE_OUTPUT") {
        Vector_<> sensitivities;
        Matrix::Multiply(gradient, provenance.EffectiveInverse(), &sensitivities);
        REQUIRE(sensitivities.size() == provenance.Axis().quotes_.size(), "QUOTE_RISK_TRANSFORM_WIDTH_MISMATCH");
        for (int i = 0; i < static_cast<int>(sensitivities.size()); ++i) {
            const double sensitivity = sensitivities[i] / provenance.Tolerance();
            const double dv01 = sensitivity * 1.0e-4;
            REQUIRE(std::isfinite(sensitivity) && std::isfinite(dv01), nonFiniteReason);
            consume(i, sensitivity, dv01);
        }
    }
} // namespace Dal::RateQuoteRiskInternal
