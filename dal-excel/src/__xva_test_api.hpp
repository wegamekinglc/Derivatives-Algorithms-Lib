#pragma once

#include "__gsr_test_api.hpp"

#include <dal-public/src/xvavaluation.hpp>

#if defined(_WIN32) && defined(DAL_EXCEL_TEST_API_EXPORTS)
#define DAL_EXCEL_XVA_API __declspec(dllexport)
#elif defined(_WIN32) && defined(DAL_EXCEL_TEST_API_IMPORTS)
#define DAL_EXCEL_XVA_API __declspec(dllimport)
#else
#define DAL_EXCEL_XVA_API
#endif

namespace Dal {
    using StorableXvaTrade_ = GSRValueHandle_<XvaTrade_>;
    using StorableXvaPortfolioResult_ = GSRValueHandle_<PortfolioXvaResult_>;
    using StorableXvaSnapshot_ = GSRValueHandle_<NettingSetSnapshot_>;
    using StorableXvaIncrementalResult_ = GSRValueHandle_<IncrementalXvaResult_>;
    using StorableXvaMarketRiskResult_ = GSRValueHandle_<XvaMarketRiskResult_>;
    using StorableXvaSecondOrderRiskResult_ = GSRValueHandle_<XvaSecondOrderRiskResult_>;
    using StorableXvaAllocationResult_ = GSRValueHandle_<PortfolioTradeAllocationResult_>;

    DAL_EXCEL_XVA_API void XVA_SwapTrade_New(const String_& tradeId,
                                             const String_& nettingSetId,
                                             const Date_& startDate,
                                             int numPeriods,
                                             int periodDays,
                                             double notional,
                                             double fixedRate,
                                             bool payFixed,
                                             Handle_<StorableXvaTrade_>* trade);

    DAL_EXCEL_XVA_API void XVA_EvaluatePortfolio(const Handle_<ModelData_>& model,
                                                 const Vector_<Handle_<Storable_>>& trades,
                                                 const Vector_<Date_>& observationDates,
                                                 const Matrix_<Cell_>& settings,
                                                 Handle_<StorableXvaPortfolioResult_>* result);

    DAL_EXCEL_XVA_API void XVA_BuildSnapshot(const Handle_<ModelData_>& model,
                                             const Vector_<Handle_<Storable_>>& baseTrades,
                                             const Vector_<Date_>& observationDates,
                                             const Matrix_<Cell_>& settings,
                                             const Vector_<Date_>& extraSimDates,
                                             Handle_<StorableXvaSnapshot_>* snapshot);

    DAL_EXCEL_XVA_API void XVA_FastIncremental(const Handle_<StorableXvaSnapshot_>& snapshot,
                                               const Vector_<Handle_<Storable_>>& candidateTrades,
                                               Handle_<StorableXvaIncrementalResult_>* result);

    DAL_EXCEL_XVA_API void XVA_PortfolioMarketRisk(const Handle_<ModelData_>& model,
                                                   const Vector_<Handle_<Storable_>>& trades,
                                                   const Vector_<Date_>& observationDates,
                                                   const Matrix_<Cell_>& settings,
                                                   const Matrix_<Cell_>& riskSettings,
                                                   Handle_<StorableXvaMarketRiskResult_>* result);

    DAL_EXCEL_XVA_API void XVA_PortfolioSecondOrderRisk(const Handle_<ModelData_>& model,
                                                        const Vector_<Handle_<Storable_>>& trades,
                                                        const Vector_<Date_>& observationDates,
                                                        const Matrix_<Cell_>& settings,
                                                        const Matrix_<Cell_>& secondOrderSettings,
                                                        Handle_<StorableXvaSecondOrderRiskResult_>* result);

    DAL_EXCEL_XVA_API void XVA_TradeAllocation(const Handle_<ModelData_>& model,
                                               const Vector_<Handle_<Storable_>>& trades,
                                               const Vector_<Date_>& observationDates,
                                               const Matrix_<Cell_>& settings,
                                               const String_& method,
                                               Handle_<StorableXvaAllocationResult_>* result);

