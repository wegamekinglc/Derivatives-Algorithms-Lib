#include <gtest/gtest.h>

#include <cmath>

#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/statistics.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/model/gsreuropean.hpp>
#include <dal/model/gsrmarketcalibration.hpp>
#include <dal/model/gsrslvenhanced.hpp>
#include <dal/model/gsrslvpricing.hpp>

using Dal::CalibrateGSRSLVEnhanced;
using Dal::ConvertVolQuotes;
using Dal::Date_;
using Dal::EuropeanRateOption_;
using Dal::GSRCurveData_;
using Dal::GSRFactorLeverageData_;
using Dal::GSRLeverageData_;
using Dal::GSRMonteCarloSettings_;
using Dal::GSRSLVCalibrationParameter_;
using Dal::GSRSLVEnhancedCalibrationSettings_;
using Dal::GSRSLVEnhancedModelData_;
using Dal::GSRSLVModelData_;
using Dal::GSRSLVSettings_;
using Dal::GSRSLVVarianceScheme_;
using Dal::Handle_;
using Dal::Matrix_;
using Dal::MultiFactorGSRModelData_;
using Dal::MultiFactorGSRVolData_;
using Dal::MultiFactorGSRVolSettings_;
using Dal::OptionType_;
using Dal::PriceGSREuropeanOption;
using Dal::PriceGSRSLVEnhanced;
using Dal::PriceGSRSLVEuropeanOptions;
using Dal::String_;
using Dal::Swaption_;
using Dal::Vector_;
using Dal::VolQuote_;
namespace String = Dal::String;

