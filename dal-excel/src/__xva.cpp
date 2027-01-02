#include "__gsr_helpers.hpp"
#include "__xva_test_api.hpp"

// clang-format off
/*IF--------------------------------------------------------------------------
public XVA_SwapTrade_New
    Create a vanilla interest-rate swap trade for xVA portfolio simulation
&inputs
tradeId is string
    Unique trade identifier
nettingSetId is string
    Netting set identifier
startDate is date
    First accrual start date
numPeriods is integer
    Number of accrual periods
periodDays is integer
    Days per accrual period (e.g. 180 or 365)
notional is number
    Notional amount
fixedRate is number
    Fixed coupon rate (decimal)
payFixed is boolean
    True to pay fixed and receive floating, false to receive fixed
&outputs
trade is handle StorableXvaTrade
    XVA trade handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_EvaluatePortfolio
    Evaluate portfolio EE, ENE, PFE, CVA, and DVA under a GSR model
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates starting on valuation date
&optional
settings is cell[][]
    Key/value rows: paths, seed, rsg, cptyHazard, cptyRecovery, ownHazard, ownRecovery, csaNettingSet, csaThreshold, csaMta, mporDays
&outputs
result is handle StorableXvaPortfolioResult
    Portfolio xVA result handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_BuildSnapshot
    Build a cached netting-set snapshot for fast pre-trade incremental xVA
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
baseTrades is handle[]
    Base portfolio XVA trade handles
observationDates is date[]
    Observation grid dates starting on valuation date
&optional
settings is cell[][]
    Key/value xVA configuration rows
extraSimDates is date[]
    Optional extra simulation dates for future candidate trade fixings
&outputs
snapshot is handle StorableXvaSnapshot
    Cached netting-set snapshot handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_FastIncremental
    Compute fast pre-trade incremental xVA using a cached netting-set snapshot
&inputs
snapshot is handle StorableXvaSnapshot
    Cached netting-set snapshot handle
candidateTrades is handle[]
    Candidate XVA trade handles
&outputs
result is handle StorableXvaIncrementalResult
    Incremental xVA result handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_PortfolioMarketRisk
    Compute Layer-2 SIMD JIT AAD market sensitivities (including CSA, FVA/ColVA, WWR)
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
&optional
settings is cell[][]
    Key/value xVA configuration rows
riskSettings is cell[][]
    Key/value rows: smoothEpsilon, csaSmoothEpsilon, verifyWithFiniteDiff, fdBump, maxFdChecks, maxObsPerSegment
&outputs
result is handle StorableXvaMarketRiskResult
    Market risk result handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_PortfolioSecondOrderRisk
    Compute 2nd-order Forward-over-Reverse cross-Gamma via BuildTangentGraph
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
&optional
settings is cell[][]
    Key/value xVA configuration rows
secondOrderSettings is cell[][]
    Key/value rows: smoothEpsilon, csaSmoothEpsilon, computeDva, verifyWithFiniteDiff, fdBump
&outputs
result is handle StorableXvaSecondOrderRiskResult
    Second-order cross-Gamma result handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_TradeAllocation
    Allocate netting-set CVA/DVA to trades via Euler or Aumann-Shapley
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
&optional
settings is cell[][]
    Key/value xVA configuration rows
method is string
    Allocation method: AumannShapley (default when omitted) or Euler
&outputs
result is handle StorableXvaAllocationResult
    Trade allocation result handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_Result_Get
    Read an attribute from an XVA portfolio result
&inputs
result is handle StorableXvaPortfolioResult
    Portfolio xVA result handle
attribute is string
    totalCva, totalDva, totalValueImpact, portfolioEe, portfolioEne, portfolioPfe, totalCvaStdError
&outputs
value is cell[][]
    Scalar or column vector
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_IncrementalResult_Get
    Read an attribute from an XVA incremental result
&inputs
result is handle StorableXvaIncrementalResult
    Incremental xVA result handle
attribute is string
    incrementalCva, incrementalDva, incrementalValueImpact, incrementalCvaStdError, incrementalEe, incrementalPfe
&outputs
value is cell[][]
    Scalar or column vector
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_MarketRisk_Get
    Read an attribute from an XVA market risk result
&inputs
result is handle StorableXvaMarketRiskResult
    Market risk result handle
attribute is string
    cva, dva, fva, colva, totalXvaValueImpact, labels, cvaSensitivities, dvaSensitivities, totalXvaSensitivities, usedCompiledJit, jitSegments
&outputs
value is cell[][]
    Scalar or column vector
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_SecondOrderRisk_Get
    Read an attribute from an XVA second-order cross-Gamma result
&inputs
result is handle StorableXvaSecondOrderRiskResult
    Second-order risk result handle
attribute is string
    value, allLabels, tangentLabels, firstOrder, crossGamma, usedCompiledJit
&outputs
value is cell[][]
    Scalar, vector, or matrix
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_Allocation_Get
    Read an attribute from an XVA trade allocation result
&inputs
result is handle StorableXvaAllocationResult
    Trade allocation result handle
attribute is string
    totalCva, totalDva, tradeIds, tradeCvaAllocation, tradeDvaAllocation, baselineCollateralCva, residualCva
&outputs
value is cell[][]
    Scalar or column vector
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public GSRSLVEnhanced_PriceOptions
    Price European rate options under the enhanced per-factor GSR-SLV model
&inputs
gaussianModel is handle ModelData
    MultiFactorGSRModelData base model
options is handle[]
    European option handles
&optional
settings is cell[][]
    Key/value rows: paths, seed, kappa, volOfVol, maxStep, perFactor, scheme
&outputs
result is cell[][]
    One row per option: price, standard error
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_EvaluateCirWwrPortfolio
    Evaluate portfolio xVA under stochastic CIR++ wrong-way-risk credit dynamics
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates starting on valuation date
&optional
cirSettings is cell[][]
    Key/value rows: y0, kappa, theta, xi, rhoMkt0, recovery, maxStepYears, calibrateEmpirical
settings is cell[][]
    Key/value xVA configuration rows
&outputs
result is handle StorableXvaPortfolioResult
    Portfolio xVA result handle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_EvaluateCorrelatedBilateral
    Evaluate Marshall-Olkin correlated common-shock bilateral CVA and DVA
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
commonShockFraction is number
    Common-shock coupling fraction in [0, 1]
&optional
convention is string
    Simultaneous default rule: Proportional (default when omitted), CounterpartyFirst, OwnFirst, or NoCloseoutLoss
settings is cell[][]
    Key/value xVA configuration rows
&outputs
result is cell[][]
    Key/value summary table: cva, dva, totalBilateralImpact, simultaneousCvaComponent, simultaneousDvaComponent
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_EvaluateReplacementCloseout
    Evaluate ISDA 2009 replacement-cost closeout CVA and DVA
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
&optional
mode is string
    Closeout mode: ReplacementCloseout (default when omitted) or RiskFreeCloseout
settings is cell[][]
    Key/value xVA configuration rows
&outputs
result is cell[][]
    Key/value summary table: riskFreeCva, riskFreeDva, replacementCva, replacementDva, cvaCloseoutAdjustment, dvaCloseoutAdjustment
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_DynamicSimmMva
    Evaluate pathwise dynamic ISDA SIMM v2.6 initial margin and MVA
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
&optional
simmSettings is cell[][]
    Key/value rows: mode, imFundingSpread, imThreshold, riskWeightScale, bilateralIm
settings is cell[][]
    Key/value xVA configuration rows
&outputs
result is cell[][]
    Key/value summary table: mva, t0Im, peakExpectedIm, peakQuantileIm, mvaRiskScaleSens, usedCompiledJit
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_SaCcrAndRegulatoryCapital
    Evaluate Basel III SA-CCR, IMM, BA-CVA, KVA, and coupled recursive FVA/KVA/MVA
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
&optional
capitalSettings is cell[][]
    Key/value rows: capitalMode, pd, lgd, baCvaRiskWeight, hurdleRate, borrowingSpread, lendingSpread, capitalFundingOffset
settings is cell[][]
    Key/value xVA configuration rows
&outputs
result is cell[][]
    Key/value summary table: saCcrEad, immCcrCapital, baCvaReduced, uncoupledFva, coupledFva, kva, fundingCapitalRelief, converged
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XVA_AdvancedCollateral
    Evaluate multi-currency CTD, haircuts, segregated IM, and dispute-lag collateralized xVA
&inputs
model is handle ModelData
    Single- or multi-factor GSR model
trades is handle[]
    XVA trade handles
observationDates is date[]
    Observation grid dates
&optional
collateralSettings is cell[][]
    Key/value rows: nettingSetId, threshold, mta, mporDays, assetHaircut, fxHaircut, carrySpread, receivedIm, postedIm, disputeLagDays
settings is cell[][]
    Key/value xVA configuration rows
&outputs
result is cell[][]
    Key/value summary table: cva, dva, fva, colva, mva, cvaImBenefit, cvaHaircutCost, cvaDisputeCost, disputeEventCount
-IF-------------------------------------------------------------------------*/
// clang-format on

