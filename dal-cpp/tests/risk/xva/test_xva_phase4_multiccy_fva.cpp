#include <gtest/gtest.h>

#include <cmath>

#include <dal/curve/assetcollateral.hpp>
#include <dal/curve/xccygaussianmoments.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/fundingcapital.hpp>
#include <dal/risk/xva/multiccy.hpp>

#include "xccyinstrumentfixture.hpp"

using Dal::AssetCollateral_;
using Dal::BizDayConvention_;
using Dal::CalibrationInstrument_;
using Dal::CalibrationPreparationContext_;
using Dal::Ccy_;
using Dal::CollateralType_;
using Dal::CrossCurrencySwap_;
using Dal::CrossCurrencySwapConfig_;
using Dal::CurrencyPair_;
using Dal::CurveBlock_;
using Dal::Date_;
using Dal::DateTime_;
using Dal::DayBasis_;
using Dal::DiscountCurve_;
using Dal::EvaluateXccyGaussianMoments;
using Dal::Exception_;
using Dal::FundingStoppingRule_;
using Dal::GSRCurveData_;
using Dal::GSRModelData_;
using Dal::GSRVolData_;
using Dal::Handle_;
using Dal::Holidays_;
using Dal::KvaCapitalMode_;
using Dal::LogDfScheme_;
using Dal::MarketFixingSnapshot_;
using Dal::Matrix_;
using Dal::ModelData_;
using Dal::MvaModelMode_;
using Dal::NewDiscountLogDF;
using Dal::NewXccyScriptInstrument;
using Dal::PaymentBoundary_;
using Dal::PeriodLength_;
using Dal::PrepareCalibrationInstrument;
using Dal::String_;
using Dal::SurvivalCurve_;
using Dal::Vector_;
using Dal::XccyGaussianDynamics_;
using Dal::XccyGaussianMarket_;
using Dal::XccyGaussianModelData_;
using Dal::XccyGaussianModelSpec_;
using Dal::XccyNotionalMode_;
using Dal::XccyScriptContext_;
using Dal::XvaSignConvention_;
using Dal::Tape::AssetCollateralCurve_;
using Dal::Tape::DiscountPWC_;
using Dal::Xva::BuildColvaSpreadCurve;
using Dal::Xva::ColvaConfig_;
using Dal::Xva::CreditPartyInput_;
using Dal::Xva::CsaTerms_;
using Dal::Xva::EvaluateFundingAndCapitalXva;
using Dal::Xva::EvaluateGsrPortfolioXva;
using Dal::Xva::EvaluateMultiCcyPortfolioXva;
using Dal::Xva::ExposureClockGrid_;
using Dal::Xva::ForeignCcySpec_;
using Dal::Xva::FundingCapitalConfig_;
using Dal::Xva::FvaConfig_;
using Dal::Xva::FxForwardSpec_;
using Dal::Xva::KvaConfig_;
using Dal::Xva::MultiCcyDiagnostics_;
using Dal::Xva::MultiCcyGsrFxModel_;
using Dal::Xva::MultiCcyXvaTrade_;
using Dal::Xva::MvaConfig_;
using Dal::Xva::SpreadCurve_;
using Dal::Xva::XccyResettingCouponSpec_;
using Dal::Xva::XvaEvaluationConfig_;
using Dal::Xva::XvaTrade_;

namespace {
    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    Handle_<ModelData_> BuildFlat1FGsr(const String_& name,
                                       const String_& ccy,
                                       const Date_& valDate,
                                       int maxYears,
                                       double flatRate,
                                       double a,
                                       double sigma) {
        Vector_<Date_> nodes;
        Vector_<> logDf;
        for (int y = 0; y <= maxYears; ++y) {
            nodes.push_back(valDate.AddDays(y * 365));
            logDf.push_back(-flatRate * static_cast<double>(y));
        }
        Handle_<GSRCurveData_> curve(new GSRCurveData_(name + "_curve", valDate, ccy, nodes, logDf, Vector_<String_>(), Matrix_<>()));

        Vector_<Date_> knots;
        Vector_<> gVals, hVals;
        for (int k = 0; k < maxYears; ++k) {
            knots.push_back(valDate.AddDays(k * 365));
            const double t = static_cast<double>(k);
            hVals.push_back(std::exp(-a * t) * ExpM1Ratio(-a));
            gVals.push_back(sigma * std::exp(a * t) * std::sqrt(ExpM1Ratio(2.0 * a)));
        }
        Handle_<GSRVolData_> vol(new GSRVolData_(name + "_vol", knots, gVals, knots, hVals));
        return Handle_<ModelData_>(new GSRModelData_(name, curve, vol));
    }

