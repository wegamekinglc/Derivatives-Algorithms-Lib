#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/overnightfuture.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/storage/json.hpp>

using namespace Dal;

namespace {
    const Date_ START(2032, 1, 5), END = START.AddDays(91), TODAY = START.AddDays(-5 * 365);
    const OvernightFutureHullWhite_<double> MODEL{.03, .0065};

    OvernightFutureSpec_ Quarter(bool compound, bool withPrefix = false) {
        OvernightFutureSpec_ s;
        s.index_ = "GBP-TEST-ON";
        s.currency_ = Ccy_("GBP");
        s.method_ = OvernightFutureMethod_(compound ? "Compound" : "Arithmetic");
        s.basis_ = DayBasis_("ACT_365F");
        s.start_ = START;
        s.end_ = s.settlement_ = END;
        s.contracts_ = 2.;
        s.pointValue_ = 2500.;
        s.referencePrice_ = 96.;
        if (withPrefix) {
            s.start_ = START.AddDays(-4);
            s.observations_.push_back({s.start_, START, DateTime_(START, 9)});
        }
        auto day = START;
        for (int i = 0; i < 65; ++i) {
            const auto next = day.AddDays(i % 5 == 4 ? 3 : 1);
            s.observations_.push_back({day, next, DateTime_(next, 9)});
            day = next;
        }
        return s;
    }

    auto Flat(double rate = .03) {
        const auto definition = MakeCurveDefinition("forecast", "GBP", CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD,
                                                    LogDfScheme_::Value_::LOG_LINEAR, {TODAY}, TODAY, DayBasis_("ACT_365F"));
        return BuildDiscountCurveT<double>(definition, {rate});
    }
} // namespace

TEST(OvernightConvexityTest, TestFiveYearForwardQuarterMatchesGaussianMoments) {
    const auto curve = Flat();
    for (const bool compound : {false, true}) {
        const PreparedOvernightFuture_ future(Quarter(compound), DateTime_(TODAY), MarketFixingSnapshot_());
        const auto value = future.EvaluateHullWhite(*curve, MODEL);
        ASSERT_NEAR(value.price_, compound ? 96.938400917314 : 96.952043073542, 1.e-10);
        ASSERT_NEAR(value.adjustment_ * 1.e4, compound ? -5.0351881121983 : -4.772794868056, 1.e-9);
        ASSERT_NEAR(value.margin_, 5000. * (value.price_ - 96.), 1.e-8);
    }
}

TEST(OvernightConvexityTest, TestClippedFactorsUseJointMomentsOfCompleteIntervals) {
    const auto curve = Flat();
    const auto check = [&](const Vector_<int>& days, double average, double compound) {
        for (const bool reinvest : {false, true}) {
            auto s = Quarter(reinvest);
            s.basis_ = DayBasis_("ACT_360");
            s.start_ = START.AddDays(1);
            s.observations_.clear();
            auto date = START;
            for (const int n : days) {
                const auto next = date.AddDays(n);
                s.observations_.push_back({date, next, DateTime_(next, 9)});
                date = next;
            }
            s.end_ = date.AddDays(-1);
            s.settlement_ = date;
            const PreparedOvernightFuture_ future(s, DateTime_(TODAY), MarketFixingSnapshot_());
            const auto value = future.EvaluateHullWhite(*curve, MODEL);
            ASSERT_NEAR(value.price_, reinvest ? compound : average, 1.e-10);
        }
    };
    check({4, 3, 5}, 96.9952866341087, 96.994296079814);
    check({4, 3}, 96.9954830400395, 96.9951229572686);
    check({4}, 96.995487097333, 96.995487097333);
}

TEST(OvernightConvexityTest, TestRejectInvalidGaussianInputs) {
    const PreparedOvernightFuture_ future(Quarter(true), DateTime_(TODAY), MarketFixingSnapshot_());
    const auto curve = Flat();
    const auto reject = [&](double a, double sigma) { ASSERT_THROW(static_cast<void>(future.EvaluateHullWhite(*curve, {a, sigma})), Exception_); };
    reject(-.01, .01);
    reject(.01, -.01);
    reject(std::numeric_limits<double>::infinity(), .01);
    reject(.02, std::numeric_limits<double>::quiet_NaN());
    reject(.03, 1.e6);
}

