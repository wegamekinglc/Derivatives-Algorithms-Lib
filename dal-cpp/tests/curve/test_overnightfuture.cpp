#include <gtest/gtest.h>

#include <cmath>

#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/overnightfuture.hpp>
#include <dal/storage/json.hpp>

using namespace Dal;

namespace {
    const Date_ FIRST(2027, 1, 1), SECOND(2027, 1, 5), END(2027, 1, 6);
    const DateTime_ RELEASE1(SECOND, 9), RELEASE2(END, 9);
    const String_ ON = "USD-ON";

    OvernightFutureSpec_ Contract(bool compound) {
        OvernightFutureSpec_ s;
        s.index_ = ON;
        s.currency_ = Ccy_("USD");
        s.method_ = OvernightFutureMethod_(compound ? "Compound" : "Arithmetic");
        s.basis_ = DayBasis_("ACT_360");
        s.start_ = FIRST;
        s.end_ = s.settlement_ = END;
        s.observations_ = {{FIRST, SECOND, RELEASE1}, {SECOND, END, RELEASE2}};
        s.contracts_ = 2.;
        s.pointValue_ = 2500.;
        s.referencePrice_ = 96.;
        return s;
    }
    CurveDefinition_ Geometry() {
        return MakeCurveDefinition("forecast", "USD", CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD, LogDfScheme_::Value_::LOG_LINEAR, {END},
                                   FIRST, DayBasis_("ACT_365F"));
    }
    auto Projection(double f = .04) { return BuildDiscountCurveT<double>(Geometry(), {f}); }
    auto Reload(const PreparedOvernightFuture_& future) {
        const auto script = future.Export(*Projection());
        const auto restored = handle_cast<Script::ScriptProductData_>(JSON::ReadString(JSON::WriteString(*script), false));
        return PreparedOvernightFutureScript_(future, *restored);
    }
} // namespace

TEST(OvernightFutureTest, TestFinalSettlementInPointsAndCurrency) {
    const MarketFixingSnapshot_ history({{ON, {{RELEASE1, .036}, {RELEASE2, .054}}}});
    for (const bool compound : {false, true}) {
        const PreparedOvernightFuture_ future(Contract(compound), RELEASE2, history);
        const auto value = future.Evaluate(*Projection());
        ASSERT_NEAR(value.price_, compound ? 96.039568 : 96.04, 1.e-9);
        ASSERT_NEAR(value.margin_, compound ? 197.84 : 200., 1.e-6);
        const auto script = Reload(future);
        for (const bool compiled : {false, true}) {
            const auto replay = script.Evaluate(*Projection(.09), compiled);
            ASSERT_NEAR(replay.price_, value.price_, 1.e-9);
            ASSERT_NEAR(replay.margin_, value.margin_, 1.e-6);
        }
    }
}

TEST(OvernightFutureTest, TestMixedAndUnpublishedRatesRebindOnReplay) {
    const MarketFixingSnapshot_ history({{ON, {{RELEASE1, .036}, {RELEASE2, .054}}}});
    for (const bool compound : {false, true}) {
        auto spec = Contract(compound);
        spec.contracts_ = -2.;
        const PreparedOvernightFuture_ mixed(spec, RELEASE1, history);
        const auto script = Reload(mixed);
        for (const double f : {-.01, .04}) {
            const auto projection = Projection(f);
            const double last = std::expm1(f / 365.);
            const double rate = (.0004 + (compound ? 1.0004 : 1.) * last) * 72.;
            const double price = 100. * (1. - rate + .0002);
            const auto value = mixed.Evaluate(*projection, .0002);
            ASSERT_NEAR(value.price_, price, 1.e-9);
            ASSERT_NEAR(value.margin_, -5000. * (price - 96.), 1.e-6);
            for (const bool compiled : {false, true}) {
                const auto replay = script.Evaluate(*projection, compiled, .0002);
                ASSERT_NEAR(replay.price_, price, 1.e-9);
                ASSERT_NEAR(replay.margin_, value.margin_, 1.e-6);
            }
        }
    }
}

