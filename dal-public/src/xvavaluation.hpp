#pragma once

#include <dal-public/src/assetcashflows.hpp>
#include <dal/curve/survival.hpp>
#include <dal/model/base.hpp>
#include <dal/risk/xva/aggregator.hpp>

namespace Dal {
    using Xva::AggregatePrecomputedExposures;
    using Xva::CollectRequiredSimulationDates;
    using Xva::CreditPartyInput_;
    using Xva::EvaluateGsrPortfolioXva;
    using Xva::ExposureClockGrid_;
    using Xva::FixedCouponSpec_;
    using Xva::FloatCouponSpec_;
    using Xva::FraSpec_;
    using Xva::MakeCompoundedOisTrade;
    using Xva::MergeTradeExposureChunks;
    using Xva::NettingSetGrouping_;
    using Xva::NettingSetResult_;
    using Xva::OisCouponSpec_;
    using Xva::OisObservationInput_;
    using Xva::PortfolioXvaResult_;
    using Xva::ScenarioIdentity_;
    using Xva::TradeExposureChunk_;
    using Xva::XvaEvaluationConfig_;
    using Xva::XvaSimulationSettings_;
    using Xva::XvaTrade_;

    [[nodiscard]] SurvivalCurve_ BuildSurvivalCurveFromCdsQuotes(const CdsSchedule_& schedule,
                                                                 const Vector_<CdsQuote_>& quotes,
                                                                 const DiscountCurve_& discount);

    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioXva(const Handle_<ModelData_>& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config);
} // namespace Dal