    Handle_<DiscountCurve_> FlatLogDf(const String_& ccy, const Date_& valDate, const Date_& endDate, double rate) {
        return Handle_<DiscountCurve_>(NewDiscountLogDF("curve_" + ccy, ccy, {valDate, endDate},
                                                        {0.0, -rate * static_cast<double>(endDate - valDate) / 365.0}, DayBasis_("ACT365F"),
                                                        LogDfScheme_::Value_::LOG_LINEAR));
    }
    XccyResettingCouponSpec_ MakeResettingPrincipal(const Date_& reset, const Date_& payment, double weight) {
        XccyResettingCouponSpec_ rc;
        rc.fxResetDate_ = reset;
        rc.paymentDate_ = payment;
        rc.foreignNotionalScale_ = weight;
        rc.isPrincipalExchange_ = true;
        return rc;
    }

    XccyResettingCouponSpec_ MakeResettingFloat(const Date_& reset,
                                                const Date_& payment,
                                                double weight,
                                                const Date_& fixing,
                                                const Date_& accStart,
                                                const Date_& accEnd,
                                                double dcf,
                                                const String_& route) {
        XccyResettingCouponSpec_ rc;
        rc.fxResetDate_ = reset;
        rc.fixingDate_ = fixing;
        rc.accrualStart_ = accStart;
        rc.accrualEnd_ = accEnd;
        rc.paymentDate_ = payment;
        rc.foreignNotionalScale_ = weight;
        rc.isPrincipalExchange_ = false;
        rc.isFloating_ = true;
        rc.fixedRateOrSpread_ = 1.0 / dcf;
        rc.rateAccrual_ = dcf;
        rc.payAccrual_ = dcf;
        rc.projectionTenor_ = route;
        return rc;
    }

    MultiCcyXvaTrade_ LowerXccyProgramToMultiCcyTrade(const Dal::XccyGaussianMomentProgram_& program, double eurSpread) {
        MultiCcyXvaTrade_ mtmSwap;
        mtmSwap.tradeId_ = "MTM_XCCY_18M";
        mtmSwap.nettingSetId_ = "NS_XCCY";
        mtmSwap.resettingForeignCurrency_ = "EUR";
        XvaTrade_ usdLeg{"USD_LEG", "NS_XCCY", {}, {}, {}, {}};
        XvaTrade_ eurLeg{"EUR_LEG", "NS_XCCY", {}, {}, {}, {}};

        for (const auto& term : program.Terms()) {
            const double w = term.annuity_ ? (term.weight_ * eurSpread) : term.weight_;
            if (!term.growth_.has_value()) {
                if (term.foreignPayment_)
                    eurLeg.fixedCoupons_.push_back({term.payment_, w});
                else if (!term.reset_.has_value())
                    usdLeg.fixedCoupons_.push_back({term.payment_, w});
                else
                    mtmSwap.resettingDomesticCoupons_.push_back(MakeResettingPrincipal(*term.reset_, term.payment_, w));
                continue;
            }
            const auto& per = *term.growth_;
            const double dcf = per.accrual_.dcf_;
            if (term.foreignPayment_)
                eurLeg.floatCoupons_.push_back({per.rateFixingTime_.Date(), per.schedule_.accrualStart_, per.schedule_.accrualEnd_, term.payment_,
                                                w, dcf, dcf, 1.0 / dcf, term.projectionRoute_, std::nullopt});
            else if (!term.reset_.has_value())
                usdLeg.floatCoupons_.push_back({per.rateFixingTime_.Date(), per.schedule_.accrualStart_, per.schedule_.accrualEnd_, term.payment_,
                                                w, dcf, dcf, 1.0 / dcf, term.projectionRoute_, std::nullopt});
            else
                mtmSwap.resettingDomesticCoupons_.push_back(MakeResettingFloat(*term.reset_, term.payment_, w, per.rateFixingTime_.Date(),
                                                                               per.schedule_.accrualStart_, per.schedule_.accrualEnd_, dcf,
                                                                               term.projectionRoute_));
        }
        mtmSwap.currencyLegs_.push_back({"USD", std::move(usdLeg)});
        mtmSwap.currencyLegs_.push_back({"EUR", std::move(eurLeg)});
        return mtmSwap;
    }

