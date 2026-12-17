#include "__valuationworkflows.hpp"

#include "__platform.hpp"
#include "_xlcall.hpp"

// clang-format off
/*IF--------------------------------------------------------------------------
public EquityVanilla_New
    Create an equity contract with explicit exercise dates
&inputs
optionType is string
    CALL or PUT
strike is number
    Positive strike
exerciseDates is date[]
    Increasing exercise dates
&outputs
contract is handle StorableEquityVanilla
    Equity contract
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public PricingRequest_New
    Bind an equity or physical exercise contract to its pricing inputs
&inputs
contract is handle Storable
    EquityVanilla or script product with EXERCISE INTO
model is handle ModelData
    Black-Scholes or GSR model
evaluationDate is date
    Valuation date
&optional
riskOrder is cell
    Derivative order 0, 1 or 2, default 0
paths is cell
    Monte Carlo pricing paths, default 65536
pde is handle StorableEarlyExercisePdeSettings
    Early exercise PDE settings
&outputs
request is handle StorablePricingRequest
    Pricing request for inspection and valuation
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public InspectPricingMethods
    List engines and reasons a method is unavailable
&inputs
request is handle StorablePricingRequest
    Pricing inputs
&outputs
methods is cell[][]
    Method, engine, maximum risk order and rejection reason
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public ValueByPricingMethod
    Price by a selected method or the first eligible method
&inputs
request is handle StorablePricingRequest
    Pricing inputs
&optional
method is string
    Analytic, PDE or MonteCarlo. Leave blank for automatic selection
&outputs
values is cell[][]
    Method, engine, risk order, metric and value
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public ScenarioOption_New
    Identify a European equity option for portfolio shocks
&inputs
optionId is string
    Unique trade identifier
currency is string
    Reporting currency of the trade
contract is handle StorableEquityVanilla
    Single exercise date contract
model is handle ModelData
    Black-Scholes model
&outputs
option is handle StorableScenarioOption
    Scenario option
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public ScenarioPortfolio_New
    Capture the base market and portfolio for repeated stress tests
&inputs
market is handle StorableRatePricingMarket
    Market with valuation time, discount components and fixings
trades is handle[]
    IRS trades and scenario options
&outputs
portfolio is handle StorableScenarioPortfolio
    Base portfolio
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public SpotShift_New
    Multiply the current spot and then add an amount
&inputs
optionId is string
    Scenario option identifier
multiplier is number
    Factor applied to the current spot
amount is number
    Additive spot shift
&outputs
shift is handle StorableScenarioShift
    Spot scenario step
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public LogDiscountShift_New
    Add a shift to a log discount factor node
&inputs
componentKey is string
    Curve identifier
nodeDate is date
    Date of an existing non-anchor node
amount is number
    Absolute change in the natural log of the discount factor
&outputs
shift is handle StorableScenarioShift
    Log discount scenario step
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EstimatePortfolioChange
    Estimate first-order portfolio changes for ordered market shocks
&inputs
portfolio is handle StorableScenarioPortfolio
    Base portfolio
&optional
shifts is handle[]
    Spot and log discount shifts in application order
&outputs
report is handle StorableScenarioReport
    Use ScenarioReport.Get to inspect the result
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RevaluePortfolio
    Reprice the portfolio after ordered market shocks
&inputs
portfolio is handle StorableScenarioPortfolio
    Base portfolio
&optional
shifts is handle[]
    Spot and log discount shifts in application order
&outputs
report is handle StorableScenarioReport
    Use ScenarioReport.Get to inspect the result
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public ScenarioReport_Get
    Read an ordered scenario report table
&inputs
report is handle StorableScenarioReport
    Portfolio change report
table is string
    Steps, Trades, Totals or Settings
&outputs
values is cell[][]
    Selected table with column names
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public GsrTermProjection_New
    Identify a direct projection or its spread over a named projection
&inputs
family is string
    Index family
tenor is string
    Index tenor
curve is handle StorableDiscountCurve
    Standalone projection or spread curve
&optional
baseFamily is string
    Direct parent family for a spread
baseTenor is string
    Direct parent tenor for a spread
&outputs
projection is handle StorableGsrTermProjection
    Named projection input
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public SnapshotGSRTermCurves
    Sample GSR curves with explicit agreement and projection identities
&inputs
name is string
    Snapshot name
collateralType is string
    OIS or GC
agreement is string
    Collateral agreement identifier
discount is handle StorableDiscountCurve
    Discount curve defining the common currency
projections is handle[]
    Named term projections in output order
nodes is date[]
    Increasing node dates beginning at valuation
&outputs
snapshot is handle GSRCurveData
    Curve data for a GSR model
-IF-------------------------------------------------------------------------*/
// clang-format on

#ifdef _WIN32
namespace Dal {
#include <dal-excel/auto/MG_EquityVanilla_New_public.inc>
#include <dal-excel/auto/MG_EstimatePortfolioChange_public.inc>
#include <dal-excel/auto/MG_GsrTermProjection_New_public.inc>
#include <dal-excel/auto/MG_InspectPricingMethods_public.inc>
#include <dal-excel/auto/MG_LogDiscountShift_New_public.inc>
#include <dal-excel/auto/MG_PricingRequest_New_public.inc>
#include <dal-excel/auto/MG_RevaluePortfolio_public.inc>
#include <dal-excel/auto/MG_ScenarioOption_New_public.inc>
#include <dal-excel/auto/MG_ScenarioPortfolio_New_public.inc>
#include <dal-excel/auto/MG_ScenarioReport_Get_public.inc>
#include <dal-excel/auto/MG_SnapshotGSRTermCurves_public.inc>
#include <dal-excel/auto/MG_SpotShift_New_public.inc>
#include <dal-excel/auto/MG_ValueByPricingMethod_public.inc>
} // namespace Dal
#endif
