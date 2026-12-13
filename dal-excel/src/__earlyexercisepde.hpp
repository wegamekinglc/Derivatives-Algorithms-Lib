#pragma once

#include <dal-public/src/earlyexercisepde.hpp>
#include <dal-public/src/marketivearlyexercisepde.hpp>

#include "__marketivsurface.hpp"
#include "__risk.hpp"

#if defined(_WIN32) && defined(DAL_EXCEL_TEST_API_EXPORTS)
#define DAL_EARLY_PDE_API __declspec(dllexport)
#elif defined(_WIN32) && defined(DAL_EXCEL_TEST_API_IMPORTS)
#define DAL_EARLY_PDE_API __declspec(dllimport)
#else
#define DAL_EARLY_PDE_API
#endif

namespace Dal::PDE {
    inline const char* RiskValueType(const EarlyExercisePdeSettings_&) { return "EarlyExercisePdeSettings"; }
    inline const char* RiskValueType(const EarlyExercisePdeRequest_&) { return "EarlyExercisePdeRequest"; }
    inline const char* RiskValueType(const EarlyExercisePdeResult_&) { return "EarlyExercisePdeResult"; }
    inline const char* RiskValueType(const MarketIvEarlyExercisePdeRequest_&) { return "MarketIvEarlyExercisePdeRequest"; }
    inline const char* RiskValueType(const MarketIvEarlyExercisePdeResult_&) { return "MarketIvEarlyExercisePdeResult"; }
    inline const char* RiskValueType(const MarketIvEarlyExercisePdeQuoteRiskRequest_&) { return "MarketIvEarlyExercisePdeQuoteRiskRequest"; }
    inline const char* RiskValueType(const MarketIvEarlyExercisePdeQuoteRiskResult_&) { return "MarketIvEarlyExercisePdeQuoteRiskResult"; }
    inline const char* RiskValueType(const MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_&) {
        return "MarketIvEarlyExercisePdePortfolioQuoteRiskRequest";
    }
    inline const char* RiskValueType(const MarketIvEarlyExercisePdePortfolioQuoteRiskResult_&) {
        return "MarketIvEarlyExercisePdePortfolioQuoteRiskResult";
    }
} // namespace Dal::PDE

