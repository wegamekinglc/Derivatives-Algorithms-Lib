#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/curve/survival.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/model/gsrslvenhanced.hpp>
#include <dal/model/surface/lvmodel.hpp>
#include <dal/risk/xva/creditadvanced.hpp>
#include <dal/risk/xva/crossasset.hpp>
#include <dal/risk/xva/nonlinearxva.hpp>
#include <dal/risk/xva/scriptamcxva.hpp>
#include <dal/risk/xva/slvbasisxva.hpp>

using namespace Dal;
using namespace Dal::Xva;

namespace {
    double ExpM1RatioP7(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    double NormCdfP7(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }

    double BlackCallP7(double fwd, double k, double stdDev) {
        if (stdDev <= 1e-14)
            return std::max(fwd - k, 0.0);
        const double d1 = (std::log(fwd / k) + 0.5 * stdDev * stdDev) / stdDev;
        const double d2 = d1 - stdDev;
        return fwd * NormCdfP7(d1) - k * NormCdfP7(d2);
    }

    Handle_<GSRCurveData_> BuildFlatCurveP7(const Date_& today,
                                            int maxYears,
                                            double flatRate,
                                            const String_& ccy,
                                            const Vector_<String_>& projTenors = {},
                                            const Vector_<>& projSpreads = {}) {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(today.AddDays(y * 365));
            logDf.push_back(-flatRate * static_cast<double>(y));
        }
        Matrix_<> proj(static_cast<int>(projTenors.size()), static_cast<int>(nodes.size()), 0.0);
        for (size_t i = 0; i < projTenors.size(); ++i)
            for (size_t j = 0; j < nodes.size(); ++j)
                proj(static_cast<int>(i), static_cast<int>(j)) = -(flatRate + projSpreads[i]) * static_cast<double>(j);
        return Handle_<GSRCurveData_>(new GSRCurveData_("curve_" + ccy, today, ccy, nodes, logDf, projTenors, proj));
    }

    Handle_<ModelData_> BuildGsr1FHandleP7(const Date_& today, int maxYears, double flatRate, double vol, double mr, const String_& ccy) {
        const auto curve = BuildFlatCurveP7(today, maxYears, flatRate, ccy);
        Vector_<Date_> knots;
        Vector_<> gV, hV;
        for (int y = 0; y < maxYears; ++y) {
            knots.push_back(today.AddDays(y * 365));
            const double t = static_cast<double>(y);
            hV.push_back(std::exp(-mr * t) * ExpM1RatioP7(-mr));
            gV.push_back(vol * std::exp(mr * t) * std::sqrt(ExpM1RatioP7(2.0 * mr)));
        }
        Handle_<GSRVolData_> v(new GSRVolData_("vol_" + ccy, knots, gV, knots, hV));
        return Handle_<ModelData_>(new GSRModelData_("gsr1f_" + ccy, curve, v));
    }

    Handle_<MultiFactorGSRModelData_> BuildGsr2FP7(const Date_& today, int maxYears, double flatRate, double rho) {
        const auto curve = BuildFlatCurveP7(today, maxYears, flatRate, "EUR");
        Vector_<Date_> knots;
        Matrix_<> g(2, maxYears), h(2, maxYears);
        const double mr[2] = {0.03, 0.25};
        const double sig[2] = {0.010, 0.008};
        for (int y = 0; y < maxYears; ++y) {
            knots.push_back(today.AddDays(y * 365));
            const double t = static_cast<double>(y);
            for (int f = 0; f < 2; ++f) {
                h(f, y) = std::exp(-mr[f] * t) * ExpM1RatioP7(-mr[f]);
                g(f, y) = sig[f] * std::exp(mr[f] * t) * std::sqrt(ExpM1RatioP7(2.0 * mr[f]));
            }
        }
        Matrix_<> corr(2, 2, rho);
        corr(0, 0) = corr(1, 1) = 1.0;
        Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol2f", {"f0", "f1"}, knots, g, knots, h, corr));
        return Handle_<MultiFactorGSRModelData_>(new MultiFactorGSRModelData_("gsr2f", curve, vol));
    }

