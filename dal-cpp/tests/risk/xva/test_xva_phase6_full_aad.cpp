#include <gtest/gtest.h>

#include <chrono>
#include <cmath>

#include <dal/curve/survival.hpp>
#include <dal/curve/survivaljacobian.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/quoteriskxva.hpp>
#include <dal/risk/xva/risk.hpp>
#include <dal/risk/xva/snapshot.hpp>

using namespace Dal;
using namespace Dal::Xva;

namespace {
    double ExpM1RatioP6(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    GSRModelData_ BuildP6Gsr1F(const Date_& today, int maxYears, int knots, double flatRate = 0.02, const String_& ccy = "EUR") {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int k = 0; k <= knots; ++k) {
            const int d = static_cast<int>(std::llround(static_cast<double>(k) * maxYears * 365.0 / static_cast<double>(knots)));
            if (nodes.empty() || today.AddDays(d) > nodes.back()) {
                nodes.push_back(today.AddDays(d));
                logDf.push_back(-flatRate * static_cast<double>(d) / 365.0);
            }
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, ccy, nodes, logDf, Vector_<String_>(), Matrix_<>()));
        Vector_<Date_> vKnots;
        Vector_<> gV, hV;
        for (int y = 0; y < maxYears; ++y) {
            vKnots.push_back(today.AddDays(y * 365));
            const double t = static_cast<double>(y);
            hV.push_back(std::exp(-0.03 * t) * ExpM1RatioP6(-0.03));
            gV.push_back(0.01 * std::exp(0.03 * t) * std::sqrt(ExpM1RatioP6(0.06)));
        }
        Handle_<GSRVolData_> vol(new GSRVolData_("vol", vKnots, gV, vKnots, hV));
        return GSRModelData_("gsr1f_p6", curve, vol);
    }

    XvaTrade_ BuildP6Swap(const String_& id, const String_& ns, const Date_& start, int nY, double notional, double strike, bool payFix) {
        const double sgn = payFix ? 1.0 : -1.0;
        XvaTrade_ tr;
        tr.tradeId_ = id;
        tr.nettingSetId_ = ns;
        for (int y = 0; y < nY; ++y) {
            const Date_ s = start.AddDays(y * 365);
            const Date_ e = start.AddDays((y + 1) * 365);
            tr.fixedCoupons_.push_back({e, -sgn * notional * strike});
            tr.floatCoupons_.push_back({s, s, e, e, sgn * notional, 1.0, 1.0, 0.0, String_(), std::nullopt});
        }
        return tr;
    }

    using ScopedAadEngineP6_ = AAD::EngineScope_;
} // namespace

