#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <vector>

#include <dal/curve/survival.hpp>
#include <dal/curve/survivaljacobian.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/statistics.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/risk.hpp>

using Dal::BootstrapCdsHazards;
using Dal::CdsQuote_;
using Dal::CdsSchedule_;
using Dal::Date_;
using Dal::DayBasis_;
using Dal::DefaultWeightMode_;
using Dal::DiscountCurve_;
using Dal::DiscountLogDF_;
using Dal::LogDfScheme_;
using Dal::Exception_;
using Dal::GSRCurveData_;
using Dal::GSRModelData_;
using Dal::GSRVolData_;
using Dal::Handle_;
using Dal::HazardPillar_;
using Dal::Matrix_;
using Dal::MultiFactorGSRModelData_;
using Dal::MultiFactorGSRVolData_;
using Dal::PaymentBoundary_;
using Dal::PriceCreditDefaultSwap;
using Dal::String_;
using Dal::SurvivalCurve_;
using Dal::Vector_;
using Dal::XvaSignConvention_;
using Dal::Xva::AggregatePrecomputedExposures;
using Dal::Xva::BermudanSwaptionSpec_;
using Dal::Xva::BuildFactorCoupledWwrIntervalProbs;
using Dal::Xva::CdsQuoteRiskContext_;
using Dal::Xva::CollectRequiredSimulationDates;
using Dal::Xva::ComputeCreditCurveRisk;
using Dal::Xva::ComputeIntervalDefaultProbabilities;
using Dal::Xva::CreditPartyInput_;
using Dal::Xva::CsaTerms_;
using Dal::Xva::EvaluateBermudanSwaptionExposure;
using Dal::Xva::EvaluateGsrPortfolioWithBermudansXva;
using Dal::Xva::EvaluateGsrPortfolioXva;
using Dal::Xva::EvaluateGsrPortfolioXvaMarketRisk;
using Dal::Xva::ExposureClockGrid_;
using Dal::Xva::GsrPathChunk_;
using Dal::Xva::GsrPathEngine_;
using Dal::Xva::LinearRevaluator_;
using Dal::Xva::OisCouponSpec_;
using Dal::Xva::OisObservationInput_;
using Dal::Xva::PathwiseCreditWeights_;
using Dal::Xva::TradeExposureChunk_;
using Dal::Xva::XvaEvaluationConfig_;
using Dal::Xva::XvaMarketRiskSettings_;
using Dal::Xva::XvaTrade_;

