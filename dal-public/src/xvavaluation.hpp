#pragma once

#include <optional>

#include <dal-public/src/assetcashflows.hpp>
#include <dal/curve/survival.hpp>
#include <dal/model/base.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/risk.hpp>

namespace Dal {
    using Xva::AdvanceCollateralBalance;
    using Xva::AggregatePrecomputedExposures;
    using Xva::BermudanAmcDiagnostics_;
    using Xva::BermudanExposureResult_;
    using Xva::BermudanSwaptionSpec_;
    using Xva::BuildColvaSpreadCurve;
    using Xva::BuildCsaScheduleMap;
    using Xva::BuildFactorCoupledWwrIntervalProbs;
    using Xva::CdsQuoteRiskContext_;
    using Xva::CollateralFxSpec_;
    using Xva::CollectRequiredMultiCcyDates;
    using Xva::CollectRequiredSimulationDates;
    using Xva::ColvaConfig_;
    using Xva::ComputeCreditCurveRisk;
    using Xva::ComputeIntervalDefaultProbabilities;
    using Xva::CreditPartyInput_;
    using Xva::CreditRiskResult_;
    using Xva::CsaScheduleMap_;
    using Xva::CsaTerms_;
    using Xva::EvaluateBermudanSwaptionExposure;
    using Xva::EvaluateFundingAndCapitalXva;
    using Xva::EvaluateGsrPortfolioWithBermudansXva;
    using Xva::EvaluateGsrPortfolioXva;
    using Xva::EvaluateGsrPortfolioXvaMarketRisk;
    using Xva::EvaluateIncrementalGsrPortfolioXva;
    using Xva::EvaluateMultiCcyPortfolioXva;
    using Xva::ExposureClockGrid_;
    using Xva::FixedCouponSpec_;
    using Xva::FloatCouponSpec_;
    using Xva::ForeignCcySpec_;
    using Xva::FraSpec_;
    using Xva::FullXvaSummary_;
    using Xva::FundingCapitalConfig_;
    using Xva::FvaConfig_;
    using Xva::FxForwardSpec_;
    using Xva::IncrementalNettingSetResult_;
    using Xva::IncrementalXvaResult_;
    using Xva::KvaConfig_;
    using Xva::MakeCompoundedOisTrade;
    using Xva::MergeTradeExposureChunks;
    using Xva::MultiCcyDiagnostics_;
    using Xva::MultiCcyGsrFxModel_;
    using Xva::MultiCcyPathChunk_;
    using Xva::MultiCcyPathEngine_;
    using Xva::MultiCcyXvaTrade_;
    using Xva::MvaConfig_;
    using Xva::NettingSetGrouping_;
    using Xva::NettingSetResult_;
    using Xva::OisCouponSpec_;
    using Xva::OisObservationInput_;
    using Xva::PathwiseCreditWeights_;
    using Xva::PortfolioWithBermudansResult_;
    using Xva::PortfolioXvaResult_;
    using Xva::ScenarioIdentity_;
    using Xva::SpreadCurve_;
    using Xva::TargetCollateralBalance;
    using Xva::TradeExposureChunk_;
    using Xva::XccyResettingCouponSpec_;
    using Xva::XvaAadDiagnostics_;
    using Xva::XvaEvaluationConfig_;
    using Xva::XvaMarketRiskResult_;
    using Xva::XvaMarketRiskSettings_;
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

    [[nodiscard]] XvaMarketRiskResult_ EvaluateGsrPortfolioXvaMarketRisk(const Handle_<ModelData_>& model,
                                                                         const Vector_<XvaTrade_>& trades,
                                                                         const XvaEvaluationConfig_& config,
                                                                         const XvaMarketRiskSettings_& riskSettings = {});

    [[nodiscard]] BermudanExposureResult_ EvaluateBermudanSwaptionExposure(const Handle_<ModelData_>& model,
                                                                           const BermudanSwaptionSpec_& spec,
                                                                           const XvaEvaluationConfig_& config,
                                                                           const Vector_<Date_>& extraRequiredDates = {});

    [[nodiscard]] PortfolioWithBermudansResult_ EvaluateGsrPortfolioWithBermudansXva(const Handle_<ModelData_>& model,
                                                                                     const Vector_<XvaTrade_>& linearTrades,
                                                                                     const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                                     const XvaEvaluationConfig_& config);
} // namespace Dal