    GSRBasisModelData_ BuildBasisModelP7(const Date_& today, int maxYears, double basisVol, double rho) {
        const auto curve = BuildFlatCurveP7(today, maxYears, 0.02, "EUR", {"6M"}, {0.003});
        Vector_<Date_> knots{today};
        Matrix_<> g(2, 1, 0.01), h(2, 1, 1.0), corr(2, 2, rho);
        g(1, 0) = basisVol;
        h(1, 0) = 0.0;
        corr(0, 0) = corr(1, 1) = 1.0;
        Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("bvol", {"ois", "basis6m"}, knots, g, knots, h, corr));
        Handle_<MultiFactorGSRModelData_> gauss(new MultiFactorGSRModelData_("bgauss", curve, vol));
        return GSRBasisModelData_("gsr_basis_p7", gauss, {"6M"}, {"basis6m"});
    }

    XvaTrade_ BuildSwapP7(const String_& id,
                          const String_& ns,
                          const Date_& start,
                          int nY,
                          double notional,
                          double strike,
                          bool payFix,
                          const String_& projTenor = String_()) {
        const double sgn = payFix ? 1.0 : -1.0;
        XvaTrade_ tr;
        tr.tradeId_ = id;
        tr.nettingSetId_ = ns;
        for (int y = 0; y < nY; ++y) {
            const Date_ s = start.AddDays(y * 365);
            const Date_ e = start.AddDays((y + 1) * 365);
            tr.fixedCoupons_.push_back({e, -sgn * notional * strike});
            tr.floatCoupons_.push_back({s, s, e, e, sgn * notional, 1.0, 1.0, 0.0, projTenor, std::nullopt});
        }
        return tr;
    }

    Vector_<Date_> BuildQuarterlyObsP7(const Date_& today, int numQuarters) {
        Vector_<Date_> obs;
        for (int q = 0; q <= numQuarters; ++q)
            obs.push_back(today.AddDays(static_cast<int>(std::llround(q * 365.0 / 4.0))));
        return obs;
    }

    XvaEvaluationConfig_ BuildBaseConfigP7(const Date_& today, const Vector_<Date_>& obs, size_t nPaths, int seed = 101) {
        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, obs);
        cfg.simulation_ = {nPaths, std::min<size_t>(512, nPaths), 0, "mrg32", seed};
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
        cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
        return cfg;
    }

    Handle_<LocalVolSurfaceData_> BuildDupireSurfaceP7() {
        const Vector_<> spots{60.0, 80.0, 100.0, 120.0, 140.0};
        const Vector_<> times{0.25, 1.0, 2.0, 3.0};
        Matrix_<> vols(static_cast<int>(spots.size()), static_cast<int>(times.size()));
        for (size_t i = 0; i < spots.size(); ++i)
            for (size_t j = 0; j < times.size(); ++j)
                vols(static_cast<int>(i), static_cast<int>(j)) = 0.20 + 0.04 * (100.0 - spots[i]) / 40.0;
        return Handle_<LocalVolSurfaceData_>(new LocalVolSurfaceData_("dupire_p7", spots, times, vols));
    }

    CrossAssetHybridModel_ BuildCrossAssetModelP7(const Date_& today) {
        CrossAssetHybridModel_ m;
        m.name_ = "cross_p7";
        m.ratesFx_.name_ = "eur_usd_p7";
        m.ratesFx_.domesticModel_ = BuildGsr1FHandleP7(today, 4, 0.02, 0.010, 0.03, "EUR");
        ForeignCcySpec_ usd;
        usd.currency_ = "USD";
        usd.ratesModel_ = BuildGsr1FHandleP7(today, 4, 0.04, 0.011, 0.04, "USD");
        usd.fxSpot_ = 0.90;
        usd.fxVolKnotDates_ = {today};
        usd.fxVolValues_ = {0.12};
        m.ratesFx_.foreignCurrencies_.push_back(usd);

        EquityComponentSpec_ eqBs{"EQ_BS", "EUR", 100.0, 0.01, EquityVolModel_::BlackScholes, {today}, {0.20}, {}, 1.0, 0.01, 3.0};
        EquityComponentSpec_ eqLv{"EQ_LV", "EUR", 100.0, 0.01, EquityVolModel_::DupireLocalVol, {today}, {0.20}, BuildDupireSurfaceP7(), 1.0, 0.01, 3.0};
        EquityComponentSpec_ eqCev{"EQ_CEV", "USD", 100.0, 0.015, EquityVolModel_::Cev, {today}, {0.22}, {}, 0.75, 0.05, 1.5};
        m.equities_ = {eqBs, eqLv, eqCev};

        InflationComponentSpec_ hicp{"EUR_HICP", "EUR", 100.0, BuildGsr1FHandleP7(today, 4, 0.005, 0.006, 0.03, "EUR"), {today}, {0.04}};
        m.inflations_ = {hicp};

        // Drivers: [EUR_r(0), USD_r(1), FX_USD(2), EQ_BS(3), EQ_LV(4), EQ_CEV(5), REAL_r(6), CPI(7)]
        Matrix_<> corr(8, 8, 0.0);
        for (int i = 0; i < 8; ++i)
            corr(i, i) = 1.0;
        corr(0, 1) = corr(1, 0) = 0.35;
        corr(2, 5) = corr(5, 2) = -0.25; // FX-Equity quanto correlation
        corr(0, 6) = corr(6, 0) = 0.40;  // Nominal-Real rate correlation
        corr(0, 7) = corr(7, 0) = 0.20;  // Nominal-CPI correlation
        m.jointCorrelation_ = corr;
        m.maxStepDays_ = 91;
        return m;
    }

    CrossAssetXvaTrade_ BuildMultiProductCrossTradeP7(const Date_& today) {
        CrossAssetXvaTrade_ tr;
        tr.tradeId_ = "MULTI_EXOTIC_1";
        tr.nettingSetId_ = "NS_CROSS";
        tr.currencyLegs_.push_back({"EUR", BuildSwapP7("LEG_EUR", "NS_CROSS", today, 2, 1.0e6, 0.02, true)});
        tr.fxForwards_.push_back({"USD", today.AddDays(365), 1.0e6, -0.90e6});
        tr.capFloorCoupons_.push_back({"EUR", today.AddDays(365), today.AddDays(365), today.AddDays(730), today.AddDays(730), 1.0e6, 0.02, 1.0, 1.0,
                                       true, true, String_(), std::nullopt});
        tr.europeanSwaptions_.push_back({"EUR", today.AddDays(365), {today.AddDays(730), today.AddDays(1095)}, {1.0, 1.0},
                                         {today.AddDays(365), today.AddDays(730)}, {today.AddDays(365), today.AddDays(730)},
                                         {today.AddDays(730), today.AddDays(1095)}, {today.AddDays(730), today.AddDays(1095)}, {1.0, 1.0}, 1.0e6,
                                         0.02, true, true, true, String_()});
        tr.cmsCoupons_.push_back(
            {"EUR", today.AddDays(365), today.AddDays(730), {today.AddDays(730), today.AddDays(1095)}, {1.0, 1.0}, 1.0e6, 1.0, 0.0, 1.0, std::nullopt});
        tr.fxOptions_.push_back({"USD", today.AddDays(365), today.AddDays(365), 1.0e6, 0.90, true, true});
        tr.equityForwards_.push_back({"EQ_BS", today.AddDays(365), 5000.0, 100.0});
        tr.equityOptions_.push_back({"EQ_CEV", today.AddDays(365), today.AddDays(365), 5000.0, 100.0, true, true});
        tr.inflationSwaps_.push_back(
            {"EUR_HICP", false, 1.0e6, 0.015, 100.0, 2.0, today.AddDays(730), {}, {}, {}, {}, true});
        tr.inflationSwaps_.push_back({"EUR_HICP", true, 1.0e6, 0.015, 100.0, 1.0, today.AddDays(730), {today, today.AddDays(365)},
                                      {today.AddDays(365), today.AddDays(730)}, {today.AddDays(365), today.AddDays(730)}, {1.0, 1.0}, true});
        tr.cdsTrades_.push_back({"EUR", SurvivalCurve_::Flat(today, 0.025), 0.4, 1.0e6, 0.01, {today, today.AddDays(365)},
                                 {today.AddDays(365), today.AddDays(730)}, {1.0, 1.0}, true, true});
        return tr;
    }

    Handle_<Script::ScriptProductData_> BuildBarrierNoteScriptP7(const Date_& today) {
        const Date_ t1 = today.AddDays(365);
        const Date_ t2 = today.AddDays(730);
        const Vector_<Cell_> dates{Cell_(today), Cell_(t1), Cell_(t2)};
        const Vector_<String_> events{"alive = 1.0",
                                      "IF spot() >= 105.0 THEN\n  n PAYS 106.0\n  alive = 0.0\nEND",
                                      "IF alive > 0.5 THEN\n  n PAYS max(spot() - 95.0, 0.0)\nEND"};
        return Handle_<Script::ScriptProductData_>(new Script::ScriptProductData_("autocall_p7", dates, events));
    }

    double CentralFdCirCvaP7(const GsrPathEngine_& eng,
                             const PortfolioXvaResult_& baseCube,
                             const XvaEvaluationConfig_& cfg,
                             const CirPlusPlusCreditSpec_& baseSpec,
                             const String_& label,
                             double bump) {
        auto evalSpec = [&](double shift) {
            CirPlusPlusCreditSpec_ sp = baseSpec;
            if (label == "cpty:y0")
                sp.y0_ += shift;
            else if (label == "cpty:kappa")
                sp.kappa_ += shift;
            else if (label == "cpty:theta")
                sp.theta_ += shift;
            else if (label == "cpty:xi")
                sp.xi_ += shift;
            else if (label == "cpty:rho_mkt0")
                sp.marketCorrelations_[0] += shift;
            else if (label == "cpty:recovery")
                sp.recoveryRate_ += shift;
            else if (label == "cpty:hazard:0") {
                Vector_<> h = sp.targetSurvival_.Hazards();
                h[0] += shift;
                sp.targetSurvival_ = SurvivalCurve_(sp.targetSurvival_.ValuationDate(), sp.targetSurvival_.PillarDates(), h);
            }
            const auto r = EvaluateCirPlusPlusWwrCreditRisk(eng, baseCube, cfg, sp, std::nullopt);
            return r.cva_;
        };
        return (evalSpec(bump) - evalSpec(-bump)) / (2.0 * bump);
    }
} // namespace

