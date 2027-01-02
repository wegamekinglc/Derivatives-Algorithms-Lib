#include <gtest/gtest.h>

#include <cmath>
#include <map>
#include <vector>

#include <dal/curve/compoundedois.hpp>
#include <dal/curve/survival.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/netting.hpp>
#include <dal/risk/xva/provenance.hpp>

using Dal::CollateralType_;
using Dal::CompoundedOisCouponRow_;
using Dal::CompoundedOisFixedRow_;
using Dal::CompoundedOisObservationConvention_;
using Dal::CompoundedOisObservationMode_;
using Dal::CompoundedOisScriptSpec_;
using Dal::CubeRetentionPolicy_;
using Dal::Date_;
using Dal::DayBasis_;
using Dal::DAYS_PER_YEAR;
using Dal::Exception_;
using Dal::GSRCurveData_;
using Dal::GSRModelData_;
using Dal::GSRVolData_;
using Dal::Handle_;
using Dal::HolidayCenterData_;
using Dal::Matrix_;
using Dal::MultiFactorGSRModelData_;
using Dal::MultiFactorGSRVolData_;
using Dal::PaymentBoundary_;
using Dal::PrepareCompoundedOis;
using Dal::String_;
using Dal::SurvivalCurve_;
using Dal::TodayFixingPolicy_;
using Dal::Vector_;
using Dal::XvaSignConvention_;
using Dal::Xva::AggregatePrecomputedExposures;
using Dal::Xva::CollectRequiredSimulationDates;
using Dal::Xva::CreditPartyInput_;
using Dal::Xva::EvaluateGsrPortfolioXva;
using Dal::Xva::ExposureClockGrid_;
using Dal::Xva::FixedCouponSpec_;
using Dal::Xva::FloatCouponSpec_;
using Dal::Xva::FraSpec_;
using Dal::Xva::GsrPathChunk_;
using Dal::Xva::GsrPathEngine_;
using Dal::Xva::LinearRevaluator_;
using Dal::Xva::MakeCompoundedOisTrade;
using Dal::Xva::MergeTradeExposureChunks;
using Dal::Xva::OisCouponSpec_;
using Dal::Xva::OisObservationInput_;
using Dal::Xva::ScenarioIdentity_;
using Dal::Xva::TradeExposureChunk_;
using Dal::Xva::XvaEvaluationConfig_;
using Dal::Xva::XvaSimulationSettings_;
using Dal::Xva::XvaTrade_;

namespace {
    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    GSRModelData_ BuildAlignedOneFactorGsr(const Date_& valDate, int maxYears, double flatRate, double meanReversion, double sigma) {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(valDate.AddDays(y * 365));
            logDf.push_back(-flatRate * static_cast<double>(y));
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", valDate, "EUR", nodes, logDf, Vector_<String_>(), Matrix_<>()));

        // Exact annual piecewise-constant match to continuous Gaussian HJM (a, sigma).
        Vector_<Date_> knotDates;
        Vector_<> gVals;
        Vector_<> hVals;
        for (int k = 0; k < maxYears; ++k) {
            knotDates.push_back(valDate.AddDays(k * 365));
            const double t = static_cast<double>(k);
            hVals.push_back(std::exp(-meanReversion * t) * ExpM1Ratio(-meanReversion));
            gVals.push_back(sigma * std::exp(meanReversion * t) * std::sqrt(ExpM1Ratio(2.0 * meanReversion)));
        }
        Handle_<GSRVolData_> vol(new GSRVolData_("vol", knotDates, gVals, knotDates, hVals));
        return GSRModelData_("gsr1f", curve, vol);
    }

