#pragma once

#include <optional>

#include <dal-public/src/assetcashflows.hpp>
#include <dal/curve/survival.hpp>
#include <dal/curve/survivaljacobian.hpp>
#include <dal/model/base.hpp>
#include <dal/model/gsrslvenhanced.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/collateraladvanced.hpp>
#include <dal/risk/xva/creditadvanced.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/crossasset.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/nonlinearxva.hpp>
#include <dal/risk/xva/quoteriskxva.hpp>
#include <dal/risk/xva/regulatorycapital.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/risk/xva/scriptamcxva.hpp>
#include <dal/risk/xva/serialization.hpp>
#include <dal/risk/xva/simmmva.hpp>
#include <dal/risk/xva/slvbasisxva.hpp>
#include <dal/risk/xva/snapshot.hpp>

namespace Dal {
    using Xva::AdvanceCollateralBalance;
    using Xva::AggregatePrecomputedExposures;
    using Xva::BermudanAmcDiagnostics_;
    using Xva::BermudanExposureResult_;
    using Xva::BermudanSwaptionSpec_;
    using Xva::BootstrapParSwapCurveJacobian;
    using Xva::BuildColvaSpreadCurve;
    using Xva::BuildCsaScheduleMap;
    using Xva::BuildFactorCoupledWwrIntervalProbs;
    using Xva::CdsQuoteRiskContext_;
    using Xva::CollateralFxSpec_;
    using Xva::CollectRequiredMultiCcyDates;
    using Xva::CollectRequiredSimulationDates;
    using Xva::ColvaConfig_;
    using Xva::ComputeCreditCurveRisk;
    using Xva::ComputeFullXvaProfileRisk;
    using Xva::ComputeIntervalDefaultProbabilities;
    using Xva::CreditPartyInput_;
    using Xva::CreditRiskResult_;
    using Xva::CsaScheduleMap_;
    using Xva::CsaTerms_;
    using Xva::EvaluateBermudanSwaptionExposure;
    using Xva::EvaluateFastIncrementalFromSnapshot;
    using Xva::EvaluateFundingAndCapitalXva;
    using Xva::EvaluateGsrPortfolioWithBermudansXva;
    using Xva::EvaluateGsrPortfolioXva;
    using Xva::EvaluateGsrPortfolioXvaMarketRisk;
    using Xva::EvaluateIncrementalGsrPortfolioXva;
    using Xva::EvaluateMultiCcyPortfolioXva;
    using Xva::EvaluateMultiCcyPortfolioXvaMarketRisk;
    using Xva::EvaluateMultiCcyPortfolioXvaSecondOrderRisk;
    using Xva::ExposureClockGrid_;
    using Xva::FactorWwrSpec_;
    using Xva::FixedCouponSpec_;
    using Xva::FloatCouponSpec_;
    using Xva::ForeignCcySpec_;
    using Xva::FraSpec_;
    using Xva::FullXvaProfileRiskResult_;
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
    using Xva::NettingSetAllocationResult_;
    using Xva::NettingSetGrouping_;
    using Xva::NettingSetResult_;
    using Xva::NettingSetSnapshot_;
    using Xva::OisCouponSpec_;
    using Xva::OisObservationInput_;
    using Xva::ParCurveJacobianResult_;
    using Xva::ParRateQuoteInstrument_;
    using Xva::PathwiseCreditWeights_;
    using Xva::PortfolioTradeAllocationResult_;
    using Xva::PortfolioWithBermudansResult_;
    using Xva::PortfolioXvaResult_;
    using Xva::PullbackXvaMarketRiskToQuotes;
    using Xva::PullbackXvaMarketRiskWithProvenance;
    using Xva::PullbackXvaMarketRiskWithStagedRecord;
    using Xva::ScenarioIdentity_;
    using Xva::SpreadCurve_;
    using Xva::TargetCollateralBalance;
    using Xva::TradeExposureChunk_;
    using Xva::XccyResettingCouponSpec_;
    using Xva::XvaAadDiagnostics_;
    using Xva::XvaAllocationMethod_;
    using Xva::XvaEvaluationConfig_;
    using Xva::XvaMarketRiskResult_;
    using Xva::XvaMarketRiskSettings_;
    using Xva::XvaQuoteRiskResult_;
    using Xva::XvaSecondOrderRiskResult_;
    using Xva::XvaSecondOrderRiskSettings_;
    using Xva::XvaSimulationSettings_;
    using Xva::XvaTrade_;
    using Xva::XvaTradeAllocationSettings_;
    // Phase 7: GSR-SLV / Stochastic Basis / Cross-Asset Hybrid / Nonlinear / Script-AMC / Advanced Credit
    using Xva::BuildCirPlusPlusWwrWeights;
    using Xva::CapFloorCouponSpec_;
    using Xva::CdsTradeSpec_;
    using Xva::CirAnalyticSurvival;
    using Xva::CirPlusPlusCreditSpec_;
    using Xva::CirPlusPlusRiskResult_;
    using Xva::CirPlusPlusWwrResult_;
    using Xva::CloseoutValuationMode_;
    using Xva::CmsCouponSpec_;
    using Xva::CollectRequiredCrossAssetDates;
    using Xva::ComputeCorrelatedBilateralDefaultProbs;
    using Xva::CorrelatedBilateralDefaultSpec_;
    using Xva::CorrelatedBilateralProbs_;
    using Xva::CorrelatedBilateralXvaResult_;
    using Xva::CrossAssetDiagnostics_;
    using Xva::CrossAssetHybridModel_;
    using Xva::CrossAssetPathChunk_;
    using Xva::CrossAssetPathEngine_;
    using Xva::CrossAssetXvaTrade_;
    using Xva::EquityComponentSpec_;
    using Xva::EquityForwardSpec_;
    using Xva::EquityOptionSpec_;
    using Xva::EquityVolModel_;
    using Xva::EuropeanSwaptionSpec_;
    using Xva::EvaluateCirPlusPlusWwrCreditRisk;
    using Xva::EvaluateCorrelatedBilateralXva;
    using Xva::EvaluateCrossAssetPortfolioXva;
    using Xva::EvaluateGsrBasisPortfolioXva;
    using Xva::EvaluateGsrSlvPortfolioXva;
    using Xva::EvaluatePortfolioWithScriptExoticsXva;
    using Xva::EvaluateReplacementCloseoutXva;
    using Xva::EvaluateScriptExoticExposure;
    using Xva::FxOptionSpec_;
    using Xva::GsrBasisPathEngine_;
    using Xva::GsrSlvPathChunk_;
    using Xva::GsrSlvPathEngine_;
    using Xva::GsrSlvXvaDiagnostics_;
    using Xva::InflationComponentSpec_;
    using Xva::InflationSwapSpec_;
    using Xva::PortfolioWithScriptExoticsResult_;
    using Xva::ReplacementCloseoutResult_;
    using Xva::ScriptAmcDiagnostics_;
    using Xva::ScriptExoticExposureResult_;
    using Xva::ScriptExoticSpec_;
    using Xva::SimultaneousDefaultConvention_;
    // Phase 8: Dynamic SIMM MVA, Basel III Capital & Recursive Solver, Advanced Collateral, Binary Persistence
    using Xva::AdvancedCollateralXvaResult_;
    using Xva::AdvancedCsaSpec_;
    using Xva::BaCvaCounterpartyInput_;
    using Xva::BaCvaIndexHedgeInput_;
    using Xva::BaCvaResult_;
    using Xva::BinaryPrecisionMode_;
    using Xva::BinarySerializationStats_;
    using Xva::BuildSaCcrInputsFromXvaTrades;
    using Xva::CollateralAssetSpec_;
    using Xva::CollateralAssetType_;
    using Xva::ComputeBaCvaCapital;
    using Xva::ComputeDynamicSimmMvaRisk;
    using Xva::ComputeForwardSaCcrEadProfile;
    using Xva::ComputeImmCcrCapital;
    using Xva::ComputeSaCcrEad;
    using Xva::ComputeSaCvaCapital;
    using Xva::ComputeStaticSimmIm;
    using Xva::CtdSelection_;
    using Xva::DeserializeNettingSetSnapshot;
    using Xva::DeserializeTradeExposureChunk;
    using Xva::DisputePolicySpec_;
    using Xva::DynamicSimmMode_;
    using Xva::DynamicSimmMvaConfig_;
    using Xva::DynamicSimmMvaResult_;
    using Xva::DynamicSimmMvaRiskResult_;
    using Xva::EvaluateAdvancedCollateralXva;
    using Xva::EvaluateDynamicSimmMva;
    using Xva::EvaluateRegulatoryKvaAndRecursiveXva;
    using Xva::ImmCapitalConfig_;
    using Xva::ImmCapitalResult_;
    using Xva::LoadNettingSetSnapshotFromFile;
    using Xva::LoadTradeExposureChunkFromFile;
    using Xva::RecursiveXvaConfig_;
    using Xva::RecursiveXvaResult_;
    using Xva::RegulatoryCapitalMode_;
    using Xva::SaCcrAssetClass_;
    using Xva::SaCcrMarginTerms_;
    using Xva::SaCcrResult_;
    using Xva::SaCcrTradeInput_;
    using Xva::SaCvaResult_;
    using Xva::SaCvaSensitivity_;
    using Xva::SaveNettingSetSnapshotToFile;
    using Xva::SaveTradeExposureChunkToFile;
    using Xva::SelectCheapestToDeliverCollateral;
    using Xva::SerializeNettingSetSnapshot;
    using Xva::SerializeTradeExposureChunk;
    using Xva::SimmParams_;
    using Xva::SimmRiskClass_;
    using Xva::SimmSensitivityEntry_;
    using Xva::SimmStaticResult_;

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