namespace Dal {
    namespace {
        using namespace GSRWorksheet;

        Dictionary_ ParseXvaDict(const Matrix_<Cell_>& cells) {
            REQUIRE(cells.Empty() || cells.Cols() == 2, "InvalidXvaWorksheet: settings must have two columns");
            Dictionary_ d;
            for (int r = 0; r < cells.Rows(); ++r)
                d.Insert(Cell::ToString(cells(r, 0)), cells(r, 1));
            return d;
        }

        struct XvaCellParams_ {
            double cptyHaz_ = 0.03, cptyRec_ = 0.4, ownHaz_ = 0.02, ownRec_ = 0.4;
            bool hasCpty_ = true, hasOwn_ = false;
            int mporDays_ = 0;
            String_ csaNs_;
            double csaThresh_ = 0.0, csaMta_ = 0.0, csaIa_ = 0.0;
        };

        bool ApplyXvaSimSetting(const String_& k, const Cell_& v, XvaEvaluationConfig_* cfg) {
            if (k == "paths")
                cfg->simulation_.nPaths_ = static_cast<size_t>(Integer(Cell::ToDouble(v)));
            else if (k == "chunkSize")
                cfg->simulation_.chunkSize_ = static_cast<size_t>(Integer(Cell::ToDouble(v)));
            else if (k == "seed")
                cfg->simulation_.seed_ = Integer(Cell::ToDouble(v));
            else if (k == "rsg")
                cfg->simulation_.rsg_ = Cell::ToString(v);
            else
                return false;
            return true;
        }

        bool ApplyXvaCreditSetting(const String_& k, const Cell_& v, XvaCellParams_* p) {
            if (k == "cptyHazard") {
                p->cptyHaz_ = Cell::ToDouble(v);
                p->hasCpty_ = p->cptyHaz_ >= 0.0;
            } else if (k == "cptyRecovery")
                p->cptyRec_ = Cell::ToDouble(v);
            else if (k == "ownHazard") {
                p->ownHaz_ = Cell::ToDouble(v);
                p->hasOwn_ = true;
            } else if (k == "ownRecovery")
                p->ownRec_ = Cell::ToDouble(v);
            else
                return false;
            return true;
        }

        bool ApplyXvaCsaSetting(const String_& k, const Cell_& v, XvaCellParams_* p) {
            if (k == "mporDays")
                p->mporDays_ = Integer(Cell::ToDouble(v));
            else if (k == "csaNettingSet")
                p->csaNs_ = Cell::ToString(v);
            else if (k == "csaThreshold")
                p->csaThresh_ = Cell::ToDouble(v);
            else if (k == "csaMta")
                p->csaMta_ = Cell::ToDouble(v);
            else if (k == "csaIndependentAmount")
                p->csaIa_ = Cell::ToDouble(v);
            else
                return false;
            return true;
        }

        bool ApplyXvaConvSetting(const String_& k, const Cell_& v, XvaEvaluationConfig_* cfg) {
            if (k == "paymentBoundary")
                cfg->paymentBoundary_ = PaymentBoundary_(Cell::ToString(v));
            else if (k == "signConvention")
                cfg->signConvention_ = XvaSignConvention_(Cell::ToString(v));
            else if (k == "defaultWeightMode")
                cfg->defaultWeightMode_ = DefaultWeightMode_(Cell::ToString(v));
            else
                return false;
            return true;
        }

