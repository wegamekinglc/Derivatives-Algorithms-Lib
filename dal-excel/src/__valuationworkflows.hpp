#pragma once

#include <dal-public/src/gsrtermsnapshot.hpp>
#include <dal-public/src/portfolioscenarios.hpp>

#include "__curve_storable.hpp"
#include "__earlyexercisepde.hpp"

#if defined(_WIN32) && defined(DAL_EXCEL_TEST_API_EXPORTS)
#define DAL_WORKFLOW_API __declspec(dllexport)
#elif defined(_WIN32) && defined(DAL_EXCEL_TEST_API_IMPORTS)
#define DAL_WORKFLOW_API __declspec(dllimport)
#else
#define DAL_WORKFLOW_API
#endif

namespace Dal {
    inline const char* RiskValueType(const EquityVanilla_&) { return "EquityVanilla"; }
    inline const char* RiskValueType(const PricingRequest_&) { return "PricingRequest"; }
    inline const char* RiskValueType(const ScenarioOption_&) { return "ScenarioOption"; }
    inline const char* RiskValueType(const ScenarioPortfolio_&) { return "ScenarioPortfolio"; }
    inline const char* RiskValueType(const ScenarioShift_&) { return "ScenarioShift"; }
    inline const char* RiskValueType(const ScenarioReport_&) { return "ScenarioReport"; }
    inline const char* RiskValueType(const GsrTermProjection_&) { return "GsrTermProjection"; }

    using StorableEquityVanilla_ = Excel::StorableRiskValue_<EquityVanilla_>;
    using StorablePricingRequest_ = Excel::StorableRiskValue_<PricingRequest_>;
    using StorableScenarioOption_ = Excel::StorableRiskValue_<ScenarioOption_>;
    using StorableScenarioPortfolio_ = Excel::StorableRiskValue_<ScenarioPortfolio_>;
    using StorableScenarioShift_ = Excel::StorableRiskValue_<ScenarioShift_>;
    using StorableScenarioReport_ = Excel::StorableRiskValue_<ScenarioReport_>;
    using StorableGsrTermProjection_ = Excel::StorableRiskValue_<GsrTermProjection_>;

    DAL_WORKFLOW_API void EquityVanilla_New(const String_&, double, const Vector_<Date_>&, Handle_<StorableEquityVanilla_>*);
    DAL_WORKFLOW_API void PricingRequest_New(const Handle_<Storable_>&,
                                             const Handle_<ModelData_>&,
                                             const Date_&,
                                             const Cell_&,
                                             const Cell_&,
                                             const Handle_<StorableEarlyExercisePdeSettings_>&,
                                             Handle_<StorablePricingRequest_>*);
    DAL_WORKFLOW_API void InspectPricingMethods(const Handle_<StorablePricingRequest_>&, Matrix_<Cell_>*);
    DAL_WORKFLOW_API void ValueByPricingMethod(const Handle_<StorablePricingRequest_>&, const String_&, Matrix_<Cell_>*);
    DAL_WORKFLOW_API void ScenarioOption_New(const String_&,
                                            const String_&,
                                            const Handle_<StorableEquityVanilla_>&,
                                            const Handle_<ModelData_>&,
                                            Handle_<StorableScenarioOption_>*);
    DAL_WORKFLOW_API void ScenarioPortfolio_New(const Handle_<StorableRatePricingMarket_>&,
                                               const Vector_<Handle_<Storable_>>&,
                                               Handle_<StorableScenarioPortfolio_>*);
    DAL_WORKFLOW_API void SpotShift_New(const String_&, double, double, Handle_<StorableScenarioShift_>*);
    DAL_WORKFLOW_API void LogDiscountShift_New(const String_&, const Date_&, double, Handle_<StorableScenarioShift_>*);
    DAL_WORKFLOW_API void EstimatePortfolioChange(const Handle_<StorableScenarioPortfolio_>&,
                                                 const Vector_<Handle_<Storable_>>&,
                                                 Handle_<StorableScenarioReport_>*);
    DAL_WORKFLOW_API void RevaluePortfolio(const Handle_<StorableScenarioPortfolio_>&,
                                          const Vector_<Handle_<Storable_>>&,
                                          Handle_<StorableScenarioReport_>*);
    DAL_WORKFLOW_API void ScenarioReport_Get(const Handle_<StorableScenarioReport_>&, const String_&, Matrix_<Cell_>*);
    DAL_WORKFLOW_API void GsrTermProjection_New(const String_&,
                                               const String_&,
                                               const Handle_<StorableDiscountCurve_>&,
                                               const String_&,
                                               const String_&,
                                               Handle_<StorableGsrTermProjection_>*);
    DAL_WORKFLOW_API void SnapshotGSRTermCurves(const String_&,
                                               const String_&,
                                               const String_&,
                                               const Handle_<StorableDiscountCurve_>&,
                                               const Vector_<Handle_<Storable_>>&,
                                               const Vector_<Date_>&,
                                               Handle_<GSRCurveData_>*);
} // namespace Dal

#undef DAL_WORKFLOW_API
