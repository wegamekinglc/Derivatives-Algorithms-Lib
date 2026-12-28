#include <gtest/gtest.h>

#include <limits>

#include <dal/curve/xccyrfrcalibration.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/xccyrfr.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2029, 1, 8), FIRST(2030, 1, 8), SECOND(2031, 1, 8), END(2032, 1, 8);
    const DateTime_ VALUATION(TODAY, 10);
    const XccyCashCollateral_ USD(Ccy_("USD"), "CASH"), GBP(Ccy_("GBP"), "OTHER");

    Handle_<DiscountCurve_> Flat(const String_& currency, double rate) {
        return Handle_<DiscountCurve_>(new Tape::DiscountPWC_<double>("flat", currency, {TODAY}, {rate}));
    }

    XccyRfrSwap_ Swap(const XccyCashCollateral_& agreement, const Vector_<Date_>& dates, double quote) {
        XccyRfrSwap_ trade{agreement,
                           {Ccy_("USD"), 1.1e6, {"USD-ON", 11, 0}, DayBasis_("ACT_360"), {"US", {}}, dates},
                           {Ccy_("EUR"), 1.e6, {"EUR-ON", 11, 0}, DayBasis_("ACT_360"), {"EU", {}}, dates},
                           quote};
        trade.initialNotionalExchange_ = trade.finalNotionalExchange_ = true;
        return trade;
    }

    XccyRfrCalibrationSpec_ Spec() {
        XccyRfrCalibrationSpec_ spec;
        spec.valuation_ = VALUATION;
        spec.fxSpot_ = 1.1;
        spec.domesticDiscounts_ = {{USD, Flat("USD", .04)}};
        spec.projections_ = {{"USD-ON", Flat("USD", .045)}, {"EUR-ON", Flat("EUR", .027)}};
        spec.instruments_ = {Swap(USD, {TODAY, FIRST}, -.002061335399774157), Swap(USD, {TODAY, FIRST, SECOND}, -.003061257411941364),
                             Swap(USD, {TODAY, FIRST, SECOND, END}, -.004235963373963165)};
        return spec;
    }

    PreparedXccyRfr_ Replay(const XccyRfrSwap_& trade) {
        return {Script::LoadXccyRfrScriptJson(Script::DumpXccyRfrScriptJson(trade)), VALUATION, MarketFixingSnapshot_()};
    }
} // namespace

TEST(XccyRfrCalibrationTest, TestFitThreeMaturitiesAndRepriceReplayedQuotes) {
    const auto spec = Spec();
    const auto fit = PreparedXccyRfrCalibration_(spec).Fit();
    ASSERT_EQ(fit.Pillars(), (Vector_<Date_>{FIRST, SECOND, END}));
    const Vector_<> target{.024, .026, .0285};
    ASSERT_EQ(fit.Forwards().size(), target.size());
    ASSERT_EQ(fit.ModelSpreads().size(), target.size());
    for (size_t i = 0; i < target.size(); ++i) {
        ASSERT_NEAR(fit.Forwards()[i], target[i], 1.e-11);
        ASSERT_NEAR(fit.ModelSpreads()[i], spec.instruments_[i].spread_, 1.e-12);
        const auto plan = Replay(spec.instruments_[i]);
        const Script::PreparedXccyRfrScript_ script(plan);
        ASSERT_NEAR(plan.Evaluate(fit.Market()).pv_, 0., 1.e-6);
        for (bool compiled : {false, true})
            ASSERT_NEAR(script.Evaluate(fit.Market(), compiled).pv_, 0., 1.e-6);
    }
    const auto trade = Replay(Swap(USD, {FIRST, SECOND, END}, .001));
    ASSERT_NEAR(trade.Evaluate(fit.Market()).pv_, -12900.023128494, 1.e-6);
}

namespace {
    XccyRfrCalibrationSpec_ Switched() {
        auto spec = Spec();
        const XccyCashSchedule_ schedule({{TODAY, FIRST, USD}, {FIRST, END, GBP}});
        spec.domesticDiscounts_.emplace_back(GBP, Flat("USD", .037));
        for (auto& instrument : spec.instruments_)
            instrument.collateral_ = schedule.Collateral();
        spec.instruments_[1].spread_ = -.004573402807022740;
        spec.instruments_[2].spread_ = -.006250497343499992;
        return spec;
    }