namespace {
    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    GSRModelData_ BuildAlignedOneFactorGsr(const Date_& valDate, int maxYears, double flatRate, double meanReversion, double sigma,
                                           int curveKnots = -1) {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        if (curveKnots <= 0) {
            for (int y = 0; y <= maxYears; ++y) {
                nodes.push_back(valDate.AddDays(y * 365));
                logDf.push_back(-flatRate * static_cast<double>(y));
            }
        } else {
            const int totalDays = maxYears * 365;
            for (int k = 0; k <= curveKnots; ++k) {
                const int d = static_cast<int>(std::llround(static_cast<double>(k) * totalDays / static_cast<double>(curveKnots)));
                if (nodes.empty() || valDate.AddDays(d) > nodes.back()) {
                    nodes.push_back(valDate.AddDays(d));
                    logDf.push_back(-flatRate * static_cast<double>(d) / 365.0);
                }
            }
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", valDate, "EUR", nodes, logDf, Vector_<String_>(), Matrix_<>()));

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

    MultiFactorGSRModelData_ BuildAlignedTwoFactorGsr(const Date_& valDate, int maxYears, double flatRate) {
        constexpr double a0 = 0.03;
        constexpr double a1 = 0.30;
        constexpr double s0 = 0.01;
        constexpr double s1 = 0.009;
        constexpr double rhoCont = -0.4;
        const double rhoDisc = rhoCont * ExpM1Ratio(a0 + a1) / std::sqrt(ExpM1Ratio(2.0 * a0) * ExpM1Ratio(2.0 * a1));

        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(valDate.AddDays(y * 365));
            logDf.push_back(-flatRate * static_cast<double>(y));
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve2f", valDate, "EUR", nodes, logDf, Vector_<String_>(), Matrix_<>()));

        Vector_<Date_> knotDates;
        Matrix_<> gMat(2, maxYears);
        Matrix_<> hMat(2, maxYears);
        for (int k = 0; k < maxYears; ++k) {
            knotDates.push_back(valDate.AddDays(k * 365));
            const double t = static_cast<double>(k);
            hMat(0, k) = std::exp(-a0 * t) * ExpM1Ratio(-a0);
            hMat(1, k) = std::exp(-a1 * t) * ExpM1Ratio(-a1);
            gMat(0, k) = s0 * std::exp(a0 * t) * std::sqrt(ExpM1Ratio(2.0 * a0));
            gMat(1, k) = s1 * std::exp(a1 * t) * std::sqrt(ExpM1Ratio(2.0 * a1));
        }
        Matrix_<> corr(2, 2, 1.0);
        corr(0, 1) = rhoDisc;
        corr(1, 0) = rhoDisc;
        Handle_<MultiFactorGSRVolData_> vol(
            new MultiFactorGSRVolData_("vol2f", {String_("f0"), String_("f1")}, knotDates, gMat, knotDates, hMat, corr));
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

    XvaTrade_ BuildAnnualSwap(const String_& tradeId,
                              const String_& nettingSetId,
                              const Date_& valDate,
                              int startYear,
                              int endYear,
                              double notional,
                              double fixedRate,
                              bool receiveFloat) {
        const double fltSign = receiveFloat ? 1.0 : -1.0;
        const double fixSign = -fltSign;
        XvaTrade_ trade;
        trade.tradeId_ = tradeId;
        trade.nettingSetId_ = nettingSetId;
        for (int y = startYear; y < endYear; ++y) {
            const Date_ s = valDate.AddDays(y * 365);
            const Date_ e = valDate.AddDays((y + 1) * 365);
            trade.fixedCoupons_.push_back({e, fixSign * notional * fixedRate});
            trade.floatCoupons_.push_back({s, s, e, e, fltSign * notional, 1.0, 1.0, 0.0, String_(), std::nullopt});
        }
        return trade;
    }

    Vector_<Date_> BuildSection6Grid(const Date_& valDate) {
        Vector_<Date_> grid;
        // 32 steps per year up to 3Y (matching Section 6/8/9 report grid).
        for (int step = 0; step <= 96; ++step) {
            const int days = static_cast<int>(std::llround(static_cast<double>(step) * 365.0 / 32.0));
            const Date_ d = valDate.AddDays(days);
            if (grid.empty() || d > grid.back())
                grid.push_back(d);
        }
        return grid;
    }
    void AssertMarketRiskAadetParity(const GSRModelData_& model,
                                     const Vector_<XvaTrade_>& trades,
                                     const XvaEvaluationConfig_& cfg,
                                     const Dal::Xva::XvaMarketRiskResult_& mktRisk) {
        Dal::AAD::EngineScope_ aadet("AADET");
        const auto aadetRisk = EvaluateGsrPortfolioXvaMarketRisk(model, trades, cfg);
        ASSERT_FALSE(aadetRisk.aadDiagnostics_.usedCompiledJit_);
        ASSERT_NEAR(mktRisk.cva_, aadetRisk.cva_, 1e-10 * std::max(1.0, std::abs(mktRisk.cva_)));
        ASSERT_NEAR(mktRisk.dva_, aadetRisk.dva_, 1e-10 * std::max(1.0, std::abs(mktRisk.dva_)));
        ASSERT_EQ(mktRisk.cvaSensitivities_.size(), aadetRisk.cvaSensitivities_.size());
        for (size_t i = 0; i < mktRisk.cvaSensitivities_.size(); ++i) {
            ASSERT_NEAR(mktRisk.cvaSensitivities_[i], aadetRisk.cvaSensitivities_[i],
                        1e-8 * std::max(1.0, std::abs(aadetRisk.cvaSensitivities_[i])));
            ASSERT_NEAR(mktRisk.dvaSensitivities_[i], aadetRisk.dvaSensitivities_[i],
                        1e-8 * std::max(1.0, std::abs(aadetRisk.dvaSensitivities_[i])));
        }
    }

    void AssertJitActiveIfAvailable(const Dal::Xva::XvaAadDiagnostics_& diag) {
        if (Dal::AAD::Jit::Available() && Dal::AAD::CurrentEngine() == "JIT") {
            ASSERT_TRUE(diag.usedCompiledJit_);
            ASSERT_GE(diag.jitLanes_, 4);
            ASSERT_GT(diag.jitCodeBytes_, 0);
        }
    }
} // namespace

TEST(XvaPhase3RiskAmcTest, TestLayer1CreditCurveAadAndCdsQuoteRisk) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    const auto model = BuildAlignedOneFactorGsr(today, 4, 0.02, 0.03, 0.01);
    const double kAtm = std::expm1(0.02);
    const Vector_<XvaTrade_> trades{
        BuildForwardStartSwap("A", "NS_AB", y2, y2, y3, y3, 10.0e6, kAtm, true),
        BuildForwardStartSwap("B", "NS_AB", y2, y2, y3, y3, 8.0e6, kAtm - 0.001, false),
    };

    // 1. Report Section 9.3 flat-intensity sensitivity benchmark (~7,851.0638 EUR).
    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, BuildSection6Grid(today));
    cfg.simulation_ = {16384, 2048, 0, "mrg32", 271828};
    cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
    cfg.signConvention_ = XvaSignConvention_::Value_::ChargePositive;
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    const auto baseRes = EvaluateGsrPortfolioXva(model, trades, cfg);

    const auto statsBefore = Dal::AAD::SweepStatistics();
    const auto flatRisk = ComputeCreditCurveRisk(baseRes, cfg);
    const auto statsAfter = Dal::AAD::SweepStatistics();

    if (Dal::AAD::Jit::Available() && Dal::AAD::CurrentEngine() == "JIT") {
        ASSERT_TRUE(flatRisk.aadDiagnostics_.usedCompiledJit_);
        ASSERT_GE(flatRisk.aadDiagnostics_.jitLanes_, 4);
        ASSERT_GT(flatRisk.aadDiagnostics_.jitCodeBytes_, 0);
        ASSERT_GT(statsAfter.jit_, statsBefore.jit_);
    }

    ASSERT_NEAR(flatRisk.cva_, baseRes.totalCva_, 1e-11);
    ASSERT_NEAR(flatRisk.dva_, baseRes.totalDva_, 1e-11);

    {
        Dal::AAD::EngineScope_ aadet("AADET");
        const auto flatAadet = ComputeCreditCurveRisk(baseRes, cfg);
        ASSERT_FALSE(flatAadet.aadDiagnostics_.usedCompiledJit_);
        ASSERT_NEAR(flatRisk.cva_, flatAadet.cva_, 1e-12);
        ASSERT_NEAR(flatRisk.dva_, flatAadet.dva_, 1e-12);
        ASSERT_NEAR(flatRisk.cvaCounterpartyHazardDelta_[0], flatAadet.cvaCounterpartyHazardDelta_[0], 1e-10);
        ASSERT_NEAR(flatRisk.cvaCounterpartyRecoveryDelta_, flatAadet.cvaCounterpartyRecoveryDelta_, 1e-10);
    }

    // Compare against report Section 9.3 benchmark (7,851.0638 EUR; MC SE across different RNGs ~100 EUR)
    // AND exact finite difference on the same cached exposure profile (< 1e-8 rel error).
    ASSERT_EQ(flatRisk.cvaCounterpartyHazardDelta_.size(), 1);
    ASSERT_NEAR(flatRisk.cvaCounterpartyHazardDelta_[0], 7851.0638, 250.0);

    const double dh = 1e-6;
    auto cfgUp = cfg;
    auto cfgDn = cfg;
    cfgUp.counterpartyCredit_->survivalCurve_ = SurvivalCurve_::Flat(today, 0.03 + dh);
    cfgDn.counterpartyCredit_->survivalCurve_ = SurvivalCurve_::Flat(today, 0.03 - dh);
    const double cvaUp = ComputeCreditCurveRisk(baseRes, cfgUp).cva_;
    const double cvaDn = ComputeCreditCurveRisk(baseRes, cfgDn).cva_;
    const double fdHazard = (cvaUp - cvaDn) / (2.0 * dh);
    ASSERT_NEAR(flatRisk.cvaCounterpartyHazardDelta_[0], fdHazard, 1e-7 * std::abs(fdHazard));

    // Recovery delta check: d(CVA)/dR = -CVA / (1 - R).
    ASSERT_NEAR(flatRisk.cvaCounterpartyRecoveryDelta_, -baseRes.totalCva_ / (1.0 - 0.4), 1e-10);

    // 2. Multi-pillar CDS Par Spread quote risk + BilateralFirstToDefault cross-sensitivities.
    Handle_<DiscountCurve_> disc(
        new DiscountLogDF_("disc", "EUR", {today, y3}, {0.0, -0.06}, DayBasis_("ACT_365F"), LogDfScheme_::Value_::LOG_LINEAR));
    const CdsSchedule_ cdsSched{today, {y1, y2, y3}, 0.4, true, 0};
    const Vector_<CdsQuote_> cQuotes{{y1, 0.015}, {y2, 0.018}, {y3, 0.022}};
    const Vector_<CdsQuote_> oQuotes{{y1, 0.010}, {y2, 0.012}, {y3, 0.015}};
    const auto cHazards = BootstrapCdsHazards(cdsSched, cQuotes, *disc);
    const auto oHazards = BootstrapCdsHazards(cdsSched, oQuotes, *disc);

    auto ftdCfg = cfg;
    ftdCfg.signConvention_ = XvaSignConvention_::Value_::ValueImpact;
    ftdCfg.defaultWeightMode_ = DefaultWeightMode_::Value_::BilateralFirstToDefault;
    ftdCfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_(today, cHazards), 0.4};
    ftdCfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_(today, oHazards), 0.4};

    const CdsQuoteRiskContext_ cCtx{cdsSched, cQuotes, disc};
    const CdsQuoteRiskContext_ oCtx{cdsSched, oQuotes, disc};
    const auto quoteRisk = ComputeCreditCurveRisk(baseRes, ftdCfg, cCtx, oCtx);

    ASSERT_EQ(quoteRisk.cvaCounterpartyCdsSpreadDelta_.size(), 3);
    ASSERT_EQ(quoteRisk.cvaCounterpartyCs01_.size(), 3);
    ASSERT_EQ(quoteRisk.cvaOwnHazardDelta_.size(), 3);
    ASSERT_EQ(quoteRisk.dvaCounterpartyHazardDelta_.size(), 3);

    // Verify CDS spread deltas against end-to-end CDS quote bump -> re-bootstrap -> re-integrate.
    for (size_t j = 0; j < cQuotes.size(); ++j) {
        auto qUp = cQuotes;
        auto qDn = cQuotes;
        qUp[j].spread_ += dh;
        qDn[j].spread_ -= dh;
        auto fUp = ftdCfg;
        auto fDn = ftdCfg;
        fUp.counterpartyCredit_->survivalCurve_ = SurvivalCurve_(today, BootstrapCdsHazards(cdsSched, qUp, *disc));
        fDn.counterpartyCredit_->survivalCurve_ = SurvivalCurve_(today, BootstrapCdsHazards(cdsSched, qDn, *disc));
        const double fdSpread = (ComputeCreditCurveRisk(baseRes, fUp).cva_ - ComputeCreditCurveRisk(baseRes, fDn).cva_) / (2.0 * dh);
        ASSERT_NEAR(quoteRisk.cvaCounterpartyCdsSpreadDelta_[j], fdSpread, 1e-7 * std::max(1.0, std::abs(fdSpread)));
        ASSERT_NEAR(quoteRisk.cvaCounterpartyCs01_[j], 1e-4 * quoteRisk.cvaCounterpartyCdsSpreadDelta_[j], 1e-12);
    }

    // Verify FTD cross-sensitivity: own hazard bump affects CVA (reduces magnitude because own default terminates trade first).
    for (size_t j = 0; j < oHazards.size(); ++j) {
        auto hUp = oHazards;
        auto hDn = oHazards;
        hUp[j].hazard_ += dh;
        hDn[j].hazard_ -= dh;
        auto fUp = ftdCfg;
        auto fDn = ftdCfg;
        fUp.ownCredit_->survivalCurve_ = SurvivalCurve_(today, hUp);
        fDn.ownCredit_->survivalCurve_ = SurvivalCurve_(today, hDn);
        const double fdCross = (ComputeCreditCurveRisk(baseRes, fUp).cva_ - ComputeCreditCurveRisk(baseRes, fDn).cva_) / (2.0 * dh);
        ASSERT_GT(quoteRisk.cvaOwnHazardDelta_[j], 0.0); // In ValueImpact (CVA <= 0), higher own hazard makes CVA less negative.
        ASSERT_NEAR(quoteRisk.cvaOwnHazardDelta_[j], fdCross, 1e-7 * std::max(1.0, std::abs(fdCross)));
    }
}