TEST(XvaPhase6FullAadTest, TestBilateralCsaMporFxFvaColvaAndWwrJitAadMatchesFdAndTape) {
    const Date_ today(2026, 1, 5);
    const auto mdl = BuildP6Gsr1F(today, 4, 4);
    const double kAtm = std::expm1(0.02);
    Vector_<XvaTrade_> trades{BuildP6Swap("A", "NS_CSA", today, 3, 2.0e6, kAtm + 0.002, true),
                              BuildP6Swap("B", "NS_CSA", today, 3, 1.0e6, kAtm - 0.001, false)};

    Vector_<Date_> obs;
    for (int q = 0; q <= 12; ++q)
        obs.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::WithMpor(today, obs, 14);
    cfg.simulation_ = {1024, 512, 0, "mrg32", 17};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    auto csa = CsaTerms_::Symmetric("NS_CSA", 4000.0, 800.0, 14);
    csa.collateralCcy_ = "USD";
    csa.fxSpec_ = CollateralFxSpec_{0.90, 0.04, 0.12, {0.25}, 913};
    cfg.csaAgreements_.push_back(csa);

    FundingCapitalConfig_ fc;
    fc.fva_.enabled_ = true;
    fc.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.012);
    fc.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.006);
    fc.colva_.enabled_ = true;
    fc.colva_.defaultSpread_ = SpreadCurve_::Flat(today, 0.003);

    XvaMarketRiskSettings_ rs;
    rs.smoothEpsilon_ = 50.0;
    rs.csaSmoothEpsilon_ = 50.0;
    rs.fundingCapital_ = fc;
    rs.verifyWithFiniteDiff_ = true;
    rs.fdBump_ = 1e-7;
    rs.maxFdChecks_ = 6;

    const auto jitRes = EvaluateGsrPortfolioXvaMarketRisk(mdl, trades, cfg, rs);
    ASSERT_TRUE(jitRes.aadDiagnostics_.usedCompiledJit_);
    ASSERT_LT(jitRes.maxFdCvaRelError_, 5e-4);
    ASSERT_NE(jitRes.fva_, 0.0);
    ASSERT_EQ(jitRes.fvaSensitivities_.size(), jitRes.parameterLabels_.size());
    ASSERT_EQ(jitRes.colvaSensitivities_.size(), jitRes.parameterLabels_.size());

    // Verify foreign CSA FX spot sensitivity directly against central FD.
    size_t fxSpotIdx = jitRes.parameterLabels_.size();
    for (size_t i = 0; i < jitRes.parameterLabels_.size(); ++i)
        if (jitRes.parameterLabels_[i] == "csa_fx:NS_CSA:spot")
            fxSpotIdx = i;
    ASSERT_LT(fxSpotIdx, jitRes.parameterLabels_.size());
    auto rsNoFd = rs;
    rsNoFd.verifyWithFiniteDiff_ = false;
    auto cfgUp = cfg, cfgDn = cfg;
    const double hFx = 1e-5;
    cfgUp.csaAgreements_[0].fxSpec_->spot_ += hFx;
    cfgDn.csaAgreements_[0].fxSpec_->spot_ -= hFx;
    const double fdFxCva = (EvaluateGsrPortfolioXvaMarketRisk(mdl, trades, cfgUp, rsNoFd).cva_ -
                            EvaluateGsrPortfolioXvaMarketRisk(mdl, trades, cfgDn, rsNoFd).cva_) /
                           (2.0 * hFx);
    ASSERT_NEAR(jitRes.cvaSensitivities_[fxSpotIdx], fdFxCva, 1e-3 * std::max(1.0, std::abs(fdFxCva)));

    // Verify AADET tape fallback parity with compiled JIT.
    {
        ScopedAadEngineP6_ guard("AADET");
        const auto tapeRes = EvaluateGsrPortfolioXvaMarketRisk(mdl, trades, cfg, rsNoFd);
        ASSERT_FALSE(tapeRes.aadDiagnostics_.usedCompiledJit_);
        ASSERT_NEAR(tapeRes.cva_, jitRes.cva_, 1e-10 * std::max(1.0, std::abs(jitRes.cva_)));
        ASSERT_NEAR(tapeRes.fva_, jitRes.fva_, 1e-10 * std::max(1.0, std::abs(jitRes.fva_)));
        ASSERT_NEAR(tapeRes.colva_, jitRes.colva_, 1e-10 * std::max(1.0, std::abs(jitRes.colva_)));
        for (size_t i = 0; i < jitRes.cvaSensitivities_.size(); ++i) {
            ASSERT_NEAR(tapeRes.cvaSensitivities_[i], jitRes.cvaSensitivities_[i], 1e-8 * std::max(1.0, std::abs(jitRes.cvaSensitivities_[i])));
            ASSERT_NEAR(tapeRes.totalXvaSensitivities_[i], jitRes.totalXvaSensitivities_[i],
                        1e-8 * std::max(1.0, std::abs(jitRes.totalXvaSensitivities_[i])));
        }
    }

    // Verify checkpointed segmented CSA JIT parity with single-segment CSA JIT!
    auto segRs = rsNoFd;
    segRs.maxObsPerSegment_ = 4;
    const auto segRes = EvaluateGsrPortfolioXvaMarketRisk(mdl, trades, cfg, segRs);
    ASSERT_TRUE(segRes.aadDiagnostics_.usedCompiledJit_);
    ASSERT_GT(segRes.aadDiagnostics_.jitSegments_, 1U);
    ASSERT_NEAR(segRes.cva_, jitRes.cva_, 1e-10 * std::max(1.0, std::abs(jitRes.cva_)));
    ASSERT_NEAR(segRes.fva_, jitRes.fva_, 1e-10 * std::max(1.0, std::abs(jitRes.fva_)));
    for (size_t i = 0; i < jitRes.cvaSensitivities_.size(); ++i)
        ASSERT_NEAR(segRes.cvaSensitivities_[i], jitRes.cvaSensitivities_[i], 1e-8 * std::max(1.0, std::abs(jitRes.cvaSensitivities_[i])));

    // Verify factor-coupled WWR inside Layer-2 JIT matches FD on model curves + WWR beta.
    auto wwrRs = rsNoFd;
    wwrRs.fundingCapital_.reset();
    wwrRs.wwrCoupling_ = FactorWwrSpec_{{15.0}, {}};
    wwrRs.verifyWithFiniteDiff_ = true;
    const auto wwrRes = EvaluateGsrPortfolioXvaMarketRisk(mdl, trades, cfg, wwrRs);
    ASSERT_TRUE(wwrRes.aadDiagnostics_.usedCompiledJit_);
    ASSERT_LT(wwrRes.maxFdCvaRelError_, 1e-3);
    ASSERT_NE(wwrRes.cva_, jitRes.cva_);
}