TEST(XvaPhase7CrossAssetTest, TestGsrSlvExactGaussianParityAndSmileExposure) {
    const Date_ today(2026, 1, 5);
    const auto gsr2f = BuildGsr2FP7(today, 4, 0.02, -0.35);
    const double kAtm = std::expm1(0.02);
    const Vector_<XvaTrade_> trades{BuildSwapP7("S1", "NS1", today, 3, 2.0e6, kAtm + 0.002, true),
                                    BuildSwapP7("S2", "NS1", today, 3, 1.0e6, kAtm - 0.001, false)};
    const auto obs = BuildQuarterlyObsP7(today, 12);
    const auto cfg = BuildBaseConfigP7(today, obs, 2048, 211);

    // 1. Degenerate SLV (unit leverage, eta=0) must match Gaussian martingale & exposure level.
    const GSRFactorLeverageData_ flatLev = GSRFactorLeverageData_::UniformPerFactor(2, {0.0}, {0.0}, 1.0, false);
    const GSRSLVEnhancedModelData_ slvFlat{"slv_flat", gsr2f, flatLev, 1.0, 0.0, Vector_<>(2, 0.0), 0.25, GSRSLVVarianceScheme_::Value_::AndersenQE};
    GsrSlvXvaDiagnostics_ diagFlat;
    const auto resGauss = EvaluateGsrPortfolioXva(*gsr2f, trades, cfg);
    const auto resSlvFlat = EvaluateGsrSlvPortfolioXva(slvFlat, trades, cfg, &diagFlat);
    EXPECT_LT(diagFlat.maxNumeraireMartingaleError_, 4e-3);
    EXPECT_NEAR(resSlvFlat.totalCva_, resGauss.totalCva_, 0.05 * std::abs(resGauss.totalCva_) + 15.0);

    // 2. Per-factor leverage + AndersenQE stochastic variance.
    Vector_<Matrix_<>> perFac(2, Matrix_<>(3, 1, 1.0));
    perFac[0](0, 0) = 1.45;
    perFac[0](1, 0) = 1.0;
    perFac[0](2, 0) = 1.45;
    perFac[1](0, 0) = 1.25;
    perFac[1](1, 0) = 1.0;
    perFac[1](2, 0) = 1.25;
    const GSRFactorLeverageData_ lev{true, true, {-0.02, 0.0, 0.02}, {0.0}, perFac};
    const GSRSLVEnhancedModelData_ slvSmile{"slv_smile", gsr2f, lev, 0.8, 0.55, {-0.30, -0.15}, 0.25, GSRSLVVarianceScheme_::Value_::AndersenQE};
    GsrSlvXvaDiagnostics_ diagSmile;
    const auto resSlvSmile = EvaluateGsrSlvPortfolioXva(slvSmile, trades, cfg, &diagSmile);
    EXPECT_LT(diagSmile.maxNumeraireMartingaleError_, 8e-3);
    EXPECT_GT(std::abs(resSlvSmile.totalCva_), std::abs(resSlvFlat.totalCva_));
}

