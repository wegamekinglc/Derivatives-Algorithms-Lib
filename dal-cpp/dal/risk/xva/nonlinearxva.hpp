#pragma once

#include <cstddef>
#include <optional>
#include <utility>

#include <dal/curve/survival.hpp>
#include <dal/math/vectors.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/crossasset.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct CapFloorCouponSpec_ {
        String_ currency_;
        Date_ fixingDate_;
        Date_ accrualStart_;
        Date_ accrualEnd_;
        Date_ paymentDate_;
        double notional_ = 0.0;
        double strike_ = 0.0;
        double rateAccrual_ = 1.0;
        double payAccrual_ = 1.0;
        bool isCap_ = true;
        bool isLong_ = true;
        String_ projectionTenor_;
        std::optional<double> historicalFixing_;
    };

    struct EuropeanSwaptionSpec_ {
        String_ currency_;
        Date_ expiryDate_;
        Vector_<Date_> fixedPayDates_;
        Vector_<> fixedAccruals_;
        Vector_<Date_> floatFixDates_;
        Vector_<Date_> floatStartDates_;
        Vector_<Date_> floatEndDates_;
        Vector_<Date_> floatPayDates_;
        Vector_<> floatAccruals_;
        double notional_ = 0.0;
        double strike_ = 0.0;
        bool isPayer_ = true;
        bool isLong_ = true;
        bool physicalSettlement_ = true;
        String_ projectionTenor_;
    };

    struct CmsCouponSpec_ {
        String_ currency_;
        Date_ fixingDate_;
        Date_ paymentDate_;
        Vector_<Date_> swapPayDates_;
        Vector_<> swapAccruals_;
        double notional_ = 0.0;
        double payAccrual_ = 1.0;
        double spread_ = 0.0;
        double gearing_ = 1.0;
        std::optional<double> historicalFixing_;
    };

    struct FxOptionSpec_ {
        String_ foreignCurrency_;
        Date_ expiryDate_;
        Date_ paymentDate_;
        double foreignNotional_ = 0.0;
        double strike_ = 1.0; // Domestic per foreign
        bool isCall_ = true;  // Call on foreign currency (receive foreign, pay domestic)
        bool isLong_ = true;
    };

    struct EquityForwardSpec_ {
        String_ equityId_;
        Date_ maturityDate_;
        double notionalUnits_ = 0.0; // Signed number of shares/units
        double strike_ = 100.0;      // Forward price in equity's local currency
    };

    struct EquityOptionSpec_ {
        String_ equityId_;
        Date_ expiryDate_;
        Date_ paymentDate_;
        double notionalUnits_ = 0.0;
        double strike_ = 100.0;
        bool isCall_ = true;
        bool isLong_ = true;
    };

    struct InflationSwapSpec_ {
        String_ indexId_;
        bool isYearOnYear_ = false; // false = ZCIS, true = YYIS
        double notional_ = 0.0;
        double fixedRate_ = 0.0;
        double baseIndex_ = 100.0; // Used for ZCIS
        double zcisTenorYears_ = 1.0;
        Date_ maturityDate_;       // Used for ZCIS
        // Used for YYIS: period i has index ratio I(periodEndDates_[i]) / I(periodStartDates_[i]) paid at periodPayDates_[i].
        Vector_<Date_> periodStartDates_;
        Vector_<Date_> periodEndDates_;
        Vector_<Date_> periodPayDates_;
        Vector_<> periodAccruals_;
        bool receiveInflation_ = true;
    };

    struct CdsTradeSpec_ {
        String_ currency_;
        SurvivalCurve_ referenceSurvival_;
        double referenceRecovery_ = 0.4;
        double notional_ = 0.0;
        double runningSpread_ = 0.01;
        Vector_<Date_> feeStartDates_;
        Vector_<Date_> feeEndDates_;
        Vector_<> feeAccruals_;
        bool isProtectionBuyer_ = true;
        // Weight conditional alive MTM by reference survival probability S_ref(t) (default true for expected unconditional MTM).
        bool weightByReferenceSurvival_ = true;
    };

    // Unified cross-asset trade supporting linear multi-currency legs, FX forwards, resetting XCCY coupons,
    // Caps/Floors, European Swaptions, CMS, FX Options, Equity Forwards/Options, ZCIS/YYIS Inflation Swaps, and CDS.
    struct CrossAssetXvaTrade_ {
        String_ tradeId_;
        String_ nettingSetId_;
        Vector_<std::pair<String_, XvaTrade_>> currencyLegs_;
        Vector_<FxForwardSpec_> fxForwards_;
        String_ resettingForeignCurrency_;
        Vector_<XccyResettingCouponSpec_> resettingDomesticCoupons_;
        Vector_<CapFloorCouponSpec_> capFloorCoupons_;
        Vector_<EuropeanSwaptionSpec_> europeanSwaptions_;
        Vector_<CmsCouponSpec_> cmsCoupons_;
        Vector_<FxOptionSpec_> fxOptions_;
        Vector_<EquityForwardSpec_> equityForwards_;
        Vector_<EquityOptionSpec_> equityOptions_;
        Vector_<InflationSwapSpec_> inflationSwaps_;
        Vector_<CdsTradeSpec_> cdsTrades_;
    };

    [[nodiscard]] Vector_<Date_> CollectRequiredCrossAssetDates(const Vector_<CrossAssetXvaTrade_>& trades,
                                                                const Vector_<Date_>& observationDates,
                                                                const Date_& valuationDate);

    // Evaluates a full cross-asset linear + nonlinear portfolio under CrossAssetHybridModel_ with CSA, MPOR,
    // optional diagnostics (FX/Equity/CPI martingale checks), and optional pathwise WWR weights.
    [[nodiscard]] PortfolioXvaResult_ EvaluateCrossAssetPortfolioXva(const CrossAssetHybridModel_& model,
                                                                     const Vector_<CrossAssetXvaTrade_>& trades,
                                                                     const XvaEvaluationConfig_& config,
                                                                     CrossAssetDiagnostics_* diagnostics = nullptr,
                                                                     const PathwiseCreditWeights_* pathwiseWeights = nullptr);
} // namespace Dal::Xva