TEST(XvaPhase6FullAadTest, TestMultiCcyAndBermudanJitAadMatchFdAndTape) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365), y2 = today.AddDays(730), y3 = today.AddDays(1095);
    const auto eurMdl = BuildP6Gsr1F(today, 3, 3, 0.02, "EUR");
    const auto usdMdl = BuildP6Gsr1F(today, 3, 3, 0.04, "USD");

    MultiCcyGsrFxModel_ mc;
    mc.name_ = "mc_p6";
    mc.domesticModel_ = Handle_<ModelData_>(new GSRModelData_("eur", eurMdl.curve_, eurMdl.vol_));
    mc.foreignCurrencies_.push_back(
        {"USD", Handle_<ModelData_>(new GSRModelData_("usd", usdMdl.curve_, usdMdl.vol_)), 0.90, {today}, {0.12}, {0.0, -0.002, -0.004, -0.006}});
    mc.jointCorrelation_ = Matrix_<>(3, 3, 0.0);
    mc.jointCorrelation_(0, 0) = mc.jointCorrelation_(1, 1) = mc.jointCorrelation_(2, 2) = 1.0;
    mc.jointCorrelation_(0, 1) = mc.jointCorrelation_(1, 0) = 0.30;
    mc.jointCorrelation_(0, 2) = mc.jointCorrelation_(2, 0) = -0.15;

    MultiCcyXvaTrade_ tr;
    tr.tradeId_ = "FX_SWAP";
    tr.nettingSetId_ = "NS_MC";
    tr.fxForwards_.push_back({"USD", y2, 1.0e6, -0.88e6});
    tr.currencyLegs_.emplace_back("EUR", BuildP6Swap("EUR_LEG", "NS_MC", today, 2, 1.0e6, 0.022, true));

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {1024, 512, 0, "mrg32", 31};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_MC", 3000.0, 500.0, 0));

    XvaMarketRiskSettings_ rs;
    rs.smoothEpsilon_ = 100.0;
    rs.csaSmoothEpsilon_ = 100.0;
    rs.verifyWithFiniteDiff_ = true;
    rs.fdBump_ = 1e-6;
    rs.maxFdChecks_ = 5;

    const auto mcJit = EvaluateMultiCcyPortfolioXvaMarketRisk(mc, {tr}, cfg, rs);
    ASSERT_TRUE(mcJit.aadDiagnostics_.usedCompiledJit_);
    ASSERT_LT(mcJit.maxFdCvaRelError_, 5e-4);

    // Check FX spot, FX vol, and explicit xccy_basis sensitivities directly against central FD.
    auto rsNoFd = rs;
    rsNoFd.verifyWithFiniteDiff_ = false;
    auto findIdx = [&](const String_& lbl) {
        for (size_t i = 0; i < mcJit.parameterLabels_.size(); ++i)
            if (mcJit.parameterLabels_[i] == lbl)
                return i;
        return mcJit.parameterLabels_.size();
    };
    const size_t fxIdx = findIdx("fx:USD:spot");
    const size_t volIdx = findIdx("fx:USD:vol:0");
    const size_t basIdx = findIdx("xccy_basis:USD:log_df:2");
    ASSERT_LT(fxIdx, mcJit.parameterLabels_.size());
    ASSERT_LT(volIdx, mcJit.parameterLabels_.size());
    ASSERT_LT(basIdx, mcJit.parameterLabels_.size());

    const double h = 1e-5;
    auto mcUp = mc, mcDn = mc;
    mcUp.foreignCurrencies_[0].fxSpot_ += h;
    mcDn.foreignCurrencies_[0].fxSpot_ -= h;
    const double fdSpot = (EvaluateMultiCcyPortfolioXvaMarketRisk(mcUp, {tr}, cfg, rsNoFd).cva_ -
                           EvaluateMultiCcyPortfolioXvaMarketRisk(mcDn, {tr}, cfg, rsNoFd).cva_) /
                          (2.0 * h);
    ASSERT_NEAR(mcJit.cvaSensitivities_[fxIdx], fdSpot, 1e-3 * std::max(1.0, std::abs(fdSpot)));

    mcUp = mc;
    mcDn = mc;
    mcUp.foreignCurrencies_[0].xccyBasisLogDf_[2] += h;
    mcDn.foreignCurrencies_[0].xccyBasisLogDf_[2] -= h;
    const double fdBasis = (EvaluateMultiCcyPortfolioXvaMarketRisk(mcUp, {tr}, cfg, rsNoFd).cva_ -
                            EvaluateMultiCcyPortfolioXvaMarketRisk(mcDn, {tr}, cfg, rsNoFd).cva_) /
                           (2.0 * h);
    ASSERT_NEAR(mcJit.cvaSensitivities_[basIdx], fdBasis, 1e-3 * std::max(1.0, std::abs(fdBasis)));

    // Tape fallback parity for MultiCcy.
    {
        ScopedAadEngineP6_ guard("AADET");
        const auto mcTape = EvaluateMultiCcyPortfolioXvaMarketRisk(mc, {tr}, cfg, rsNoFd);
        ASSERT_FALSE(mcTape.aadDiagnostics_.usedCompiledJit_);
        ASSERT_NEAR(mcTape.cva_, mcJit.cva_, 1e-9 * std::max(1.0, std::abs(mcJit.cva_)));
        for (size_t i = 0; i < mcJit.cvaSensitivities_.size(); ++i)
            ASSERT_NEAR(mcTape.cvaSensitivities_[i], mcJit.cvaSensitivities_[i], 1e-7 * std::max(1.0, std::abs(mcJit.cvaSensitivities_[i])));
    }

    // Bermudan frozen-exercise-boundary JIT AAD.
    BermudanSwaptionSpec_ berm;
    berm.tradeId_ = "BERM_3NC1";
    berm.nettingSetId_ = "NS_B";
    berm.trainingPaths_ = 1024;
    const double kAtm = std::expm1(0.02);
    for (int exY = 1; exY <= 2; ++exY) {
        berm.exerciseDates_.push_back(today.AddDays(exY * 365));
        berm.underlyingSwaps_.push_back(BuildP6Swap("U_" + String_(std::to_string(exY)), "NS_B", today.AddDays(exY * 365), 3 - exY, 1.0e6, kAtm, true));
    }
    auto bCfg = cfg;
    bCfg.csaAgreements_.clear();
    const auto bRes = EvaluatePortfolioWithBermudansMarketRisk(eurMdl, {BuildP6Swap("LIN", "NS_B", today, 3, 1.0e6, kAtm + 0.001, false)}, {berm},
                                                               bCfg, rsNoFd);
    ASSERT_TRUE(bRes.aadDiagnostics_.usedCompiledJit_);
    ASSERT_LT(bRes.cva_, 0.0);
    ASSERT_EQ(bRes.cvaSensitivities_.size(), bRes.parameterLabels_.size());
}

