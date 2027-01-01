#pragma once

#include <cstddef>
#include <optional>

#include <dal/math/vectors.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    enum class CollateralAssetType_ {
        Cash,
        SovereignBond,
        CorporateBond,
        EquityCollateral
    };

    // Single eligible collateral asset inside a multi-currency CSA basket.
    struct CollateralAssetSpec_ {
        String_ assetId_;
        String_ currency_;
        CollateralAssetType_ assetType_ = CollateralAssetType_::Cash;
        // Valuation haircut in [0, 1) applied on liquidation (e.g. 0.0 cash, 0.02 sovereign, 0.08 corporate, 0.15 equity).
        double assetHaircut_ = 0.0;
        // Additional cross-currency FX haircut in [0, 1) when collateral currency != agreement base currency (e.g. 0.08 BCBS).
        double fxMismatchHaircut_ = 0.0;
        // Annualized collateral remuneration / funding carry spread over risk-free (higher = more attractive to receive,
        // lower = cheaper to deliver when posting).
        SpreadCurve_ carrySpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.0);
        // Optional collateral value volatility during MPOR (0 = deterministic value over MPOR).
        double collateralVol_ = 0.0;
        double rateCorrelation_ = 0.0;

        [[nodiscard]] double EffectiveHaircutFactor() const noexcept { return (1.0 - assetHaircut_) * (1.0 - fxMismatchHaircut_); }
        void Validate() const;
    };

    // Margin dispute policy modeling extended closeout / settlement lag on disputed margin calls.
    struct DisputePolicySpec_ {
        bool enabled_ = false;
        // Absolute call-change threshold above which a margin call enters dispute (0 = use relativeFraction).
        double disputeThresholdAmount_ = 0.0;
        // Additional settlement lag days added to MPOR on disputed calls.
        int disputeLagDays_ = 5;
        // Fraction in [0, 1] of disputed call delivered immediately (undisputed portion); remainder delayed by disputeLagDays_.
        double undisputedDeliveryFraction_ = 0.5;

        void Validate() const;
    };

    // Institutional CSA specification supporting multi-currency CTD baskets, non-cash haircuts,
    // segregated IM vs rehypothecable VM split, and margin dispute lags.
    struct AdvancedCsaSpec_ {
        CsaTerms_ baseVmCsa_;
        Vector_<CollateralAssetSpec_> eligibleAssets_;
        bool enableCheapestToDeliver_ = true;
        // True = posted/received VM is rehypothecable (offsets bank funding -> FVA uses V - VM);
        // false = VM is segregated (does not reduce FVA).
        bool vmRehypothecable_ = true;
        // Segregated Initial Margin (IM): posted IM reduces counterparty DVA & is funded via MVA (NOT rehypothecable);
        // received IM reduces bank CVA & is NOT rehypothecable for bank funding.
        bool imSegregated_ = true;
        // Optional flat [path * nObs] or [nObs] posted/received IM trajectories (e.g. from EvaluateDynamicSimmMva).
        Vector_<> postedImProfileOrCube_;
        Vector_<> receivedImProfileOrCube_;
        // Funding / IM spreads and stopping rule for decomposed FVA/ColVA/MVA.
        SpreadCurve_ borrowingSpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.012);
        SpreadCurve_ lendingSpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.006);
        SpreadCurve_ imFundingSpread_ = SpreadCurve_::Flat(Date_(2026, 1, 5), 0.008);
        FundingStoppingRule_ stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;
        DisputePolicySpec_ disputePolicy_;

        void Validate() const;
    };

    struct CtdSelection_ {
        size_t postedAssetIndex_ = 0;
        size_t receivedAssetIndex_ = 0;
        String_ postedAssetId_;
        String_ receivedAssetId_;
        double postedEffectiveCarry_ = 0.0;
        double receivedEffectiveCarry_ = 0.0;
        double ctdOptionalitySpread_ = 0.0; // receivedEffectiveCarry - postedEffectiveCarry
    };

    // Selects the optimal posted (cheapest to deliver) and received collateral asset on a date given basket spreads & haircuts.
    [[nodiscard]] CtdSelection_ SelectCheapestToDeliverCollateral(const Vector_<CollateralAssetSpec_>& assets, const Date_& date);

    struct AdvancedCollateralXvaResult_ {
        String_ nettingSetId_;
        double cva_ = 0.0;
        double dva_ = 0.0;
        double fva_ = 0.0;
        double colva_ = 0.0;
        double mva_ = 0.0;
        double totalXvaValueImpact_ = 0.0;
        // Diagnostics separating individual enterprise CSA effects:
        double cvaWithoutImOrHaircut_ = 0.0;
        double cvaImBenefit_ = 0.0;      // CVA reduction from segregated received IM
        double cvaHaircutCost_ = 0.0;    // CVA increase from non-cash / FX haircuts
        double cvaDisputeCost_ = 0.0;    // CVA increase from margin dispute lag
        double ctdColvaOptionality_ = 0.0;
        size_t disputeEventCount_ = 0;
        Vector_<Date_> observationDates_;
        Vector_<> eeProfile_;
        Vector_<> eneProfile_;
        Vector_<> expectedVmProfile_;
        Vector_<> expectedPostedImProfile_;
        Vector_<> expectedReceivedImProfile_;
        Vector_<CtdSelection_> ctdSchedule_;
    };

    // Evaluates advanced collateralized xVA (CTD basket, haircuts, segregated IM vs rehypothecable VM, dispute lags)
    // from a PortfolioXvaResult_ evaluated with CubeRetentionPolicy_::NettingSetOnly (or FullTradeCube).
    [[nodiscard]] AdvancedCollateralXvaResult_ EvaluateAdvancedCollateralXva(const PortfolioXvaResult_& baseResultWithCube,
                                                                             const XvaEvaluationConfig_& config,
                                                                             const AdvancedCsaSpec_& advCsa);
} // namespace Dal::Xva
