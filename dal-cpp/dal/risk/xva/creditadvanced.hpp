#pragma once

#include <cstddef>
#include <optional>

#include <dal/curve/survival.hpp>
#include <dal/math/vectors.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    // Stochastic CIR++ hazard rate: lambda(t) = y(t) + psi(t),
    //   dy_t = kappa * (theta - y_t) dt + xi * sqrt(y_t) dW_lambda,
    // simulated via Andersen QE with market-driver correlation vector rhoMarket_.
    // Deterministic shift psi(t) is analytically calibrated (Brigo-Mercurio) to reproduce targetSurvival_.
    struct CirPlusPlusCreditSpec_ {
        SurvivalCurve_ targetSurvival_ = SurvivalCurve_::Flat(Date_(2000, 1, 1), 0.0);
        double recoveryRate_ = 0.4;
        double y0_ = 0.01;
        double kappa_ = 0.5;
        double theta_ = 0.01;
        double xi_ = 0.08;
        // Correlation between dW_lambda and each market factor driver (norm <= 1).
        // Empty => independent stochastic hazard; single entry => correlation with factor 0.
        Vector_<> marketCorrelations_;
        double maxStepYears_ = 0.25;
        int seedOffset_ = 19937;
        // When true, applies a small per-interval deterministic shift correction so empirical path-averaged
        // survival matches targetSurvival_ to machine precision.
        bool calibrateEmpiricalSurvival_ = true;

        void Validate() const;
    };

    struct CirPlusPlusWwrResult_ {
        PathwiseCreditWeights_ weights_;
        Vector_<Date_> defaultGrid_;
        Vector_<> meanCounterpartySurvival_;
        Vector_<> targetCounterpartySurvival_;
        Vector_<> meanCounterpartyHazard_;
        double maxCounterpartySurvivalError_ = 0.0;
        Vector_<> meanOwnSurvival_;
        Vector_<> targetOwnSurvival_;
        Vector_<> meanOwnHazard_;
        double maxOwnSurvivalError_ = 0.0;
    };

    struct CirPlusPlusRiskResult_ {
        double cva_ = 0.0;
        double dva_ = 0.0;
        Vector_<String_> parameterLabels_;
        Vector_<> cvaSensitivities_;
        Vector_<> dvaSensitivities_;
        XvaAadDiagnostics_ aadDiagnostics_;
    };

    // Analytic Brigo-Mercurio CIR zero-coupon bond P_CIR(0, t) = A(t) * exp(-B(t) * y0).
    [[nodiscard]] double CirAnalyticSurvival(double y0, double kappa, double theta, double xi, double t);

    // Simulates correlated CIR++ stochastic hazard rates coupled to GSR market drivers and produces
    // calibrated PathwiseCreditWeights_ matching target marginal survival curves.
    [[nodiscard]] CirPlusPlusWwrResult_ BuildCirPlusPlusWwrWeights(const GsrPathEngine_& engine,
                                                                   const Vector_<Date_>& defaultGrid,
                                                                   const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                                   const std::optional<CirPlusPlusCreditSpec_>& ownSpec);

    // Evaluates a GSR portfolio with correlated CIR++ stochastic hazard-rate WWR.
    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioCirWwrXva(const GSRModelData_& model,
                                                                    const Vector_<XvaTrade_>& trades,
                                                                    const XvaEvaluationConfig_& config,
                                                                    const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                                    const std::optional<CirPlusPlusCreditSpec_>& ownSpec,
                                                                    CirPlusPlusWwrResult_* wwrDiagnostics = nullptr);

    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioCirWwrXva(const MultiFactorGSRModelData_& model,
                                                                    const Vector_<XvaTrade_>& trades,
                                                                    const XvaEvaluationConfig_& config,
                                                                    const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                                    const std::optional<CirPlusPlusCreditSpec_>& ownSpec,
                                                                    CirPlusPlusWwrResult_* wwrDiagnostics = nullptr);

    // Compiled SIMD JIT AAD sensitivities of CIR++ WWR CVA/DVA with respect to
    // (y0, kappa, theta, xi, marketCorrelations, target hazard knots, recovery) given retained discounted exposure.
    [[nodiscard]] CirPlusPlusRiskResult_ EvaluateCirPlusPlusWwrCreditRisk(const GsrPathEngine_& engine,
                                                                          const PortfolioXvaResult_& baseResultWithCube,
                                                                          const XvaEvaluationConfig_& config,
                                                                          const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                                          const std::optional<CirPlusPlusCreditSpec_>& ownSpec);

    // -------------------- Correlated Common-Shock Bilateral Default (Marshall-Olkin) --------------------

    enum class SimultaneousDefaultConvention_ {
        Proportional,
        CounterpartyFirst,
        OwnFirst,
        NoCloseoutLoss
    };

    struct CorrelatedBilateralDefaultSpec_ {
        // Constant common-shock intensity lambda_joint >= 0 (clamped to min(lambda_C, lambda_B) on each interval).
        double commonShockHazard_ = 0.0;
        // Optional fractional coupling in [0, 1]: effective lambda_joint(t) = max(commonShockHazard_, commonShockFraction_ * min(h_C, h_B)).
        double commonShockFraction_ = 0.0;
        SimultaneousDefaultConvention_ simultaneousConvention_ = SimultaneousDefaultConvention_::Proportional;

        void Validate() const;
    };

    struct CorrelatedBilateralProbs_ {
        Vector_<> counterpartyFirstProb_;
        Vector_<> ownFirstProb_;
        Vector_<> simultaneousProb_;
        Vector_<> effectiveCvaProb_;
        Vector_<> effectiveDvaProb_;
        Vector_<> jointSurvival_;
    };

    [[nodiscard]] CorrelatedBilateralProbs_ ComputeCorrelatedBilateralDefaultProbs(const SurvivalCurve_& counterparty,
                                                                                   const SurvivalCurve_& own,
                                                                                   const Vector_<Date_>& defaultGrid,
                                                                                   const CorrelatedBilateralDefaultSpec_& spec);

    struct CorrelatedBilateralXvaResult_ {
        double cva_ = 0.0;
        double dva_ = 0.0;
        double totalBilateralImpact_ = 0.0;
        double simultaneousCvaComponent_ = 0.0;
        double simultaneousDvaComponent_ = 0.0;
        CorrelatedBilateralProbs_ probabilities_;
    };

    [[nodiscard]] CorrelatedBilateralXvaResult_ EvaluateCorrelatedBilateralXva(const PortfolioXvaResult_& baseResult,
                                                                               const XvaEvaluationConfig_& config,
                                                                               const CorrelatedBilateralDefaultSpec_& spec);

    // -------------------- ISDA Replacement-Cost Closeout --------------------

    enum class CloseoutValuationMode_ {
        RiskFreeCloseout,
        ReplacementCloseout
    };

    struct ReplacementCloseoutResult_ {
        CloseoutValuationMode_ mode_ = CloseoutValuationMode_::ReplacementCloseout;
        double riskFreeCva_ = 0.0;
        double riskFreeDva_ = 0.0;
        double replacementCva_ = 0.0;
        double replacementDva_ = 0.0;
        double cvaCloseoutAdjustment_ = 0.0;
        double dvaCloseoutAdjustment_ = 0.0;
        Vector_<> residualOwnDvaProfile_;
        Vector_<> residualCptyCvaProfile_;
    };

    // Evaluates ISDA 2009 replacement-cost closeout CVA/DVA from portfolio exposure profiles (or retained netting-set cube).
    // Under ReplacementCloseout, counterparty default closeout incorporates surviving bank's residual DVA
    // V_repl(tau_C) = V(tau_C) + DVA_res(tau_C), and own default closeout incorporates residual counterparty CVA.
    [[nodiscard]] ReplacementCloseoutResult_ EvaluateReplacementCloseoutXva(const PortfolioXvaResult_& baseResult,
                                                                            const XvaEvaluationConfig_& config,
                                                                            CloseoutValuationMode_ mode = CloseoutValuationMode_::ReplacementCloseout);
} // namespace Dal::Xva