namespace {
    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    Handle_<MultiFactorGSRModelData_> BuildAligned2FGsr(const Date_& today, int maxYears = 15) {
        const auto date = [&](int k) { return today.AddDays(k * 365); };
        Handle_<GSRCurveData_> curve(
            new GSRCurveData_("curve", today, "USD", {today, date(maxYears)}, {0.0, -0.02 * maxYears}, {}, Matrix_<>(0, 0)));
        const double a[2] = {0.03, 0.30};
        const double vol[2] = {0.010, 0.009};
        MultiFactorGSRVolSettings_ s;
        s.factorNames_ = {"f1", "f2"};
        s.gValues_ = Matrix_<>(2, maxYears, 0.0);
        s.hValues_ = Matrix_<>(2, maxYears, 0.0);
        for (int k = 0; k < maxYears; ++k) {
            s.gKnotDates_.push_back(date(k));
            s.hKnotDates_.push_back(date(k));
            for (int i = 0; i < 2; ++i) {
                s.gValues_(i, k) = vol[i] * std::exp(a[i] * k) * std::sqrt(ExpM1Ratio(2.0 * a[i]));
                s.hValues_(i, k) = std::exp(-a[i] * k) * ExpM1Ratio(-a[i]);
            }
        }
        s.correlations_ = Matrix_<>(2, 2, 1.0);
        s.correlations_(0, 1) = s.correlations_(1, 0) =
            -0.4 * ExpM1Ratio(a[0] + a[1]) / std::sqrt(ExpM1Ratio(2.0 * a[0]) * ExpM1Ratio(2.0 * a[1]));
        return Handle_<MultiFactorGSRModelData_>(
            new MultiFactorGSRModelData_("gsr2f", curve, Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("vol2f", s))));
    }

    Swaption_ MakeSwaption(const Date_& today, int expiryY, int tenorY, double strike) {
        const auto date = [&](int k) { return today.AddDays(k * 365); };
        Swaption_ sw;
        sw.expiry_ = date(expiryY);
        sw.strike_ = strike;
        sw.type_ = OptionType_("CALL");
        for (int j = expiryY + 1; j <= expiryY + tenorY; ++j) {
            sw.fixed_.push_back({date(j), 1.0});
            sw.floating_.push_back({date(j - 1), date(j - 1), date(j), date(j), 1.0, 1.0, "12M"});
        }
        return sw;
    }

    double NormalIvBp(const GSRCurveData_& curve, const Swaption_& sw, double price) {
        VolQuote_ dummy{"q", sw, 0.01, 0.001};
        const auto mkt = ConvertVolQuotes(curve, {dummy})[0];
        const double T = (sw.expiry_ - curve.evaluationDate_) / 365.0;
        return Dal::Distribution::BachelierIV(mkt.forward_, sw.strike_, sw.type_, price / mkt.annuity_) / std::sqrt(T) * 1e4;
    }
    void BuildExperimentB1Quotes(const Date_& today,
                                 const MultiFactorGSRModelData_& gsr,
                                 double fwd,
                                 Vector_<VolQuote_>* qB1,
                                 Vector_<VolQuote_>* hB1) {
        const double atm1 = NormalIvBp(*gsr.curve_, MakeSwaption(today, 3, 1, fwd), PriceGSREuropeanOption(gsr, MakeSwaption(today, 3, 1, fwd), {32, true}).price_) * 1e-4;
        const double atm5 = NormalIvBp(*gsr.curve_, MakeSwaption(today, 3, 5, fwd), PriceGSREuropeanOption(gsr, MakeSwaption(today, 3, 5, fwd), {32, true}).price_) * 1e-4;
        const double atm10 = NormalIvBp(*gsr.curve_, MakeSwaption(today, 3, 10, fwd), PriceGSREuropeanOption(gsr, MakeSwaption(today, 3, 10, fwd), {32, true}).price_) * 1e-4;
        const auto smileB1 = [&](int tenor, double rk) {
            if (tenor == 1)
                return atm1 + 0.15 * rk + 3.0 * rk * rk;
            return (tenor == 10 ? atm10 - 0.12 * rk : atm5 + 0.015 * rk) + 3.0 * rk * rk;
        };
        for (const int tenor : {1, 10}) {
            for (const double rk : {-0.010, -0.005, 0.0, 0.005, 0.010})
                qB1->push_back({"3Yx" + String::FromInt(tenor) + "Y_" + String::FromInt(static_cast<int>(std::llround(rk * 1e4))),
                                MakeSwaption(today, 3, tenor, fwd + rk), smileB1(tenor, rk), 0.0005});
            for (const double rk : {-0.0075, 0.0075})
                hB1->push_back({"H3Yx" + String::FromInt(tenor) + "Y_" + String::FromInt(static_cast<int>(std::llround(rk * 1e4))),
                                MakeSwaption(today, 3, tenor, fwd + rk), smileB1(tenor, rk), 0.0005});
        }
        for (const double rk : {-0.010, 0.0, 0.010})
            hB1->push_back({"H3Yx5Y_" + String::FromInt(static_cast<int>(std::llround(rk * 1e4))), MakeSwaption(today, 3, 5, fwd + rk),
                            smileB1(5, rk), 0.0005});
    }
} // namespace