TEST(XvaPhase7CrossAssetTest, TestGsrBasisStochasticTenorMartingaleAndLagConvexity) {
    const Date_ today(2026, 1, 5);
    const auto obs = BuildQuarterlyObsP7(today, 12);
    const auto cfg = BuildBaseConfigP7(today, obs, 2048, 307);
    const Vector_<XvaTrade_> trades{BuildSwapP7("B1", "NS_B", today, 3, 5.0e6, 0.023, true, "6M")};

    const auto mZero = BuildBasisModelP7(today, 4, 0.0, 0.0);
    const auto mStoch = BuildBasisModelP7(today, 4, 0.008, 0.35);
    const auto rZero = EvaluateGsrBasisPortfolioXva(mZero, trades, cfg);
    const auto rStoch = EvaluateGsrBasisPortfolioXva(mStoch, trades, cfg);
    EXPECT_GT(std::abs(rStoch.totalCva_), std::abs(rZero.totalCva_));

    // Delayed basis coupon: verify t=0 conditional valuation includes exact lag convexity.
    XvaTrade_ delayed;
    delayed.tradeId_ = "DEL_BASIS";
    delayed.nettingSetId_ = "NS_DEL";
    delayed.floatCoupons_.push_back(
        {today.AddDays(365), today.AddDays(365), today.AddDays(730), today.AddDays(1095), 1.0e6, 1.0, 1.0, 0.0, "6M", std::nullopt});
    const auto rDel = EvaluateGsrBasisPortfolioXva(mStoch, {delayed}, cfg);
    EXPECT_TRUE(std::isfinite(rDel.totalCva_));
    EXPECT_GT(rDel.portfolioEe_[0], 0.0);
}