    DAL_EXCEL_XVA_API void XVA_Result_Get(const Handle_<StorableXvaPortfolioResult_>& result, const String_& attribute, Matrix_<Cell_>* value);
    DAL_EXCEL_XVA_API void
    XVA_IncrementalResult_Get(const Handle_<StorableXvaIncrementalResult_>& result, const String_& attribute, Matrix_<Cell_>* value);
    DAL_EXCEL_XVA_API void XVA_MarketRisk_Get(const Handle_<StorableXvaMarketRiskResult_>& result, const String_& attribute, Matrix_<Cell_>* value);
    DAL_EXCEL_XVA_API void
    XVA_SecondOrderRisk_Get(const Handle_<StorableXvaSecondOrderRiskResult_>& result, const String_& attribute, Matrix_<Cell_>* value);
    DAL_EXCEL_XVA_API void XVA_Allocation_Get(const Handle_<StorableXvaAllocationResult_>& result, const String_& attribute, Matrix_<Cell_>* value);

    DAL_EXCEL_XVA_API void GSRSLVEnhanced_PriceOptions(const Handle_<ModelData_>& gaussianModel,
                                                       const Vector_<Handle_<Storable_>>& options,
                                                       const Matrix_<Cell_>& settings,
                                                       Matrix_<Cell_>* result);

    DAL_EXCEL_XVA_API void XVA_EvaluateCirWwrPortfolio(const Handle_<ModelData_>& model,
                                                       const Vector_<Handle_<Storable_>>& trades,
                                                       const Vector_<Date_>& observationDates,
                                                       const Matrix_<Cell_>& cirSettings,
                                                       const Matrix_<Cell_>& settings,
                                                       Handle_<StorableXvaPortfolioResult_>* result);

    DAL_EXCEL_XVA_API void XVA_EvaluateCorrelatedBilateral(const Handle_<ModelData_>& model,
                                                           const Vector_<Handle_<Storable_>>& trades,
                                                           const Vector_<Date_>& observationDates,
                                                           double commonShockFraction,
                                                           const String_& convention,
                                                           const Matrix_<Cell_>& settings,
                                                           Matrix_<Cell_>* result);

    DAL_EXCEL_XVA_API void XVA_EvaluateReplacementCloseout(const Handle_<ModelData_>& model,
                                                           const Vector_<Handle_<Storable_>>& trades,
                                                           const Vector_<Date_>& observationDates,
                                                           const String_& mode,
                                                           const Matrix_<Cell_>& settings,
                                                           Matrix_<Cell_>* result);

    DAL_EXCEL_XVA_API void XVA_DynamicSimmMva(const Handle_<ModelData_>& model,
                                              const Vector_<Handle_<Storable_>>& trades,
                                              const Vector_<Date_>& observationDates,
                                              const Matrix_<Cell_>& simmSettings,
                                              const Matrix_<Cell_>& settings,
                                              Matrix_<Cell_>* result);

    DAL_EXCEL_XVA_API void XVA_SaCcrAndRegulatoryCapital(const Handle_<ModelData_>& model,
                                                         const Vector_<Handle_<Storable_>>& trades,
                                                         const Vector_<Date_>& observationDates,
                                                         const Matrix_<Cell_>& capitalSettings,
                                                         const Matrix_<Cell_>& settings,
                                                         Matrix_<Cell_>* result);

    DAL_EXCEL_XVA_API void XVA_AdvancedCollateral(const Handle_<ModelData_>& model,
                                                  const Vector_<Handle_<Storable_>>& trades,
                                                  const Vector_<Date_>& observationDates,
                                                  const Matrix_<Cell_>& collateralSettings,
                                                  const Matrix_<Cell_>& settings,
                                                  Matrix_<Cell_>* result);
} // namespace Dal

#undef DAL_EXCEL_XVA_API