    Matrix_<> MakeDefault3x3XccyCorr() {
        Matrix_<> c(3, 3, 0.0);
        const double vals[3][3] = {{1.0, 0.30, -0.20}, {0.30, 1.0, -0.25}, {-0.20, -0.25, 1.0}};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                c(i, j) = vals[i][j];
        return c;
    }
} // namespace

TEST(XvaPhase4MultiCcyFvaTest, TestMultiCurrencyMartingalesXccyMomentsParityAndThreeCcyCsa) {
    const Date_ today(2026, 1, 5);
    const Date_ y1(2027, 1, 5);
    const Date_ y2(2028, 1, 5);
    const Date_ y3(2029, 1, 5);

    // 1. Construct a canonical DAL XccyGaussianModelData_ (USD domestic, EUR foreign, basis 30bp, correlated 3x3).
    XccyGaussianModelSpec_ xspec;
    xspec.market_.valuationTime_ = DateTime_(today);
    xspec.market_.pair_ = CurrencyPair_(Ccy_("USD"), Ccy_("EUR"));
    xspec.market_.collateralCurrency_ = Ccy_("USD");
    xspec.market_.fxSpot_ = 1.10;
    xspec.market_.discountRoute_ = "USD.OIS";
    xspec.market_.domesticBlock_.reset(new CurveBlock_("domestic", "USD", {{CollateralType_("OIS"), FlatLogDf("USD", today, y3, 0.04)}},
                                                       {{PeriodLength_("3M"), FlatLogDf("USD", today, y3, 0.045)}}));
    xspec.market_.foreignBlock_.reset(new CurveBlock_("foreign", "EUR", {{CollateralType_("OIS"), FlatLogDf("EUR", today, y3, 0.02)}},
                                                      {{PeriodLength_("6M"), FlatLogDf("EUR", today, y3, 0.026)}}));
    xspec.market_.basis_ = FlatLogDf("USD", today, y3, 0.003);

    xspec.dynamics_.domesticA_ = 0.03;
    xspec.dynamics_.foreignA_ = 0.07;
    xspec.dynamics_.bucketEndDates_ = {y3};
    xspec.dynamics_.domesticSigma_ = {0.010};
    xspec.dynamics_.foreignSigma_ = {0.009};
    xspec.dynamics_.fxSigma_ = {0.12};
    xspec.dynamics_.factorNames_ = {"rate:USD", "rate:EUR", "fx:EUR/USD"};
    xspec.dynamics_.correlation_ = MakeDefault3x3XccyCorr();

    const XccyGaussianModelData_ xccyData("usd_eur_xccy", Handle_<XccyGaussianMarket_>(new XccyGaussianMarket_("mkt", xspec.market_)),
                                          Handle_<XccyGaussianDynamics_>(new XccyGaussianDynamics_("dyn", xspec.dynamics_)));

    const MultiCcyGsrFxModel_ mcModel = MultiCcyGsrFxModel_::FromXccyGaussianModel(xccyData, y3, 30);

    // 2. FX Forward + exact martingale conservation & numeraire diagnostics.
    {
        MultiCcyXvaTrade_ fxFwd;
        fxFwd.tradeId_ = "FXFWD_3Y";
        fxFwd.nettingSetId_ = "NS_FX";
        fxFwd.fxForwards_.push_back({"EUR", y3, 1.0e6, -1.10e6});

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
        cfg.simulation_ = {16384, 2048, 0, "rqmc", 42};
        cfg.cubeRetention_ = Dal::CubeRetentionPolicy_::Value_::FullTradeCube;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};

        MultiCcyDiagnostics_ diag;
        const auto res = EvaluateMultiCcyPortfolioXva(mcModel, {fxFwd}, cfg, &diag);

        ASSERT_EQ(diag.foreignCurrencies_.size(), 1);
        ASSERT_EQ(diag.foreignCurrencies_[0], "EUR");
        for (size_t o = 0; o < diag.observationDates_.size(); ++o) {
            // Forward FX martingale: E^Qd[S(t) / N_d(t)] == S(0) * P_f^eff(0, t).
            ASSERT_NEAR(diag.meanDiscountedFx_[0][o], diag.analyticDiscountedFx_[0][o], 0.0025);
            // Discounted foreign bank account martingale: E^Qd[S(t) * N_f(t) / N_d(t)] == S(0) == 1.10.
            ASSERT_NEAR(diag.meanDiscountedForeignBankAccount_[0][o], 1.10, 0.0025);
        }

        // Exact analytic PV of the 3Y FX forward: 1e6 * 1.10 * P_f^eff(0, y3) - 1.10e6 * P_d(0, y3).
        const double t3 = static_cast<double>(y3 - today) / 365.0;
        const double expectedPv0 = 1.0e6 * 1.10 * std::exp(-(0.02 - 0.003) * t3) - 1.10e6 * std::exp(-0.04 * t3);
        ASSERT_NEAR(res.retainedTradeCube_[0], expectedPv0, 1e-6);

        // Martingale check across observation dates: E^Qd[D_d(t) * V(t)] == V(0).
        const size_t nPaths = cfg.simulation_.nPaths_;
        const size_t nObs = 4;
        for (size_t o = 1; o < nObs; ++o) {
            double sumDiscMtm = 0.0;
            for (size_t p = 0; p < nPaths; ++p)
                sumDiscMtm += res.retainedDiscountFactors_[p * nObs + o] * res.retainedTradeCube_[p * nObs + o];
            ASSERT_NEAR(sumDiscMtm / static_cast<double>(nPaths), expectedPv0, 2500.0);
        }
    }

    // 3. Mark-to-Market Resetting XCCY Swap parity against DAL's exact EvaluateXccyGaussianMoments oracle!
    {
        const Date_ xToday = Dal::TestXccy::TODAY;
        const Date_ xStart = Dal::TestXccy::START;
        const Date_ xEnd(2028, 11, 4);
        const double eurSpread = 0.001;

        XccyGaussianModelSpec_ mspec;
        mspec.market_.valuationTime_ = DateTime_(xToday);
        mspec.market_.pair_ = CurrencyPair_(Ccy_("USD"), Ccy_("EUR"));
        mspec.market_.collateralCurrency_ = Ccy_("USD");
        mspec.market_.fxSpot_ = 1.10;
        mspec.market_.discountRoute_ = "USD.OIS";
        mspec.market_.domesticBlock_.reset(new CurveBlock_("domestic", "USD", {{CollateralType_("OIS"), FlatLogDf("USD", xToday, xEnd.AddDays(10), 0.04)}},
                                                           {{PeriodLength_("3M"), FlatLogDf("USD", xToday, xEnd.AddDays(10), 0.045)}}));
        mspec.market_.foreignBlock_.reset(new CurveBlock_("foreign", "EUR", {{CollateralType_("OIS"), FlatLogDf("EUR", xToday, xEnd.AddDays(10), 0.02)}},
                                                          {{PeriodLength_("6M"), FlatLogDf("EUR", xToday, xEnd.AddDays(10), 0.026)}}));
        mspec.market_.basis_ = FlatLogDf("USD", xToday, xEnd.AddDays(10), 0.003);
        mspec.dynamics_.domesticA_ = 0.03;
        mspec.dynamics_.foreignA_ = 0.07;
        mspec.dynamics_.bucketEndDates_ = {xEnd.AddDays(10)};
        mspec.dynamics_.domesticSigma_ = {0.010};
        mspec.dynamics_.foreignSigma_ = {0.009};
        mspec.dynamics_.fxSigma_ = {0.12};
        mspec.dynamics_.factorNames_ = {"rate:USD", "rate:EUR", "fx:EUR/USD"};
        mspec.dynamics_.correlation_ = xspec.dynamics_.correlation_;

        const XccyGaussianModelData_ mData("mtm_xccy_data", Handle_<XccyGaussianMarket_>(new XccyGaussianMarket_("mkt", mspec.market_)),
                                           Handle_<XccyGaussianDynamics_>(new XccyGaussianDynamics_("dyn", mspec.dynamics_)));
        const MultiCcyGsrFxModel_ mMcModel = MultiCcyGsrFxModel_::FromXccyGaussianModel(mData, xEnd.AddDays(10), 30);

        auto swapCfg = Dal::TestXccy::Config(XccyNotionalMode_::Value_::MARK_TO_MARKET);
        swapCfg.pair_ = CurrencyPair_(Ccy_("USD"), Ccy_("EUR"));
        swapCfg.domesticNotional_ = 1.10e6;
        swapCfg.foreignNotional_ = 1.00e6;
        swapCfg.fxReset_.fixingLag_ = 2; // Align FX reset with 2-day rate fixing lag so fxResetDate <= fixingDate.
        const CrossCurrencySwap_ nativeSwap(xToday, xStart, xEnd, eurSpread, swapCfg);
        const auto inst = NewXccyScriptInstrument(nativeSwap, {"mtm_xccy_18m", "USD.OIS", true, 1e-12});

        XccyScriptContext_ xctx;
        xctx.valuationTime_ = DateTime_(xToday);
        xctx.pair_ = *mspec.market_.pair_;
        xctx.collateralCurrency_ = mspec.market_.collateralCurrency_;
        xctx.discountRoute_ = mspec.market_.discountRoute_;
        xctx.fixings_.reset(new MarketFixingSnapshot_({}));
        CalibrationPreparationContext_ prepCtx;
        prepCtx.xccy_ = std::make_shared<const XccyScriptContext_>(xctx);
        const auto prepared = PrepareCalibrationInstrument(inst, "Price", prepCtx);
        const auto program = Dal::LowerXccyGaussianMoments(prepared);
        const auto oracle = EvaluateXccyGaussianMoments<double>(program, mData);

        const MultiCcyXvaTrade_ mtmSwap = LowerXccyProgramToMultiCcyTrade(program, eurSpread);

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(xToday, {xToday, xStart, Date_(2027, 11, 4), Date_(2028, 5, 4), xEnd.AddDays(5)});
        cfg.simulation_ = {4096, 1024, 0, "rqmc", 77};
        cfg.cubeRetention_ = Dal::CubeRetentionPolicy_::Value_::FullTradeCube;
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(xToday, 0.03), 0.4};

        const auto res = EvaluateMultiCcyPortfolioXva(mMcModel, {mtmSwap}, cfg);
        const double multiCcyPv0 = res.retainedTradeCube_[0];
        // Match DAL's exact continuous-time EvaluateXccyGaussianMoments oracle within 0.25 bp of 1.1M USD notional (< 25 USD).
        ASSERT_NEAR(multiCcyPv0, oracle.price_, 25.0);
        // Also verify martingale conservation at t = xStart (before any cashflow settles): E^Qd[D(t) * V(t)] == oracle.price_.
        double sumDiscStart = 0.0;
        const size_t nObs = 5;
        for (size_t p = 0; p < cfg.simulation_.nPaths_; ++p)
            sumDiscStart += res.retainedDiscountFactors_[p * nObs + 1] * res.retainedTradeCube_[p * nObs + 1];
        ASSERT_NEAR(sumDiscStart / static_cast<double>(cfg.simulation_.nPaths_), oracle.price_, 200.0);
        ASSERT_LT(res.totalCva_, 0.0);
    }

    // 4. 3-currency (EUR reporting + USD + GBP) portfolio with a USD cash CSA on the joint EUR/USD FX path.
    {
        MultiCcyGsrFxModel_ tri;
        tri.name_ = "tri_ccy";
        tri.domesticModel_ = BuildFlat1FGsr("eur", "EUR", today, 3, 0.02, 0.03, 0.01);
        tri.foreignCurrencies_.push_back({"USD", BuildFlat1FGsr("usd", "USD", today, 3, 0.04, 0.04, 0.011), 0.90, {today}, {0.10}, {}});
        tri.foreignCurrencies_.push_back({"GBP", BuildFlat1FGsr("gbp", "GBP", today, 3, 0.045, 0.05, 0.012), 1.15, {today}, {0.09}, {}});
        // 5 factors: [EUR_r, USD_r, USD/EUR_fx, GBP_r, GBP/EUR_fx].
        tri.jointCorrelation_ = Matrix_<>(5, 5, 0.0);
        for (int i = 0; i < 5; ++i)
            tri.jointCorrelation_(i, i) = 1.0;
        tri.jointCorrelation_(0, 1) = tri.jointCorrelation_(1, 0) = 0.40;
        tri.jointCorrelation_(0, 3) = tri.jointCorrelation_(3, 0) = 0.35;
        tri.jointCorrelation_(1, 3) = tri.jointCorrelation_(3, 1) = 0.45;
        tri.jointCorrelation_(2, 4) = tri.jointCorrelation_(4, 2) = 0.50;

        MultiCcyXvaTrade_ tUsd;
        tUsd.tradeId_ = "FX_USD";
        tUsd.nettingSetId_ = "NS_TRI";
        tUsd.fxForwards_.push_back({"USD", y2, 1.0e6, -0.90e6});

        MultiCcyXvaTrade_ tGbp;
        tGbp.tradeId_ = "FX_GBP";
        tGbp.nettingSetId_ = "NS_TRI";
        tGbp.fxForwards_.push_back({"GBP", y2, -0.8e6, 0.92e6});

        XvaEvaluationConfig_ cfg;
        cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, today.AddDays(182), y1, y1.AddDays(182), y2});
        cfg.simulation_ = {2048, 512, 0, "mrg32", 99};
        cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};

        const auto uncoll = EvaluateMultiCcyPortfolioXva(tri, {tUsd, tGbp}, cfg);
        auto csaCfg = cfg;
        auto csa = CsaTerms_::Symmetric("NS_TRI", 5000.0, 1000.0, 0);
        csa.collateralCcy_ = "USD";
        csaCfg.csaAgreements_.push_back(csa);
        const auto coll = EvaluateMultiCcyPortfolioXva(tri, {tUsd, tGbp}, csaCfg);

        ASSERT_LT(coll.CvaCharge(), 0.25 * uncoll.CvaCharge());
        ASSERT_TRUE(coll.nettingSets_[0].hasCsa_);
    }
}