    [[nodiscard]] XvaMarketRiskResult_ EvaluatePortfolioWithBermudansMarketRisk(const Handle_<ModelData_>& model,
                                                                                const Vector_<XvaTrade_>& linearTrades,
                                                                                const Vector_<BermudanSwaptionSpec_>& bermudans,
                                                                                const XvaEvaluationConfig_& config,
                                                                                const XvaMarketRiskSettings_& riskSettings = {});

    [[nodiscard]] XvaSecondOrderRiskResult_ EvaluateGsrPortfolioXvaSecondOrderRisk(const Handle_<ModelData_>& model,
                                                                                   const Vector_<XvaTrade_>& trades,
                                                                                   const XvaEvaluationConfig_& config,
                                                                                   const XvaSecondOrderRiskSettings_& settings = {});

    [[nodiscard]] NettingSetSnapshot_ BuildGsrNettingSetSnapshot(const Handle_<ModelData_>& model,
                                                                 const Vector_<XvaTrade_>& baseTrades,
                                                                 const XvaEvaluationConfig_& config,
                                                                 const Vector_<Date_>& extraSimulationDates = {});

    [[nodiscard]] PortfolioTradeAllocationResult_ ComputeXvaTradeAllocation(const Handle_<ModelData_>& model,
                                                                            const Vector_<XvaTrade_>& trades,
                                                                            const XvaEvaluationConfig_& config,
                                                                            const XvaTradeAllocationSettings_& settings = {});

    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioCirWwrXva(const Handle_<ModelData_>& model,
                                                                    const Vector_<XvaTrade_>& trades,
                                                                    const XvaEvaluationConfig_& config,
                                                                    const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                                    const std::optional<CirPlusPlusCreditSpec_>& ownSpec,
                                                                    CirPlusPlusWwrResult_* wwrDiagnostics = nullptr);

    [[nodiscard]] DynamicSimmMvaResult_ EvaluateDynamicSimmMva(const Handle_<ModelData_>& model,
                                                               const Vector_<XvaTrade_>& trades,
                                                               const XvaEvaluationConfig_& config,
                                                               const DynamicSimmMvaConfig_& simmConfig);
} // namespace Dal
