#pragma once

#include <cstddef>
#include <optional>

#include <dal/curve/discount.hpp>
#include <dal/curve/survivaljacobian.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/string/strings.hpp>

namespace Dal::Xva {
    struct CdsQuoteRiskContext_ {
        CdsSchedule_ schedule_;
        Vector_<CdsQuote_> quotes_;
        Handle_<DiscountCurve_> discount_;
    };

    struct XvaAadDiagnostics_ {
        bool usedCompiledJit_ = false;
        size_t jitLanes_ = 0;
        size_t jitCodeBytes_ = 0;
        double jitCompileSeconds_ = 0.0;
        String_ aadEngine_;
        String_ fallbackReason_;
        size_t jitSegments_ = 0;
    };

    struct CreditRiskResult_ {
        double cva_ = 0.0;
        double dva_ = 0.0;
        Vector_<> cvaCounterpartyHazardDelta_;
        Vector_<> cvaOwnHazardDelta_;
        double cvaCounterpartyRecoveryDelta_ = 0.0;
        Vector_<> dvaOwnHazardDelta_;
        Vector_<> dvaCounterpartyHazardDelta_;
        double dvaOwnRecoveryDelta_ = 0.0;
        Vector_<> cvaCounterpartyCdsSpreadDelta_;
        Vector_<> cvaCounterpartyCs01_;
        Vector_<> dvaOwnCdsSpreadDelta_;
        Vector_<> dvaOwnCs01_;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    // Layer-1 compiled JIT AAD sensitivities across CVA, DVA, FCA, FBA, FVA, ColVA, MVA, KVA, and TotalXvaValueImpact.
    struct FullXvaProfileRiskResult_ {
        double cva_ = 0.0;
        double dva_ = 0.0;
        double fca_ = 0.0;
        double fba_ = 0.0;
        double fva_ = 0.0;
        double colva_ = 0.0;
        double mva_ = 0.0;
        double kva_ = 0.0;
        double totalXvaValueImpact_ = 0.0;
        Vector_<String_> parameterLabels_;
        Vector_<> totalXvaSensitivities_;
        Vector_<> cvaSensitivities_;
        Vector_<> dvaSensitivities_;
        Vector_<> fvaSensitivities_;
        Vector_<> colvaSensitivities_;
        Vector_<> mvaSensitivities_;
        Vector_<> kvaSensitivities_;
        Vector_<> totalCounterpartyCs01_;
        Vector_<> totalOwnCs01_;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    struct FactorWwrSpec_ {
        // Factor loadings beta (length == GSR factor count) coupling party hazard to GSR state X(t):
        //   lambda_{p, k} = c_k * exp(beta^T X_p(t_k)), calibrated to preserve marginal survival.
        Vector_<> counterpartyBeta_;
        Vector_<> ownBeta_;
    };

    struct XvaMarketRiskSettings_ {
        // C^1 smooth max width around zero for exposure max(u, 0) (0.0 = exact pathwise indicator).
        double smoothEpsilon_ = 0.0;
        // C^1 smooth width for CSA threshold and MTA transitions (0.0 = exact pathwise Select).
        double csaSmoothEpsilon_ = 0.0;
        bool verifyWithFiniteDiff_ = false;
        double fdBump_ = 1e-7;
        size_t maxFdChecks_ = 6;
        // Optional cap on observation dates per compiled JIT segment (0 = auto).
        size_t maxObsPerSegment_ = 0;
        // Optional funding/collateral valuation adjustments differentiated jointly on the same JIT path sweep.
        std::optional<FundingCapitalConfig_> fundingCapital_;
        // Optional pathwise factor-coupled wrong-way risk differentiated inside the Layer-2 JIT kernel.
        std::optional<FactorWwrSpec_> wwrCoupling_;
    };

    struct XvaMarketRiskResult_ {
        double cva_ = 0.0;
        double dva_ = 0.0;
        double fva_ = 0.0;
        double colva_ = 0.0;
        double totalXvaValueImpact_ = 0.0;
        Vector_<String_> parameterLabels_;
        Vector_<> cvaSensitivities_;
        Vector_<> dvaSensitivities_;
        Vector_<> fvaSensitivities_;
        Vector_<> colvaSensitivities_;
        Vector_<> totalXvaSensitivities_;
        double maxFdCvaAbsError_ = 0.0;
        double maxFdCvaRelError_ = 0.0;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    // Layer-1 credit curve and CDS par-spread sensitivities via compiled JIT reverse-mode AAD on cached exposure profiles.
    [[nodiscard]] CreditRiskResult_ ComputeCreditCurveRisk(const PortfolioXvaResult_& baseResult,
                                                           const XvaEvaluationConfig_& config,
                                                           const std::optional<CdsQuoteRiskContext_>& counterpartyCds = std::nullopt,
                                                           const std::optional<CdsQuoteRiskContext_>& ownCds = std::nullopt);

    // Layer-1 unified compiled JIT AAD for CVA, DVA, FVA, ColVA, MVA, KVA, and TotalXvaValueImpact.
    [[nodiscard]] FullXvaProfileRiskResult_ ComputeFullXvaProfileRisk(const PortfolioXvaResult_& baseResult,
                                                                      const XvaEvaluationConfig_& config,
                                                                      const FundingCapitalConfig_& fcConfig,
                                                                      const std::optional<CdsQuoteRiskContext_>& counterpartyCds = std::nullopt,
                                                                      const std::optional<CdsQuoteRiskContext_>& ownCds = std::nullopt);

    // Layer-2 market sensitivities (curve log-DF knots, g, H, optional foreign CSA FX, FVA/ColVA, WWR)
    // via whole-path compiled SIMD JIT AAD, O(1) in parameter count, with full CSA + MPOR support.
    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const GSRModelData_& model,
                                                                         const Vector_<XvaTrade_>& trades,
                                                                         const XvaEvaluationConfig_& config,
                                                                         const XvaMarketRiskSettings_& riskSettings = {});

    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const MultiFactorGSRModelData_& model,
                                                                         const Vector_<XvaTrade_>& trades,
                                                                         const XvaEvaluationConfig_& config,
                                                                         const XvaMarketRiskSettings_& riskSettings = {});

    // Layer-2 multi-currency GSR-FX compiled SIMD JIT AAD (dom/for curves, FX spot/vol, xccy basis, CSA + MPOR).
    [[nodiscard]] XvaMarketRiskResult_ EvaluateMultiCcyPortfolioXvaMarketRisk(const MultiCcyGsrFxModel_& model,
                                                                              const Vector_<MultiCcyXvaTrade_>& trades,
                                                                              const XvaEvaluationConfig_& config,
                                                                              const XvaMarketRiskSettings_& riskSettings = {});

    // Layer-2 Bermudan + linear portfolio market risk via frozen AMC exercise boundary inside compiled SIMD JIT.
    [[nodiscard]] XvaMarketRiskResult_ EvaluatePortfolioWithBermudansMarketRisk(const GSRModelData_& model,
                                                                                const Vector_<XvaTrade_>& linearTrades,
                                                                                const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                                const XvaEvaluationConfig_& config,
                                                                                const XvaMarketRiskSettings_& riskSettings = {});

    [[nodiscard]] XvaMarketRiskResult_ EvaluatePortfolioWithBermudansMarketRisk(const MultiFactorGSRModelData_& model,
                                                                                const Vector_<XvaTrade_>& linearTrades,
                                                                                const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                                const XvaEvaluationConfig_& config,
                                                                                const XvaMarketRiskSettings_& riskSettings = {});
} // namespace Dal::Xva