TEST(GsrSlvEnhancedTest, TestScalarDegeneracyMatchesBaseGsrSlvAndPreservesMartingale) {
    const Date_ today(2026, 1, 2);
    const auto gsr = BuildAligned2FGsr(today, 10);
    const double fwd = std::expm1(0.02);

    const Vector_<> shifts{-0.02, 0.0, 0.02};
    const Vector_<> times{0.0};
    Matrix_<> levVals(3, 1);
    levVals(0, 0) = 1.25;
    levVals(1, 0) = 1.00;
    levVals(2, 0) = 0.85;
    Handle_<GSRLeverageData_> scalarLev(new GSRLeverageData_("lev", shifts, times, levVals));

    GSRSLVSettings_ baseSet;
    baseSet.kappa_ = 1.0;
    baseSet.volOfVol_ = 0.35;
    baseSet.varianceCorrelations_ = {-0.2, 0.1};
    baseSet.maxStep_ = 0.25;
    const GSRSLVModelData_ baseModel("base_slv", gsr, scalarLev, baseSet);

    GSRSLVEnhancedModelData_ enhModel;
    enhModel.name_ = "enh_scalar";
    enhModel.gaussian_ = gsr;
    enhModel.leverage_ = GSRFactorLeverageData_::FromScalar(*scalarLev);
    enhModel.kappa_ = baseSet.kappa_;
    enhModel.volOfVol_ = baseSet.volOfVol_;
    enhModel.varianceCorrelations_ = baseSet.varianceCorrelations_;
    enhModel.maxStep_ = baseSet.maxStep_;
    enhModel.varianceScheme_ = GSRSLVVarianceScheme_::Value_::FullTruncationEuler;

    const Vector_<EuropeanRateOption_> opts{
        MakeSwaption(today, 3, 5, fwd - 0.01),
        MakeSwaption(today, 3, 5, fwd),
        MakeSwaption(today, 3, 5, fwd + 0.01),
    };

    const auto basePrices = PriceGSRSLVEuropeanOptions(baseModel, opts, GSRMonteCarloSettings_{8192, 1729, 32});
    const auto enhEuler = PriceGSRSLVEnhanced(enhModel, opts, 8192, 1729);
    enhModel.varianceScheme_ = GSRSLVVarianceScheme_::Value_::AndersenQE;
    const auto enhQe = PriceGSRSLVEnhanced(enhModel, opts, 8192, 1729);

    if (Dal::AAD::Jit::Available() && Dal::AAD::CurrentEngine() == "JIT") {
        ASSERT_TRUE(enhEuler.usedCompiledJit_);
        ASSERT_TRUE(enhQe.usedCompiledJit_);
    }

    ASSERT_LT(enhEuler.numeraireMartingaleError_, 2e-3);
    ASSERT_LT(enhQe.numeraireMartingaleError_, 2e-3);

    for (size_t i = 0; i < opts.size(); ++i) {
        const double combSe = std::hypot(basePrices[i].standardError_, enhEuler.standardErrors_[i]);
        ASSERT_NEAR(enhEuler.prices_[i], basePrices[i].price_, 3.5 * combSe + 1e-4);
        const double combSeQe = std::hypot(basePrices[i].standardError_, enhQe.standardErrors_[i]);
        ASSERT_NEAR(enhQe.prices_[i], basePrices[i].price_, 4.0 * combSeQe + 2e-4);
    }
}