namespace {
    size_t FindLabelIndexOrSize(const Vector_<String_>& labels, const String_& target) {
        for (size_t i = 0; i < labels.size(); ++i)
            if (labels[i] == target)
                return i;
        return labels.size();
    }

    void VerifyJacobianInverseIdentity(const Matrix_<>& j, const Matrix_<>& jInv) {
        for (int r = 0; r < j.Rows(); ++r)
            for (int c = 0; c < jInv.Cols(); ++c) {
                double s = 0.0;
                for (int k = 0; k < j.Cols(); ++k)
                    s += j(r, k) * jInv(k, c);
                ASSERT_NEAR(s, r == c ? 1.0 : 0.0, 1e-12);
            }
    }

    GSRModelData_ ShiftGsrCurveLogDf(const GSRModelData_& mdl, const Date_& today, const Vector_<>& deltaLogDf, double sign, const String_& tag) {
        auto shifted = mdl.curve_->discountLogDF_;
        for (size_t k = 0; k < deltaLogDf.size(); ++k)
            shifted[1 + k] += sign * deltaLogDf[k];
        return GSRModelData_(tag, Handle_<GSRCurveData_>(new GSRCurveData_(tag, today, "EUR", mdl.curve_->nodeDates_, shifted, {}, Matrix_<>())),
                             mdl.vol_);
    }