TEST(OvernightFutureTest, TestFullProjectionAndClippedFirstWeight) {
    const MarketFixingSnapshot_ history({{ON, {{RELEASE1, .036}, {RELEASE2, .054}}}});
    for (const bool compound : {false, true}) {
        auto s = Contract(compound);
        const double first = std::expm1(.04 * 4. / 365.), last = std::expm1(.04 / 365.);
        for (const bool clipped : {false, true}) {
            if (clipped)
                s.start_ = FIRST.AddDays(1);
            const PreparedOvernightFuture_ future(s, DateTime_(FIRST), history);
            const double x = first * (clipped ? .75 : 1.);
            const double accrued = x + last + (compound ? x * last : 0.);
            const double price = 100. * (1. - accrued * 360. / (clipped ? 4. : 5.));
            ASSERT_NEAR(future.Evaluate(*Projection()).price_, price, 1.e-9);
            ASSERT_NEAR(Reload(future).Evaluate(*Projection(), true).price_, price, 1.e-9);
        }
    }
}

TEST(OvernightFutureTest, TestNativeAndScriptRiskMatchAnalyticAndBumpedMargin) {
    const MarketFixingSnapshot_ history({{ON, {{RELEASE1, .036}}}});
    for (const bool compound : {false, true}) {
        const PreparedOvernightFuture_ future(Contract(compound), RELEASE1, history);
        const auto script = Reload(future);
        const double expected = -50. * 72. * (compound ? 1.0004 : 1.) * std::exp(.04 / 365.) / 365.;
        const auto margin = [&](double f) { return future.Evaluate(*Projection(f)).margin_; };
        ASSERT_NEAR((margin(.04001) - margin(.03999)) * 5., expected, 1.e-6);
        for (int mode = 0; mode < 3; ++mode) {
            auto* tape = AAD::Tape();
            AAD::Clear(*tape);
            auto inputs = RegisterCurveParameters({.04, .0002});
            AAD::NewRecording(*tape);
            const auto curve = BuildDiscountCurveT<AAD::Number_>(Geometry(), {inputs[0]});
            auto result = mode == 0 ? future.Evaluate(*curve, inputs[1]) : script.Evaluate(*curve, mode == 2, inputs[1]);
            AAD::Adjoint(result.margin_) = 1.;
            AAD::PropagateToStart(*tape);
            const double delta = AAD::AdjointValue(inputs[0]) * 1.e-4;
            const double adjustment = AAD::AdjointValue(inputs[1]) * 1.e-4;
            AAD::Clear(*tape);
            ASSERT_NEAR(delta, expected, 1.e-6);
            ASSERT_NEAR(adjustment, 50., 1.e-6);
        }
    }
}

TEST(OvernightFutureTest, TestPublicationTimeAndFinalPriceBoundary) {
    const MarketFixingSnapshot_ empty;
    const auto s = Contract(true);
    const PreparedOvernightFuture_ projected(s, RELEASE1, empty);
    ASSERT_NEAR(projected.Evaluate(*Projection()).price_, 100. * (1. - 72. * std::expm1(.04 * 5. / 365.)), 1.e-9);
    ASSERT_THROW(PreparedOvernightFuture_(s, DateTime_(SECOND, 9, 1), empty), Exception_);
    const MarketFixingSnapshot_ history({{ON, {{RELEASE1, .036}, {RELEASE2, .054}}}});
    ASSERT_THROW(PreparedOvernightFuture_(s, DateTime_(END.AddDays(1)), history), Exception_);
    const PreparedOvernightFuture_ settled(s, RELEASE2, history);
    ASSERT_THROW(static_cast<void>(settled.Evaluate(*Projection(), .0002)), Exception_);
    ASSERT_THROW(static_cast<void>(Reload(settled).Evaluate(*Projection(), true, .0002)), Exception_);
}

TEST(OvernightFutureTest, TestRejectInvalidScheduleAndEconomics) {
    const auto reject = [](const OvernightFutureSpec_& s) {
        ASSERT_THROW(PreparedOvernightFuture_(s, DateTime_(FIRST), MarketFixingSnapshot_()), Exception_);
    };
    auto s = Contract(false);
    s.start_ = Date_();
    reject(s);
    s = Contract(false);
    s.end_ = FIRST;
    reject(s);
    s = Contract(true);
    s.settlement_ = SECOND;
    reject(s);
    s = Contract(false);
    s.observations_[0].rateEnd_ = SECOND.AddDays(-1);
    reject(s);
    s.observations_[0].rateEnd_ = END;
    reject(s);
    s = Contract(true);
    s.observations_[1].publication_ = RELEASE1;
    reject(s);
    s = Contract(true);
    s.observations_.pop_back();
    reject(s);
    s = Contract(false);
    s.pointValue_ = 0.;
    reject(s);
    s = Contract(false);
    s.method_ = {};
    reject(s);
}