TEST(GsrSlvEnhancedTest, TestExperimentB2AndersenQeEliminatesFellerViolationStepDrift) {
    const Date_ today(2026, 1, 2);
    const auto gsr = BuildAligned2FGsr(today, 10);
    const double fwd = std::expm1(0.02);

    const Swaption_ atmSw = MakeSwaption(today, 3, 5, fwd);
    const double atm5 = NormalIvBp(*gsr->curve_, atmSw, PriceGSREuropeanOption(*gsr, atmSw, {32, true}).price_) * 1e-4;

    // 1. Pure CIR Feller-violation stress check (kappa = 0.15, volOfVol = 1.65 -> 2*kappa = 0.30 << eta^2 = 2.7225):
    //    Isolate variance discretization drift between dt = 0.25 and dt = 1/16 on 3Yx5Y ATM swaption.
    {
        const Vector_<EuropeanRateOption_> stressOpts{atmSw};
        GSRSLVEnhancedModelData_ m;
        m.name_ = "feller_stress";
        m.gaussian_ = gsr;
        m.leverage_ = {false, true, {0.0}, {0.0}, {Matrix_<>(1, 1, 1.0)}};
        m.kappa_ = 0.15;
        m.volOfVol_ = 1.65;
        m.varianceCorrelations_ = {0.0, 0.0};

        const auto measureAtmDriftBp = [&](GSRSLVVarianceScheme_ scheme, double* combSeBpOut) {
            m.varianceScheme_ = scheme;
            m.maxStep_ = 0.25;
            const auto coarse = PriceGSRSLVEnhanced(m, stressOpts, 32768, 999);
            m.maxStep_ = 1.0 / 16.0;
            const auto fine = PriceGSRSLVEnhanced(m, stressOpts, 32768, 999);
            VolQuote_ dummy{"q", atmSw, 0.01, 0.001};
            const auto mkt = ConvertVolQuotes(*gsr->curve_, {dummy})[0];
            *combSeBpOut = std::hypot(coarse.standardErrors_[0], fine.standardErrors_[0]) / mkt.vega_ * 1e4;
            return std::abs(NormalIvBp(*gsr->curve_, atmSw, coarse.prices_[0]) - NormalIvBp(*gsr->curve_, atmSw, fine.prices_[0]));
        };

        double eulerSeBp = 0.0, qeSeBp = 0.0;
        const double eulerDriftBp = measureAtmDriftBp(GSRSLVVarianceScheme_::Value_::FullTruncationEuler, &eulerSeBp);
        const double qeDriftBp = measureAtmDriftBp(GSRSLVVarianceScheme_::Value_::AndersenQE, &qeSeBp);
        ASSERT_GT(eulerDriftBp, 2.5);
        ASSERT_GT(eulerDriftBp, 3.0 * eulerSeBp);
        ASSERT_LT(qeDriftBp, 1.5);
        ASSERT_LT(qeDriftBp, 2.5 * qeSeBp);
        ASSERT_LT(qeDriftBp, 0.35 * eulerDriftBp);
    }

    // 2. Full Experiment B2 quartic-wing calibration at coarse dt = 0.25 with Andersen QE:
    //    Must converge with active stochastic variance violating Feller and pass half-step validation.
    {
        const auto smileB2 = [&](double rk) { return atm5 - 0.04 * rk + 9.0 * rk * rk + 120.0 * rk * rk * rk * rk; };
        Vector_<VolQuote_> qB2, hB2;
        for (const double rk : {-0.015, -0.010, -0.005, 0.0, 0.005, 0.010, 0.015})
            qB2.push_back({"B2_" + String::FromInt(static_cast<int>(std::llround(rk * 1e4))), MakeSwaption(today, 3, 5, fwd + rk), smileB2(rk),
                           0.0005});
        for (const double rk : {-0.0125, -0.0075, 0.0075, 0.0125})
            hB2.push_back({"B2H_" + String::FromInt(static_cast<int>(std::llround(rk * 1e4))), MakeSwaption(today, 3, 5, fwd + rk), smileB2(rk),
                           0.0005});

        GSRSLVEnhancedModelData_ init;
        init.name_ = "b2_qe";
        init.gaussian_ = gsr;
        init.leverage_ = {false, true, {-0.03, -0.015, 0.0, 0.015, 0.03}, {0.0}, {Matrix_<>(5, 1, 1.0)}};
        init.kappa_ = 0.5;
        init.volOfVol_ = 0.5;
        init.varianceCorrelations_ = {0.0, 0.0};
        init.maxStep_ = 0.25;
        init.varianceScheme_ = GSRSLVVarianceScheme_::Value_::AndersenQE;

        Vector_<GSRSLVCalibrationParameter_> params{
            {"kappa", 0.1, 4.0, 1.0},
            {"volOfVol", 0.0, 1.5, 1.0},
        };
        for (int r = 0; r < 5; ++r)
            params.push_back({"leverage:" + String::FromInt(r) + ":0", 0.15, 3.0, 1.0});

        GSRSLVEnhancedCalibrationSettings_ cal;
        cal.pricingPaths_ = 4096;
        cal.validationPaths_ = 8192;
        cal.maxIterations_ = 15;
        cal.smoothingWeight_ = 0.01;

        const auto statsBefore = Dal::AAD::SweepStatistics();
        const auto res = CalibrateGSRSLVEnhanced(init, qB2, params, cal, hB2);
        const auto statsAfter = Dal::AAD::SweepStatistics();
        if (Dal::AAD::Jit::Available() && Dal::AAD::CurrentEngine() == "JIT") {
            ASSERT_TRUE(res.usedCompiledJit_);
            ASSERT_GT(statsAfter.jit_, statsBefore.jit_);
        }
        ASSERT_TRUE(res.numericalValidationPassed_);
        ASSERT_GT(res.model_.volOfVol_, 0.5);
        ASSERT_LT(res.inSampleIvRmseBp_, 1.5);
        ASSERT_LT(res.heldOutIvRmseBp_, 2.2);
    }
}