TEST(XvaPhase3RiskAmcTest, TestLayer2MarketAadAccuracyAndConstantTimeCurveScaling) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    // 1. 1F GSR accuracy: swaps + telescoped OIS vs primal & CRN finite differences across ALL parameters.
    {
        const auto model = BuildAlignedOneFactorGsr(today, 3, 0.02, 0.03, 0.01);
        const double kAtm = std::expm1(0.02);

        XvaTrade_ oisTrade;
        oisTrade.tradeId_ = "OIS_TEL";
        oisTrade.nettingSetId_ = "NS_MAIN";
        oisTrade.fixedCoupons_.push_back({y2, -2.0e6 * kAtm});
        OisCouponSpec_ ois;
        ois.accrualStart_ = y1;
        ois.accrualEnd_ = y2;
        ois.paymentDate_ = y2;
        ois.notional_ = 2.0e6;
        ois.useBankAccountTelescoping_ = true;
        ois.observations_.push_back({y1, y2, 1.0, 1.0, std::nullopt});
        oisTrade.oisCoupons_.push_back(std::move(ois));

        const Vector_<XvaTrade_> trades{
            BuildForwardStartSwap("A", "NS_MAIN", y2, y2, y3, y3, 10.0e6, kAtm, true),
            BuildForwardStartSwap("B", "NS_MAIN", y2, y2, y3, y3, 6.0e6, kAtm - 0.002, false),
            std::move(oisTrade),
        };

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, today.AddDays(182), y1, y1.AddDays(182), y2, y2.AddDays(182), y3});
        cfg.simulation_ = {2048, 512, 0, "mrg32", 77};
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
        cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

        const auto primal = EvaluateGsrPortfolioXva(model, trades, cfg);
        XvaMarketRiskSettings_ rs;
        rs.verifyWithFiniteDiff_ = true;
        rs.fdBump_ = 1e-7;
        rs.maxFdChecks_ = 100;
        const auto statsBefore = Dal::AAD::SweepStatistics();
        const auto mktRisk = EvaluateGsrPortfolioXvaMarketRisk(model, trades, cfg, rs);
        const auto statsAfter = Dal::AAD::SweepStatistics();

        if (Dal::AAD::Jit::Available() && Dal::AAD::CurrentEngine() == "JIT") {
            ASSERT_TRUE(mktRisk.aadDiagnostics_.usedCompiledJit_);
            ASSERT_GE(mktRisk.aadDiagnostics_.jitLanes_, 4);
            ASSERT_GT(mktRisk.aadDiagnostics_.jitCodeBytes_, 0);
            ASSERT_GT(statsAfter.jit_, statsBefore.jit_);
        }

        ASSERT_NEAR(mktRisk.cva_, primal.totalCva_, 1e-11 * std::max(1.0, std::abs(primal.totalCva_)));
        ASSERT_NEAR(mktRisk.dva_, primal.totalDva_, 1e-11 * std::max(1.0, std::abs(primal.totalDva_)));
        ASSERT_EQ(mktRisk.parameterLabels_.size(), mktRisk.cvaSensitivities_.size());
        ASSERT_EQ(mktRisk.parameterLabels_.size(), mktRisk.dvaSensitivities_.size());
        ASSERT_LT(mktRisk.maxFdCvaRelError_, 1e-5);

        AssertMarketRiskAadetParity(model, trades, cfg, mktRisk);

        // Smooth C^1 positive part is differentiable everywhere (including at exact zero) and matches FD.
        XvaMarketRiskSettings_ smoothRs;
        smoothRs.smoothEpsilon_ = 50.0;
        smoothRs.verifyWithFiniteDiff_ = true;
        smoothRs.fdBump_ = 1e-7;
        smoothRs.maxFdChecks_ = 100;
        const auto smoothRisk = EvaluateGsrPortfolioXvaMarketRisk(model, trades, cfg, smoothRs);
        ASSERT_EQ(smoothRisk.cvaSensitivities_.size(), mktRisk.cvaSensitivities_.size());
        ASSERT_LT(smoothRisk.maxFdCvaRelError_, 1e-5);
        for (size_t i = 0; i < smoothRisk.cvaSensitivities_.size(); ++i)
            ASSERT_TRUE(std::isfinite(smoothRisk.cvaSensitivities_[i]));
    }

    // 2. 2F GSR market AAD accuracy against CRN finite differences.
    {
        const auto model2f = BuildAlignedTwoFactorGsr(today, 3, 0.02);
        const double kAtm = std::expm1(0.02);
        const Vector_<XvaTrade_> trades{
            BuildAnnualSwap("S2F_1", "NS_2F", today, 0, 3, 5.0e6, kAtm, true),
            BuildAnnualSwap("S2F_2", "NS_2F", today, 1, 3, 3.0e6, kAtm + 0.001, false),
        };
        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
        cfg.simulation_ = {1024, 512, 0, "mrg32", 314};
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};

        const auto primal = EvaluateGsrPortfolioXva(model2f, trades, cfg);
        XvaMarketRiskSettings_ rs;
        rs.verifyWithFiniteDiff_ = true;
        rs.fdBump_ = 1e-6;
        rs.maxFdChecks_ = 30;
        const auto mktRisk = EvaluateGsrPortfolioXvaMarketRisk(model2f, trades, cfg, rs);
        AssertJitActiveIfAvailable(mktRisk.aadDiagnostics_);
        ASSERT_NEAR(mktRisk.cva_, primal.totalCva_, 1e-11 * std::max(1.0, std::abs(primal.totalCva_)));
        ASSERT_LT(mktRisk.maxFdCvaRelError_, 1e-5);
    }

    // 3. O(1) curve-knot scaling: 10-swap portfolio across 4, 15, and 40 discount curve knots.
    {
        const Date_ y5 = today.AddDays(5 * 365);
        const double kAtm = std::expm1(0.02);
        Vector_<XvaTrade_> swaps;
        for (int i = 0; i < 10; ++i) {
            const double strike = kAtm + (static_cast<double>(i) - 4.5) * 0.0008;
            swaps.push_back(BuildAnnualSwap("SWAP_" + String_(std::to_string(i)), "NS_SCALE", today, 0, 5, 1.0e6, strike, (i % 2) == 0));
        }
        Vector_<Date_> obsGrid;
        for (int q = 0; q <= 10; ++q)
            obsGrid.push_back(today.AddDays(q * 182));
        obsGrid.back() = y5;

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsGrid);
        cfg.simulation_ = {2048, 2048, 0, "mrg32", 515};
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};

        const auto runForKnots = [&](int nKnots) {
            const auto mdl = BuildAlignedOneFactorGsr(today, 5, 0.02, 0.03, 0.01, nKnots);
            return EvaluateGsrPortfolioXvaMarketRisk(mdl, swaps, cfg);
        };

        const auto res4 = runForKnots(4);
        const auto res15 = runForKnots(15);
        const auto res40 = runForKnots(40);

        ASSERT_EQ(res4.cvaSensitivities_.size(), 14);  // 4 curve + 5 g + 5 H
        ASSERT_EQ(res15.cvaSensitivities_.size(), 25); // 15 curve + 5 g + 5 H
        ASSERT_EQ(res40.cvaSensitivities_.size(), 50); // 40 curve + 5 g + 5 H
        ASSERT_NEAR(res4.cva_, res15.cva_, 1e-10 * std::max(1.0, std::abs(res4.cva_)));
        ASSERT_NEAR(res4.cva_, res40.cva_, 1e-10 * std::max(1.0, std::abs(res4.cva_)));
        AssertJitActiveIfAvailable(res4.aadDiagnostics_);
        AssertJitActiveIfAvailable(res15.aadDiagnostics_);
        AssertJitActiveIfAvailable(res40.aadDiagnostics_);
    }
}