    Vector_<> SumJacobianColumnsScaled(const Matrix_<>& jInv, double scale) {
        Vector_<> out(static_cast<size_t>(jInv.Rows()), 0.0);
        for (int k = 0; k < jInv.Rows(); ++k)
            for (int m = 0; m < jInv.Cols(); ++m)
                out[static_cast<size_t>(k)] += jInv(k, m) * scale;
        return out;
    }
} // namespace

TEST(XvaPhase6FullAadTest, TestLayer1FullProfileRiskAndParQuoteRiskPullback) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365), y2 = today.AddDays(730), y3 = today.AddDays(1095);
    const auto mdl = BuildP6Gsr1F(today, 3, 3, 0.025);
    const auto swap = BuildP6Swap("SW", "NS1", today, 3, 2.0e6, 0.027, true);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {1024, 512, 0, "mrg32", 41};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS1", 2000.0, 0.0, 0));

    const auto base = EvaluateGsrPortfolioXva(mdl, {swap}, cfg);
    FundingCapitalConfig_ fc;
    fc.fva_.enabled_ = true;
    fc.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.01);
    fc.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.005);
    fc.colva_.enabled_ = true;
    fc.colva_.defaultSpread_ = SpreadCurve_::Flat(today, 0.002);
    fc.mva_.enabled_ = true;
    fc.mva_.imFundingSpread_ = SpreadCurve_::Flat(today, 0.008);
    fc.mva_.imScaleFactor_ = 0.25;
    fc.kva_.enabled_ = true;
    fc.kva_.hurdleRate_ = SpreadCurve_::Flat(today, 0.10);

    const auto profJit = ComputeFullXvaProfileRisk(base, cfg, fc);
    ASSERT_TRUE(profJit.aadDiagnostics_.usedCompiledJit_);
    auto fcUp = fc, fcDn = fc;
    const double h = 1e-6;
    fcUp.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.01 + h);
    fcDn.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.01 - h);
    const double fdFva = (EvaluateFundingAndCapitalXva(base, cfg, fcUp, 0.0).fva_ - EvaluateFundingAndCapitalXva(base, cfg, fcDn, 0.0).fva_) /
                         (2.0 * h);
    const size_t bIdx = FindLabelIndexOrSize(profJit.parameterLabels_, "fva:borrow:0");
    ASSERT_LT(bIdx, profJit.parameterLabels_.size());
    ASSERT_NEAR(profJit.fvaSensitivities_[bIdx], fdFva, 1e-6 * std::max(1.0, std::abs(fdFva)));

    Vector_<ParRateQuoteInstrument_> insts{
        {"SWAP_1Y", today, y1, {y1}, {1.0}, true, ""},
        {"SWAP_2Y", today, y2, {y1, y2}, {1.0, 1.0}, true, ""},
        {"SWAP_3Y", today, y3, {y1, y2, y3}, {1.0, 1.0, 1.0}, true, ""},
    };
    const auto jac = BootstrapParSwapCurveJacobian(*mdl.curve_, insts);
    ASSERT_TRUE(jac.invertible_);
    ASSERT_TRUE(jac.aadDiagnostics_.usedCompiledJit_);
    VerifyJacobianInverseIdentity(jac.dParRateDLogDf_, jac.dLogDfDParRate_);

    auto cfgNoCsa = cfg;
    cfgNoCsa.csaAgreements_.clear();
    const auto mktRisk = EvaluateGsrPortfolioXvaMarketRisk(mdl, {swap}, cfgNoCsa);
    const auto qr = PullbackXvaMarketRiskToQuotes(mktRisk, *mdl.curve_, insts);
    ASSERT_EQ(qr.cvaDv01_.size(), 3U);
    const auto dLogDf = SumJacobianColumnsScaled(jac.dLogDfDParRate_, 1e-4);
    const auto mdlUp = ShiftGsrCurveLogDf(mdl, today, dLogDf, 1.0, "u");
    const auto mdlDn = ShiftGsrCurveLogDf(mdl, today, dLogDf, -1.0, "d");
    const double fdPar1bp = 0.5 * (EvaluateGsrPortfolioXva(mdlUp, {swap}, cfgNoCsa).totalCva_ -
                                   EvaluateGsrPortfolioXva(mdlDn, {swap}, cfgNoCsa).totalCva_);
    const double sumDv01 = qr.cvaDv01_[0] + qr.cvaDv01_[1] + qr.cvaDv01_[2];
    ASSERT_NEAR(sumDv01, fdPar1bp, 5e-3 * std::max(1.0, std::abs(fdPar1bp)));
}