TEST(GsrSlvEnhancedTest, TestExperimentB1PerFactorLeverageSolvesOpposingCrossTenorSkew) {
    const Date_ today(2026, 1, 2);
    const auto gsr = BuildAligned2FGsr(today, 15);
    const double fwd = std::expm1(0.02);
    Vector_<VolQuote_> qB1, hB1;
    BuildExperimentB1Quotes(today, *gsr, fwd, &qB1, &hB1);

    GSRSLVEnhancedCalibrationSettings_ cal;
    cal.pricingPaths_ = 4096;
    cal.validationPaths_ = 8192;
    cal.maxIterations_ = 20;
    cal.smoothingWeight_ = 0.0;

    // 1. Scalar leverage baseline: cannot invert 3Yx10Y skew opposite to 3Yx1Y.
    GSRSLVEnhancedModelData_ scalarInit;
    scalarInit.name_ = "b1_scalar";
    scalarInit.gaussian_ = gsr;
    scalarInit.leverage_ = {false, true, {-0.03, -0.015, 0.0, 0.015, 0.03}, {0.0}, {Matrix_<>(5, 1, 1.0)}};
    scalarInit.kappa_ = 0.5;
    scalarInit.volOfVol_ = 0.0;
    scalarInit.maxStep_ = 0.25;
    scalarInit.varianceScheme_ = GSRSLVVarianceScheme_::Value_::AndersenQE;

    Vector_<GSRSLVCalibrationParameter_> scalarParams;
    for (int r = 0; r < 5; ++r)
        scalarParams.push_back({"leverage:" + String::FromInt(r) + ":0", 0.1, 3.0, 1.0});
    const auto scalarRes = CalibrateGSRSLVEnhanced(scalarInit, qB1, scalarParams, cal, hB1);
    const double scalarSkew10YBp = (scalarRes.modelNormalIvs_[9] - scalarRes.modelNormalIvs_[5]) * 1e4;
    ASSERT_GT(scalarSkew10YBp, 0.0);

    // 2. Per-factor leverage (3 knots per factor = 6 parameters, matching DiffFusion QG's 6-parameter budget):
    //    Slow factor calibrates to negative skew while fast factor calibrates to positive skew.
    GSRSLVEnhancedModelData_ pfInit = scalarInit;
    pfInit.name_ = "b1_perfactor";
    pfInit.leverage_ = GSRFactorLeverageData_::UniformPerFactor(2, {-0.025, 0.0, 0.025}, {0.0}, 1.0, false);

    Vector_<GSRSLVCalibrationParameter_> pfParams;
    for (int f = 0; f < 2; ++f)
        for (int r = 0; r < 3; ++r)
            pfParams.push_back({"leverage:" + String::FromInt(f) + ":" + String::FromInt(r) + ":0", 0.1, 3.5, 1.0});
    const auto pfRes = CalibrateGSRSLVEnhanced(pfInit, qB1, pfParams, cal, hB1);

    const double pfSkew1YBp = (pfRes.modelNormalIvs_[4] - pfRes.modelNormalIvs_[0]) * 1e4;
    const double pfSkew10YBp = (pfRes.modelNormalIvs_[9] - pfRes.modelNormalIvs_[5]) * 1e4;
    ASSERT_GT(pfSkew1YBp, 5.0);
    ASSERT_LT(pfSkew10YBp, -5.0);
    ASSERT_GT(pfRes.model_.leverage_.factorSurfaces_[0](0, 0), pfRes.model_.leverage_.factorSurfaces_[0](2, 0));
    ASSERT_LT(pfRes.model_.leverage_.factorSurfaces_[1](0, 0), pfRes.model_.leverage_.factorSurfaces_[1](2, 0));
    ASSERT_LT(pfRes.inSampleIvRmseBp_, 7.5);
    ASSERT_LT(pfRes.heldOutIvRmseBp_, 6.5);
    ASSERT_LT(pfRes.inSampleIvRmseBp_, 0.85 * scalarRes.inSampleIvRmseBp_);
    ASSERT_LT(pfRes.heldOutIvRmseBp_, 0.90 * scalarRes.heldOutIvRmseBp_);
    ASSERT_TRUE(pfRes.numericalValidationPassed_);
}