TEST(XvaPhase4MultiCcyFvaTest, TestFundingCapitalZeroDegeneracyDoubleCountGuardsAndReconciliation) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);

    const auto modelHandle = BuildFlat1FGsr("eur1f", "EUR", today, 3, 0.02, 0.03, 0.01);
    const auto& model = *dynamic_cast<const GSRModelData_*>(modelHandle.get());

    const double kAtm = std::expm1(0.02);
    // One uncollateralized netting set (NS_UNCOLL) and one CSA netting set (NS_CSA) with positive MTM -> positive collateral held.
    XvaTrade_ tUncoll;
    tUncoll.tradeId_ = "UNCOLL_SWAP";
    tUncoll.nettingSetId_ = "NS_UNCOLL";
    tUncoll.fixedCoupons_.push_back({y3, -5.0e6 * kAtm});
    tUncoll.floatCoupons_.push_back({y2, y2, y3, y3, 5.0e6, 1.0, 1.0, 0.0, String_(), std::nullopt});

    XvaTrade_ tCsa;
    tCsa.tradeId_ = "CSA_ITMSWAP";
    tCsa.nettingSetId_ = "NS_CSA";
    tCsa.fixedCoupons_.push_back({y3, 2.0e6 * 0.05}); // Strongly ITM positive MTM (~94k EUR) so bank holds collateral C > 0.

    XvaEvaluationConfig_ cfg;
    cfg.clockGrid_ = ExposureClockGrid_::Uniform(today, {today, y1, y2, y3});
    cfg.simulation_ = {2048, 512, 0, "mrg32", 42};
    cfg.counterpartyCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.03), 0.4};
    cfg.ownCredit_ = CreditPartyInput_{SurvivalCurve_::Flat(today, 0.02), 0.4};
    cfg.csaAgreements_.push_back(CsaTerms_::Symmetric("NS_CSA", 0.0, 0.0, 0));

    const auto creditRes = EvaluateGsrPortfolioXva(model, {tUncoll, tCsa}, cfg);

    // 1. AssetCollateralCurve_ ColVA spread extraction matches exact analytical +55 bp spread (3%*1.05 + 0.4% - 3% = 0.55%).
    {
        const AssetCollateral_ terms(Ccy_("EUR"), "CSA1", "BUND", 1.05);
        Handle_<DiscountCurve_> assetRate(new DiscountPWC_<double>("asset", "EUR", {today}, {0.03}));
        Handle_<DiscountCurve_> directRate(new DiscountPWC_<double>("direct", "EUR", {today}, {0.004}));
        const AssetCollateralCurve_<double> collCurve("coll", terms, assetRate, directRate);
        const DiscountPWC_<double> rfCurve("rf", "EUR", {today}, {0.03});

        const auto spread = BuildColvaSpreadCurve(today, {today, y1, y2, y3}, collCurve, rfCurve);
        ASSERT_EQ(spread.rates_.size(), 3);
        for (double r : spread.rates_)
            ASSERT_NEAR(r, 0.0055, 1e-12);
    }

    // 2. Zero-spread / zero-occupancy degeneracy: FVA == ColVA == MVA == KVA == 0.0 identically.
    {
        FundingCapitalConfig_ zeroFc;
        zeroFc.fva_.enabled_ = true;
        zeroFc.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.0);
        zeroFc.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.0);
        zeroFc.colva_.enabled_ = true;
        zeroFc.colva_.defaultSpread_ = SpreadCurve_::Flat(today, 0.0);
        zeroFc.mva_.enabled_ = true;
        zeroFc.mva_.imFundingSpread_ = SpreadCurve_::Flat(today, 0.008);
        zeroFc.mva_.imScaleFactor_ = 0.0;
        zeroFc.mva_.staticImFloor_ = 0.0;
        zeroFc.kva_.enabled_ = true;
        zeroFc.kva_.hurdleRate_ = SpreadCurve_::Flat(today, 0.10);
        zeroFc.kva_.rwaWeight_ = 0.0;

        const auto sum = EvaluateFundingAndCapitalXva(creditRes, cfg, zeroFc, 94000.0);
        ASSERT_DOUBLE_EQ(sum.fca_, 0.0);
        ASSERT_DOUBLE_EQ(sum.fba_, 0.0);
        ASSERT_DOUBLE_EQ(sum.fva_, 0.0);
        ASSERT_DOUBLE_EQ(sum.colva_, 0.0);
        ASSERT_DOUBLE_EQ(sum.mva_, 0.0);
        ASSERT_DOUBLE_EQ(sum.kva_, 0.0);
        ASSERT_NEAR(sum.TotalXvaValueImpact(), creditRes.TotalValueImpact(), 1e-12);
        ASSERT_NEAR(sum.AdjustedPortfolioValue(), 94000.0 + creditRes.TotalValueImpact(), 1e-12);
    }

    // 3. Double-counting guards must reject charging FVA/ColVA when base discounting already includes them.
    {
        FundingCapitalConfig_ dupFva;
        dupFva.fva_.enabled_ = true;
        dupFva.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.01);
        dupFva.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.005);
        dupFva.fva_.baseDiscountIncludesFunding_ = true;
        ASSERT_THROW(static_cast<void>(EvaluateFundingAndCapitalXva(creditRes, cfg, dupFva)), Exception_);

        FundingCapitalConfig_ dupColva;
        dupColva.colva_.enabled_ = true;
        dupColva.colva_.defaultSpread_ = SpreadCurve_::Flat(today, 0.002);
        dupColva.colva_.baseDiscountIsCollateralCurve_ = true;
        ASSERT_THROW(static_cast<void>(EvaluateFundingAndCapitalXva(creditRes, cfg, dupColva)), Exception_);
    }

    // 4. Full additive ValueImpact vs ChargePositive reconciliation and stopping-rule monotonicity.
    {
        FundingCapitalConfig_ fullFc;
        fullFc.fva_.enabled_ = true;
        fullFc.fva_.borrowingSpread_ = SpreadCurve_::Flat(today, 0.012);
        fullFc.fva_.lendingSpread_ = SpreadCurve_::Flat(today, 0.008);
        fullFc.fva_.stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;

        fullFc.colva_.enabled_ = true;
        fullFc.colva_.defaultSpread_ = SpreadCurve_::Flat(today, 0.0055);

        fullFc.mva_.enabled_ = true;
        fullFc.mva_.imFundingSpread_ = SpreadCurve_::Flat(today, 0.010);
        fullFc.mva_.mode_ = MvaModelMode_::Value_::SensitivitySimmProxy;
        fullFc.mva_.initialDv01_ = 1500.0;
        fullFc.mva_.simmRiskWeight_ = 50.0;
        fullFc.mva_.mporDays_ = 10;

        fullFc.kva_.enabled_ = true;
        fullFc.kva_.hurdleRate_ = SpreadCurve_::Flat(today, 0.10);
        fullFc.kva_.mode_ = KvaCapitalMode_::Value_::ExposureProfileProxy;

        const double basePv = 94176.45;
        const auto valImpact = EvaluateFundingAndCapitalXva(creditRes, cfg, fullFc, basePv);
        ASSERT_LT(valImpact.cva_, 0.0);
        ASSERT_GT(valImpact.dva_, 0.0);
        ASSERT_LT(valImpact.fca_, 0.0);
        ASSERT_GT(valImpact.fba_, 0.0);
        ASSERT_LT(valImpact.colva_, 0.0); // Holding positive collateral while paying +55bp above OIS is a cost.
        ASSERT_LT(valImpact.mva_, 0.0);
        ASSERT_LT(valImpact.kva_, 0.0);
        ASSERT_NEAR(valImpact.TotalXvaValueImpact(),
                    valImpact.cva_ + valImpact.dva_ + valImpact.fva_ + valImpact.colva_ + valImpact.mva_ + valImpact.kva_, 1e-12);
        ASSERT_NEAR(valImpact.AdjustedPortfolioValue(), basePv + valImpact.TotalXvaValueImpact(), 1e-12);

        // ChargePositive sign convention produces the exact same AdjustedPortfolioValue!
        auto cpCfg = cfg;
        cpCfg.signConvention_ = XvaSignConvention_::Value_::ChargePositive;
        const auto cpCredit = EvaluateGsrPortfolioXva(model, {tUncoll, tCsa}, cpCfg);
        const auto cpSummary = EvaluateFundingAndCapitalXva(cpCredit, cpCfg, fullFc, basePv);
        ASSERT_GT(cpSummary.fca_, 0.0);
        ASSERT_LT(cpSummary.fba_, 0.0);
        ASSERT_GT(cpSummary.mva_, 0.0);
        ASSERT_GT(cpSummary.kva_, 0.0);
        ASSERT_NEAR(cpSummary.AdjustedPortfolioValue(), valImpact.AdjustedPortfolioValue(), 1e-11);

        // Stopping-rule monotonicity: survival probability FirstToDefault <= CounterpartyDefault <= NoDefault.
        auto noDefFc = fullFc;
        noDefFc.fva_.stoppingRule_ = FundingStoppingRule_::Value_::NoDefault;
        auto cptyDefFc = fullFc;
        cptyDefFc.fva_.stoppingRule_ = FundingStoppingRule_::Value_::CounterpartyDefault;
        const auto sNoDef = EvaluateFundingAndCapitalXva(creditRes, cfg, noDefFc, basePv);
        const auto sCpty = EvaluateFundingAndCapitalXva(creditRes, cfg, cptyDefFc, basePv);
        ASSERT_LE(std::abs(valImpact.fca_), std::abs(sCpty.fca_));
        ASSERT_LE(std::abs(sCpty.fca_), std::abs(sNoDef.fca_));
    }
}
