#pragma once

#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrslvcalibration.hpp>
#include <dal/model/gsrslvdata.hpp>
#include <dal/platform/platform.hpp>
#include <dal/protocol/rateoption.hpp>
#include <dal/protocol/volquote.hpp>
#include <dal/string/strings.hpp>

/*IF--------------------------------------------------------------------------
enumeration GSRSLVVarianceScheme
    CIR variance discretization scheme for GSR stochastic local volatility
switchable
alternative FullTruncationEuler
alternative AndersenQE
-IF-------------------------------------------------------------------------*/

namespace Dal {
#include <dal/auto/MG_GSRSLVVarianceScheme_enum.hpp>

    // Per-factor or shared-scalar positive local leverage surface(s) for multi-factor GSR-SLV.
    // When perFactor_ == false (scalar mode), factorSurfaces_[0] is evaluated at short-rate shift H(t)^T X
    // and shared across all rate factors (reproducing GSRLeverageData_).
    // When perFactor_ == true:
    //   - useFactorCoordinate_ == true:  factorSurfaces_[i] is evaluated at factor i's own coordinate H_i(t) * X_i
    //                                    (enabling curve-shape / constant-short-rate relative vol shifts).
    //   - useFactorCoordinate_ == false: factorSurfaces_[i] is evaluated at the common short-rate shift H(t)^T X
    //                                    (eliminating cross-factor correlation collisions on opposing cross-tenor skews).
    struct GSRFactorLeverageData_ {
        bool perFactor_ = false;
        bool useFactorCoordinate_ = true;
        Vector_<> rateShifts_;
        Vector_<> times_;
        // Size 1 when perFactor_ == false, or size == numFactors when perFactor_ == true.
        // Each matrix has shape [rateShifts_.size() x times_.size()].
        Vector_<Matrix_<>> factorSurfaces_;

        void Validate(size_t numFactors) const;

        [[nodiscard]] static GSRFactorLeverageData_ FromScalar(const GSRLeverageData_& scalar);
        [[nodiscard]] static GSRFactorLeverageData_ UniformPerFactor(size_t numFactors,
                                                                     const Vector_<>& rateShifts,
                                                                     const Vector_<>& times,
                                                                     double initialValue = 1.0,
                                                                     bool useFactorCoordinate = true);
    };

    struct GSRSLVEnhancedModelData_ {
        String_ name_;
        Handle_<MultiFactorGSRModelData_> gaussian_;
        GSRFactorLeverageData_ leverage_;
        double kappa_ = 1.0;
        double volOfVol_ = 0.5;
        Vector_<> varianceCorrelations_;
        double maxStep_ = 0.25;
        GSRSLVVarianceScheme_ varianceScheme_ = GSRSLVVarianceScheme_::Value_::AndersenQE;

        void Validate() const;
        [[nodiscard]] Matrix_<> DriverCorrelation() const;
        [[nodiscard]] Vector_<String_> ParameterLabels() const;
        [[nodiscard]] double GetParameter(const String_& label) const;
        void SetParameter(const String_& label, double value);
    };

    struct GSRSLVEnhancedPricingResult_ {
        Vector_<> prices_;
        Vector_<> standardErrors_;
        // Discounted zero-coupon bond martingale error |E[1/N(T)] - P(0, T)| at the latest option expiry.
        double numeraireMartingaleError_ = 0.0;
        bool usedCompiledJit_ = false;
    };

    struct GSRSLVEnhancedCalibrationSettings_ {
        size_t pricingPaths_ = 4096;
        int pricingSeed_ = 1729;
        size_t validationPaths_ = 8192;
        int validationSeed_ = 81173;
        double validationSigma_ = 3.0;
        int maxIterations_ = 20;
        double gradientTolerance_ = 1e-6;
        double fdBump_ = 1e-3;
        double smoothingWeight_ = 0.0;
        double priorWeight_ = 0.0;
        bool staged_ = true;
        bool useJitAadJacobian_ = true;
    };

    struct GSRSLVEnhancedCalibrationResult_ {
        GSRSLVEnhancedModelData_ model_;
        Vector_<> modelPrices_;
        Vector_<> marketPrices_;
        Vector_<> standardErrors_;
        Vector_<> modelNormalIvs_;
        Vector_<> marketNormalIvs_;
        Vector_<> validationPrices_;
        Vector_<> validationStandardErrors_;
        Vector_<> numericalErrors_;
        Vector_<> heldOutPrices_;
        Vector_<> heldOutModelNormalIvs_;
        Vector_<> heldOutMarketNormalIvs_;
        Vector_<> parameters_;
        double inSampleIvRmseBp_ = 0.0;
        double heldOutIvRmseBp_ = 0.0;
        double maxNumericalErrorBp_ = 0.0;
        bool converged_ = false;
        bool numericalValidationPassed_ = false;
        bool usedCompiledJit_ = false;
        int iterations_ = 0;
        int evaluations_ = 0;
        int jacobianRank_ = 0;
        double jacobianConditionEstimate_ = 0.0;
    };

    [[nodiscard]] GSRSLVEnhancedPricingResult_ PriceGSRSLVEnhanced(const GSRSLVEnhancedModelData_& model,
                                                                   const Vector_<EuropeanRateOption_>& options,
                                                                   size_t nPaths = 4096,
                                                                   int seed = 1729);

    [[nodiscard]] GSRSLVEnhancedCalibrationResult_ CalibrateGSRSLVEnhanced(const GSRSLVEnhancedModelData_& initial,
                                                                           const Vector_<VolQuote_>& quotes,
                                                                           const Vector_<GSRSLVCalibrationParameter_>& parameters,
                                                                           const GSRSLVEnhancedCalibrationSettings_& settings = {},
                                                                           const Vector_<VolQuote_>& heldOut = {});
} // namespace Dal