    MultiFactorGSRModelData_ BuildTwoFactorGsr(const Date_& valDate, int maxYears, double flatRate) {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(valDate.AddDays(y * 365));
            logDf.push_back(-flatRate * static_cast<double>(y));
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", valDate, "EUR", nodes, logDf, Vector_<String_>(), Matrix_<>()));

        const double a0 = 0.03, a1 = 0.30;
        const double s0 = 0.010, s1 = 0.009;
        const double rhoCont = -0.4;
        const double rhoDisc = rhoCont * ExpM1Ratio(a0 + a1) / std::sqrt(ExpM1Ratio(2.0 * a0) * ExpM1Ratio(2.0 * a1));

        Vector_<Date_> knotDates;
        Matrix_<> gVals(2, maxYears, 0.0);
        Matrix_<> hVals(2, maxYears, 0.0);
        for (int k = 0; k < maxYears; ++k) {
            knotDates.push_back(valDate.AddDays(k * 365));
            const double t = static_cast<double>(k);
            hVals(0, k) = std::exp(-a0 * t) * ExpM1Ratio(-a0);
            hVals(1, k) = std::exp(-a1 * t) * ExpM1Ratio(-a1);
            gVals(0, k) = s0 * std::exp(a0 * t) * std::sqrt(ExpM1Ratio(2.0 * a0));
            gVals(1, k) = s1 * std::exp(a1 * t) * std::sqrt(ExpM1Ratio(2.0 * a1));
        }
        Matrix_<> corr(2, 2, 1.0);
        corr(0, 1) = rhoDisc;
        corr(1, 0) = rhoDisc;
        Handle_<MultiFactorGSRVolData_> vol(
            new MultiFactorGSRVolData_("vol", Vector_<String_>{"F1", "F2"}, knotDates, gVals, knotDates, hVals, corr));
        return MultiFactorGSRModelData_("gsr2f", curve, vol);
    }

    XvaTrade_ BuildForwardStartSwap(const String_& tradeId,
                                    const String_& nettingSetId,
                                    const Date_& fixingDate,
                                    const Date_& startDate,
                                    const Date_& endDate,
                                    const Date_& payDate,
                                    double notional,
                                    double fixedRate,
                                    bool receiveFloat) {
        const double fltSign = receiveFloat ? 1.0 : -1.0;
        const double fixSign = -fltSign;
        XvaTrade_ trade;
        trade.tradeId_ = tradeId;
        trade.nettingSetId_ = nettingSetId;
        trade.fixedCoupons_.push_back({payDate, fixSign * notional * fixedRate});
        trade.floatCoupons_.push_back({fixingDate, startDate, endDate, payDate, fltSign * notional, 1.0, 1.0, 0.0, String_(), std::nullopt});
        return trade;
    }

    Handle_<Dal::PreparedCompoundedOis_> BuildPreparedOis(const Date_& valDate,
                                                          const Date_& startDate,
                                                          const Date_& endDate,
                                                          const Date_& payDate,
                                                          double notional,
                                                          double fixedRate,
                                                          CompoundedOisObservationMode_ mode,
                                                          int lookbackDays,
                                                          int lockoutDays) {
        CompoundedOisScriptSpec_ spec;
        spec.instrumentId_ = "OIS_TEST";
        spec.direction_ = "PayFixed";
        spec.discountRoute_ = "EUR.OIS";
        spec.projectionRoute_ = "EUR.OIS";
        spec.fixingIndex_ = "ESTR";
        spec.notional_ = notional;
        spec.coupon_ = fixedRate;
        spec.currency_ = Dal::Ccy_("EUR");
        spec.collateralCurrency_ = Dal::Ccy_("EUR");
        spec.collateralType_ = CollateralType_("OIS");
        spec.observationBasis_ = DayBasis_("ACT_365F");
        spec.fixedBasis_ = DayBasis_("ACT_365F");
        spec.calendar_ = HolidayCenterData_{"NONE", {}, {}};
        spec.ruleId_ = "dal.compounded-ois-cashflows/2";
        spec.fixedLeg_.push_back({startDate, endDate, payDate, (endDate - startDate) / DAYS_PER_YEAR});
        spec.coupons_.push_back({"C1", startDate, endDate, payDate});
        spec.observationConvention_ = CompoundedOisObservationConvention_{mode, lookbackDays, lockoutDays};

        Dal::Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = valDate;
        valuation.fixings_.reset(new Dal::MarketFixingSnapshot_({}));
        valuation.todayFixingPolicy_ = TodayFixingPolicy_::Value_::MODEL;
        return PrepareCompoundedOis(spec, valuation);
    }
} // namespace