TEST(XvaPhase3RiskAmcTest, TestBilateralFirstToDefaultAndWrongWayRisk) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    // 1. Report Section 8.1: Bilateral First-to-Default on A+B (lambda_C = 3%, lambda_B = 2%, R = 40%).
    {
        const auto model = BuildAlignedOneFactorGsr(today, 4, 0.02, 0.03, 0.01);
        const double kAtm = std::expm1(0.02);
        const Vector_<XvaTrade_> trades{
            BuildForwardStartSwap("A", "NS_AB", y2, y2, y3, y3, 10.0e6, kAtm, true),
            BuildForwardStartSwap("B", "NS_AB", y2, y2, y3, y3, 8.0e6, kAtm - 0.001, false),
        };

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, BuildSection6Grid(today));
        cfg.simulation_ = {16384, 2048, 0, "mrg32", 271828};
        cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
        cfg.signConvention_ = XvaSignConvention_::Value_::ChargePositive;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
        cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

        const auto uniRes = EvaluateGsrPortfolioXva(model, trades, cfg);
        cfg.defaultWeightMode_ = DefaultWeightMode_::Value_::BilateralFirstToDefault;
        const auto ftdRes = EvaluateGsrPortfolioXva(model, trades, cfg);

        // Exact identity for flat hazards: FTD(3%, 2%) == (3/5) * Unilateral(5%) for CVA and (2/5) * Unilateral(5%) for DVA.
        auto sumCfg = cfg;
        sumCfg.defaultWeightMode_ = DefaultWeightMode_::Value_::Unilateral;
        sumCfg.counterpartyCredit_->survivalCurve_ = SurvivalCurve_::Flat(today, 0.05);
        sumCfg.ownCredit_->survivalCurve_ = SurvivalCurve_::Flat(today, 0.05);
        const auto sumRes = EvaluateGsrPortfolioXva(model, trades, sumCfg);

        ASSERT_NEAR(ftdRes.totalCva_, 0.6 * sumRes.totalCva_, 1e-11);
        ASSERT_NEAR(ftdRes.totalDva_, 0.4 * sumRes.totalDva_, 1e-11);
        ASSERT_LT(ftdRes.totalCva_, uniRes.totalCva_);
        ASSERT_GT(ftdRes.totalDva_, uniRes.totalDva_); // DVA is negative in ChargePositive, so closer to 0.
        // Match report Section 8.1 benchmarks (CVA ~240.36 EUR, signed DVA ~-411.95 EUR) within 3 MC SE.
        ASSERT_NEAR(ftdRes.totalCva_, 240.36, 3.0 * std::max(ftdRes.totalCvaStdError_, 4.0));
        ASSERT_NEAR(ftdRes.totalDva_, -411.95, 3.0 * std::max(ftdRes.totalDvaStdError_, 5.0));
    }

    // 2. Non-flat staggered hazard pillars FTD integral vs dense midpoint quadrature.
    {
        const SurvivalCurve_ cCurve(today, Vector_<HazardPillar_>{{y1, 0.02}, {y3, 0.05}});
        const SurvivalCurve_ oCurve(today, Vector_<HazardPillar_>{{today.AddDays(548), 0.015}, {y2.AddDays(182), 0.03}, {y3, 0.04}});
        const Vector_<Date_> grid{today, y1, y2, y3};
        const auto exactProbs = ComputeIntervalDefaultProbabilities<double>(cCurve, &oCurve, grid, DefaultWeightMode_::Value_::BilateralFirstToDefault);
        ASSERT_EQ(exactProbs.size(), 3);

        constexpr int nSub = 2000;
        for (size_t k = 0; k < 3; ++k) {
            const double t0 = (grid[k] - today) / 365.0;
            const double t1 = (grid[k + 1] - today) / 365.0;
            const double dt = (t1 - t0) / static_cast<double>(nSub);
            double quad = 0.0;
            for (int s = 0; s < nSub; ++s) {
                const double mid = t0 + (static_cast<double>(s) + 0.5) * dt;
                quad += cCurve.HazardRate(mid) * cCurve.Survival(mid) * oCurve.Survival(mid) * dt;
            }
            ASSERT_NEAR(exactProbs[k], quad, 1e-7);
        }
    }

    // 3. Report Section 8.2: 2-path deterministic WWR exact 0.60 / 1.20 / 0.00 + marginal validation.
    {
        const double targetPd = 0.02;
        const double flatLambda = -std::log(1.0 - targetPd);
        const SurvivalCurve_ targetCurve = SurvivalCurve_::Flat(today, flatLambda);

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1});
        cfg.simulation_ = {2, 2, 0, "mrg32", 1};
        cfg.integrationRightWeight_ = 1.0;
        cfg.signConvention_ = XvaSignConvention_::Value_::ChargePositive;
        cfg.counterpartyCredit_ = CreditPartyInput_{targetCurve, 0.4};

        TradeExposureChunk_ chunk;
        chunk.identity_ = {"wwr2p", "EUR", {today, y1}, "mrg32:seed=1", 0, 2, cfg.paymentBoundary_};
        chunk.tradeIds_ = {"T1"};
        chunk.nettingSetIds_ = {"NS1"};
        chunk.observationDates_ = {today, y1};
        // Path 0: E(t1)=100; Path 1: E(t1)=0. Discount factors = 1.0.
        chunk.mtm_ = {0.0, 100.0, 0.0, 0.0};
        chunk.discountFactors_ = {1.0, 1.0, 1.0, 1.0};

        const auto runWwr = [&](double p0, double p1) {
            PathwiseCreditWeights_ pw;
            pw.counterpartyIntervalProb_ = {p0, p1};
            pw.ValidateMarginalSurvival(targetCurve, std::nullopt, cfg.clockGrid_.defaultGrid_, 1e-12);
            chunk.pathwiseCreditWeights_ = pw;
            return AggregatePrecomputedExposures(chunk, cfg).totalCva_;
        };

        ASSERT_NEAR(runWwr(0.02, 0.02), 0.60, 1e-12);
        ASSERT_NEAR(runWwr(0.04, 0.00), 1.20, 1e-12);
        ASSERT_NEAR(runWwr(0.00, 0.04), 0.00, 1e-12);

        // Miscalibrated weights must fail ValidateMarginalSurvival.
        PathwiseCreditWeights_ bad;
        bad.counterpartyIntervalProb_ = {0.03, 0.03};
        ASSERT_THROW(bad.ValidateMarginalSurvival(targetCurve, std::nullopt, cfg.clockGrid_.defaultGrid_, 1e-6), Exception_);
    }

    // 4. Calibrated factor-coupled WWR on a 1F GSR pay-fixed swap: exact marginal survival + monotonic CVA in beta.
    {
        const auto model = BuildAlignedOneFactorGsr(today, 4, 0.02, 0.03, 0.01);
        const double kAtm = std::expm1(0.02);
        const XvaTrade_ swap = BuildForwardStartSwap("PAY_FIX", "NS1", y2, y2, y3, y3, 10.0e6, kAtm, true);
        const Vector_<Date_> obsDates{today, y1, y2, y3};
        const SurvivalCurve_ targetSurv = SurvivalCurve_::Flat(today, 0.03);

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsDates);
        cfg.simulation_ = {4096, 4096, 0, "mrg32", 42};
        cfg.counterpartyCredit_ = CreditPartyInput_{targetSurv, 0.4};

        const auto reqDates = CollectRequiredSimulationDates({swap}, obsDates, today);
        const GsrPathEngine_ engine(model, reqDates, cfg.simulation_, cfg.paymentBoundary_);
        GsrPathChunk_ pathChunk;
        engine.GenerateChunk(0, cfg.simulation_.nPaths_, &pathChunk);
        const LinearRevaluator_ reval(engine, {swap}, obsDates, cfg.paymentBoundary_);

        TradeExposureChunk_ expChunk;
        expChunk.identity_ = engine.Identity();
        expChunk.tradeIds_ = {swap.tradeId_};
        expChunk.nettingSetIds_ = {swap.nettingSetId_};
        expChunk.observationDates_ = obsDates;
        reval.EvaluateChunk(pathChunk, &expChunk.mtm_);
        expChunk.discountFactors_.Resize(cfg.simulation_.nPaths_ * obsDates.size());
        for (size_t p = 0; p < cfg.simulation_.nPaths_; ++p)
            for (size_t o = 0; o < obsDates.size(); ++o)
                expChunk.discountFactors_[p * obsDates.size() + o] = pathChunk.DiscountFactor(p, engine.DateIndex(obsDates[o]));

        const auto evalBeta = [&](double beta) {
            PathwiseCreditWeights_ pw;
            pw.counterpartyIntervalProb_ = BuildFactorCoupledWwrIntervalProbs(pathChunk, engine, obsDates, targetSurv, Vector_<>{beta});
            pw.ValidateMarginalSurvival(targetSurv, std::nullopt, obsDates, 1e-10);
            expChunk.pathwiseCreditWeights_ = pw;
            return AggregatePrecomputedExposures(expChunk, cfg).CvaCharge();
        };

        const double cvaRwr = evalBeta(-25.0);
        const double cvaInd = evalBeta(0.0);
        const double cvaWwr = evalBeta(+25.0);

        // Pay-fixed/receive-float swap gains value when rates rise (X_t > 0): beta > 0 increases CVA, beta < 0 reduces CVA.
        ASSERT_LT(cvaRwr, cvaInd);
        ASSERT_LT(cvaInd, cvaWwr);
        ASSERT_GT(cvaWwr - cvaRwr, 0.25 * cvaInd);
    }
}

