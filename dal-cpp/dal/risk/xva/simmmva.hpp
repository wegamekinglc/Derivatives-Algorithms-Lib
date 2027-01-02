#pragma once

#include <cstddef>
#include <map>
#include <optional>

#include <dal/curve/survival.hpp>
#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    enum class SimmRiskClass_ {
        InterestRate,
        Fx,
        Equity,
        CreditQualifying,
        Inflation
    };

    enum class DynamicSimmMode_ {
        // Exact conditional forward IR DV01 per SIMM tenor bucket on every GSR path (ultra-fast, exact for linear IR).
        AnalyticForwardDelta,
        // Out-of-sample polynomial regression of pathwise portfolio MTM onto state factors differentiated analytically.
        AmcRegressionForwardDelta
    };

    // Single delta sensitivity entry for static ISDA SIMM v2.6 aggregation.
    struct SimmSensitivityEntry_ {
        SimmRiskClass_ riskClass_ = SimmRiskClass_::InterestRate;
        String_ bucket_; // Currency code for IR/FX, sector bucket for EQ/Credit, currency for Inflation
        double tenorYears_ = 5.0; // Used for IR tenor bucket mapping
        double amount_ = 0.0;     // Sensitivity in reporting currency (per 1 bp for IR/Credit/Inf; per 1% for FX/EQ)
    };

    // Calibrated ISDA SIMM v2.6 risk-weight, correlation, and concentration parameters.
    struct SimmParams_ {
        // 12 standard ISDA SIMM IR tenors in years: 2W, 1M, 3M, 6M, 1Y, 2Y, 3Y, 5Y, 10Y, 15Y, 20Y, 30Y.
        Vector_<> irTenorYears_;
        Vector_<> irRiskWeights_; // Risk weight per 1 bp sensitivity for each standard tenor
        Matrix_<> irTenorCorr_;   // 12 x 12 intra-currency tenor correlation matrix
        double irCrossCcyCorr_ = 0.27;
        double irConcentrationThreshold_ = 2.5e8; // Reporting currency per bp
        double fxRiskWeight_ = 8.4;               // Per 1% FX delta (i.e. 8.4% vol weight -> 8.4 on 1% sensitivity)
        double fxCrossCcyCorr_ = 0.50;
        double equityRiskWeight_ = 25.0;          // Per 1% equity delta
        double equityCrossBucketCorr_ = 0.15;
        double creditRiskWeight_ = 75.0;          // Per 1 bp CS01
        double creditCrossBucketCorr_ = 0.45;
        double inflationRiskWeight_ = 63.0;       // Per 1 bp inflation delta
        double irInflationCorr_ = 0.33;
        // 5 x 5 cross-risk-class correlation matrix ordered [IR, FX, EQ, Credit, Inflation].
        Matrix_<> crossClassCorr_;
        double riskWeightScale_ = 1.0;

        [[nodiscard]] static SimmParams_ IsdaV26();
        void Validate() const;
    };

    struct SimmStaticResult_ {
        double totalIm_ = 0.0;
        double irIm_ = 0.0;
        double fxIm_ = 0.0;
        double equityIm_ = 0.0;
        double creditIm_ = 0.0;
        double inflationIm_ = 0.0;
    };

    // Exact ISDA SIMM v2.6 static initial margin across all configured risk classes and buckets.
    [[nodiscard]] SimmStaticResult_ ComputeStaticSimmIm(const Vector_<SimmSensitivityEntry_>& sensitivities,
                                                        const SimmParams_& params = SimmParams_::IsdaV26());

    struct DynamicSimmMvaConfig_ {
        SimmParams_ simmParams_ = SimmParams_::IsdaV26();
        DynamicSimmMode_ mode_ = DynamicSimmMode_::AnalyticForwardDelta;
        SpreadCurve_ imFundingSpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.008);
        FundingStoppingRule_ stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;
        // Bilateral IM posting: bank posts IM (funded -> MVA) and counterparty posts symmetric IM (reduces CVA when applied).
        bool bilateralIm_ = true;
        // Regulatory IM threshold (typically 50M EUR/USD under uncleared margin rules; 0 = full IM posted from dollar one).
        double imThreshold_ = 0.0;
        // Minimum transfer amount for IM calls (0 = continuous).
        double imMta_ = 0.0;
        // Optional polynomial degree for AmcRegressionForwardDelta mode (1..3).
        int amcDegree_ = 2;
        // Percentile level for reported IM tail profile (e.g. 0.95).
        double imQuantileLevel_ = 0.95;
        // Retain full [path x obs] dynamic IM matrix (needed when passing IM directly into advanced segregated-IM CSA/CVA).
        bool retainPathwiseIm_ = false;

        void Validate() const;
    };

    struct DynamicSimmMvaResult_ {
        double mva_ = 0.0;
        double t0Im_ = 0.0;
        double peakExpectedIm_ = 0.0;
        double peakQuantileIm_ = 0.0;
        XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
        DynamicSimmMode_ mode_ = DynamicSimmMode_::AnalyticForwardDelta;
        Vector_<Date_> observationDates_;
        Vector_<> expectedPostedImProfile_;
        Vector_<> expectedReceivedImProfile_;
        Vector_<> discountedExpectedPostedImProfile_;
        Vector_<> quantilePostedImProfile_;
        // Optional flat [path * nObs] pathwise posted IM (populated when retainPathwiseIm_ == true).
        Vector_<> pathwisePostedIm_;
    };

    struct DynamicSimmMvaRiskResult_ {
        double mva_ = 0.0;
        Vector_<String_> parameterLabels_;
        Vector_<> mvaSensitivities_;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    // Evaluates pathwise dynamic ISDA SIMM v2.6 initial margin profiles and MVA on a 1F or MF GSR portfolio.
    [[nodiscard]] DynamicSimmMvaResult_ EvaluateDynamicSimmMva(const GSRModelData_& model,
                                                               const Vector_<XvaTrade_>& trades,
                                                               const XvaEvaluationConfig_& config,
                                                               const DynamicSimmMvaConfig_& simmConfig);

    [[nodiscard]] DynamicSimmMvaResult_ EvaluateDynamicSimmMva(const MultiFactorGSRModelData_& model,
                                                               const Vector_<XvaTrade_>& trades,
                                                               const XvaEvaluationConfig_& config,
                                                               const DynamicSimmMvaConfig_& simmConfig);

    // Compiled SIMD JIT AAD sensitivities of Dynamic SIMM MVA w.r.t. IM funding spread knots, survival hazard knots,
    // and SIMM riskWeightScale_ (with automatic AADET tape fallback on non-JIT hosts).
    [[nodiscard]] DynamicSimmMvaRiskResult_ ComputeDynamicSimmMvaRisk(const DynamicSimmMvaResult_& mvaResult,
                                                                      const XvaEvaluationConfig_& config,
                                                                      const DynamicSimmMvaConfig_& simmConfig);
} // namespace Dal::Xva