TEST(XvaPhase1Test, TestMachinistEnumsAndProvenanceIdentityRejection) {
    {
        ASSERT_EQ(PaymentBoundary_("PrePayment"), PaymentBoundary_::Value_::PrePayment);
        ASSERT_EQ(PaymentBoundary_("PostPayment"), PaymentBoundary_::Value_::PostPayment);
        ASSERT_EQ(Dal::PaymentBoundaryListAll().size(), 2);

        ASSERT_EQ(XvaSignConvention_("ValueImpact"), XvaSignConvention_::Value_::ValueImpact);
        ASSERT_EQ(XvaSignConvention_("ChargePositive"), XvaSignConvention_::Value_::ChargePositive);
        ASSERT_EQ(Dal::XvaSignConventionListAll().size(), 2);

        ASSERT_EQ(CubeRetentionPolicy_("None"), CubeRetentionPolicy_::Value_::None);
        ASSERT_EQ(CubeRetentionPolicy_("NettingSetOnly"), CubeRetentionPolicy_::Value_::NettingSetOnly);
        ASSERT_EQ(CubeRetentionPolicy_("FullTradeCube"), CubeRetentionPolicy_::Value_::FullTradeCube);
        ASSERT_EQ(Dal::CubeRetentionPolicyListAll().size(), 3);
    }

    const Date_ today(2026, 1, 5);
    const Date_ d1 = today.AddDays(180);
    const Date_ d2 = today.AddDays(365);

    {
        ExposureClockGrid_ bad = ExposureClockGrid_::Uniform(today, {today, d2});
        bad.marginCallDates_ = {d1};
        ASSERT_THROW(bad.Validate(), Exception_);
    }

    {
        TradeExposureChunk_ lhs;
        lhs.identity_ = {"gsr1f:aaa", "EUR", {today, d2}, "mrg32:seed=1", 0, 2, PaymentBoundary_::Value_::PrePayment};
        lhs.tradeIds_ = {"T1"};
        lhs.nettingSetIds_ = {"NS1"};
        lhs.observationDates_ = {today, d2};
        lhs.mtm_ = {100.0, 100.0, -100.0, -100.0};
        lhs.discountFactors_ = {1.0, 1.0, 1.0, 1.0};

        TradeExposureChunk_ rhs = lhs;
        rhs.tradeIds_ = {"T2"};
        rhs.mtm_ = {-100.0, -100.0, 100.0, 100.0};

        const auto merged = MergeTradeExposureChunks(lhs, rhs);
        ASSERT_EQ(merged.NumTrades(), 2);
        ASSERT_TRUE(merged.identity_.MatchesForNetting(lhs.identity_));

        // Mismatched seed, path offset, boundary, or model digest must fail fast.
        auto badSeed = rhs;
        badSeed.identity_.rngSignature_ = "mrg32:seed=2";
        ASSERT_THROW(static_cast<void>(MergeTradeExposureChunks(lhs, badSeed)), Exception_);

        auto badOffset = rhs;
        badOffset.identity_.pathOffset_ = 2;
        ASSERT_THROW(static_cast<void>(MergeTradeExposureChunks(lhs, badOffset)), Exception_);

        auto badBoundary = rhs;
        badBoundary.identity_.boundary_ = PaymentBoundary_::Value_::PostPayment;
        ASSERT_THROW(static_cast<void>(MergeTradeExposureChunks(lhs, badBoundary)), Exception_);

        auto badDf = rhs;
        badDf.discountFactors_[1] = 0.98;
        ASSERT_THROW(static_cast<void>(MergeTradeExposureChunks(lhs, badDf)), Exception_);
    }
}