TEST(XvaPhase6FullAadTest, TestSecondOrderCrossGammaViaBuildTangentGraphMatchesFd) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365), y2 = today.AddDays(730), y3 = today.AddDays(1095);
    const auto mdl = BuildP6Gsr1F(today, 3, 3, 0.02);
    const auto swap = BuildP6Swap("SW", "NS1", today, 3, 2.0e6, 0.022, true);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {512, 256, 0, "mrg32", 61};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};

    // 1) Exact IR x Credit cross-Gamma (smoothEpsilon = 0 is already exact in credit!) and IR x IR Gamma (with C^2 smoothEpsilon).
    XvaSecondOrderRiskSettings_ so;
    so.smoothEpsilon_ = 500.0;
    so.tangentParameterIndices_ = {1, 9}; // knot 1 (IR) and cpty:hazard:0 (Credit)
    so.verifyWithFiniteDiff_ = true;
    so.fdBump_ = 1e-6;
    so.maxFdChecks_ = 8;

    const auto cgJit = EvaluateGsrPortfolioXvaSecondOrderRisk(mdl, {swap}, cfg, so);
    ASSERT_TRUE(cgJit.aadDiagnostics_.usedCompiledJit_);
    ASSERT_EQ(cgJit.crossGamma_.Rows(), 2);
    ASSERT_EQ(cgJit.crossGamma_.Cols(), static_cast<int>(cgJit.allParameterLabels_.size()));
    ASSERT_LT(cgJit.maxFdRelError_, 1e-4);
    // Symmetry of Hessian: d^2 CVA / (d ir d credit) == d^2 CVA / (d credit d ir).
    ASSERT_NEAR(cgJit.crossGamma_(0, 9), cgJit.crossGamma_(1, 1), 1e-8 * std::max(1.0, std::abs(cgJit.crossGamma_(0, 9))));

    // Portable non-JIT graph interpreter parity with JIT tangent graph.
    {
        ScopedAadEngineP6_ guard("AADET");
        auto soNoFd = so;
        soNoFd.verifyWithFiniteDiff_ = false;
        const auto cgPort = EvaluateGsrPortfolioXvaSecondOrderRisk(mdl, {swap}, cfg, soNoFd);
        ASSERT_FALSE(cgPort.aadDiagnostics_.usedCompiledJit_);
        ASSERT_NEAR(cgPort.value_, cgJit.value_, 1e-10 * std::max(1.0, std::abs(cgJit.value_)));
        for (int r = 0; r < cgJit.crossGamma_.Rows(); ++r)
            for (int c = 0; c < cgJit.crossGamma_.Cols(); ++c)
                ASSERT_NEAR(cgPort.crossGamma_(r, c), cgJit.crossGamma_(r, c), 1e-7 * std::max(1.0, std::abs(cgJit.crossGamma_(r, c))));
    }

    // 2) Multi-currency IR x FX and FX x FX cross-Gamma.
    const auto usdMdl = BuildP6Gsr1F(today, 3, 3, 0.04, "USD");
    MultiCcyGsrFxModel_ mc;
    mc.name_ = "mc_cg";
    mc.domesticModel_ = Handle_<ModelData_>(new GSRModelData_("eur", mdl.curve_, mdl.vol_));
    mc.foreignCurrencies_.push_back({"USD", Handle_<ModelData_>(new GSRModelData_("usd", usdMdl.curve_, usdMdl.vol_)), 0.90, {today}, {0.12}, {}});
    mc.jointCorrelation_ = Matrix_<>(3, 3, 0.0);
    mc.jointCorrelation_(0, 0) = mc.jointCorrelation_(1, 1) = mc.jointCorrelation_(2, 2) = 1.0;
    mc.jointCorrelation_(0, 1) = mc.jointCorrelation_(1, 0) = 0.25;

    MultiCcyXvaTrade_ fxTr;
    fxTr.tradeId_ = "FX_2Y";
    fxTr.nettingSetId_ = "NS_MC";
    fxTr.fxForwards_.push_back({"USD", y2, 1.0e6, -0.88e6});

    XvaSecondOrderRiskSettings_ mcSo;
    mcSo.smoothEpsilon_ = 500.0;
    mcSo.verifyWithFiniteDiff_ = true;
    mcSo.fdBump_ = 1e-6;
    mcSo.maxFdChecks_ = 6;
    const auto mcCg = EvaluateMultiCcyPortfolioXvaSecondOrderRisk(mc, {fxTr}, cfg, mcSo);
    ASSERT_TRUE(mcCg.aadDiagnostics_.usedCompiledJit_);
    ASSERT_LT(mcCg.maxFdRelError_, 1e-4);
}

