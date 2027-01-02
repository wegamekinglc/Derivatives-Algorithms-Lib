#pragma once

#include <cstddef>
#include <optional>
#include <utility>

#include <dal/curve/calibration.hpp>
#include <dal/curve/quoteriskprovenance.hpp>
#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct ParRateQuoteInstrument_ {
        String_ instrumentId_;
        Date_ startDate_;
        Date_ maturityDate_;
        // For par swaps: fixed-leg payment dates and accrual fractions.
        // If empty, treated as a single deposit/zero rate from startDate_ to maturityDate_.
        Vector_<Date_> paymentDates_;
        Vector_<> accruals_;
        bool isSwap_ = true;
        // Empty or "OIS" uses the discount curve; non-empty uses the named projection curve tenor.
        String_ projectionTenor_;
    };

    struct ParCurveJacobianResult_ {
        Vector_<String_> instrumentIds_;
        Vector_<> parRates_;
        // Rows = instruments (M), Cols = free curve discount log-DF knots (N = nodeDates.size() - 1).
        Matrix_<> dParRateDLogDf_;
        // Rows = free curve discount log-DF knots (N), Cols = instruments (M).
        Matrix_<> dLogDfDParRate_;
        bool invertible_ = false;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    struct XvaQuoteRiskResult_ {
        double baseCva_ = 0.0;
        double baseDva_ = 0.0;
        double baseFva_ = 0.0;
        double baseColva_ = 0.0;
        double baseTotalXvaValueImpact_ = 0.0;
        Vector_<String_> rateInstrumentIds_;
        Vector_<> cvaRateQuoteSensitivity_;
        Vector_<> cvaDv01_;
        Vector_<> dvaDv01_;
        Vector_<> fvaDv01_;
        Vector_<> totalXvaDv01_;
        Vector_<String_> fxSpotLabels_;
        Vector_<> cvaFxDelta1Pct_;
        Vector_<> totalXvaFxDelta1Pct_;
        Vector_<String_> fxVolLabels_;
        Vector_<> cvaFxVega1VolPt_;
        Vector_<> totalXvaFxVega1VolPt_;
        Vector_<String_> counterpartyCdsLabels_;
        Vector_<> cvaCounterpartyCs01_;
        Vector_<String_> ownCdsLabels_;
        Vector_<> dvaOwnCs01_;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    struct XvaSecondOrderRiskSettings_ {
        // C^2 convex polynomial smooth max width around zero for exposure max(u, 0).
        // For IR x Credit cross-Gamma, 0.0 is exact; for IR x IR / IR x FX / FX x FX Gamma, use smoothEpsilon_ > 0.
        double smoothEpsilon_ = 0.0;
        double csaSmoothEpsilon_ = 0.0;
        // Active input indices to differentiate in forward tangent mode.
        // If empty, defaults to all active credit hazard inputs (or first FX spot / curve knot when no credit is configured).
        Vector_<size_t> tangentParameterIndices_;
        // False = differentiate CVA (default); true = differentiate DVA.
        bool computeDva_ = false;
        bool verifyWithFiniteDiff_ = false;
        double fdBump_ = 1e-5;
        size_t maxFdChecks_ = 4;
    };

    struct XvaSecondOrderRiskResult_ {
        double value_ = 0.0;
        // Ordered active inputs: model curve/g/H, optional FX spots/vols, followed by credit hazard knots and recovery.
        Vector_<String_> allParameterLabels_;
        Vector_<> firstOrderSensitivities_;
        Vector_<size_t> tangentParameterIndices_;
        Vector_<String_> tangentParameterLabels_;
        // Rows = tangentParameterIndices_.size(), Cols = allParameterLabels_.size().
        // crossGamma_(d, j) = d^2(value) / (d theta_j d theta_{tangentParameterIndices_[d]}).
        Matrix_<> crossGamma_;
        double maxFdAbsError_ = 0.0;
        double maxFdRelError_ = 0.0;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    // Computes par deposit/swap rates and exact Jacobian d(par_rate)/d(log_DF) via compiled JIT AAD (with AADET fallback),
    // together with its inverse d(log_DF)/d(par_rate) for market quote-risk pullback.
    [[nodiscard]] ParCurveJacobianResult_ BootstrapParSwapCurveJacobian(const GSRCurveData_& curve,
                                                                        const Vector_<ParRateQuoteInstrument_>& instruments);

    // Pulls back Layer-2 model-parameter sensitivities to market par-swap DV01s, FX 1% Delta / 1-vol-pt Vega, and CDS CS01.
    [[nodiscard]] XvaQuoteRiskResult_ PullbackXvaMarketRiskToQuotes(const XvaMarketRiskResult_& marketRisk,
                                                                    const GSRCurveData_& discountCurve,
                                                                    const Vector_<ParRateQuoteInstrument_>& rateInstruments,
                                                                    const std::optional<CreditRiskResult_>& creditRisk = std::nullopt,
                                                                    const Vector_<std::pair<String_, double>>& fxSpotValues = {},
                                                                    const String_& curveLabelPrefix = "");

    // Directly bridges Layer-2 XVA market risk into DAL's RateQuoteRiskProvenance_ quote-risk pullback.
    [[nodiscard]] XvaQuoteRiskResult_ PullbackXvaMarketRiskWithProvenance(const XvaMarketRiskResult_& marketRisk,
                                                                          const RateQuoteRiskProvenance_& provenance,
                                                                          const String_& curveLabelPrefix = "",
                                                                          const Vector_<size_t>& marketParamIndices = {});

    // Directly bridges Layer-2 XVA market risk into DAL's StagedMultiCurveCalibrationRecord_ quote-risk mapping.
    [[nodiscard]] XvaQuoteRiskResult_ PullbackXvaMarketRiskWithStagedRecord(const XvaMarketRiskResult_& marketRisk,
                                                                            const StagedMultiCurveCalibrationRecord_& record,
                                                                            const String_& curveLabelPrefix = "",
                                                                            const Vector_<size_t>& marketParamIndices = {});

    // 2nd-order Forward-over-Reverse (FoR) cross-Gamma via AAD::Jit::BuildTangentGraph
    // (IR x Credit, IR x IR, and bilateral CSA cross-Gamma on compiled wide SIMD JIT, with portable fallback).
    [[nodiscard]] XvaSecondOrderRiskResult_ EvaluateGsrPortfolioXvaSecondOrderRisk(const GSRModelData_& model,
                                                                                   const Vector_<XvaTrade_>& trades,
                                                                                   const XvaEvaluationConfig_& config,
                                                                                   const XvaSecondOrderRiskSettings_& settings = {});

    [[nodiscard]] XvaSecondOrderRiskResult_ EvaluateGsrPortfolioXvaSecondOrderRisk(const MultiFactorGSRModelData_& model,
                                                                                   const Vector_<XvaTrade_>& trades,
                                                                                   const XvaEvaluationConfig_& config,
                                                                                   const XvaSecondOrderRiskSettings_& settings = {});

    // Multi-currency 2nd-order FoR cross-Gamma via AAD::Jit::BuildTangentGraph (IR x FX, FX x FX, IR x Credit).
    [[nodiscard]] XvaSecondOrderRiskResult_ EvaluateMultiCcyPortfolioXvaSecondOrderRisk(const MultiCcyGsrFxModel_& model,
                                                                                        const Vector_<MultiCcyXvaTrade_>& trades,
                                                                                        const XvaEvaluationConfig_& config,
                                                                                        const XvaSecondOrderRiskSettings_& settings = {});
} // namespace Dal::Xva