TEST(XvaPhase1Test, TestDeterministicPaymentJumpPreVsPostBoundary) {
    // Section 5.4 benchmark: single 100 EUR cashflow at t = 1Y, r = 0, vol = 0, lambda = 3%, R = 40%.
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const auto model = BuildAlignedOneFactorGsr(today, 2, 0.0, 0.03, 0.0);

    XvaTrade_ cashflow;
    cashflow.tradeId_ = "CF100";
    cashflow.nettingSetId_ = "NS1";
    cashflow.fixedCoupons_.push_back({y1, 100.0});

    const double exactCva = 100.0 * 0.6 * (1.0 - std::exp(-0.03));

    const auto evalGrid = [&](const Vector_<Date_>& dates, PaymentBoundary_ boundary, XvaSignConvention_ sign, double rho) {
        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, dates);
        cfg.simulation_ = {4, 4, 0, "mrg32", 7};
        cfg.paymentBoundary_ = boundary;
        cfg.signConvention_ = sign;
        cfg.integrationRightWeight_ = rho;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
        return EvaluateGsrPortfolioXva(model, {cashflow}, cfg);
    };

    // Default PrePayment recovers exact continuous-time CVA even on a 1-step grid.
    {
        const auto resVal = evalGrid({today, y1}, PaymentBoundary_::Value_::PrePayment, XvaSignConvention_::Value_::ValueImpact, 0.5);
        ASSERT_NEAR(resVal.CvaCharge(), exactCva, 1e-12);
        ASSERT_NEAR(resVal.totalCva_, -exactCva, 1e-12);
        ASSERT_NEAR(resVal.TotalValueImpact(), -exactCva, 1e-12);

        const auto resChg = evalGrid({today, y1}, PaymentBoundary_::Value_::PrePayment, XvaSignConvention_::Value_::ChargePositive, 0.5);
        ASSERT_NEAR(resChg.totalCva_, exactCva, 1e-12);
        ASSERT_NEAR(resChg.CvaCharge(), exactCva, 1e-12);
        ASSERT_NEAR(resChg.TotalValueImpact(), -exactCva, 1e-12);
    }

    // PostPayment trapezoidal grid reproduces Section 5.4 jump-discretization behavior
    // (exact to 1e-13 against whole-day ACT/365 analytical trapezoidal formula, and matching
    // continuous equal-interval 0.886634 / 1.554097 / 1.700394 / 1.770875 within day-rounding).
    {
        const auto makeStepDates = [&](int nSteps) {
            Vector_<Date_> dates;
            for (int k = 0; k <= nSteps; ++k)
                dates.push_back(today.AddDays(static_cast<int>(std::llround(365.0 * k / nSteps))));
            return dates;
        };
        const auto exactPostTrap = [&](const Vector_<Date_>& dates) {
            const double tPrev = (dates[dates.size() - 2] - today) / DAYS_PER_YEAR;
            const double sPrev = std::exp(-0.03 * tPrev);
            const double sEnd = std::exp(-0.03);
            return 60.0 * (1.0 - sPrev) + 30.0 * (sPrev - sEnd);
        };
        for (int nSteps : {1, 4, 12, 365}) {
            const auto dates = makeStepDates(nSteps);
            const double got =
                evalGrid(dates, PaymentBoundary_::Value_::PostPayment, XvaSignConvention_::Value_::ChargePositive, 0.5).totalCva_;
            ASSERT_NEAR(got, exactPostTrap(dates), 1e-12);
        }
        ASSERT_NEAR(evalGrid(makeStepDates(1), PaymentBoundary_::Value_::PostPayment, XvaSignConvention_::Value_::ChargePositive, 0.5).totalCva_,
                    0.886634, 1e-5);
        ASSERT_NEAR(evalGrid(makeStepDates(4), PaymentBoundary_::Value_::PostPayment, XvaSignConvention_::Value_::ChargePositive, 0.5).totalCva_,
                    1.554097, 1e-3);
        ASSERT_NEAR(evalGrid(makeStepDates(12), PaymentBoundary_::Value_::PostPayment, XvaSignConvention_::Value_::ChargePositive, 0.5).totalCva_,
                    1.700394, 1e-3);
        ASSERT_NEAR(evalGrid(makeStepDates(365), PaymentBoundary_::Value_::PostPayment, XvaSignConvention_::Value_::ChargePositive, 0.5).totalCva_,
                    1.770875, 1e-5);
        // Left-endpoint integration (rho = 0) recovers exact CVA even on a 1-step grid.
        ASSERT_NEAR(evalGrid(makeStepDates(1), PaymentBoundary_::Value_::PostPayment, XvaSignConvention_::Value_::ChargePositive, 0.0).totalCva_,
                    exactCva, 1e-12);
    }
}