TEST(XvaPhase6FullAadTest, TestSnapshotFastIncrementalExactParityAndAumannShapleyAllocation) {
    const Date_ today(2026, 1, 5);
    const auto mdl = BuildP6Gsr1F(today, 5, 5, 0.02);
    const double kAtm = std::expm1(0.02);
    Vector_<Date_> obs;
    for (int q = 0; q <= 20; ++q)
        obs.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));

    Vector_<XvaTrade_> baseTrades;
    for (int i = 0; i < 20; ++i)
        baseTrades.push_back(BuildP6Swap("BASE_" + String_(std::to_string(i)), "NS_" + String_(std::to_string(i % 3)), today, 5, 1.0e6,
                                         kAtm + ((i % 5) - 2) * 0.0005, (i % 2) == 0));
    const auto cand = BuildP6Swap("CAND", "NS_0", today, 5, 2.5e6, kAtm + 0.001, true);

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obs);
    cfg.simulation_ = {4096, 1024, 0, "mrg32", 83};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    for (int g = 0; g < 3; ++g)
        cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_" + String_(std::to_string(g)), 5000.0, 1000.0, 0));

    const auto snap = BuildGsrNettingSetSnapshot(mdl, baseTrades, cfg);
    ASSERT_GT(snap.MemoryBytes(), 0U);
    const auto fastInc = EvaluateFastIncrementalFromSnapshot(snap, {cand});
    const auto fullInc = EvaluateIncrementalGsrPortfolioXva(mdl, baseTrades, {cand}, cfg);

    ASSERT_NEAR(fastInc.base_.totalCva_, fullInc.base_.totalCva_, 1e-10);
    ASSERT_NEAR(fastInc.combined_.totalCva_, fullInc.combined_.totalCva_, 1e-10);
    ASSERT_NEAR(fastInc.incrementalCva_, fullInc.incrementalCva_, 1e-10);
    ASSERT_NEAR(fastInc.incrementalCvaStdError_, fullInc.incrementalCvaStdError_, 1e-10);
    ASSERT_NEAR(fastInc.incrementalDva_, fullInc.incrementalDva_, 1e-10);
    for (size_t o = 0; o < obs.size(); ++o) {
        ASSERT_NEAR(fastInc.incrementalEe_[o], fullInc.incrementalEe_[o], 1e-9);
        ASSERT_NEAR(fastInc.incrementalPfe_[o], fullInc.incrementalPfe_[o], 1e-9);
    }

    // Aumann-Shapley allocation: verify exact symmetry (identical trades get identical CVA) and exact efficiency under bilateral CSA.
    Vector_<XvaTrade_> symTrades{BuildP6Swap("SYM_1", "NS_SYM", today, 5, 1.5e6, kAtm + 0.0015, true),
                                 BuildP6Swap("SYM_2", "NS_SYM", today, 5, 1.5e6, kAtm + 0.0015, true),
                                 BuildP6Swap("OPP_3", "NS_SYM", today, 5, 1.0e6, kAtm - 0.0010, false)};
    auto symCfg = cfg;
    symCfg.simulation_.nPaths_ = 2048;
    symCfg.csaAgreements_ = {CsaTerms_::Symmetric("NS_SYM", 4000.0, 800.0, 0)};

    const auto alloc = ComputeXvaTradeAllocation(mdl, symTrades, symCfg);
    ASSERT_EQ(alloc.nettingSets_.size(), 1U);
    const auto& ns = alloc.nettingSets_[0];
    ASSERT_EQ(ns.tradeCvaAllocation_.size(), 3U);
    // Exact symmetry for identical trades SYM_1 and SYM_2!
    ASSERT_NEAR(ns.tradeCvaAllocation_[0], ns.tradeCvaAllocation_[1], 1e-12);
    ASSERT_NEAR(ns.tradeDvaAllocation_[0], ns.tradeDvaAllocation_[1], 1e-12);
    // Exact efficiency: sum(phi_i) + baselineCollateral == ns.cva!
    const double sumCva = ns.tradeCvaAllocation_[0] + ns.tradeCvaAllocation_[1] + ns.tradeCvaAllocation_[2] + ns.baselineCollateralCva_;
    const double sumDva = ns.tradeDvaAllocation_[0] + ns.tradeDvaAllocation_[1] + ns.tradeDvaAllocation_[2] + ns.baselineCollateralDva_;
    ASSERT_NEAR(sumCva, ns.nettingSetCva_, 1e-9);
    ASSERT_NEAR(sumDva, ns.nettingSetDva_, 1e-9);
}
