#pragma once

#include <map>
#include <memory>
#include <optional>
#include <variant>

#include <dal/curve/discount.hpp>
#include <dal/curve/xccycalibration.hpp>
#include <dal/curve/xccyinstrument.hpp>
#include <dal/indice/fixingsnapshot.hpp>
#include <dal/protocol/rateconvention.hpp>
#include <dal/risk/report.hpp>
#include <dal/time/datetime.hpp>

/*IF--------------------------------------------------------------------------
enumeration RateInstrumentType
    Closed rate-instrument pricing family registry
switchable
alternative DEPOSIT
alternative FRA
alternative FUTURE
alternative OIS
alternative IRS
alternative BASIS_SWAP
alternative XCCY
-IF-------------------------------------------------------------------------*/

namespace Dal {
#include <dal/auto/MG_RateInstrumentType_enum.hpp>

    struct DepositTradeTerms_ {
        double notional_ = 0.0;
        double contractRate_ = 0.0;
        bool lend_ = true;
        RateIndexConvention_ index_;
        String_ discountComponentKey_;
    };

    struct FraTradeTerms_ {
        double notional_ = 0.0;
        double contractRate_ = 0.0;
        bool receiveFloating_ = true;
        bool settleAtStart_ = true;
        RateIndexConvention_ index_;
        FixingIdentity_ fixingIdentity_;
        String_ forecastComponentKey_;
        String_ discountComponentKey_;
    };

    struct FutureTradeTerms_ {
        double contractCount_ = 0.0;
        bool long_ = true;
        double referencePrice_ = 0.0;
        double contractValuePerPricePoint_ = 0.0;
        double convexityAdjustment_ = 0.0;
        RateIndexConvention_ index_;
        FixingIdentity_ fixingIdentity_;
        String_ forecastComponentKey_;
    };

    struct FixedFloatTradeTerms_ {
        double notional_ = 0.0;
        double contractRate_ = 0.0;
        bool payFixed_ = true;
        RateLegConvention_ fixedLeg_;
        RateLegConvention_ floatLeg_;
        RateIndexConvention_ floatIndex_;
        FixingIdentity_ fixingIdentity_;
        String_ forecastComponentKey_;
        String_ discountComponentKey_;
    };

    struct OisTradeTerms_ {
        FixedFloatTradeTerms_ value_;
    };

    struct IrsTradeTerms_ {
        FixedFloatTradeTerms_ value_;
        DateGeneration_ generation_ = DateGeneration_::Value_::Forward;
    };

    struct BasisTradeTerms_ {
        double notional_ = 0.0;
        double contractSpread_ = 0.0;
        bool receiveReferencePaySpread_ = true;
        RateLegConvention_ spreadLeg_;
        RateLegConvention_ referenceLeg_;
        RateIndexConvention_ spreadIndex_;
        RateIndexConvention_ referenceIndex_;
        FixingIdentity_ spreadFixingIdentity_;
        FixingIdentity_ referenceFixingIdentity_;
        String_ spreadForecastComponentKey_;
        String_ referenceForecastComponentKey_;
        String_ discountComponentKey_;
    };

    struct XccyTradeTerms_ {
        double positionCount_ = 0.0;
        double contractSpread_ = 0.0;
        bool spreadOnForeignLeg_ = true;
        bool receiveNonSpreadPaySpread_ = true;
        CrossCurrencySwapConfig_ config_;
    };

    using RateTradeTerms_ =
        std::variant<DepositTradeTerms_, FraTradeTerms_, FutureTradeTerms_, OisTradeTerms_, IrsTradeTerms_, BasisTradeTerms_, XccyTradeTerms_>;

    struct RateTradeDefinition_ {
        String_ instrumentId_;
        RateInstrumentType_ instrumentType_;
        Date_ tradeDate_;
        Date_ startDate_;
        Date_ maturityDate_;
        Ccy_ currencyOrPair_;
        RateTradeTerms_ terms_;
    };

    struct RatePricingMarket_ {
        DateTime_ valuationTime_;
        Ccy_ resultCurrency_;
        std::map<String_, Handle_<DiscountCurve_>> curveComponents_;
        std::shared_ptr<const CrossCurrencyMarket_> xccyMarket_;
        Handle_<MarketFixingSnapshot_> fixings_;
    };

    struct RateCashflowPlan_ {
        RateTradeDefinition_ trade_;
        Vector_<FixingRequest_> requiredHistoricalFixings_;
        Vector_<String_> dependencyComponentKeys_;
    };

    struct RatePricingTradeResult_ {
        String_ instrumentId_;
        RateInstrumentType_ instrumentType_;
        bool succeeded_ = false;
        double pv_ = 0.0;
        Ccy_ currency_;
        Vector_<FixingRequest_> requiredHistoricalFixings_;
        Vector_<FixingRequest_> missingHistoricalFixings_;
        Vector_<String_> dependencyComponentKeys_;
        String_ error_;
    };

    struct IrsCashflow_ {
        String_ instrumentId_;
        Ccy_ currency_;
        String_ leg_;
        int period_ = 0;
        Date_ unadjustedStart_;
        Date_ unadjustedEnd_;
        Date_ accrualStart_;
        Date_ accrualEnd_;
        Date_ paymentDate_;
        bool isStub_ = false;
        double accrualFactor_ = 0.0;
        String_ indexName_;
        std::optional<DateTime_> fixingTime_;
        String_ rateSource_;
        std::optional<double> rate_;
        std::optional<double> amount_;
        double discountFactor_ = 0.0;
        std::optional<double> pv_;
    };