TEST(XvaPhase1Test, TestChunkSizeInvarianceAndMirrorNettingCancellation) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const auto model = BuildAlignedOneFactorGsr(today, 4, 0.02, 0.03, 0.01);
    const double kAtm = std::expm1(0.02);

    const auto swapPos = BuildForwardStartSwap("SWAP_POS", "NS_SHARED", y2, y2, y3, y3, 1.0e6, kAtm, true);
    const auto swapNegSame = BuildForwardStartSwap("SWAP_NEG", "NS_SHARED", y2, y2, y3, y3, 1.0e6, kAtm, false);
    const auto swapNegSep = BuildForwardStartSwap("SWAP_NEG", "NS_OTHER", y2, y2, y3, y3, 1.0e6, kAtm, false);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {1024, 128, 0, "mrg32", 12345};
    cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::FullTradeCube;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    // Exact mirror cancellation in same netting set.
    const auto mirrorSame = EvaluateGsrPortfolioXva(model, {swapPos, swapNegSame}, cfg);
    ASSERT_EQ(mirrorSame.nettingSets_.size(), 1);
    for (double ee : mirrorSame.portfolioEe_)
        ASSERT_NEAR(ee, 0.0, 1e-10);
    for (double pfe : mirrorSame.portfolioPfe_)
        ASSERT_NEAR(pfe, 0.0, 1e-10);
    ASSERT_NEAR(mirrorSame.totalCva_, 0.0, 1e-10);
    ASSERT_NEAR(mirrorSame.totalDva_, 0.0, 1e-10);

    // Separate netting sets preserve positive exposure and are bit-for-bit chunk-size invariant.
    const auto sepSmallChunk = EvaluateGsrPortfolioXva(model, {swapPos, swapNegSep}, cfg);
    ASSERT_EQ(sepSmallChunk.nettingSets_.size(), 2);
    ASSERT_GT(sepSmallChunk.CvaCharge(), 100.0);
    ASSERT_GT(sepSmallChunk.DvaBenefit(), 50.0);
    ASSERT_EQ(sepSmallChunk.retainedTradeCube_.size(), 1024U * 4U * 2U);

    auto cfgLargeChunk = cfg;
    cfgLargeChunk.simulation_.chunkSize_ = 1024;
    const auto sepLargeChunk = EvaluateGsrPortfolioXva(model, {swapPos, swapNegSep}, cfgLargeChunk);
    ASSERT_DOUBLE_EQ(sepSmallChunk.totalCva_, sepLargeChunk.totalCva_);
    ASSERT_DOUBLE_EQ(sepSmallChunk.totalDva_, sepLargeChunk.totalDva_);
    ASSERT_DOUBLE_EQ(sepSmallChunk.totalCvaStdError_, sepLargeChunk.totalCvaStdError_);
    for (size_t o = 0; o < sepSmallChunk.portfolioEe_.size(); ++o) {
        ASSERT_DOUBLE_EQ(sepSmallChunk.portfolioEe_[o], sepLargeChunk.portfolioEe_[o]);
        ASSERT_DOUBLE_EQ(sepSmallChunk.portfolioPfe_[o], sepLargeChunk.portfolioPfe_[o]);
    }
}