namespace Dal {
    using StorableEarlyExercisePdeSettings_ = Excel::StorableRiskValue_<EarlyExercisePdeSettings_>;
    using StorableEarlyExercisePdeRequest_ = Excel::StorableRiskValue_<EarlyExercisePdeRequest_>;
    using StorableEarlyExercisePdeResult_ = Excel::StorableRiskValue_<EarlyExercisePdeResult_>;
    DAL_EARLY_PDE_API void EarlyExercisePdeSettings_New(const String_&, const Matrix_<Cell_>&, Handle_<StorableEarlyExercisePdeSettings_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeSettings_Get_Configuration(const Handle_<StorableEarlyExercisePdeSettings_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeRequest_New(const String_&,
                                                       const Matrix_<Cell_>&,
                                                       const Matrix_<Cell_>&,
                                                       const Matrix_<Cell_>&,
                                                       const Matrix_<Cell_>&,
                                                       const Handle_<StorableEarlyExercisePdeSettings_>&,
                                                       Handle_<StorableEarlyExercisePdeRequest_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeRequest_Get_Settings(const Handle_<StorableEarlyExercisePdeRequest_>&,
                                                                Handle_<StorableEarlyExercisePdeSettings_>*);
    DAL_EARLY_PDE_API void
    EarlyExercisePdeResult_New(const String_&, const Handle_<StorableEarlyExercisePdeRequest_>&, Handle_<StorableEarlyExercisePdeResult_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_Request(const Handle_<StorableEarlyExercisePdeResult_>&,
                                                              Handle_<StorableEarlyExercisePdeRequest_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_Price(const Handle_<StorableEarlyExercisePdeResult_>&, double*);
    DAL_EARLY_PDE_API void EarlyExercisePdeRequest_Get_Contract(const Handle_<StorableEarlyExercisePdeRequest_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeRequest_Get_Market(const Handle_<StorableEarlyExercisePdeRequest_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeRequest_Get_Carry(const Handle_<StorableEarlyExercisePdeRequest_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeRequest_Get_ExerciseDates(const Handle_<StorableEarlyExercisePdeRequest_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_Summary(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_Grid(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_TimeGrid(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_Steps(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_ExerciseLevels(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_ExerciseRegions(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_Execution(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void EarlyExercisePdeResult_Get_Failure(const Handle_<StorableEarlyExercisePdeResult_>&, Matrix_<Cell_>*);

    using StorableMarketIvEarlyExercisePdeRequest_ = Excel::StorableRiskValue_<MarketIvEarlyExercisePdeRequest_>;
    using StorableMarketIvEarlyExercisePdeResult_ = Excel::StorableRiskValue_<MarketIvEarlyExercisePdeResult_>;
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeRequest_New(const String_&,
                                                               const Matrix_<Cell_>&,
                                                               const Handle_<StorableMarketIvDupireResult_>&,
                                                               const Matrix_<Cell_>&,
                                                               const Handle_<StorableEarlyExercisePdeSettings_>&,
                                                               const Cell_&,
                                                               Handle_<StorableMarketIvEarlyExercisePdeRequest_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_New(const String_&,
                                                              const Handle_<StorableMarketIvEarlyExercisePdeRequest_>&,
                                                              Handle_<StorableMarketIvEarlyExercisePdeResult_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_Price(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&, double*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_Summary(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_Grid(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_TimeGrid(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_Steps(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_ExerciseLevels(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&,
                                                                             Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_ExerciseRegions(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&,
                                                                              Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_Execution(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&, Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeResult_Get_Failure(const Handle_<StorableMarketIvEarlyExercisePdeResult_>&, Matrix_<Cell_>*);

    using StorableMarketIvEarlyExercisePdeQuoteRiskRequest_ = Excel::StorableRiskValue_<MarketIvEarlyExercisePdeQuoteRiskRequest_>;
    using StorableMarketIvEarlyExercisePdeQuoteRiskResult_ = Excel::StorableRiskValue_<MarketIvEarlyExercisePdeQuoteRiskResult_>;
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeQuoteRiskRequest_New(const String_&,
                                                                        const Matrix_<Cell_>&,
                                                                        const Handle_<StorableMarketIvCalibrationSnapshot_>&,
                                                                        const Handle_<StorableMarketIvDupireRequest_>&,
                                                                        const Matrix_<Cell_>&,
                                                                        const Matrix_<Cell_>&,
                                                                        const Matrix_<Cell_>&,
                                                                        const Handle_<StorableEarlyExercisePdeSettings_>&,
                                                                        Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskRequest_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeQuoteRiskResult_New(const String_&,
                                                                       const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskRequest_>&,
                                                                       Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>&,
                                                                               Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>&,
                                                                                 Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeQuoteRiskResult_Get_TimeGrid(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>&,
                                                                                Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdeQuoteRiskResult_Get_Rows(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>&,
                                                                            Matrix_<Cell_>*);
    using StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ = Excel::StorableRiskValue_<MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_>;
    using StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_ = Excel::StorableRiskValue_<MarketIvEarlyExercisePdePortfolioQuoteRiskResult_>;
    DAL_EARLY_PDE_API void
    MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New(const String_&,
                                                          const Matrix_<Cell_>&,
                                                          const Handle_<StorableMarketIvCalibrationSnapshot_>&,
                                                          const Handle_<StorableMarketIvDupireRequest_>&,
                                                          const Matrix_<Cell_>&,
                                                          const Matrix_<Cell_>&,
                                                          const Handle_<StorableEarlyExercisePdeSettings_>&,
                                                          Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_>*);
    DAL_EARLY_PDE_API void
    MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New(const String_&,
                                                         const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_>&,
                                                         Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>*);
    DAL_EARLY_PDE_API void
    MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Rows(const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>&,
                                                              Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void
    MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Execution(const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>&,
                                                                   Matrix_<Cell_>*);
    DAL_EARLY_PDE_API void MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid(
        const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>&, const String_&, Matrix_<Cell_>*);
} // namespace Dal

#undef DAL_EARLY_PDE_API