TEST(OvernightConvexityTest, TestReloadRebindsBothModelAndCurveWithoutDoubleCounting) {
    const PreparedOvernightFuture_ future(Quarter(true), DateTime_(TODAY), MarketFixingSnapshot_());
    const auto snapshot = future.ExportHullWhite(*Flat(), MODEL);
    ASSERT_NEAR(std::stod(snapshot->EventTexts().front().c_str()), -.00050351881121983, 1.e-13);
    const auto source = handle_cast<Script::ScriptProductData_>(JSON::ReadString(JSON::WriteString(*snapshot), false));
    const PreparedOvernightFutureScript_ script(future, *source);
    const auto curve = Flat(.04);
    for (const double sigma : {0., .0065, .012}) {
        const OvernightFutureHullWhite_<double> model{.05, sigma};
        const auto native = future.EvaluateHullWhite(*curve, model);
        ASSERT_NEAR(native.price_, future.Evaluate(*curve, native.adjustment_).price_, 1.e-10);
        if (sigma == 0.)
            ASSERT_DOUBLE_EQ(native.adjustment_, 0.);
        for (const bool compiled : {false, true}) {
            const auto value = script.EvaluateHullWhite(*curve, compiled, model);
            ASSERT_NEAR(value.price_, native.price_, 1.e-10);
            ASSERT_NEAR(value.margin_, native.margin_, 1.e-7);
            ASSERT_DOUBLE_EQ(value.adjustment_, native.adjustment_);
            ASSERT_NEAR(script.Evaluate(*curve, compiled).price_, future.Evaluate(*curve).price_, 1.e-10);
            ASSERT_THROW(static_cast<void>(script.EvaluateHullWhite(*curve, compiled, {.03, -.01})), Exception_);
        }
    }
}

TEST(OvernightConvexityTest, TestEachForecastIsBoundOnlyOnce) {
    struct CountedCurve_ : Tape::DiscountPWC_<double> {
        int* calls_;
        explicit CountedCurve_(int* calls) : DiscountPWC_("counted", "GBP", {TODAY}, {.03}), calls_(calls) {}
        double operator()(const Date_& from, const Date_& to) const override {
            ++*calls_;
            return DiscountPWC_::operator()(from, to);
        }
    };
    const PreparedOvernightFuture_ future(Quarter(true), DateTime_(TODAY), MarketFixingSnapshot_());
    int calls = 0;
    const CountedCurve_ curve(&calls);
    const auto source = future.ExportHullWhite(curve, MODEL);
    ASSERT_EQ(calls, 65);
    const PreparedOvernightFutureScript_ script(future, *source);
    for (int i = 0; i < 3; ++i) {
        calls = 0;
        const auto result = i == 0 ? future.EvaluateHullWhite(curve, MODEL) : script.EvaluateHullWhite(curve, i == 2, MODEL);
        ASSERT_NEAR(result.price_, 96.938400917314, 1.e-10);
        ASSERT_EQ(calls, 65);
    }
}

namespace {
    struct Risk_ {
        double price_, curve_, meanReversion_, volatility_;
    };

    Risk_ Risk(const PreparedOvernightFuture_& future, const PreparedOvernightFutureScript_& script, int mode, double a, double sigma) {
        AAD::RecordingScope_ recording;
        AAD::Number_ rate;
        OvernightFutureHullWhite_<AAD::Number_> model;
        recording.RegisterInput(rate, .03);
        recording.RegisterInput(model.meanReversion_, a);
        recording.RegisterInput(model.volatility_, sigma);
        recording.StartRecording();
        const Tape::DiscountPWC_<AAD::Number_> curve("forecast", "GBP", {TODAY}, {rate});
        auto result = mode == 0 ? future.EvaluateHullWhite(curve, model) : script.EvaluateHullWhite(curve, mode == 2, model);
        recording.FinishRecording();
        AAD::Adjoint(result.price_) = 1.;
        recording.Reverse();
        return {AAD::Value(result.price_), AAD::AdjointValue(rate), AAD::AdjointValue(model.meanReversion_), AAD::AdjointValue(model.volatility_)};
    }
} // namespace

TEST(OvernightConvexityTest, TestActiveCurveAndParametersMatchIndependentSensitivities) {
    for (const bool compound : {false, true}) {
        const PreparedOvernightFuture_ future(Quarter(compound), DateTime_(TODAY), MarketFixingSnapshot_());
        const auto source = future.Export(*Flat(), .0001);
        const auto restored = handle_cast<Script::ScriptProductData_>(JSON::ReadString(JSON::WriteString(*source), false));
        const PreparedOvernightFutureScript_ script(future, *restored);
        const auto price = [&](double f) { return future.EvaluateHullWhite(*Flat(f), MODEL).price_; };
        const double delta = (price(.03001) - price(.02999)) / .00002;
        for (int mode = 0; mode < 3; ++mode) {
            const auto risk = Risk(future, script, mode, .03, .0065);
            ASSERT_NEAR(risk.price_, price(.03), 1.e-10);
            ASSERT_NEAR(risk.curve_, delta, 1.e-6);
            ASSERT_NEAR(risk.meanReversion_, compound ? .251335993084 : .238402560626, 1.e-8);
            ASSERT_NEAR(risk.volatility_, compound ? -15.493851661151 : -14.685540555006, 1.e-8);
            const auto limit = Risk(future, script, mode, 0., .0065);
            ASSERT_NEAR(limit.price_, compound ? 96.930146376467 : 96.944217742212, 1.e-10);
            ASSERT_NEAR(limit.meanReversion_, compound ? .300592366642 : .284804625750, 1.e-8);
            ASSERT_NEAR(Risk(future, script, mode, 1.e-10, .0065).meanReversion_, limit.meanReversion_, 1.e-8);
            const auto zero = Risk(future, script, mode, .03, 0.);
            ASSERT_NEAR(zero.price_, future.Evaluate(*Flat()).price_, 1.e-10);
            ASSERT_DOUBLE_EQ(zero.volatility_, 0.);
            ASSERT_DOUBLE_EQ(zero.meanReversion_, 0.);
        }
    }
}