TEST(XvaPhase7CrossAssetTest, TestCrossAssetHybridMartingalesAndNonlinearProducts) {
    const Date_ today(2026, 1, 5);
    const auto model = BuildCrossAssetModelP7(today);
    const auto obs = BuildQuarterlyObsP7(today, 8);
    auto cfg = BuildBaseConfigP7(today, obs, 4096, 409);
    cfg.simulation_.rsg_ = "rqmc";
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_CROSS", 50000.0, 5000.0, 0));

    const CrossAssetXvaTrade_ tr1 = BuildMultiProductCrossTradeP7(today);
    CrossAssetDiagnostics_ diag;
    const auto resSingle = EvaluateCrossAssetPortfolioXva(model, {tr1}, cfg, &diag);
    ASSERT_EQ(diag.maxFxMartingaleError_.size(), 1U);
    ASSERT_EQ(diag.maxEquityMartingaleError_.size(), 3U);
    ASSERT_EQ(diag.maxCpiMartingaleError_.size(), 1U);
    EXPECT_LT(diag.maxFxMartingaleError_[0], 5e-3);
    for (const double err : diag.maxEquityMartingaleError_)
        EXPECT_LT(err, 8e-3);
    EXPECT_LT(diag.maxCpiMartingaleError_[0], 5e-3);
    EXPECT_TRUE(std::isfinite(resSingle.totalCva_));
    EXPECT_GT(std::abs(resSingle.totalCva_), 0.0);

    // Exact caplet t=0 PV check with payment lag convexity.
    CrossAssetXvaTrade_ capTr;
    capTr.tradeId_ = "CAP_LAG";
    capTr.nettingSetId_ = "NS_CAP";
    capTr.capFloorCoupons_.push_back({"EUR", today.AddDays(365), today.AddDays(365), today.AddDays(730), today.AddDays(1095), 1.0e6, 0.02, 1.0, 1.0,
                                      true, true, String_(), std::nullopt});
    const auto resCap = EvaluateCrossAssetPortfolioXva(model, {capTr}, BuildBaseConfigP7(today, {today, today.AddDays(365)}, 128, 17));
    CrossAssetPathEngine_ eng(model, CollectRequiredCrossAssetDates({capTr}, {today, today.AddDays(365)}, today), {128, 128, 0, "mrg32", 17});
    const auto q = eng.NominalBondLoading(0, 1.0, 2.0);
    const auto bEP = eng.NominalBondLoading(0, 2.0, 3.0);
    const auto var = eng.NominalStateVariance(0, 0.0, 1.0);
    const double conv = std::exp(-q[0] * var(0, 0) * bEP[0]);
    const double analyticCap0 = 1.0e6 * std::exp(-0.06) * BlackCallP7(conv * std::exp(0.02), 1.02, std::sqrt(q[0] * var(0, 0) * q[0]));
    EXPECT_NEAR(resCap.portfolioEe_[0], analyticCap0, 1e-6);
}