TEST(GsrSlvEnhancedTest, TestOwnFactorCoordinateEnablesConstantShortRateCurveShapeSmile) {
    const Date_ today(2026, 1, 2);
    const auto gsr = BuildAligned2FGsr(today, 15);
    const double fwd = std::expm1(0.02);

    // Asymmetric per-factor leverage indexed by own factor coordinate H_i(t) * X_i:
    // Factor 0 ramps up on positive twists while factor 1 ramps up symmetrically on negative twists.
    GSRSLVEnhancedModelData_ ownCoord;
    ownCoord.name_ = "own_coord";
    ownCoord.gaussian_ = gsr;
    ownCoord.leverage_ = GSRFactorLeverageData_::UniformPerFactor(2, {-0.02, 0.0, 0.02}, {0.0}, 1.0, true);
    ownCoord.leverage_.factorSurfaces_[0](0, 0) = 0.6;
    ownCoord.leverage_.factorSurfaces_[0](1, 0) = 1.0;
    ownCoord.leverage_.factorSurfaces_[0](2, 0) = 1.8;
    ownCoord.leverage_.factorSurfaces_[1](0, 0) = 1.8;
    ownCoord.leverage_.factorSurfaces_[1](1, 0) = 1.0;
    ownCoord.leverage_.factorSurfaces_[1](2, 0) = 0.6;
    ownCoord.kappa_ = 0.5;
    ownCoord.volOfVol_ = 0.35;
    ownCoord.maxStep_ = 0.25;
    ownCoord.varianceScheme_ = GSRSLVVarianceScheme_::Value_::AndersenQE;

    const Vector_<EuropeanRateOption_> opts{
        MakeSwaption(today, 3, 1, fwd - 0.01),
        MakeSwaption(today, 3, 1, fwd + 0.01),
        MakeSwaption(today, 3, 10, fwd - 0.01),
        MakeSwaption(today, 3, 10, fwd + 0.01),
    };
    const auto res = PriceGSRSLVEnhanced(ownCoord, opts, 8192, 2026);
    ASSERT_LT(res.numeraireMartingaleError_, 2e-3);

    // Factor 0 dominates 10Y (positive skew), while opposing factor 1 pulls 1Y skew lower relative to 10Y.
    const double iv1Lo = NormalIvBp(*gsr->curve_, std::get<Swaption_>(opts[0]), res.prices_[0]);
    const double iv1Hi = NormalIvBp(*gsr->curve_, std::get<Swaption_>(opts[1]), res.prices_[1]);
    const double iv10Lo = NormalIvBp(*gsr->curve_, std::get<Swaption_>(opts[2]), res.prices_[2]);
    const double iv10Hi = NormalIvBp(*gsr->curve_, std::get<Swaption_>(opts[3]), res.prices_[3]);
    ASSERT_GT(iv10Hi - iv10Lo, 5.0);
    ASSERT_GT((iv10Hi - iv10Lo) - (iv1Hi - iv1Lo), 3.0);
}