    struct XccyFxSpotDeltaResult_ {
        String_ instrumentId_;
        std::optional<CurrencyPair_> pair_;
        std::optional<double> pv_;
        Ccy_ pvCurrency_;
        String_ spotUnit_;
        std::optional<double> delta_;
        Ccy_ deltaUnit_;
        String_ status_;
        String_ error_;
    };

    struct RateTradeNodeSensitivityResult_ {
        bool eligible_ = false;
        double pv_ = 0.0;
        Vector_<> gradient_;
        String_ reason_;
    };

    // One (trade, component) entry of the batch sweep: exactly the single-trade result shape plus
    // the addressing fields, in deterministic trade-major then key order.
    struct RateTradeNodeSensitivityCell_ {
        String_ instrumentId_;
        String_ componentKey_;
        RateTradeNodeSensitivityResult_ result_;
    };

    // Aggregation meta row, parallel to the batch cells: the failure token (empty when eligible),
    // the trade's actual PV currency, and that cell's PV.
    struct RatePortfolioNodeRiskMetaEntry_ {
        String_ instrumentId_;
        String_ componentKey_;
        bool eligible_ = false;
        String_ reason_;
        Ccy_ actualPvCcy_;
        double pv_ = 0.0;
    };

    // One dense Report_ per component over its node axis: node count and order from
    // BuildCurveParameterLayout, header rows from DescribeCurveFreeParameters. Absent when the
    // component's classification or preparation fails (the meta table carries those tokens).
    struct RatePortfolioNodeRiskComponent_ {
        String_ componentKey_;
        std::shared_ptr<Report_> values_;
    };

    struct RatePortfolioNodeRisk_ {
        String_ policy_ = "UnconvertedByActualPvCcy";
        Vector_<RatePortfolioNodeRiskComponent_> components_;
        std::map<String_, double> pvByActualPvCcy_;
        Vector_<RatePortfolioNodeRiskMetaEntry_> meta_;
    };

    // Immutable trade snapshot and coupon geometry; every call uses the supplied current market.
    // Copies share the snapshot, moved-from objects are empty, and const calls may run concurrently.
    // Invalid trade geometry remains a per-row pricing/risk failure, with ordinary error precedence.
    class PreparedRateTrades_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;

    public:
        explicit PreparedRateTrades_(Vector_<RateTradeDefinition_> trades);
        [[nodiscard]] int Size() const;
        [[nodiscard]] Vector_<RatePricingTradeResult_> Price(const RatePricingMarket_& market) const;
        [[nodiscard]] Vector_<RateTradeNodeSensitivityCell_> NodeSensitivities(const RatePricingMarket_& market,
                                                                               const Vector_<String_>& componentKeys) const;
    };

    RateCashflowPlan_ BuildRateCashflowPlan(const RateTradeDefinition_& trade, const DateTime_& valuationTime);
    // Market-aware plan: identical to the (trade, valuationTime) form for single-currency families;
    // for XCCY it additionally emits the dependency keys of the curves the trade actually consumes,
    // addressed by pointer identity against curveComponents_ (frozen P0 follow-up 1).
    RateCashflowPlan_ BuildRateCashflowPlan(const RateTradeDefinition_& trade, const RatePricingMarket_& market);
    RatePricingTradeResult_ PriceRateTrade(const RateTradeDefinition_& trade, const RatePricingMarket_& market);
    Vector_<RatePricingTradeResult_> PriceRateTrades(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market);
    // Unsettled IRS coupons in trade currency, fixed leg first. Periods are one-based within each original leg.
    // MISSING_HISTORICAL_FIXING leaves rate, amount and PV absent. Only sum complete rows when every PV is present.
    Vector_<IrsCashflow_> ExplainIrsCashflows(const RateTradeDefinition_& trade, const RatePricingMarket_& market);
    // Differentiate domestic PV with respect to domestic currency per unit of foreign currency.
    // Curves and observed fixings are fixed. Batch rows follow input order, including failures.
    XccyFxSpotDeltaResult_ XccyFxSpotDelta(const RateTradeDefinition_& trade, const RatePricingMarket_& market);
    Vector_<XccyFxSpotDeltaResult_> XccyFxSpotDeltaBatch(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market);
    RateTradeNodeSensitivityResult_
    RateTradeNodeSensitivities(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const String_& componentKey);
    // Batch sweep over the Cartesian product of trades and one shared componentKeys list, serially
    // and deterministically: per-entry failure isolation, nothing thrown, numerically identical to
    // the single-trade call for every successful entry. Passive pricing is hoisted per trade and
    // classification/preparation per component, not per (trade, component).
    Vector_<RateTradeNodeSensitivityCell_>
    RateTradeNodeSensitivitiesBatch(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market, const Vector_<String_>& componentKeys);
    // Portfolio aggregation over the same batch: one dense Report_ per component, PV totals grouped
    // by each trade's actual PV currency (unconverted, frozen P0 contract 3), failures and
    // currencies in the parallel meta table.
    RatePortfolioNodeRisk_
    AggregateRatePortfolioNodeRisk(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market, const Vector_<String_>& componentKeys);
    // Node-axis labels of one component, "<date>:<component>" per parameter, from the same
    // DescribeCurveFreeParameters source as the aggregation tensors; empty when the component is
    // unavailable or its representation is not AAD-enabled.
    Vector_<String_> RateNodeSensitivityAxisLabels(const RatePricingMarket_& market, const String_& componentKey);
} // namespace Dal
