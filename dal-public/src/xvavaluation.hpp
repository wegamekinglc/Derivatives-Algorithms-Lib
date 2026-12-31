#pragma once

#include <dal-public/src/assetcashflows.hpp>
#include <dal/curve/survival.hpp>
#include <dal/model/base.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/incremental.hpp>

namespace Dal {
    using Xva::AdvanceCollateralBalance;
    using Xva::AggregatePrecomputedExposures;
    using Xva::BuildCsaScheduleMap;
    using Xva::CollateralFxSpec_;
    using Xva::CollectRequiredSimulationDates;
    using Xva::CreditPartyInput_;
    using Xva::CsaScheduleMap_;
    using Xva::CsaTerms_;
    using Xva::EvaluateGsrPortfolioXva;
    using Xva::EvaluateIncrementalGsrPortfolioXva;
    using Xva::ExposureClockGrid_;
    using Xva::FixedCouponSpec_;
    using Xva::FloatCouponSpec_;
    using Xva::FraSpec_;
    using Xva::IncrementalNettingSetResult_;
    using Xva::IncrementalXvaResult_;
    using Xva::MakeCompoundedOisTrade;
    using Xva::MergeTradeExposureChunks;
    using Xva::NettingSetGrouping_;
    using Xva::NettingSetResult_;
    using Xva::OisCouponSpec_;
    using Xva::OisObservationInput_;
    using Xva::PortfolioXvaResult_;
    using Xva::ScenarioIdentity_;
    using Xva::TargetCollateralBalance;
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

    [[nodiscard]] IncrementalXvaResult_ EvaluateIncrementalGsrPortfolioXva(const Handle_<ModelData_>& model,
                                                                           const Vector_<XvaTrade_>& baseTrades,
                                                                           const Vector_<XvaTrade_>& incrementalTrades,
                                                                           const XvaEvaluationConfig_& config);
} // namespace Dal