        bool ApplyXvaSetting(const String_& k, const Cell_& v, XvaEvaluationConfig_* cfg, XvaCellParams_* p) {
            return ApplyXvaSimSetting(k, v, cfg) || ApplyXvaCreditSetting(k, v, p) || ApplyXvaCsaSetting(k, v, p) ||
                   ApplyXvaConvSetting(k, v, cfg);
        }

        XvaEvaluationConfig_ BuildXvaConfigFromCells(const Vector_<Date_>& obsDates, const Matrix_<Cell_>& settings) {
            REQUIRE(!obsDates.empty(), "InvalidXvaWorksheet: observationDates must be non-empty");
            const Date_ valDate = obsDates.front();
            XvaEvaluationConfig_ cfg;
            cfg.simulation_ = {2048, 512, 0, "mrg32", 42};
            XvaCellParams_ p;
            for (const auto& [k, v] : ParseXvaDict(settings))
                REQUIRE(ApplyXvaSetting(k, v, &cfg, &p), "InvalidXvaWorksheet: unknown setting '" + k + "'");
            cfg.clockGrid_ = p.mporDays_ > 0 ? ExposureClockGrid_::WithMpor(valDate, obsDates, p.mporDays_)
                                             : ExposureClockGrid_::Uniform(valDate, obsDates);
            if (p.hasCpty_)
                cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(valDate, p.cptyHaz_), p.cptyRec_};
            if (p.hasOwn_)
                cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(valDate, p.ownHaz_), p.ownRec_};
            if (!p.csaNs_.empty())
                cfg.csaAgreements_.push_back(CsaTerms_::Symmetric(p.csaNs_, p.csaThresh_, p.csaMta_, p.mporDays_, p.csaIa_));
            return cfg;
        }

        Matrix_<Cell_> ScalarCell(double v) {
            Matrix_<Cell_> m(1, 1);
            m(0, 0) = Cell_(v);
            return m;
        }

        Matrix_<Cell_> BoolCell(bool v) {
            Matrix_<Cell_> m(1, 1);
            m(0, 0) = Cell_(v);
            return m;
        }
    } // namespace

    void XVA_SwapTrade_New(const String_& tradeId,
                           const String_& nettingSetId,
                           const Date_& startDate,
                           int numPeriods,
                           int periodDays,
                           double notional,
                           double fixedRate,
                           bool payFixed,
                           Handle_<StorableXvaTrade_>* trade) {
        REQUIRE(numPeriods > 0 && periodDays > 0, "InvalidXvaSwap: numPeriods and periodDays must be positive");
        XvaTrade_ tr;
        tr.tradeId_ = tradeId;
        tr.nettingSetId_ = nettingSetId;
        const double sgn = payFixed ? 1.0 : -1.0;
        const double acc = static_cast<double>(periodDays) / 365.0;
        for (int p = 0; p < numPeriods; ++p) {
            const Date_ s = startDate.AddDays(p * periodDays);
            const Date_ e = startDate.AddDays((p + 1) * periodDays);
            tr.fixedCoupons_.push_back({e, -sgn * notional * fixedRate * acc});
            tr.floatCoupons_.push_back({s, s, e, e, sgn * notional, acc, acc, 0.0, String_(), std::nullopt});
        }
        *trade = Handle_<StorableXvaTrade_>(new StorableXvaTrade_("XvaTrade", tr));
    }

    void XVA_EvaluatePortfolio(const Handle_<ModelData_>& model,
                               const Vector_<Handle_<Storable_>>& trades,
                               const Vector_<Date_>& observationDates,
                               const Matrix_<Cell_>& settings,
                               Handle_<StorableXvaPortfolioResult_>* result) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        *result = Handle_<StorableXvaPortfolioResult_>(
            new StorableXvaPortfolioResult_("XvaPortfolioResult", EvaluateGsrPortfolioXva(model, Values<XvaTrade_>(trades), cfg)));
    }

    void XVA_BuildSnapshot(const Handle_<ModelData_>& model,
                           const Vector_<Handle_<Storable_>>& baseTrades,
                           const Vector_<Date_>& observationDates,
                           const Matrix_<Cell_>& settings,
                           const Vector_<Date_>& extraSimDates,
                           Handle_<StorableXvaSnapshot_>* snapshot) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        *snapshot = Handle_<StorableXvaSnapshot_>(
            new StorableXvaSnapshot_("XvaSnapshot", BuildGsrNettingSetSnapshot(model, Values<XvaTrade_>(baseTrades), cfg, extraSimDates)));
    }

    void XVA_FastIncremental(const Handle_<StorableXvaSnapshot_>& snapshot,
                             const Vector_<Handle_<Storable_>>& candidateTrades,
                             Handle_<StorableXvaIncrementalResult_>* result) {
        REQUIRE(bool(snapshot), "InvalidXvaWorksheet: null snapshot handle");
        *result = Handle_<StorableXvaIncrementalResult_>(
            new StorableXvaIncrementalResult_("XvaIncrementalResult",
                                              EvaluateFastIncrementalFromSnapshot(snapshot->value_, Values<XvaTrade_>(candidateTrades))));
    }

    void XVA_PortfolioMarketRisk(const Handle_<ModelData_>& model,
                                 const Vector_<Handle_<Storable_>>& trades,
                                 const Vector_<Date_>& observationDates,
                                 const Matrix_<Cell_>& settings,
                                 const Matrix_<Cell_>& riskSettings,
                                 Handle_<StorableXvaMarketRiskResult_>* result) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        XvaMarketRiskSettings_ rs;
        for (const auto& [k, v] : ParseXvaDict(riskSettings)) {
            if (k == "smoothEpsilon")
                rs.smoothEpsilon_ = Cell::ToDouble(v);
            else if (k == "csaSmoothEpsilon")
                rs.csaSmoothEpsilon_ = Cell::ToDouble(v);
            else if (k == "verifyWithFiniteDiff")
                rs.verifyWithFiniteDiff_ = Cell::ToBool(v);
            else if (k == "fdBump")
                rs.fdBump_ = Cell::ToDouble(v);
            else if (k == "maxFdChecks")
                rs.maxFdChecks_ = static_cast<size_t>(Integer(Cell::ToDouble(v)));
            else if (k == "maxObsPerSegment")
                rs.maxObsPerSegment_ = static_cast<size_t>(Integer(Cell::ToDouble(v)));
            else
                THROW("InvalidXvaWorksheet: unknown risk setting '" + k + "'");
        }
        *result = Handle_<StorableXvaMarketRiskResult_>(
            new StorableXvaMarketRiskResult_("XvaMarketRiskResult", EvaluateGsrPortfolioXvaMarketRisk(model, Values<XvaTrade_>(trades), cfg, rs)));
    }

    void XVA_PortfolioSecondOrderRisk(const Handle_<ModelData_>& model,
                                      const Vector_<Handle_<Storable_>>& trades,
                                      const Vector_<Date_>& observationDates,
                                      const Matrix_<Cell_>& settings,
                                      const Matrix_<Cell_>& secondOrderSettings,
                                      Handle_<StorableXvaSecondOrderRiskResult_>* result) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        XvaSecondOrderRiskSettings_ so;
        for (const auto& [k, v] : ParseXvaDict(secondOrderSettings)) {
            if (k == "smoothEpsilon")
                so.smoothEpsilon_ = Cell::ToDouble(v);
            else if (k == "csaSmoothEpsilon")
                so.csaSmoothEpsilon_ = Cell::ToDouble(v);
            else if (k == "computeDva")
                so.computeDva_ = Cell::ToBool(v);
            else if (k == "verifyWithFiniteDiff")
                so.verifyWithFiniteDiff_ = Cell::ToBool(v);
            else if (k == "fdBump")
                so.fdBump_ = Cell::ToDouble(v);
            else
                THROW("InvalidXvaWorksheet: unknown second-order setting '" + k + "'");
        }
        *result = Handle_<StorableXvaSecondOrderRiskResult_>(new StorableXvaSecondOrderRiskResult_(
            "XvaSecondOrderRiskResult", EvaluateGsrPortfolioXvaSecondOrderRisk(model, Values<XvaTrade_>(trades), cfg, so)));
    }

    void XVA_TradeAllocation(const Handle_<ModelData_>& model,
                             const Vector_<Handle_<Storable_>>& trades,
                             const Vector_<Date_>& observationDates,
                             const Matrix_<Cell_>& settings,
                             const String_& method,
                             Handle_<StorableXvaAllocationResult_>* result) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        XvaTradeAllocationSettings_ as;
        if (String::Equivalent(method, "Euler"))
            as.method_ = XvaAllocationMethod_::Euler;
        else if (method.empty() || String::Equivalent(method, "AumannShapley"))
            as.method_ = XvaAllocationMethod_::AumannShapley;
        else
            THROW("InvalidXvaWorksheet: unknown allocation method '" + method + "'");
        *result = Handle_<StorableXvaAllocationResult_>(
            new StorableXvaAllocationResult_("XvaAllocationResult", ComputeXvaTradeAllocation(model, Values<XvaTrade_>(trades), cfg, as)));
    }

    void XVA_Result_Get(const Handle_<StorableXvaPortfolioResult_>& result, const String_& attribute, Matrix_<Cell_>* value) {
        REQUIRE(bool(result), "InvalidXvaWorksheet: null portfolio result handle");
        const auto& r = result->value_;
        if (attribute == "totalCva")
            *value = ScalarCell(r.totalCva_);
        else if (attribute == "totalDva")
            *value = ScalarCell(r.totalDva_);
        else if (attribute == "totalValueImpact")
            *value = ScalarCell(r.TotalValueImpact());
        else if (attribute == "totalCvaStdError")
            *value = ScalarCell(r.totalCvaStdError_);
        else if (attribute == "portfolioEe")
            *value = Column(r.portfolioEe_);
        else if (attribute == "portfolioEne")
            *value = Column(r.portfolioEne_);
        else if (attribute == "portfolioPfe")
            *value = Column(r.portfolioPfe_);
        else
            THROW("InvalidXvaWorksheet: unknown portfolio result attribute '" + attribute + "'");
    }

    void XVA_IncrementalResult_Get(const Handle_<StorableXvaIncrementalResult_>& result, const String_& attribute, Matrix_<Cell_>* value) {
        REQUIRE(bool(result), "InvalidXvaWorksheet: null incremental result handle");
        const auto& r = result->value_;
        if (attribute == "incrementalCva")
            *value = ScalarCell(r.incrementalCva_);
        else if (attribute == "incrementalDva")
            *value = ScalarCell(r.incrementalDva_);
        else if (attribute == "incrementalValueImpact")
            *value = ScalarCell(r.IncrementalValueImpact());
        else if (attribute == "incrementalCvaStdError")
            *value = ScalarCell(r.incrementalCvaStdError_);
        else if (attribute == "incrementalEe")
            *value = Column(r.incrementalEe_);
        else if (attribute == "incrementalPfe")
            *value = Column(r.incrementalPfe_);
        else
            THROW("InvalidXvaWorksheet: unknown incremental attribute '" + attribute + "'");
    }

    void XVA_MarketRisk_Get(const Handle_<StorableXvaMarketRiskResult_>& result, const String_& attribute, Matrix_<Cell_>* value) {
        REQUIRE(bool(result), "InvalidXvaWorksheet: null market risk handle");
        const auto& r = result->value_;
        const std::map<String_, double> scalars{{"cva", r.cva_},
                                                {"dva", r.dva_},
                                                {"fva", r.fva_},
                                                {"colva", r.colva_},
                                                {"totalXvaValueImpact", r.totalXvaValueImpact_},
                                                {"jitSegments", static_cast<double>(r.aadDiagnostics_.jitSegments_)}};
        if (const auto it = scalars.find(attribute); it != scalars.end()) {
            *value = ScalarCell(it->second);
            return;
        }
        const std::map<String_, const Vector_<>*> vecs{{"cvaSensitivities", &r.cvaSensitivities_},
                                                       {"dvaSensitivities", &r.dvaSensitivities_},
                                                       {"totalXvaSensitivities", &r.totalXvaSensitivities_}};
        if (const auto it = vecs.find(attribute); it != vecs.end()) {
            *value = Column(*it->second);
            return;
        }
        if (attribute == "labels")
            *value = Column(r.parameterLabels_);
        else if (attribute == "usedCompiledJit")
            *value = BoolCell(r.aadDiagnostics_.usedCompiledJit_);
        else
            THROW("InvalidXvaWorksheet: unknown market risk attribute '" + attribute + "'");
    }

    void XVA_SecondOrderRisk_Get(const Handle_<StorableXvaSecondOrderRiskResult_>& result, const String_& attribute, Matrix_<Cell_>* value) {
        REQUIRE(bool(result), "InvalidXvaWorksheet: null second-order risk handle");
        const auto& r = result->value_;
        if (attribute == "value")
            *value = ScalarCell(r.value_);
        else if (attribute == "allLabels")
            *value = Column(r.allParameterLabels_);
        else if (attribute == "tangentLabels")
            *value = Column(r.tangentParameterLabels_);
        else if (attribute == "firstOrder")
            *value = Column(r.firstOrderSensitivities_);
        else if (attribute == "crossGamma")
            *value = Cells(r.crossGamma_);
        else if (attribute == "usedCompiledJit")
            *value = BoolCell(r.aadDiagnostics_.usedCompiledJit_);
        else
            THROW("InvalidXvaWorksheet: unknown second-order attribute '" + attribute + "'");
    }

    namespace {
        template <class MemberFn_> Vector_<> FlattenAllocDouble(const PortfolioTradeAllocationResult_& r, MemberFn_ fn) {
            Vector_<> out;
            for (const auto& ns : r.nettingSets_)
                for (const double v : fn(ns))
                    out.push_back(v);
            return out;
        }

        template <class MemberFn_> double SumAllocScalar(const PortfolioTradeAllocationResult_& r, MemberFn_ fn) {
            double s = 0.0;
            for (const auto& ns : r.nettingSets_)
                s += fn(ns);
            return s;
        }
        Vector_<String_> CollectAllocTradeIds(const PortfolioTradeAllocationResult_& r) {
            Vector_<String_> ids;
            for (const auto& ns : r.nettingSets_)
                for (const auto& id : ns.tradeIds_)
                    ids.push_back(id);
            return ids;
        }

        bool TryGetAllocScalarAttr(const PortfolioTradeAllocationResult_& r, const String_& attribute, Matrix_<Cell_>* value) {
            if (attribute == "totalCva")
                *value = ScalarCell(r.totalCva_);
            else if (attribute == "totalDva")
                *value = ScalarCell(r.totalDva_);
            else if (attribute == "baselineCollateralCva")
                *value = ScalarCell(SumAllocScalar(r, [](const auto& ns) { return ns.baselineCollateralCva_; }));
            else if (attribute == "residualCva")
                *value = ScalarCell(SumAllocScalar(r, [](const auto& ns) { return ns.residualCva_; }));
            else
                return false;
            return true;
        }
    } // namespace

    void XVA_Allocation_Get(const Handle_<StorableXvaAllocationResult_>& result, const String_& attribute, Matrix_<Cell_>* value) {
        REQUIRE(bool(result), "InvalidXvaWorksheet: null allocation handle");
        const auto& r = result->value_;
        if (TryGetAllocScalarAttr(r, attribute, value))
            return;
        if (attribute == "tradeIds")
            *value = Column(CollectAllocTradeIds(r));
        else if (attribute == "tradeCvaAllocation")
            *value = Column(FlattenAllocDouble(r, [](const auto& ns) -> const Vector_<>& { return ns.tradeCvaAllocation_; }));
        else if (attribute == "tradeDvaAllocation")
            *value = Column(FlattenAllocDouble(r, [](const auto& ns) -> const Vector_<>& { return ns.tradeDvaAllocation_; }));
        else
            THROW("InvalidXvaWorksheet: unknown allocation attribute '" + attribute + "'");
    }

    namespace {
        void ApplySlvEnhancedSetting(const String_& k, const Cell_& v, size_t* paths, int* seed, bool* perFactor, GSRSLVEnhancedModelData_* model) {
            if (k == "paths")
                *paths = static_cast<size_t>(Integer(Cell::ToDouble(v)));
            else if (k == "seed")
                *seed = Integer(Cell::ToDouble(v));
            else if (k == "kappa")
                model->kappa_ = Cell::ToDouble(v);
            else if (k == "volOfVol")
                model->volOfVol_ = Cell::ToDouble(v);
            else if (k == "maxStep")
                model->maxStep_ = Cell::ToDouble(v);
            else if (k == "perFactor")
                *perFactor = Cell::ToBool(v);
            else if (k == "scheme")
                model->varianceScheme_ = GSRSLVVarianceScheme_(Cell::ToString(v));
            else
                THROW("InvalidGSRSLVEnhancedWorksheet: unknown setting '" + k + "'");
        }
    } // namespace

    void GSRSLVEnhanced_PriceOptions(const Handle_<ModelData_>& gaussianModel,
                                     const Vector_<Handle_<Storable_>>& options,
                                     const Matrix_<Cell_>& settings,
                                     Matrix_<Cell_>* result) {
        const auto mf = handle_cast<MultiFactorGSRModelData_>(gaussianModel);
        REQUIRE(bool(mf), "InvalidGSRSLVEnhancedWorksheet: requires MultiFactorGSRModelData");
        size_t paths = 4096;
        int seed = 1729;
        GSRSLVEnhancedModelData_ model;
        model.name_ = "excel_slv_enhanced";
        model.gaussian_ = mf;
        const size_t nF = mf->vol_->factorNames_.size();
        model.varianceCorrelations_ = Vector_<>(nF, 0.0);
        bool perFactor = true;
        for (const auto& [k, v] : ParseXvaDict(settings))
            ApplySlvEnhancedSetting(k, v, &paths, &seed, &perFactor, &model);
        model.leverage_ = perFactor ? GSRFactorLeverageData_::UniformPerFactor(nF, {-0.05, 0.05}, {0.0}, 1.0)
                                    : GSRFactorLeverageData_{false, true, {-0.05, 0.05}, {0.0}, {Matrix_<>(2, 1, 1.0)}};
        Vector_<EuropeanRateOption_> opts;
        for (const auto& h : options) {
            const auto opt = handle_cast<StorableEuropeanRateOption_>(h);
            REQUIRE(bool(opt), "InvalidGSRSLVEnhancedWorksheet: expected StorableEuropeanRateOption");
            opts.push_back(opt->option_);
        }
        const auto priced = PriceGSRSLVEnhanced(model, opts, paths, seed);
        *result = Matrix_<Cell_>(static_cast<int>(priced.prices_.size()), 2);
        for (size_t i = 0; i < priced.prices_.size(); ++i) {
            (*result)(static_cast<int>(i), 0) = Cell_(priced.prices_[i]);
            (*result)(static_cast<int>(i), 1) = Cell_(priced.standardErrors_[i]);
        }
    }

    namespace {
        bool ApplyCirCoreParam(const String_& k, const Cell_& v, CirPlusPlusCreditSpec_* sp) {
            if (k == "y0")
                sp->y0_ = Cell::ToDouble(v);
            else if (k == "kappa")
                sp->kappa_ = Cell::ToDouble(v);
            else if (k == "theta")
                sp->theta_ = Cell::ToDouble(v);
            else if (k == "xi")
                sp->xi_ = Cell::ToDouble(v);
            else
                return false;
            return true;
        }

        void ApplyCirWwrSetting(const String_& k, const Cell_& v, CirPlusPlusCreditSpec_* sp) {
            if (ApplyCirCoreParam(k, v, sp))
                return;
            if (k == "rhoMkt0")
                sp->marketCorrelations_ = {Cell::ToDouble(v)};
            else if (k == "recovery")
                sp->recoveryRate_ = Cell::ToDouble(v);
            else if (k == "maxStepYears")
                sp->maxStepYears_ = Cell::ToDouble(v);
            else if (k == "calibrateEmpirical")
                sp->calibrateEmpiricalSurvival_ = Cell::ToBool(v);
            else
                THROW("InvalidXvaCirWwrWorksheet: unknown setting '" + k + "'");
        }

        SimultaneousDefaultConvention_ ParseSimultaneousConv(const String_& convention) {
            if (convention.empty() || String::Equivalent(convention, "Proportional"))
                return SimultaneousDefaultConvention_::Proportional;
            if (String::Equivalent(convention, "CounterpartyFirst"))
                return SimultaneousDefaultConvention_::CounterpartyFirst;
            if (String::Equivalent(convention, "OwnFirst"))
                return SimultaneousDefaultConvention_::OwnFirst;
            if (String::Equivalent(convention, "NoCloseoutLoss"))
                return SimultaneousDefaultConvention_::NoCloseoutLoss;
            THROW("InvalidXvaWorksheet: unknown simultaneous default convention '" + convention + "'");
        }

        Matrix_<Cell_> MakeKeyValueTable(const Vector_<std::pair<String_, double>>& rows) {
            Matrix_<Cell_> out(static_cast<int>(rows.size()), 2);
            for (size_t i = 0; i < rows.size(); ++i) {
                out(static_cast<int>(i), 0) = Cell_(rows[i].first);
                out(static_cast<int>(i), 1) = Cell_(rows[i].second);
            }
            return out;
        }
    } // namespace

    void XVA_EvaluateCirWwrPortfolio(const Handle_<ModelData_>& model,
                                     const Vector_<Handle_<Storable_>>& trades,
                                     const Vector_<Date_>& observationDates,
                                     const Matrix_<Cell_>& cirSettings,
                                     const Matrix_<Cell_>& settings,
                                     Handle_<StorableXvaPortfolioResult_>* result) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        REQUIRE(cfg.counterpartyCredit_.has_value(), "InvalidXvaCirWwrWorksheet: counterparty credit must be enabled");
        CirPlusPlusCreditSpec_ spec;
        spec.targetSurvival_ = cfg.counterpartyCredit_->survivalCurve_;
        spec.recoveryRate_ = cfg.counterpartyCredit_->recoveryRate_;
        for (const auto& [k, v] : ParseXvaDict(cirSettings))
            ApplyCirWwrSetting(k, v, &spec);
        *result = Handle_<StorableXvaPortfolioResult_>(
            new StorableXvaPortfolioResult_("XvaPortfolioResult", EvaluateGsrPortfolioCirWwrXva(model, Values<XvaTrade_>(trades), cfg, spec, std::nullopt)));
    }

    void XVA_EvaluateCorrelatedBilateral(const Handle_<ModelData_>& model,
                                         const Vector_<Handle_<Storable_>>& trades,
                                         const Vector_<Date_>& observationDates,
                                         double commonShockFraction,
                                         const String_& convention,
                                         const Matrix_<Cell_>& settings,
                                         Matrix_<Cell_>* result) {
        auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        cfg.defaultWeightMode_ = DefaultWeightMode_::Value_::BilateralFirstToDefault;
        const auto base = EvaluateGsrPortfolioXva(model, Values<XvaTrade_>(trades), cfg);
        const CorrelatedBilateralDefaultSpec_ spec{0.0, commonShockFraction, ParseSimultaneousConv(convention)};
        const auto corr = EvaluateCorrelatedBilateralXva(base, cfg, spec);
        *result = MakeKeyValueTable({{"cva", corr.cva_},
                                     {"dva", corr.dva_},
                                     {"totalBilateralImpact", corr.totalBilateralImpact_},
                                     {"simultaneousCvaComponent", corr.simultaneousCvaComponent_},
                                     {"simultaneousDvaComponent", corr.simultaneousDvaComponent_}});
    }

    void XVA_EvaluateReplacementCloseout(const Handle_<ModelData_>& model,
                                         const Vector_<Handle_<Storable_>>& trades,
                                         const Vector_<Date_>& observationDates,
                                         const String_& mode,
                                         const Matrix_<Cell_>& settings,
                                         Matrix_<Cell_>* result) {
        auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
        const auto base = EvaluateGsrPortfolioXva(model, Values<XvaTrade_>(trades), cfg);
        const bool isRiskFree = !mode.empty() && String::Equivalent(mode, "RiskFreeCloseout");
        REQUIRE(isRiskFree || mode.empty() || String::Equivalent(mode, "ReplacementCloseout"),
                "InvalidXvaWorksheet: unknown closeout mode '" + mode + "'");
        const auto repl = EvaluateReplacementCloseoutXva(
            base, cfg, isRiskFree ? CloseoutValuationMode_::RiskFreeCloseout : CloseoutValuationMode_::ReplacementCloseout);
        *result = MakeKeyValueTable({{"riskFreeCva", repl.riskFreeCva_},
                                     {"riskFreeDva", repl.riskFreeDva_},
                                     {"replacementCva", repl.replacementCva_},
                                     {"replacementDva", repl.replacementDva_},
                                     {"cvaCloseoutAdjustment", repl.cvaCloseoutAdjustment_},
                                     {"dvaCloseoutAdjustment", repl.dvaCloseoutAdjustment_}});
    }

    namespace {
        void ApplySimmSettingRow(const String_& k, const Cell_& v, const Date_& today, DynamicSimmMvaConfig_* cfg) {
            if (k == "mode")
                cfg->mode_ = String::Equivalent(Cell::ToString(v), "AmcRegressionForwardDelta")
                                 ? DynamicSimmMode_::AmcRegressionForwardDelta
                                 : DynamicSimmMode_::AnalyticForwardDelta;
            else if (k == "imFundingSpread")
                cfg->imFundingSpread_ = SpreadCurve_::Flat(today, Cell::ToDouble(v));
            else if (k == "imThreshold")
                cfg->imThreshold_ = Cell::ToDouble(v);
            else if (k == "riskWeightScale")
                cfg->simmParams_.riskWeightScale_ = Cell::ToDouble(v);
            else if (k == "bilateralIm")
                cfg->bilateralIm_ = Cell::ToBool(v);
            else
                THROW("InvalidXvaSimmWorksheet: unknown setting '" + k + "'");
        }

        RegulatoryCapitalMode_ ParseCapitalModeCell(const String_& s) {
            if (String::Equivalent(s, "SaCcrIrb"))
                return RegulatoryCapitalMode_::SaCcrIrb;
            if (String::Equivalent(s, "ImmIrb"))
                return RegulatoryCapitalMode_::ImmIrb;
            if (String::Equivalent(s, "BaCva"))
                return RegulatoryCapitalMode_::BaCva;
            if (String::Equivalent(s, "SaCva"))
                return RegulatoryCapitalMode_::SaCva;
            return RegulatoryCapitalMode_::CombinedImmPlusBaCva;
        }

        bool ApplyCapitalCoreRow(const String_& k, const Cell_& v, RecursiveXvaConfig_* cfg) {
            if (k == "capitalMode")
                cfg->capitalMode_ = ParseCapitalModeCell(Cell::ToString(v));
            else if (k == "pd")
                cfg->immConfig_.pd_ = Cell::ToDouble(v);
            else if (k == "lgd")
                cfg->immConfig_.lgd_ = Cell::ToDouble(v);
            else if (k == "baCvaRiskWeight")
                cfg->baCvaRiskWeight_ = Cell::ToDouble(v);
            else
                return false;
            return true;
        }

        void ApplyCapitalSettingRow(const String_& k, const Cell_& v, const Date_& today, RecursiveXvaConfig_* cfg) {
            if (ApplyCapitalCoreRow(k, v, cfg))
                return;
            if (k == "hurdleRate")
                cfg->capitalHurdleRate_ = Cell::ToDouble(v);
            else if (k == "borrowingSpread")
                cfg->borrowingSpread_ = SpreadCurve_::Flat(today, Cell::ToDouble(v));
            else if (k == "lendingSpread")
                cfg->lendingSpread_ = SpreadCurve_::Flat(today, Cell::ToDouble(v));
            else if (k == "capitalFundingOffset")
                cfg->capitalFundingOffsetFraction_ = Cell::ToDouble(v);
            else
                THROW("InvalidXvaCapitalWorksheet: unknown setting '" + k + "'");
        }

        struct AdvCollParams_ {
            String_ nsId_ = "NS1";
            double threshold_ = 0.0, mta_ = 0.0, assetHc_ = 0.0, fxHc_ = 0.0, carry_ = 0.0;
            double recIm_ = 0.0, postIm_ = 0.0;
            int mporDays_ = 0, dispLag_ = 0;
        };

        bool ApplyAdvCollVmRow(const String_& k, const Cell_& v, AdvCollParams_* p) {
            if (k == "nettingSetId")
                p->nsId_ = Cell::ToString(v);
            else if (k == "threshold")
                p->threshold_ = Cell::ToDouble(v);
            else if (k == "mta")
                p->mta_ = Cell::ToDouble(v);
            else if (k == "mporDays")
                p->mporDays_ = Cell::ToInt(v);
            else if (k == "assetHaircut")
                p->assetHc_ = Cell::ToDouble(v);
            else
                return false;
            return true;
        }

        void ApplyAdvCollRow(const String_& k, const Cell_& v, AdvCollParams_* p) {
            if (ApplyAdvCollVmRow(k, v, p))
                return;
            if (k == "fxHaircut")
                p->fxHc_ = Cell::ToDouble(v);
            else if (k == "carrySpread")
                p->carry_ = Cell::ToDouble(v);
            else if (k == "receivedIm")
                p->recIm_ = Cell::ToDouble(v);
            else if (k == "postedIm")
                p->postIm_ = Cell::ToDouble(v);
            else if (k == "disputeLagDays")
                p->dispLag_ = Cell::ToInt(v);
            else
                THROW("InvalidXvaAdvancedCollateralWorksheet: unknown setting '" + k + "'");
        }
    } // namespace

    void XVA_DynamicSimmMva(const Handle_<ModelData_>& model,
                            const Vector_<Handle_<Storable_>>& trades,
                            const Vector_<Date_>& observationDates,
                            const Matrix_<Cell_>& simmSettings,
                            const Matrix_<Cell_>& settings,
                            Matrix_<Cell_>* result) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        DynamicSimmMvaConfig_ simmCfg;
        for (const auto& [k, v] : ParseXvaDict(simmSettings))
            ApplySimmSettingRow(k, v, cfg.clockGrid_.valuationDate_, &simmCfg);
        const auto mva = EvaluateDynamicSimmMva(model, Values<XvaTrade_>(trades), cfg, simmCfg);
        const auto risk = ComputeDynamicSimmMvaRisk(mva, cfg, simmCfg);
        const double rwSens = risk.mvaSensitivities_.empty() ? 0.0 : risk.mvaSensitivities_.back();
        *result = MakeKeyValueTable({{"mva", mva.mva_},
                                     {"t0Im", mva.t0Im_},
                                     {"peakExpectedIm", mva.peakExpectedIm_},
                                     {"peakQuantileIm", mva.peakQuantileIm_},
                                     {"mvaRiskScaleSens", rwSens},
                                     {"usedCompiledJit", risk.aadDiagnostics_.usedCompiledJit_ ? 1.0 : 0.0}});
    }

    void XVA_SaCcrAndRegulatoryCapital(const Handle_<ModelData_>& model,
                                       const Vector_<Handle_<Storable_>>& trades,
                                       const Vector_<Date_>& observationDates,
                                       const Matrix_<Cell_>& capitalSettings,
                                       const Matrix_<Cell_>& settings,
                                       Matrix_<Cell_>* result) {
        const auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        const auto trVals = Values<XvaTrade_>(trades);
        const auto baseXva = EvaluateGsrPortfolioXva(model, trVals, cfg);
        RecursiveXvaConfig_ recCfg;
        for (const auto& [k, v] : ParseXvaDict(capitalSettings))
            ApplyCapitalSettingRow(k, v, cfg.clockGrid_.valuationDate_, &recCfg);
        const auto saInputs = BuildSaCcrInputsFromXvaTrades(trVals, cfg.clockGrid_.valuationDate_, "EUR");
        const auto saRes = ComputeSaCcrEad(saInputs);
        const auto immRes = ComputeImmCcrCapital(baseXva.observationDates_, baseXva.portfolioEe_, recCfg.immConfig_);
        BaCvaCounterpartyInput_ cp{"CP", recCfg.baCvaRiskWeight_, immRes.ead_, immRes.effectiveMaturity_, 0.0, 5.0, 1.0};
        const auto baRes = ComputeBaCvaCapital({cp});
        const auto recRes = EvaluateRegulatoryKvaAndRecursiveXva(baseXva, cfg, recCfg, saInputs);
        *result = MakeKeyValueTable({{"saCcrEad", saRes.ead_},
                                     {"immCcrCapital", immRes.ccrCapital_},
                                     {"baCvaReduced", baRes.kReduced_},
                                     {"uncoupledFva", recRes.uncoupledFva_},
                                     {"coupledFva", recRes.coupledFva_},
                                     {"kva", recRes.kva_},
                                     {"fundingCapitalRelief", recRes.fundingCapitalRelief_},
                                     {"converged", recRes.converged_ ? 1.0 : 0.0}});
    }

    void XVA_AdvancedCollateral(const Handle_<ModelData_>& model,
                                const Vector_<Handle_<Storable_>>& trades,
                                const Vector_<Date_>& observationDates,
                                const Matrix_<Cell_>& collateralSettings,
                                const Matrix_<Cell_>& settings,
                                Matrix_<Cell_>* result) {
        auto cfg = BuildXvaConfigFromCells(observationDates, settings);
        cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
        const auto baseXva = EvaluateGsrPortfolioXva(model, Values<XvaTrade_>(trades), cfg);
        AdvCollParams_ p;
        for (const auto& [k, v] : ParseXvaDict(collateralSettings))
            ApplyAdvCollRow(k, v, &p);
        AdvancedCsaSpec_ adv;
        adv.baseVmCsa_ = CsaTerms_::Symmetric(p.nsId_, p.threshold_, p.mta_, p.mporDays_);
        adv.eligibleAssets_.push_back({"COLL", "EUR", CollateralAssetType_::SovereignBond, p.assetHc_, p.fxHc_,
                                       SpreadCurve_::Flat(cfg.clockGrid_.valuationDate_, p.carry_)});
        if (p.recIm_ > 0.0)
            adv.receivedImProfileOrCube_ = Vector_<>(baseXva.observationDates_.size(), p.recIm_);
        if (p.postIm_ > 0.0)
            adv.postedImProfileOrCube_ = Vector_<>(baseXva.observationDates_.size(), p.postIm_);
        if (p.dispLag_ > 0) {
            adv.disputePolicy_.enabled_ = true;
            adv.disputePolicy_.disputeLagDays_ = p.dispLag_;
        }
        const auto advRes = EvaluateAdvancedCollateralXva(baseXva, cfg, adv);
        *result = MakeKeyValueTable({{"cva", advRes.cva_},
                                     {"dva", advRes.dva_},
                                     {"fva", advRes.fva_},
                                     {"colva", advRes.colva_},
                                     {"mva", advRes.mva_},
                                     {"cvaImBenefit", advRes.cvaImBenefit_},
                                     {"cvaHaircutCost", advRes.cvaHaircutCost_},
                                     {"cvaDisputeCost", advRes.cvaDisputeCost_},
                                     {"disputeEventCount", static_cast<double>(advRes.disputeEventCount_)}});
    }