TEST(OvernightFutureTest, TestScriptRejectsAnotherIndexOrPublicationSchedule) {
    const MarketFixingSnapshot_ empty;
    const PreparedOvernightFuture_ future(Contract(true), DateTime_(FIRST), empty);
    const auto source = future.Export(*Projection());
    auto s = Contract(true);
    s.index_ = "USD-OTHER";
    const PreparedOvernightFuture_ other(s, DateTime_(FIRST), empty);
    ASSERT_THROW(PreparedOvernightFutureScript_(other, *source), Exception_);
    s = Contract(true);
    s.observations_[1].publication_ = DateTime_(END, 10);
    const PreparedOvernightFuture_ later(s, DateTime_(FIRST), empty);
    ASSERT_THROW(PreparedOvernightFutureScript_(later, *source), Exception_);
    auto events = source->EventTexts();
    events.back() = "MARGIN PAYS 1";
    const Script::ScriptProductData_ changed(source->Name(), source->Dates(), events);
    ASSERT_THROW(PreparedOvernightFutureScript_(future, changed), Exception_);
}

TEST(OvernightFutureTest, TestRefitFromBumpedPricePoints) {
    const MarketFixingSnapshot_ history({{ON, {{RELEASE1, .036}}}});
    for (const bool compound : {false, true}) {
        const PreparedOvernightFuture_ future(Contract(compound), RELEASE1, history);
        const auto script = Reload(future);
        const double first = .036 * 4. / 360.;
        const auto residual = [&](double price) {
            const double accrued = (1. - price / 100.) * 5. / 360.;
            const double forward = 365. * std::log1p((accrued - first) / (compound ? 1. + first : 1.));
            return script.Evaluate(*Projection(forward), true).margin_;
        };
        const double quote = 96.05;
        ASSERT_NEAR(residual(quote), 250., 1.e-6);
        ASSERT_NEAR((residual(quote + .01) - residual(quote - .01)) * .5, 50., 1.e-6);
    }
}

TEST(OvernightFutureTest, TestQuarterlyWindowInAct365F) {
    auto s = Contract(true);
    s.basis_ = DayBasis_("ACT_365F");
    s.end_ = s.settlement_ = FIRST.AddDays(91);
    s.observations_.clear();
    for (auto start = FIRST; start < s.end_;) {
        const auto next = Holidays::NextBus(Holidays::None(), start.AddDays(1));
        s.observations_.push_back({start, next, DateTime_(next, 9)});
        start = next;
    }
    const PreparedOvernightFuture_ future(s, DateTime_(FIRST), MarketFixingSnapshot_());
    auto geometry = Geometry();
    geometry.nodeDates_ = {s.end_};
    const auto projection = BuildDiscountCurveT<double>(geometry, {.04});
    const double expected = 100. * (1. - std::expm1(.04 * 91. / 365.) * 365. / 91.);
    const auto source = future.Export(*projection);
    const PreparedOvernightFutureScript_ script(future, *source);
    ASSERT_NEAR(future.Evaluate(*projection).price_, expected, 1.e-9);
    ASSERT_NEAR(script.Evaluate(*projection, true).price_, expected, 1.e-9);
    ASSERT_NEAR(script.Evaluate(*projection, false).price_, expected, 1.e-9);
}

TEST(OvernightFutureTest, TestCompoundingRequiresPositiveGrowthAndTheContractCurrency) {
    const MarketFixingSnapshot_ history({{ON, {{RELEASE1, -91.}}}});
    const PreparedOvernightFuture_ future(Contract(true), RELEASE1, history);
    ASSERT_THROW(static_cast<void>(future.Evaluate(*Projection())), Exception_);
    ASSERT_THROW(static_cast<void>(future.Export(*Projection())), Exception_);
    auto geometry = Geometry();
    geometry.ccy_ = "EUR";
    const auto foreign = BuildDiscountCurveT<double>(geometry, {.04});
    const PreparedOvernightFuture_ live(Contract(false), DateTime_(FIRST), history);
    ASSERT_THROW(static_cast<void>(Reload(live).Evaluate(*foreign, true)), Exception_);
    ASSERT_THROW(static_cast<void>(live.Evaluate(*foreign)), Exception_);
}
