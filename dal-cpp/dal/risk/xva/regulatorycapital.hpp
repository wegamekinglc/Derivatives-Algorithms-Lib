#pragma once

#include <cstddef>
#include <optional>

#include <dal/curve/survival.hpp>
#include <dal/math/vectors.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/simmmva.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    // -------------------- Basel III SA-CCR (BCBS 279 / CRE52) --------------------

    enum class SaCcrAssetClass_ {
        InterestRate,
        Fx,
        Credit,
        Equity,
        Commodity
    };

    struct SaCcrTradeInput_ {
        String_ tradeId_;
        String_ nettingSetId_;
        SaCcrAssetClass_ assetClass_ = SaCcrAssetClass_::InterestRate;
        String_ hedgingSet_; // Currency for IR, currency pair for FX, entity/sector for Credit/EQ/Comm
        double adjustedNotional_ = 0.0; // Effective notional in reporting currency (positive)
        double supervisoryDelta_ = 1.0; // Signed delta in [-1, 1] (pay fixed = +1, rec fixed = -1, option Black delta)
        double startYears_ = 0.0;
        double endYears_ = 5.0;
        double maturityFactor_ = 1.0; // Set <= 0 to auto-compute sqrt(min(M, 1)) or 1.5*sqrt(MPOR/250)
        // Optional supervisory factor override (<= 0 uses BCBS 279 standard: IR 0.5%, FX 4%, EQ 32%, Comm 18%, Credit 0.54%).
        double supervisoryFactorOverride_ = 0.0;
        double currentMtm_ = 0.0;
    };

    struct SaCcrMarginTerms_ {
        bool isMargined_ = false;
        double currentCollateral_ = 0.0; // Net collateral held (positive = held by bank)
        double threshold_ = 0.0;
        double mta_ = 0.0;
        double nica_ = 0.0; // Net independent collateral amount
        int mporBusinessDays_ = 10;
    };

    struct SaCcrResult_ {
        double replacementCost_ = 0.0;
        double addOnAggregate_ = 0.0;
        double multiplier_ = 1.0;
        double pfe_ = 0.0;
        double ead_ = 0.0;
        double irAddOn_ = 0.0;
        double fxAddOn_ = 0.0;
        double creditAddOn_ = 0.0;
        double equityAddOn_ = 0.0;
        double commodityAddOn_ = 0.0;
    };

    // Exact BCBS 279 / CRE52 SA-CCR EAD calculation for a single netting set.
    [[nodiscard]] SaCcrResult_ ComputeSaCcrEad(const Vector_<SaCcrTradeInput_>& trades,
                                               const SaCcrMarginTerms_& margin = {},
                                               double alpha = 1.4);

    // Builds SA-CCR trade inputs directly from linear GSR XvaTrade_ specifications at valuationDate.
    [[nodiscard]] Vector_<SaCcrTradeInput_> BuildSaCcrInputsFromXvaTrades(const Vector_<XvaTrade_>& trades,
                                                                          const Date_& valuationDate,
                                                                          const String_& currency,
                                                                          const Vector_<>* tradeMtms = nullptr);

    // Projects forward expected SA-CCR EAD profile across observationDates using remaining trade tenors & expected MTM/EE.
    [[nodiscard]] Vector_<> ComputeForwardSaCcrEadProfile(const Vector_<SaCcrTradeInput_>& t0Trades,
                                                          const Vector_<Date_>& observationDates,
                                                          const Vector_<>& expectedMtmOrEeProfile,
                                                          const SaCcrMarginTerms_& margin = {},
                                                          double alpha = 1.4);

    // -------------------- Basel III CVA Capital: BA-CVA & SA-CVA (MAR50) --------------------

    struct BaCvaCounterpartyInput_ {
        String_ counterpartyId_;
        double riskWeight_ = 0.05; // Supervisory RW_c (e.g. 0.005 AAA..AA, 0.02 A, 0.03 BBB, 0.05 BB, 0.12 B/CCC)
        double ead_ = 0.0;
        double effectiveMaturityYears_ = 5.0;
        // Single-name CDS hedge effective notional (same counterparty) & maturity.
        double singleNameHedgeNotional_ = 0.0;
        double singleNameHedgeMaturity_ = 5.0;
        double singleNameHedgeCorr_ = 1.0; // r_hc (1.0 direct, 0.8 proxy, 0.5 legally related)
    };

    struct BaCvaIndexHedgeInput_ {
        double riskWeight_ = 0.015;
        double notional_ = 0.0;
        double maturityYears_ = 5.0;
    };

    struct BaCvaResult_ {
        double kReduced_ = 0.0;
        double kHedged_ = 0.0;
        double kFull_ = 0.0;
    };

    // Basel III MAR50 Basic Approach for CVA Risk (Reduced & Full BA-CVA, beta = 0.25, rho = 0.50).
    [[nodiscard]] BaCvaResult_ ComputeBaCvaCapital(const Vector_<BaCvaCounterpartyInput_>& counterparties,
                                                   const Vector_<BaCvaIndexHedgeInput_>& indexHedges = {},
                                                   double beta = 0.25);

    struct SaCvaSensitivity_ {
        String_ riskClass_; // "IR", "FX", "CounterpartyCredit", "ReferenceCredit", "Equity", "Commodity"
        String_ bucket_;
        double deltaSensitivity_ = 0.0; // CVA sensitivity (e.g. from DAL Layer-1 / Layer-2 JIT AAD)
        double vegaSensitivity_ = 0.0;
        double riskWeightOverride_ = 0.0;
    };

    struct SaCvaResult_ {
        double totalCapital_ = 0.0;
        double deltaCapital_ = 0.0;
        double vegaCapital_ = 0.0;
        double irCapital_ = 0.0;
        double fxCapital_ = 0.0;
        double creditCapital_ = 0.0;
        double equityCapital_ = 0.0;
    };

    // Basel III MAR50 Standardised Approach for CVA Risk consuming DAL AAD sensitivities directly.
    [[nodiscard]] SaCvaResult_ ComputeSaCvaCapital(const Vector_<SaCvaSensitivity_>& sensitivities, double mCva = 1.0);

    // -------------------- Basel III IMM CCR Capital (CRE53 + IRB CRE31) --------------------

    struct ImmCapitalConfig_ {
        double alpha_ = 1.4;
        double pd_ = 0.01;  // 1-year counterparty probability of default (floored at 0.0005 per Basel III)
        double lgd_ = 0.45; // Supervisory LGD
        double effectiveMaturityYears_ = 0.0; // <= 0 auto-computed from EE profile
        bool isLargeFinancialInstitution_ = false; // 1.25x asset correlation multiplier (CRE31.5)
    };

    struct ImmCapitalResult_ {
        double effectiveEpe_ = 0.0;
        double ead_ = 0.0;
        double effectiveMaturity_ = 1.0;
        double irbRiskWeight_ = 0.0; // K_IRB (capital per unit EAD)
        double ccrCapital_ = 0.0;
        Vector_<> effectiveEeProfile_;
    };

    [[nodiscard]] ImmCapitalResult_ ComputeImmCcrCapital(const Vector_<Date_>& observationDates,
                                                         const Vector_<>& eeProfile,
                                                         const ImmCapitalConfig_& config = {});

    // -------------------- Forward Regulatory KVA & Coupled Recursive FVA/KVA/MVA Solver --------------------

    enum class RegulatoryCapitalMode_ {
        SaCcrIrb,
        ImmIrb,
        BaCva,
        SaCva,
        CombinedImmPlusBaCva
    };

    struct RecursiveXvaConfig_ {
        RegulatoryCapitalMode_ capitalMode_ = RegulatoryCapitalMode_::CombinedImmPlusBaCva;
        ImmCapitalConfig_ immConfig_;
        double baCvaRiskWeight_ = 0.05;
        double capitalHurdleRate_ = 0.10; // Cost of regulatory capital over risk-free
        double capitalRatio_ = 0.08;      // Used when converting RWA to capital (8%)
        SpreadCurve_ borrowingSpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.012);
        SpreadCurve_ lendingSpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.006);
        SpreadCurve_ imFundingSpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.008);
        FundingStoppingRule_ stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;
        // Fraction phi_K in [0, 1] of regulatory capital usable to reduce unsecured funding requirement (Green-Kenyon-Dennis).
        double capitalFundingOffsetFraction_ = 1.0;
        // Optional external posted IM profile (e.g. from DynamicSimmMvaResult_::expectedPostedImProfile_).
        Vector_<> postedImProfile_;
        // Optional SA-CVA t=0 capital scalar (decays proportionally with remaining discounted EE when SA-CVA mode is selected).
        double initialSaCvaCapital_ = 0.0;
        // Fixed-point Picard solver controls.
        size_t maxIterations_ = 50;
        double convergenceTolerance_ = 1e-8;
        double dampingFactor_ = 0.5;

        void Validate() const;
    };

    struct RecursiveXvaResult_ {
        double cva_ = 0.0;
        double dva_ = 0.0;
        double uncoupledFva_ = 0.0;
        double coupledFva_ = 0.0;
        double mva_ = 0.0;
        double kva_ = 0.0;
        double totalXvaValueImpact_ = 0.0;
        double t0RegulatoryCapital_ = 0.0;
        double fundingCapitalRelief_ = 0.0; // FVA reduction from capital funding offset phi_K * K(t)
        size_t iterations_ = 0;
        bool converged_ = false;
        double finalResidual_ = 0.0;
        Vector_<Date_> observationDates_;
        Vector_<> regulatoryCapitalProfile_;
        Vector_<> coupledFundingProfile_;
    };

    // Computes forward regulatory capital K(t) and solves the coupled balance-sheet FVA/KVA/MVA fixed-point system.
    [[nodiscard]] RecursiveXvaResult_ EvaluateRegulatoryKvaAndRecursiveXva(const PortfolioXvaResult_& baseResult,
                                                                           const XvaEvaluationConfig_& config,
                                                                           const RecursiveXvaConfig_& recConfig,
                                                                           const Vector_<SaCcrTradeInput_>& saCcrTrades = {},
                                                                           const SaCcrMarginTerms_& saCcrMargin = {});
} // namespace Dal::Xva