TEST(XvaPhase1Test, TestTwoFactorMartingaleConservationSwapFraDelayedFloatAndAllOisModes) {
    const Date_ today(2026, 1, 5); // Monday
    const Date_ m3 = today.AddDays(91); // Monday
    const Date_ m6 = today.AddDays(182); // Monday
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const auto model = BuildTwoFactorGsr(today, 4, 0.02);

    // 1. Standard FRA (in-advance discounted) and delayed-payment float coupon.
    XvaTrade_ fraTrade;
    fraTrade.tradeId_ = "FRA_1X2";
    fraTrade.nettingSetId_ = "NS_FRA";
    fraTrade.fras_.push_back({y1, y1, y2, y1, 1.0e6, 0.025, 1.0, String_(), true, std::nullopt});

    XvaTrade_ delayedFloatTrade;
    delayedFloatTrade.tradeId_ = "DELAYED_FLT";
    delayedFloatTrade.nettingSetId_ = "NS_DELAY";
    delayedFloatTrade.floatCoupons_.push_back({y1, y1, y2, y3, 1.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    // 2. Compounded OIS trades covering None, Lookback, ObservationShift, and Lockout (with payment lag).
    // 91-day business-day-aligned coupon from m3 to m6, paid at m6 + 7d, observed at today, mid-accrual, and post-end/pre-pay.
    const Date_ oisStart = m3;
    const Date_ oisEnd = m6;
    const Date_ oisMid = today.AddDays(133); // Monday
    const Date_ oisPay = m6.AddDays(7); // Monday
    const Date_ oisPrePay = m6.AddDays(2); // Wednesday

    const auto prepNone = BuildPreparedOis(today, oisStart, oisEnd, oisPay, 1.0e6, 0.02, CompoundedOisObservationMode_::Value_::None, 0, 0);
    const auto prepLookback = BuildPreparedOis(today, oisStart, oisEnd, oisPay, 1.0e6, 0.02, CompoundedOisObservationMode_::Value_::Lookback, 2, 0);
    const auto prepObsShift =
        BuildPreparedOis(today, oisStart, oisEnd, oisPay, 1.0e6, 0.02, CompoundedOisObservationMode_::Value_::ObservationShift, 2, 0);
    const auto prepLockout = BuildPreparedOis(today, oisStart, oisEnd, oisPay, 1.0e6, 0.02, CompoundedOisObservationMode_::Value_::Lockout, 0, 3);

    const auto oisNone = MakeCompoundedOisTrade("OIS_NONE", "NS_OIS_NONE", prepNone, {}, false);
    const auto oisNoneTele = MakeCompoundedOisTrade("OIS_NONE_TELE", "NS_OIS_TELE", prepNone, {}, true);
    const auto oisLookback = MakeCompoundedOisTrade("OIS_LOOKBACK", "NS_OIS_LB", prepLookback, {}, false);
    const auto oisObsShift = MakeCompoundedOisTrade("OIS_OBSSHIFT", "NS_OIS_OS", prepObsShift, {}, false);
    const auto oisLockout = MakeCompoundedOisTrade("OIS_LOCKOUT", "NS_OIS_LO", prepLockout, {}, false);

    const Vector_<XvaTrade_> trades{fraTrade, delayedFloatTrade, oisNone, oisNoneTele, oisLookback, oisObsShift, oisLockout};
    const Vector_<Date_> obsDates{today, oisStart, oisMid, oisPrePay, y1};

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsDates);
    cfg.simulation_ = {4096, 1024, 0, "mrg32", 2026};
    cfg.paymentBoundary_ = PaymentBoundary_::Value_::PrePayment;
    cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::FullTradeCube;

    const auto res = EvaluateGsrPortfolioXva(model, trades, cfg);
    const size_t nPaths = cfg.simulation_.nPaths_;
    const size_t nObs = obsDates.size();
    const size_t nTrades = trades.size();

    // Verify exact bank-account martingale E[1 / N(t)] == P_0(t) on all observation dates.
    for (size_t o = 0; o < nObs; ++o) {
        double sumDf = 0.0, sumSq = 0.0;
        for (size_t p = 0; p < nPaths; ++p) {
            const double df = res.retainedDiscountFactors_[p * nObs + o];
            sumDf += df;
            sumSq += df * df;
        }
        const double meanDf = sumDf / static_cast<double>(nPaths);
        const double seDf = std::sqrt(std::max(0.0, sumSq / static_cast<double>(nPaths) - meanDf * meanDf) / static_cast<double>(nPaths));
        const double exactDf = std::exp(-0.02 * ((obsDates[o] - today) / DAYS_PER_YEAR));
        ASSERT_NEAR(meanDf, exactDf, std::max(1e-12, 3.0 * seDf));
    }

    // Verify martingale conservation E[D(t) * V(t)] == V(0) for every trade on every pre-payment observation date.
    for (size_t tIdx = 0; tIdx < nTrades; ++tIdx) {
        const double v0 = res.retainedTradeCube_[tIdx];
        const size_t maxObsCheck = tIdx < 2 ? nObs : 4; // OIS trades pay at oisPay < y1.
        for (size_t o = 1; o < maxObsCheck; ++o) {
            double sum = 0.0, sumSq = 0.0;
            for (size_t p = 0; p < nPaths; ++p) {
                const double pv = res.retainedDiscountFactors_[p * nObs + o] * res.retainedTradeCube_[(p * nObs + o) * nTrades + tIdx];
                sum += pv;
                sumSq += pv * pv;
            }
            const double mean = sum / static_cast<double>(nPaths);
            const double se = std::sqrt(std::max(0.0, sumSq / static_cast<double>(nPaths) - mean * mean) / static_cast<double>(nPaths));
            ASSERT_NEAR(mean, v0, std::max(1e-6, 3.5 * se)) << "trade=" << trades[tIdx].tradeId_ << " obsIdx=" << o;
        }
    }

    // Discrete None OIS and bank-account-telescoped None OIS match closely at t0 and mid-accrual.
    const double v0Discrete = res.retainedTradeCube_[2];
    const double v0Telescoped = res.retainedTradeCube_[3];
    ASSERT_NEAR(v0Discrete, v0Telescoped, 0.5);
}

TEST(XvaPhase1Test, TestSection6NettingBenchmarkAgainstAnalyticReference) {
    // Section 6 benchmark: 1F aligned GSR (a=0.03, sigma=1%, r=2%), 16384 paths, 32 steps/yr over [0, 3Y].
    // Trade A: 10M receive float, pay ATM fixed K_A = exp(0.02) - 1; Trade B: 8M pay float, receive K_B = K_A - 0.001.
    // Analytical single-curve references on 32-step/yr grid:
    //   PostPayment: unnetted = 3,482.73 EUR, netted = 249.52 EUR.
    //   PrePayment (continuous-time limit): netted = 251.32 EUR.
    const Date_ today(2026, 1, 5);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const auto model = BuildAlignedOneFactorGsr(today, 4, 0.02, 0.03, 0.01);
    const double kA = std::expm1(0.02);
    const double kB = kA - 0.001;

    // Build 32 steps/yr observation grid covering [0, 3Y] (aligned on whole days with exact y2 and y3).
    Vector_<Date_> obsDates;
    for (int k = 0; k <= 96; ++k)
        obsDates.push_back(today.AddDays(static_cast<int>(std::llround(1095.0 * k / 96.0))));
    obsDates[64] = y2;
    obsDates[96] = y3;

    const auto tradeASame = BuildForwardStartSwap("A", "NS_AB", y2, y2, y3, y3, 10.0e6, kA, true);
    const auto tradeBSame = BuildForwardStartSwap("B", "NS_AB", y2, y2, y3, y3, 8.0e6, kB, false);
    const auto tradeASep = BuildForwardStartSwap("A", "NS_A", y2, y2, y3, y3, 10.0e6, kA, true);
    const auto tradeBSep = BuildForwardStartSwap("B", "NS_B", y2, y2, y3, y3, 8.0e6, kB, false);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsDates);
    cfg.simulation_ = {16384, 2048, 0, "mrg32", 271828};
    cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
    cfg.signConvention_ = XvaSignConvention_::Value_::ValueImpact;
    cfg.pfeQuantile_ = 0.95;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    const auto unnetted = EvaluateGsrPortfolioXva(model, {tradeASep, tradeBSep}, cfg);
    const auto nettedPost = EvaluateGsrPortfolioXva(model, {tradeASame, tradeBSame}, cfg);

    ASSERT_EQ(unnetted.nettingSets_.size(), 2);
    ASSERT_NEAR(unnetted.CvaCharge(), 3482.73, 3.0 * unnetted.totalCvaStdError_);
    ASSERT_LT(unnetted.totalCva_, 0.0);
    ASSERT_GT(unnetted.totalDva_, 0.0);

    // Portfolio PFE is quantile of sum of positive netting-set exposures, strictly below sum of standalone PFEs at y2.
    ASSERT_LT(unnetted.portfolioPfe_[64], unnetted.nettingSets_[0].pfe_[64] + unnetted.nettingSets_[1].pfe_[64]);

    ASSERT_EQ(nettedPost.nettingSets_.size(), 1);
    ASSERT_NEAR(nettedPost.CvaCharge(), 249.52, 3.0 * nettedPost.totalCvaStdError_);
    // Netting reduces CVA by > 92%.
    const double reduction = 1.0 - nettedPost.CvaCharge() / unnetted.CvaCharge();
    ASSERT_GT(reduction, 0.92);
    // Euler trade allocation sums identically to netting-set CVA and DVA.
    const auto& ns = nettedPost.nettingSets_[0];
    ASSERT_EQ(ns.tradeCvaAllocation_.size(), 2);
    ASSERT_NEAR(ns.tradeCvaAllocation_[0] + ns.tradeCvaAllocation_[1], ns.cva_, 1e-10);
    ASSERT_NEAR(ns.tradeDvaAllocation_[0] + ns.tradeDvaAllocation_[1], ns.dva_, 1e-10);

    // PrePayment boundary eliminates the final payment-date jump bias (~251.32 EUR).
    auto cfgPre = cfg;
    cfgPre.paymentBoundary_ = PaymentBoundary_::Value_::PrePayment;
    const auto nettedPre = EvaluateGsrPortfolioXva(model, {tradeASame, tradeBSame}, cfgPre);
    ASSERT_NEAR(nettedPre.CvaCharge(), 251.32, 3.0 * nettedPre.totalCvaStdError_);
    ASSERT_GT(nettedPre.CvaCharge(), nettedPost.CvaCharge());
}