    template <class T_>
    T_ Price(const PreparedXccyRfr_& plan, const Script::PreparedXccyRfrScript_& script, const XccyRfrMarket_<T_>& market, int mode) {
        return mode == 0 ? plan.Evaluate(market).pv_ : script.Evaluate(market, mode == 2).pv_;
    }

    void CheckRisk(const PreparedXccyRfrCalibration_& calibration, const XccyRfrSwap_& trade, double target, const Vector_<>& expected) {
        const auto plan = Replay(trade);
        const Script::PreparedXccyRfrScript_ script(plan);
        const auto fit = calibration.Fit();
        const auto& quotes = fit.Quotes();
        Vector_<> bumped(quotes.size());
        for (size_t i = 0; i < quotes.size(); ++i) {
            auto up = quotes, down = quotes;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const auto plus = calibration.Fit(up), minus = calibration.Fit(down);
            bumped[i] = (plan.Evaluate(plus.Market()).pv_ - plan.Evaluate(minus.Market()).pv_) * 50.;
            ASSERT_NEAR(bumped[i], expected[i], 1.e-6);
        }
        for (int mode = 0; mode < 3; ++mode) {
            ASSERT_NEAR(Price(plan, script, fit.Market(), mode), target, 1.e-6);
            AAD::RecordingScope_ tape;
            Vector_<AAD::Number_> inputs(quotes.size());
            for (size_t i = 0; i < quotes.size(); ++i)
                tape.RegisterInput(inputs[i], quotes[i]);
            tape.StartRecording();
            const auto active = fit.Record(&tape, inputs);
            auto pv = Price(plan, script, active.Market(), mode);
            tape.FinishRecording();
            AAD::Adjoint(pv) = 1.;
            tape.Reverse();
            ASSERT_NEAR(AAD::Value(pv), target, 1.e-6);
            for (size_t i = 0; i < quotes.size(); ++i)
                ASSERT_NEAR(AAD::AdjointValue(inputs[i]) * 1.e-4, bumped[i], 1.e-6) << mode << " " << i;
        }
    }
} // namespace

TEST(XccyRfrCalibrationTest, TestImplicitQuoteAdjointsMatchAnalyticRiskAndBumpRefit) {
    const PreparedXccyRfrCalibration_ single(Spec());
    CheckRisk(single, Swap(USD, {FIRST, SECOND, END}, .001), -12900.023128494, {-107.154711061, 0., 309.024091177});
    const auto spec = Switched();
    const PreparedXccyRfrCalibration_ switched(spec);
    const auto fit = switched.Fit();
    const Vector_<> rates{.024, .026, .0285};
    for (size_t i = 0; i < rates.size(); ++i) {
        ASSERT_NEAR(fit.Forwards()[i], rates[i], 1.e-11);
        const Script::PreparedXccyRfrScript_ script(Replay(spec.instruments_[i]));
        ASSERT_NEAR(script.Evaluate(fit.Market(), true).pv_, 0., 1.e-6);
    }
    CheckRisk(switched, Swap(spec.instruments_[0].collateral_, {FIRST, SECOND, END}, .001), -19191.006762539, {-107.154711061, 0., 309.928695925});
}

TEST(XccyRfrCalibrationTest, TestRejectAmbiguousPillarsAndInconsistentMarket) {
    auto spec = Spec();
    spec.instruments_.clear();
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    spec = Spec();
    spec.instruments_[1] = spec.instruments_[0];
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    spec = Spec();
    spec.instruments_[2].collateral_ = GBP;
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    spec = Switched();
    spec.domesticDiscounts_.pop_back();
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    spec = Spec();
    spec.domesticDiscounts_.front().second = Flat("EUR", .04);
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    spec = Spec();
    spec.projections_.erase("EUR-ON");
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    spec = Spec();
    spec.lowerForward_ = 1.;
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    spec = Spec();
    spec.upperForward_ = std::numeric_limits<double>::infinity();
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
}

