#pragma once

#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/netting.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct BermudanSwaptionSpec_ {
        String_ tradeId_;
        String_ nettingSetId_;
        Vector_<Date_> exerciseDates_;
        // underlyingSwaps_[j] is the swap delivered to the option holder if exercised at exerciseDates_[j].
        Vector_<XvaTrade_> underlyingSwaps_;
        // true = our bank is option holder (long); false = counterparty is option holder (short).
        bool isLong_ = true;
        int basisDegree_ = 3;
        size_t trainingPaths_ = 16384;
        int trainingSeedOffset_ = 7919;
        String_ trainingRsg_ = "rqmc";

        void Validate(const Date_& valuationDate) const;
    };

    struct BermudanAmcDiagnostics_ {
        String_ tradeId_;
        double pv_ = 0.0;
        double pvStdError_ = 0.0;
        double t0HolderOptionValue_ = 0.0;
        Vector_<> exerciseRates_;
        size_t trainingPaths_ = 0;
        size_t pricingPaths_ = 0;
    };

    struct BermudanExposureResult_ {
        TradeExposureChunk_ exposure_;
        BermudanAmcDiagnostics_ diagnostics_;
    };

    struct PortfolioWithBermudansResult_ {
        PortfolioXvaResult_ xva_;
        Vector_<BermudanAmcDiagnostics_> bermudanDiagnostics_;
    };

    [[nodiscard]] Vector_<Date_> CollectRequiredSimulationDates(const Vector_<XvaTrade_>& linearTrades,
                                                              const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                              const Vector_<Date_>& observationDates,
                                                              const Date_& valuationDate);

    [[nodiscard]] BermudanExposureResult_ EvaluateBermudanSwaptionExposure(const GSRModelData_& model,
                                                                           const BermudanSwaptionSpec_& spec,
                                                                           const XvaEvaluationConfig_& config,
                                                                           const Vector_<Date_>& extraRequiredDates = {});

    [[nodiscard]] BermudanExposureResult_ EvaluateBermudanSwaptionExposure(const MultiFactorGSRModelData_& model,
                                                                           const BermudanSwaptionSpec_& spec,
                                                                           const XvaEvaluationConfig_& config,
                                                                           const Vector_<Date_>& extraRequiredDates = {});

    [[nodiscard]] PortfolioWithBermudansResult_ EvaluateGsrPortfolioWithBermudansXva(const GSRModelData_& model,
                                                                                     const Vector_<XvaTrade_>& linearTrades,
                                                                                     const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                                     const XvaEvaluationConfig_& config);

    [[nodiscard]] PortfolioWithBermudansResult_ EvaluateGsrPortfolioWithBermudansXva(const MultiFactorGSRModelData_& model,
                                                                                     const Vector_<XvaTrade_>& linearTrades,
                                                                                     const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                                     const XvaEvaluationConfig_& config);
} // namespace Dal::Xva