TEST(OvernightConvexityTest, TestShorterHorizonAndSlopingZeroCurve) {
    for (const bool compound : {false, true}) {
        const auto s = Quarter(compound);
        const PreparedOvernightFuture_ oneYear(s, DateTime_(START.AddDays(-365)), MarketFixingSnapshot_());
        ASSERT_NEAR(oneYear.EvaluateHullWhite(*Flat(), MODEL).price_, compound ? 96.985586124374 : 96.997165488220, 1.e-10);

        Vector_<Date_> knots{TODAY};
        Vector_<> rates{.04};
        for (const auto& row : s.observations_) {
            knots.push_back(row.rateStart_);
            const double sum = ((row.rateStart_ - TODAY) + (row.rateEnd_ - TODAY)) / 365.;
            rates.push_back(.015 + .005 * sum);
        }
        const Tape::DiscountPWC_<double> curve("steep", "GBP", knots, rates);
        const PreparedOvernightFuture_ fiveYears(s, DateTime_(TODAY), MarketFixingSnapshot_());
        const PreparedOvernightFutureScript_ script(fiveYears, *fiveYears.Export(*Flat()));
        const double expected = compound ? 93.269523752554 : 93.326488070791;
        ASSERT_NEAR(fiveYears.EvaluateHullWhite(curve, MODEL).price_, expected, 1.e-10);
        for (const bool compiled : {false, true})
            ASSERT_NEAR(script.EvaluateHullWhite(curve, compiled, MODEL).price_, expected, 1.e-10);
    }
}

TEST(OvernightConvexityTest, TestPublishedPrefixAndUnpublishedProjection) {
    const DateTime_ release(START, 9);
    const auto curve = Flat();
    for (const bool compound : {false, true}) {
        const auto s = Quarter(compound, true);
        const MarketFixingSnapshot_ history({{s.index_, {{release, .036}}}});
        const PreparedOvernightFuture_ fixed(s, release, history), pending(s, DateTime_(START, 8), history);
        const auto source = pending.ExportHullWhite(*curve, MODEL);
        const PreparedOvernightFutureScript_ script(fixed, *source);
        const double expected = compound ? 96.962742460714 : 96.974474559510;
        ASSERT_NEAR(fixed.EvaluateHullWhite(*curve, MODEL).price_, expected, 1.e-10);
        for (const bool compiled : {false, true})
            ASSERT_NEAR(script.EvaluateHullWhite(*curve, compiled, MODEL).price_, expected, 1.e-10);
        const auto native = pending.EvaluateHullWhite(*curve, MODEL);
        const double growth = std::exp(.03 * 4. / 365.) / (1. + .036 * 4. / 365.);
        ASSERT_NEAR(native.adjustment_, fixed.EvaluateHullWhite(*curve, MODEL).adjustment_ * (compound ? growth : 1.), 1.e-13);
        ASSERT_GT(native.price_, expected);
    }
}

TEST(OvernightConvexityTest, TestNoModelRiskAfterTheLastObservationStarts) {
    auto s = Quarter(true);
    s.end_ = s.settlement_ = START.AddDays(3);
    const DateTime_ release(s.end_, 9);
    s.observations_ = {{START, s.end_, release}};
    const MarketFixingSnapshot_ history({{s.index_, {{release, .036}}}});
    for (const auto& now : {DateTime_(START), DateTime_(START.AddDays(2)), release}) {
        const PreparedOvernightFuture_ future(s, now, history);
        const PreparedOvernightFutureScript_ script(future, *future.ExportHullWhite(*Flat(), MODEL));
        const auto result = future.EvaluateHullWhite(*Flat(), MODEL);
        ASSERT_DOUBLE_EQ(result.adjustment_, 0.);
        ASSERT_DOUBLE_EQ(result.price_, future.Evaluate(*Flat()).price_);
        for (int mode = 0; mode < 3; ++mode) {
            const auto risk = Risk(future, script, mode, .03, .0065);
            ASSERT_NEAR(risk.price_, result.price_, 1.e-10);
            ASSERT_DOUBLE_EQ(risk.volatility_, 0.);
            ASSERT_DOUBLE_EQ(risk.meanReversion_, 0.);
            if (now == release)
                ASSERT_DOUBLE_EQ(risk.curve_, 0.);
            else
                ASSERT_LT(risk.curve_, 0.);
        }
    }
}