#ifdef _WIN32
#include <dal-excel/auto/MG_GSRSLVEnhanced_PriceOptions_public.inc>
#include <dal-excel/auto/MG_XVA_AdvancedCollateral_public.inc>
#include <dal-excel/auto/MG_XVA_Allocation_Get_public.inc>
#include <dal-excel/auto/MG_XVA_BuildSnapshot_public.inc>
#include <dal-excel/auto/MG_XVA_DynamicSimmMva_public.inc>
#include <dal-excel/auto/MG_XVA_EvaluateCirWwrPortfolio_public.inc>
#include <dal-excel/auto/MG_XVA_EvaluateCorrelatedBilateral_public.inc>
#include <dal-excel/auto/MG_XVA_EvaluatePortfolio_public.inc>
#include <dal-excel/auto/MG_XVA_EvaluateReplacementCloseout_public.inc>
#include <dal-excel/auto/MG_XVA_FastIncremental_public.inc>
#include <dal-excel/auto/MG_XVA_IncrementalResult_Get_public.inc>
#include <dal-excel/auto/MG_XVA_MarketRisk_Get_public.inc>
#include <dal-excel/auto/MG_XVA_PortfolioMarketRisk_public.inc>
#include <dal-excel/auto/MG_XVA_PortfolioSecondOrderRisk_public.inc>
#include <dal-excel/auto/MG_XVA_Result_Get_public.inc>
#include <dal-excel/auto/MG_XVA_SaCcrAndRegulatoryCapital_public.inc>
#include <dal-excel/auto/MG_XVA_SecondOrderRisk_Get_public.inc>
#include <dal-excel/auto/MG_XVA_SwapTrade_New_public.inc>
#include <dal-excel/auto/MG_XVA_TradeAllocation_public.inc>
#endif
} // namespace Dal