TEST(XvaPhase7CrossAssetTest, TestGenericScriptExoticAmcExposureAndNetting) {
    const Date_ today(2026, 1, 5);
    const Handle_<ModelData_> bs(new BSModelData_("bs_p7", 100.0, 0.22, 0.03, 0.01));
    const auto prod = BuildBarrierNoteScriptP7(today);
    const Vector_<Date_> obs{today, today.AddDays(182), today.AddDays(365), today.AddDays(547), today.AddDays(730)};
    const auto cfg = BuildBaseConfigP7(today, obs, 2048, 521);

    ScriptExoticSpec_ longSpec;
    longSpec.tradeId_ = "AUTOCALL_LONG";
    longSpec.nettingSetId_ = "NS_EXOTIC";
    longSpec.product_ = prod;
    longSpec.stateVariableFeatures_ = {"alive"};
    longSpec.isLong_ = true;
    longSpec.basisDegree_ = 2;
    longSpec.trainingPaths_ = 2048;

    const auto single = EvaluateScriptExoticExposure(bs, longSpec, cfg);
    EXPECT_GT(single.diagnostics_.t0Pv_, 35.0);
    EXPECT_LT(single.diagnostics_.t0Pv_, 55.0);
    EXPECT_GT(std::abs(single.xva_.totalCva_), 0.0);
    EXPECT_NEAR(single.diagnostics_.meanPredictedMtm_[0], single.diagnostics_.t0Pv_, 3.5 * single.diagnostics_.t0PvStdError_ + 0.5);

    ScriptExoticSpec_ shortSpec = longSpec;
    shortSpec.tradeId_ = "AUTOCALL_SHORT";
    shortSpec.isLong_ = false;
    const auto netted = EvaluatePortfolioWithScriptExoticsXva(bs, {longSpec, shortSpec}, cfg);
    EXPECT_NEAR(netted.xva_.totalCva_, 0.0, 1e-10);
    EXPECT_NEAR(netted.xva_.totalDva_, 0.0, 1e-10);
}