TEST(XccyRfrCalibrationTest, TestRejectDegenerateQuotesAndUnbracketedRoot) {
    auto spec = Spec();
    spec.projections_["EUR-ON"] = Flat("EUR", 0.);
    spec.instruments_[0].finalNotionalExchange_ = false;
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec).Fit(), Exception_);
    spec = Spec();
    spec.upperForward_ = .01;
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec).Fit(), Exception_);
    const PreparedXccyRfrCalibration_ calibration(Spec());
    ASSERT_THROW((void)calibration.Fit({.01}), Exception_);
    ASSERT_THROW((void)calibration.Fit({0., std::numeric_limits<double>::quiet_NaN(), 0.}), Exception_);
}

TEST(XccyRfrCalibrationTest, TestRecordRequiresExactFittedQuoteValues) {
    const auto fit = PreparedXccyRfrCalibration_(Spec()).Fit();
    AAD::RecordingScope_ tape;
    Vector_<AAD::Number_> inputs(fit.Quotes().size());
    for (size_t i = 0; i < inputs.size(); ++i)
        tape.RegisterInput(inputs[i], fit.Quotes()[i] + (i == 1 ? 1.e-6 : 0.));
    tape.StartRecording();
    ASSERT_THROW((void)fit.Record(&tape, inputs), Exception_);
}

TEST(XccyRfrCalibrationTest, TestOffGridResetDependsOnAllQuotes) {
    auto trade = Swap(USD, {Date_(2030, 7, 8), SECOND, Date_(2031, 7, 8)}, .001);
    trade.notionalMode_ = XccyNotionalMode_::Value_::MARK_TO_MARKET;
    trade.fxFixingTimes_ = {DateTime_(SECOND.AddDays(-1), 10)};
    CheckRisk(PreparedXccyRfrCalibration_(Spec()), trade, -6490.543932515, {-53.318314091, -.315530001, 153.358003591});
    const auto spec = Switched();
    trade.collateral_ = spec.instruments_.front().collateral_;
    trade.receiveNonSpreadPaySpread_ = false;
    CheckRisk(PreparedXccyRfrCalibration_(spec), trade, 9632.820950104, {53.314592476, .620979223, -153.806927750});
}

TEST(XccyRfrCalibrationTest, TestReversedPairForeignSpreadAndNegativeForwards) {
    auto spec = Spec();
    spec.fxSpot_ = 1. / spec.fxSpot_;
    const auto domestic = Flat("EUR", .025);
    spec.domesticDiscounts_ = {{USD, domestic}};
    const Vector_<> target{-.012, .017, -.003};
    XccyCashCurveBook_<> book;
    book.AddDiscount(USD, domestic);
    book.AddDiscount(USD,
                     Handle_<DiscountCurve_>(new Tape::DiscountPWC_<double>("test", "USD", {TODAY, FIRST.AddDays(2), SECOND.AddDays(2)}, target)));
    const CurrencyPair_ pair(Ccy_("EUR"), Ccy_("USD"));
    const XccyRfrMarket_<> market{book.Bind(USD, pair, VALUATION, spec.fxSpot_), spec.projections_};
    for (auto& trade : spec.instruments_) {
        std::swap(trade.domestic_, trade.foreign_);
        trade.spreadOnForeignLeg_ = true;
        trade.foreign_.paymentLag_ = 2;
        trade.domestic_.paymentLag_ = 1;
        const auto& dates = trade.domestic_.boundaries_;
        if (dates.size() > 2) {
            trade.notionalMode_ = XccyNotionalMode_::Value_::MARK_TO_MARKET;
            for (size_t i = 1; i + 1 < dates.size(); ++i)
                trade.fxFixingTimes_.emplace_back(dates[i].AddDays(-1), 10);
        }
        trade.spread_ = Script::PreparedXccyRfrScript_(Replay(trade)).Evaluate(market, true).ParSpread();
    }
    const auto fit = PreparedXccyRfrCalibration_(spec).Fit();
    for (size_t i = 0; i < target.size(); ++i)
        ASSERT_NEAR(fit.Forwards()[i], target[i], 1.e-11);
    ASSERT_EQ(fit.Pillars()[0], FIRST.AddDays(2));
    ASSERT_EQ(fit.Pillars()[1], SECOND.AddDays(2));
    ASSERT_EQ(fit.Pillars()[2], END.AddDays(4));
    for (const auto& trade : spec.instruments_) {
        const Script::PreparedXccyRfrScript_ script(Replay(trade));
        ASSERT_NEAR(script.Evaluate(fit.Market(), false).pv_, 0., 1.e-6);
    }
}