TEST(GsrSlvEnhancedTest, TestCompiledJitAadMatchesScalarFallbackAndFdCalibration) {
    const Date_ today(2026, 1, 2);
    const auto gsr = BuildAligned2FGsr(today, 10);
    const double fwd = std::expm1(0.02);

    GSRSLVEnhancedModelData_ m;
    m.name_ = "jit_parity";
    m.gaussian_ = gsr;
    m.leverage_ = GSRFactorLeverageData_::UniformPerFactor(2, {-0.02, 0.0, 0.02}, {0.0}, 1.0, false);
    m.leverage_.factorSurfaces_[0](0, 0) = 1.2;
    m.leverage_.factorSurfaces_[0](2, 0) = 0.85;
    m.leverage_.factorSurfaces_[1](0, 0) = 0.9;
    m.leverage_.factorSurfaces_[1](2, 0) = 1.15;
    m.kappa_ = 0.6;
    m.volOfVol_ = 0.45;
    m.varianceCorrelations_ = {-0.15, 0.10};
    m.maxStep_ = 0.25;
    m.varianceScheme_ = GSRSLVVarianceScheme_::Value_::AndersenQE;

    const Vector_<EuropeanRateOption_> opts{MakeSwaption(today, 3, 5, fwd - 0.01), MakeSwaption(today, 3, 5, fwd),
                                            MakeSwaption(today, 3, 5, fwd + 0.01)};
    const auto jitPx = PriceGSRSLVEnhanced(m, opts, 2048, 777);
    {
        Dal::AAD::EngineScope_ aadet("AADET");
        const auto scalarPx = PriceGSRSLVEnhanced(m, opts, 2048, 777);
        ASSERT_FALSE(scalarPx.usedCompiledJit_);
        for (size_t i = 0; i < opts.size(); ++i)
            ASSERT_NEAR(jitPx.prices_[i], scalarPx.prices_[i], 1e-12);
    }

    Vector_<VolQuote_> quotes;
    for (size_t i = 0; i < opts.size(); ++i) {
        const double iv = NormalIvBp(*gsr->curve_, std::get<Swaption_>(opts[i]), jitPx.prices_[i]) * 1e-4;
        quotes.push_back({"Q_" + String::FromInt(static_cast<int>(i)), opts[i], iv, 0.0005});
    }

    GSRSLVEnhancedModelData_ init = m;
    init.leverage_ = GSRFactorLeverageData_::UniformPerFactor(2, {-0.02, 0.0, 0.02}, {0.0}, 1.0, false);
    Vector_<GSRSLVCalibrationParameter_> params{{"leverage:0:0:0", 0.2, 2.5, 1.0}, {"leverage:0:2:0", 0.2, 2.5, 1.0},
                                                {"leverage:1:0:0", 0.2, 2.5, 1.0}, {"leverage:1:2:0", 0.2, 2.5, 1.0}};

    GSRSLVEnhancedCalibrationSettings_ calJit;
    calJit.pricingPaths_ = 2048;
    calJit.validationPaths_ = 2048;
    calJit.maxIterations_ = 12;
    calJit.useJitAadJacobian_ = true;
    const auto statsBefore = Dal::AAD::SweepStatistics();
    const auto resJit = CalibrateGSRSLVEnhanced(init, quotes, params, calJit);
    const auto statsAfter = Dal::AAD::SweepStatistics();

    GSRSLVEnhancedCalibrationSettings_ calFd = calJit;
    calFd.useJitAadJacobian_ = false;
    const auto resFd = CalibrateGSRSLVEnhanced(init, quotes, params, calFd);

    if (Dal::AAD::Jit::Available() && Dal::AAD::CurrentEngine() == "JIT") {
        ASSERT_TRUE(resJit.usedCompiledJit_);
        ASSERT_GT(statsAfter.jit_, statsBefore.jit_);
    }
    ASSERT_LT(resJit.inSampleIvRmseBp_, 0.25);
    ASSERT_NEAR(resJit.inSampleIvRmseBp_, resFd.inSampleIvRmseBp_, 0.25);
}