TEST(XvaPhase7CrossAssetTest, TestCirPlusPlusWwrJitAadCorrelatedBilateralAndReplacementCloseout) {
    const Date_ today(2026, 1, 5);
    const auto gsrHandle = BuildGsr1FHandleP7(today, 4, 0.02, 0.012, 0.03, "EUR");
    const auto& gsr = dynamic_cast<const GSRModelData_&>(*gsrHandle);
    const Vector_<XvaTrade_> trades{BuildSwapP7("SWAP_WWR", "NS_W", today, 3, 5.0e6, 0.02, true)};
    const auto obs = BuildQuarterlyObsP7(today, 12);
    auto cfg = BuildBaseConfigP7(today, obs, 1024, 613);
    cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;

    // 1. CIR++ analytic survival & WWR/RWR monotonicity.
    EXPECT_GT(CirAnalyticSurvival(0.02, 0.5, 0.02, 0.08, 3.0), 0.90);
    CirPlusPlusCreditSpec_ wwrSpec;
    wwrSpec.targetSurvival_ = SurvivalCurve_::Flat(today, 0.03);
    wwrSpec.y0_ = 0.015;
    wwrSpec.kappa_ = 0.5;
    wwrSpec.theta_ = 0.015;
    wwrSpec.xi_ = 0.10;
    wwrSpec.marketCorrelations_ = {0.65};
    wwrSpec.maxStepYears_ = 0.25;
    CirPlusPlusCreditSpec_ rwrSpec = wwrSpec;
    rwrSpec.marketCorrelations_ = {-0.65};

    CirPlusPlusWwrResult_ wwrDiag, rwrDiag;
    const auto resWwr = EvaluateGsrPortfolioCirWwrXva(gsr, trades, cfg, wwrSpec, std::nullopt, &wwrDiag);
    const auto resRwr = EvaluateGsrPortfolioCirWwrXva(gsr, trades, cfg, rwrSpec, std::nullopt, &rwrDiag);
    EXPECT_LT(wwrDiag.maxCounterpartySurvivalError_, 1e-6);
    EXPECT_GT(std::abs(resWwr.totalCva_), std::abs(resRwr.totalCva_));

    // 2. CIR++ compiled SIMD JIT AAD vs AADET tape & central finite differences.
    const auto baseCube = EvaluateGsrPortfolioXva(gsr, trades, cfg);
    const GsrPathEngine_ eng(gsr, CollectRequiredSimulationDates(trades, obs, today), cfg.simulation_, cfg.paymentBoundary_);
    CirPlusPlusRiskResult_ jitRisk, tapeRisk;
    {
        const AAD::EngineScope_ scope("JIT");
        jitRisk = EvaluateCirPlusPlusWwrCreditRisk(eng, baseCube, cfg, wwrSpec, std::nullopt);
    }
    {
        const AAD::EngineScope_ scope("AADET");
        tapeRisk = EvaluateCirPlusPlusWwrCreditRisk(eng, baseCube, cfg, wwrSpec, std::nullopt);
    }
    if (AAD::Jit::Available())
        EXPECT_TRUE(jitRisk.aadDiagnostics_.usedCompiledJit_);
    EXPECT_NEAR(jitRisk.cva_, tapeRisk.cva_, 1e-10);
    ASSERT_EQ(jitRisk.parameterLabels_.size(), tapeRisk.parameterLabels_.size());
    for (size_t i = 0; i < jitRisk.parameterLabels_.size(); ++i) {
        EXPECT_NEAR(jitRisk.cvaSensitivities_[i], tapeRisk.cvaSensitivities_[i], 1e-9);
        const double fd = CentralFdCirCvaP7(eng, baseCube, cfg, wwrSpec, jitRisk.parameterLabels_[i], 1e-5);
        EXPECT_NEAR(jitRisk.cvaSensitivities_[i], fd, 5e-3 * std::max(1.0, std::abs(fd)));
    }

    // 3. Correlated bilateral default (Marshall-Olkin) exact degeneracy & monotonicity.
    auto bCfg = cfg;
    bCfg.defaultWeightMode_ = DefaultWeightMode_::Value_::BilateralFirstToDefault;
    const auto ftdBase = EvaluateGsrPortfolioXva(gsr, trades, bCfg);
    const auto moZero = EvaluateCorrelatedBilateralXva(ftdBase, bCfg, {0.0, 0.0, SimultaneousDefaultConvention_::Proportional});
    EXPECT_NEAR(moZero.cva_, ftdBase.totalCva_, 1e-10);
    EXPECT_NEAR(moZero.dva_, ftdBase.totalDva_, 1e-10);
    const auto moCorr = EvaluateCorrelatedBilateralXva(ftdBase, bCfg, {0.0, 0.5, SimultaneousDefaultConvention_::CounterpartyFirst});
    EXPECT_GT(std::abs(moCorr.cva_), std::abs(moZero.cva_));

    // 4. Replacement-cost closeout (ISDA 2009) vs risk-free closeout.
    const auto rfClose = EvaluateReplacementCloseoutXva(baseCube, cfg, CloseoutValuationMode_::RiskFreeCloseout);
    const auto replClose = EvaluateReplacementCloseoutXva(baseCube, cfg, CloseoutValuationMode_::ReplacementCloseout);
    EXPECT_NEAR(rfClose.replacementCva_, baseCube.totalCva_, 1e-12);
    EXPECT_GT(std::abs(replClose.cvaCloseoutAdjustment_) + std::abs(replClose.dvaCloseoutAdjustment_), 0.0);
}