TEST(XccyRfrCalibrationTest, TestFitPreservesCallerRecording) {
    const PreparedXccyRfrCalibration_ calibration(Spec());
    AAD::RecordingScope_ tape;
    AAD::Number_ x;
    tape.RegisterInput(x, 3.);
    tape.StartRecording();
    ASSERT_THROW((void)calibration.Fit(), Exception_);
    AAD::Number_ y = x * x;
    tape.FinishRecording();
    AAD::Adjoint(y) = 1.;
    tape.Reverse();
    ASSERT_DOUBLE_EQ(AAD::AdjointValue(x), 6.);
}

TEST(XccyRfrCalibrationTest, TestFitRestoresVectorAdjointMode) {
    const auto mode = AAD::SetNumResultsForAAD(true, 2);
    const auto fit = PreparedXccyRfrCalibration_(Spec()).Fit();
    ASSERT_NEAR(fit.Forwards()[1], .026, 1.e-11);
    ASSERT_TRUE(AAD::Tape()->multi_);
    ASSERT_EQ(AAD::Tape()->numAdj_, 2U);
}

TEST(XccyRfrCalibrationTest, TestOnePillarWithHistoryAndIndependentRefit) {
    auto spec = Spec();
    spec.instruments_.erase(spec.instruments_.begin() + 1, spec.instruments_.end());
    spec.valuation_ = DateTime_(TODAY, 12);
    ASSERT_THROW((void)PreparedXccyRfrCalibration_(spec), Exception_);
    const DateTime_ observed(TODAY, 11);
    spec.fixings_ = Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_({{"USD-ON", {{observed, .03}}}, {"EUR-ON", {{observed, .02}}}}));
    const PreparedXccyRfrCalibration_ calibration(spec);
    const auto original = calibration.Fit();
    const auto bumped = calibration.Fit({original.Quotes()[0] + .0001});
    const auto& swap = spec.instruments_.front();
    const auto replay = Script::LoadXccyRfrScriptJson(Script::DumpXccyRfrScriptJson(swap));
    const Script::PreparedXccyRfrScript_ script(PreparedXccyRfr_(replay, spec.valuation_, *spec.fixings_));
    ASSERT_NEAR(script.Evaluate(bumped.Market(), true, bumped.Quotes()[0]).pv_, 0., 1.e-6);
    ASSERT_NEAR(script.Evaluate(original.Market(), true).pv_, 0., 1.e-6);
    ASSERT_NEAR(script.Evaluate(bumped.Market(), false).ParSpread() - swap.spread_, .0001, 1.e-12);
}

TEST(XccyRfrCalibrationTest, TestCompiledJitMatchesAadetAndUsesJitSweeps) {
    const auto spec = Spec();
    const auto aadetFit = [&] {
        const AAD::EngineScope_ scope("AADET");
        return PreparedXccyRfrCalibration_(spec).Fit();
    }();
    const size_t beforeJit = AAD::SweepStatistics().jit_;
    const auto jitFit = [&] {
        const AAD::EngineScope_ scope("JIT");
        return PreparedXccyRfrCalibration_(spec).Fit();
    }();
    if (AAD::JitAvailable())
        ASSERT_GT(AAD::SweepStatistics().jit_, beforeJit);
    ASSERT_EQ(jitFit.Forwards().size(), aadetFit.Forwards().size());
    for (size_t i = 0; i < jitFit.Forwards().size(); ++i)
        ASSERT_NEAR(jitFit.Forwards()[i], aadetFit.Forwards()[i], 1.e-12);
}
