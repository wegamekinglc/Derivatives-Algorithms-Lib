#pragma once

#include <cstddef>
#include <optional>

#include <dal/curve/discount.hpp>
#include <dal/curve/survivaljacobian.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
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

    struct XvaMarketRiskSettings_ {
        // C^1 smooth max width around zero (0.0 = exact pathwise indicator max(u, 0)).
        double smoothEpsilon_ = 0.0;
        bool verifyWithFiniteDiff_ = false;
        double fdBump_ = 1e-7;
        size_t maxFdChecks_ = 6;
        // Optional cap on observation dates per compiled JIT segment (0 = auto: single segment unless graph exceeds JIT slot budget).
        size_t maxObsPerSegment_ = 0;
    };

    struct XvaMarketRiskResult_ {
        double cva_ = 0.0;
        double dva_ = 0.0;
        Vector_<String_> parameterLabels_;
        Vector_<> cvaSensitivities_;
        Vector_<> dvaSensitivities_;
        double maxFdCvaAbsError_ = 0.0;
        double maxFdCvaRelError_ = 0.0;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    // Layer-1 credit curve and CDS par-spread sensitivities via compiled JIT reverse-mode AAD on cached exposure profiles.
    [[nodiscard]] CreditRiskResult_ ComputeCreditCurveRisk(const PortfolioXvaResult_& baseResult,
                                                           const XvaEvaluationConfig_& config,
                                                           const std::optional<CdsQuoteRiskContext_>& counterpartyCds = std::nullopt,
                                                           const std::optional<CdsQuoteRiskContext_>& ownCds = std::nullopt);

    // Layer-2 market sensitivities (curve log-DF knots, g, H) via whole-path compiled SIMD JIT AAD, O(1) in parameter count.
    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const GSRModelData_& model,
                                                                         const Vector_<XvaTrade_>& trades,
                                                                         const XvaEvaluationConfig_& config,
                                                                         const XvaMarketRiskSettings_& riskSettings = {});

    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const MultiFactorGSRModelData_& model,
                                                                         const Vector_<XvaTrade_>& trades,
                                                                         const XvaEvaluationConfig_& config,
                                                                         const XvaMarketRiskSettings_& riskSettings = {});
} // namespace Dal::Xva