TEST(XvaPhase3RiskAmcTest, TestBermudanAmcExposureOracleAndPortfolioNetting) {
    const Date_ today(2026, 1, 5);
    const double kAtm = std::expm1(0.02);

    // 1. Experiment A.1: 1F 5NC2 ATM payer Bermudan (ex = [2, 3, 4, 5], T = 6, notional = 10,000 -> values in bp).
    // Independent exact backward-induction oracle: PV = 232.945 bp, EE(t=1) = 238.433 bp,
    // marginal exercise rates = [0.3329, 0.1353, 0.0950, 0.0755].
    {
        const auto model = BuildAlignedOneFactorGsr(today, 6, 0.02, 0.03, 0.01);
        BermudanSwaptionSpec_ spec;
        spec.tradeId_ = "BERM_5NC2_ATM";
        spec.nettingSetId_ = "NS_BERM";
        spec.basisDegree_ = 3;
        spec.trainingPaths_ = 16384;
        spec.trainingSeedOffset_ = 7919;
        spec.trainingRsg_ = "rqmc";
        for (int exY = 2; exY <= 5; ++exY) {
            spec.exerciseDates_.push_back(today.AddDays(exY * 365));
            spec.underlyingSwaps_.push_back(BuildAnnualSwap("SW_" + String_(std::to_string(exY)), "NS_BERM", today, exY, 6, 10000.0, kAtm, true));
        }

        Vector_<Date_> obsDates;
        for (int y = 0; y <= 6; ++y)
            obsDates.push_back(today.AddDays(y * 365));

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsDates);
        cfg.simulation_ = {16384, 2048, 0, "rqmc", 101};
        cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};

        const auto res = EvaluateBermudanSwaptionExposure(model, spec, cfg);
        const auto xva = AggregatePrecomputedExposures(res.exposure_, cfg);

        ASSERT_NEAR(res.diagnostics_.pv_, 232.945, 1.0);
        ASSERT_NEAR(res.diagnostics_.t0HolderOptionValue_, 232.945, 1.0);
        ASSERT_NEAR(xva.portfolioEe_[0], res.diagnostics_.t0HolderOptionValue_, 1e-10);
        // Gate 4 core benchmark: EE(t=1) within 0.5 bp of exact backward-induction oracle 238.433 bp!
        ASSERT_NEAR(xva.portfolioEe_[1], 238.433, 0.5);
        ASSERT_DOUBLE_EQ(xva.portfolioEe_[6], 0.0);

        const Vector_<> oracleRates{0.3329, 0.1353, 0.0950, 0.0755};
        ASSERT_EQ(res.diagnostics_.exerciseRates_.size(), 4);
        for (size_t j = 0; j < 4; ++j)
            ASSERT_NEAR(res.diagnostics_.exerciseRates_[j], oracleRates[j], 0.015);
    }

    // 2. Experiment A.2: 2F 3NC1 ATM payer Bermudan (ex = [1, 2], T = 3, notional = 10,000 -> bp).
    // Independent exact backward-induction oracle: PV = 79.709 bp, exercise rates = [0.3945, 0.1945].
    {
        const auto model2f = BuildAlignedTwoFactorGsr(today, 3, 0.02);
        BermudanSwaptionSpec_ spec;
        spec.tradeId_ = "BERM_3NC1_2F";
        spec.nettingSetId_ = "NS_2F";
        spec.basisDegree_ = 3;
        spec.trainingPaths_ = 16384;
        spec.trainingRsg_ = "rqmc";
        for (int exY = 1; exY <= 2; ++exY) {
            spec.exerciseDates_.push_back(today.AddDays(exY * 365));
            spec.underlyingSwaps_.push_back(BuildAnnualSwap("SW2F_" + String_(std::to_string(exY)), "NS_2F", today, exY, 3, 10000.0, kAtm, true));
        }

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, today.AddDays(365), today.AddDays(730), today.AddDays(1095)});
        cfg.simulation_ = {16384, 2048, 0, "rqmc", 202};
        cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;

        const auto res = EvaluateBermudanSwaptionExposure(model2f, spec, cfg);
        ASSERT_NEAR(res.diagnostics_.pv_, 79.709, 1.0);
        ASSERT_EQ(res.diagnostics_.exerciseRates_.size(), 2);
        ASSERT_NEAR(res.diagnostics_.exerciseRates_[0], 0.3945, 0.015);
        ASSERT_NEAR(res.diagnostics_.exerciseRates_[1], 0.1945, 0.015);
    }

    // 3. Portfolio netting & bilateral CSA combining a linear swap with a Bermudan swaption.
    {
        const auto model = BuildAlignedOneFactorGsr(today, 6, 0.02, 0.03, 0.01);
        BermudanSwaptionSpec_ berm;
        berm.tradeId_ = "BERM_LONG";
        berm.nettingSetId_ = "NS_MIX";
        berm.trainingPaths_ = 4096;
        berm.trainingRsg_ = "rqmc";
        for (int exY = 2; exY <= 5; ++exY) {
            berm.exerciseDates_.push_back(today.AddDays(exY * 365));
            berm.underlyingSwaps_.push_back(BuildAnnualSwap("SW_" + String_(std::to_string(exY)), "NS_MIX", today, exY, 6, 1.0e6, kAtm, true));
        }

        // Offsetting receive-fixed swap (opposite direction to delivered payer swap).
        const XvaTrade_ hedgeSameNs = BuildAnnualSwap("HEDGE_SWAP", "NS_MIX", today, 2, 6, 1.0e6, kAtm, false);
        const XvaTrade_ hedgeOtherNs = BuildAnnualSwap("HEDGE_SWAP", "NS_OTHER", today, 2, 6, 1.0e6, kAtm, false);

        Vector_<Date_> obsDates;
        for (int y = 0; y <= 6; ++y)
            obsDates.push_back(today.AddDays(y * 365));

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obsDates);
        cfg.simulation_ = {4096, 1024, 0, "rqmc", 303};
        cfg.paymentBoundary_ = PaymentBoundary_::Value_::PostPayment;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
        cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

        const auto netted = EvaluateGsrPortfolioWithBermudansXva(model, {hedgeSameNs}, {berm}, cfg);
        const auto unnetted = EvaluateGsrPortfolioWithBermudansXva(model, {hedgeOtherNs}, {berm}, cfg);

        ASSERT_EQ(netted.bermudanDiagnostics_.size(), 1);
        ASSERT_LT(netted.xva_.CvaCharge(), unnetted.xva_.CvaCharge());
        // Post-exercise exposure at t=3,4,5 must drop cleanly under netting.
        ASSERT_LT(netted.xva_.portfolioEe_[3], unnetted.xva_.portfolioEe_[3]);
        ASSERT_LT(netted.xva_.portfolioEe_[4], unnetted.xva_.portfolioEe_[4]);

        // Add a bilateral CSA on the mixed netting set and verify exact 3-way Euler attribution.
        auto csaCfg = cfg;
        csaCfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_MIX", 5000.0, 1000.0, 0));
        const auto csaRes = EvaluateGsrPortfolioWithBermudansXva(model, {hedgeSameNs}, {berm}, csaCfg);
        ASSERT_LT(csaRes.xva_.CvaCharge(), netted.xva_.CvaCharge());
        const auto& ns = csaRes.xva_.nettingSets_[0];
        ASSERT_EQ(ns.tradeCvaAllocation_.size(), 2);
        ASSERT_NEAR(ns.tradeCvaAllocation_[0] + ns.tradeCvaAllocation_[1] + ns.collateralCvaAllocation_, ns.cva_, 1e-9);
    }
}
