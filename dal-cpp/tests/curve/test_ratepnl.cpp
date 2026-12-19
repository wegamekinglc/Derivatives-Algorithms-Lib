#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/curve/ratepnl.hpp>

using Dal::Date_;
using Dal::EventRateSnapshot_;
using Dal::Exception_;
using Dal::ExplainTermPnl;
using Dal::MarketFixingSnapshot_;
using Dal::TermPnlPosition_;
using Dal::Vector_;

namespace {
    const Date_ OPEN_DATE(2029, 12, 3), CLOSE_DATE(2029, 12, 4), HORIZON(2030, 1, 31);
    const Dal::Ccy_ USD("USD");
    const Dal::TermCollateral_ CSA{USD, Dal::CollateralType_("OIS"), "CSA1"};
    const Dal::TermIndex_ BASE{USD, "BASE", Dal::PeriodLength_("1M")}, TERM{USD, "TERM1", Dal::PeriodLength_("1M")};
    const Dal::TermPnlRoutes_ ROUTES{CSA, BASE, TERM};

    EventRateSnapshot_ Snapshot(const Date_& date, const Vector_<>& quotes) {
        const auto middle = date.AddDays(15);
        return {{HORIZON, {{"Short", date}, {"Long", middle}}},
                {HORIZON, {{"Spread", date}}},
                {{"O15", date, middle}, {"O45", date, date.AddDays(45)}, {"T31", date, date.AddDays(31), true}},
                quotes};
    }
    const auto FIRST = Snapshot(OPEN_DATE, {.041, .038, .042}), LAST = Snapshot(CLOSE_DATE, {.0411, .0377, .0426});
    const Vector_<> SYNTHETIC{.04069398163222693, .03789768413792438, .04185164450473298};
    const Dal::DayBasis_ ACT("ACT_360");
    const Dal::TermCoupon_ FUTURE_COUPON{CSA, TERM, {},  OPEN_DATE.AddDays(10), OPEN_DATE.AddDays(10), OPEN_DATE.AddDays(40), OPEN_DATE.AddDays(42),
                                         ACT, 1.e7, .043};
    const Dal::TermCoupon_ BASIS{CSA, TERM, BASE, CLOSE_DATE, OPEN_DATE.AddDays(3), OPEN_DATE.AddDays(34), OPEN_DATE.AddDays(36), ACT, 1.e7, .003};
    const Dal::TermCoupon_ CASH{CSA, TERM, {}, CLOSE_DATE.AddDays(-30), CLOSE_DATE.AddDays(-30), CLOSE_DATE, CLOSE_DATE, ACT, 1.e6, .042};
    const Dal::Handle_<MarketFixingSnapshot_>
        HISTORY(new MarketFixingSnapshot_({{TERM.FixingKey(), {{Dal::DateTime_(CLOSE_DATE, 0.), .045}, {Dal::DateTime_(CASH.fixing_, 0.), .045}}},
                                           {BASE.FixingKey(), {{Dal::DateTime_(CLOSE_DATE, 0.), .039}}}}));

    Vector_<TermPnlPosition_> Portfolio() {
        auto added = FUTURE_COUPON;
        added.strike_ = .041;
        return {{"Long", FUTURE_COUPON, 1., {}, -2040., -1555.}, {"Basis", BASIS, -.5}, {"Cash", CASH}, {"New", added, 1., 90.}};
    }
} // namespace

TEST(RatePnlTest, TestTwoCloseAttribution) {
    for (bool compiled : {false, true}) {
        const auto p = ExplainTermPnl(ROUTES, FIRST, LAST, Portfolio(), HISTORY, compiled);
        ASSERT_NEAR(p.opening_, -1934.048254633, 1.e-6);
        ASSERT_NEAR(p.closing_, -2740.765701700, 1.e-6);
        ASSERT_NEAR(p.settledCash_, 250., 1.e-8);
        ASSERT_DOUBLE_EQ(p.entryCost_, 90.);
        ASSERT_NEAR(p.total_, -646.717447067, 1.e-6);
        ASSERT_NEAR(p.theta_, -.220293681, 1.e-6);
        ASSERT_NEAR(p.interpolation_, 76.300006445, 1.e-6);
        ASSERT_NEAR(p.fixing_, -1142.837887640, 1.e-6);
        ASSERT_NEAR(p.delta_, 407.312663909, 1.e-6);
        ASSERT_NEAR(p.capture_, 1.606902357, 1.e-6);
        ASSERT_NEAR(p.newTrades_, 11.124667455, 1.e-6);
        ASSERT_NEAR(p.residual_, -.003505912, 1.e-6);
        ASSERT_NEAR(p.theta_ + p.interpolation_ + p.fixing_ + p.delta_ + p.capture_ + p.newTrades_ + p.residual_, p.total_, 1.e-9);
    }
}

TEST(RatePnlTest, TestClosingQuoteRiskAfterFixing) {
    const auto p = ExplainTermPnl(ROUTES, FIRST, LAST, Portfolio(), HISTORY);
    const Vector_<> dv01{-35.387593706, 35.315199302, 82.955940791};
    ASSERT_EQ(p.buckets_.size(), dv01.size());
    double delta = 0.;
    for (size_t i = 0; i < dv01.size(); ++i) {
        const auto& bucket = p.buckets_[i];
        ASSERT_EQ(bucket.id_, LAST.periods_[i].id_);
        ASSERT_NEAR(bucket.synthetic_, SYNTHETIC[i], 1.e-13);
        ASSERT_NEAR(bucket.moveBp_, (LAST.quotes_[i] - SYNTHETIC[i]) * 1.e4, 1.e-9);
        ASSERT_NEAR(bucket.dv01_, dv01[i], 1.e-6);
        ASSERT_NEAR(bucket.contribution_, bucket.dv01_ * bucket.moveBp_, 1.e-10);
        delta += bucket.contribution_;
    }
    ASSERT_NEAR(delta, p.delta_, 1.e-10);
}

TEST(RatePnlTest, TestRejectUnobservableOrAmbiguousPositions) {
    for (bool compiled : {false, true}) {
        const auto run = [&](const Vector_<TermPnlPosition_>& positions) {
            return ExplainTermPnl(ROUTES, FIRST, LAST, positions, HISTORY, compiled);
        };
        ASSERT_THROW((void)run({{"x", BASIS}, {"X", FUTURE_COUPON}}), Exception_);
        ASSERT_THROW((void)run({{" ", BASIS}}), Exception_);
        ASSERT_THROW((void)run({{"New", FUTURE_COUPON, 1., 0., 12.}}), Exception_);
        ASSERT_THROW((void)run({{"Cash", CASH, 1., {}, {}, 1.}}), Exception_);
        auto unknown = CASH;
        unknown.receive_.family_ = "OTHER";
        ASSERT_THROW((void)run({{"Unknown", unknown}}), Exception_);
    }
}

TEST(RatePnlTest, TestValidateAmountsAndArithmetic) {
    const auto run = [](const TermPnlPosition_& position) { return ExplainTermPnl(ROUTES, FIRST, LAST, {position}, HISTORY); };
    const auto inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
    ASSERT_THROW((void)run({"n", FUTURE_COUPON, nan}), Exception_);
    ASSERT_THROW((void)run({"n", FUTURE_COUPON, std::numeric_limits<double>::max()}), Exception_);
    ASSERT_THROW((void)run({"n", FUTURE_COUPON, 1., inf}), Exception_);
    ASSERT_THROW((void)run({"n", FUTURE_COUPON, 1., {}, nan}), Exception_);
    ASSERT_THROW((void)run({"n", FUTURE_COUPON, 1., {}, {}, -inf}), Exception_);
}

TEST(RatePnlTest, TestDatesAndHistory) {
    auto misaligned = LAST;
    misaligned.spread_ = FIRST.spread_;
    ASSERT_THROW((void)misaligned.Date(), Exception_);
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, FIRST, FIRST, {}, HISTORY), Exception_);
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, LAST, FIRST, {}, HISTORY), Exception_);
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, FIRST, LAST, Portfolio(), {}), Exception_);
    const Dal::Handle_<MarketFixingSnapshot_> missing(new MarketFixingSnapshot_());
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, FIRST, LAST, {{"x", BASIS}}, missing), Exception_);
    const auto later = Snapshot(CLOSE_DATE.AddDays(1), LAST.quotes_);
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, FIRST, later, {{"x", BASIS}}, HISTORY), Exception_);
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, FIRST, later, {{"x", CASH}}, HISTORY), Exception_);
}

namespace {
    Dal::TermCurveBook_ ClosingBook(const Dal::EventCurveRates_<>& fit) {
        const auto discount = LAST.discount_.Build("OIS", "USD", fit.discount_);
        Dal::TermCurveBook_ book;
        book.AddDiscount(CSA, discount);
        book.AddProjection(CSA, BASE, discount);
        book.AddSpreadProjection(CSA, TERM, BASE, LAST.spread_.Build("Spread", "USD", fit.spread_));
        return book;
    }

    double Refit(const Vector_<>& quotes) {
        const Dal::PreparedEventCalibration_ plan(LAST.discount_, LAST.spread_, LAST.periods_);
        const auto book = ClosingBook(plan.Fit(quotes));
        const Dal::Script::ScriptValuationSettings_ settings{Dal::TodayFixingPolicy_::Value_::REQUIREHISTORICAL, CLOSE_DATE, HISTORY};
        return book.Price(FUTURE_COUPON, settings) - .5 * book.Price(BASIS, settings) + book.Price(CASH, settings);
    }
} // namespace

TEST(RatePnlTest, TestSyntheticBucketBumpAndFullRefit) {
    const auto p = ExplainTermPnl(ROUTES, FIRST, LAST, Portfolio(), HISTORY);
    for (size_t i = 0; i < SYNTHETIC.size(); ++i) {
        auto up = SYNTHETIC, down = SYNTHETIC;
        up[i] += 1.e-6;
        down[i] -= 1.e-6;
        ASSERT_NEAR(p.buckets_[i].dv01_, 50. * (Refit(up) - Refit(down)), 1.e-6);
    }
    ASSERT_NEAR(p.residual_, Refit(LAST.quotes_) - Refit(SYNTHETIC) - p.delta_, 1.e-7);
}

TEST(RatePnlTest, TestArchiveAndScriptReplay) {
    const Dal::PreparedEventCalibration_ plan(LAST.discount_, LAST.spread_, LAST.periods_);
    const auto fit = plan.Fit(SYNTHETIC);
    const auto book = ClosingBook(fit);
    Dal::CurveInstrumentGeometry_ geometry;
    geometry.today_ = CLOSE_DATE;
    geometry.knotDates_ = LAST.discount_.KnotDates();
    geometry.parameterization_ = Dal::CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
    auto spec = book.Bind(CSA, {}, geometry);
    spec.valuation_.fixings_ = HISTORY;
    spec.valuation_.todayFixingPolicy_ = Dal::TodayFixingPolicy_::Value_::REQUIREHISTORICAL;
    const auto forwards = LAST.discount_.Forwards(fit.discount_);
    for (const auto& p : Portfolio()) {
        const auto instrument = Dal::NewTermCouponScriptInstrument(p.id_, p.coupon_);
        const auto loaded = Dal::LoadCalibrationInstrumentJson(Dal::DumpCalibrationInstrumentJson(instrument));
        const Dal::PreparedTermScript_ script(loaded, spec);
        const double pv = book.Price(p.coupon_, spec.valuation_);
        ASSERT_NEAR(script.Price(forwards, false), pv, 1.e-7);
        ASSERT_NEAR(script.Price(forwards, true), pv, 1.e-7);
    }
}

TEST(RatePnlTest, TestForwardWorldAndSettlement) {
    const auto p = ExplainTermPnl(ROUTES, FIRST, LAST, {{"expiry", CASH}}, HISTORY);
    ASSERT_DOUBLE_EQ(p.closing_, 0.);
    ASSERT_NEAR(p.settledCash_, 250., 1.e-9);
    ASSERT_NEAR(p.theta_, 250. * (1. - std::pow(1. + .041 * 15. / 360., -1. / 15.)), 1.e-10);
    ASSERT_NEAR(p.total_, p.theta_, 1.e-10);
    ASSERT_DOUBLE_EQ(p.delta_, 0.);
    for (const auto& bucket : p.buckets_)
        ASSERT_DOUBLE_EQ(bucket.dv01_, 0.);
}

TEST(RatePnlTest, TestNewAndEmptyBooks) {
    const auto empty = ExplainTermPnl(ROUTES, FIRST, LAST, {}, HISTORY);
    ASSERT_DOUBLE_EQ(empty.total_, 0.);
    const auto p = ExplainTermPnl(ROUTES, FIRST, LAST, {{"New", FUTURE_COUPON, -1., 0., {}, 125.}}, HISTORY);
    ASSERT_DOUBLE_EQ(p.opening_, 0.);
    ASSERT_DOUBLE_EQ(p.capture_, 0.);
    ASSERT_DOUBLE_EQ(p.total_, 125.);
    ASSERT_DOUBLE_EQ(p.newTrades_, 125.);
    ASSERT_DOUBLE_EQ(p.delta_, 0.);
    ASSERT_DOUBLE_EQ(p.residual_, 0.);
}

TEST(RatePnlTest, TestChangingClosingQuoteOrderAndSignedNetting) {
    auto other = LAST;
    std::swap(other.periods_.front(), other.periods_.back());
    std::swap(other.quotes_.front(), other.quotes_.back());
    const auto p = ExplainTermPnl(ROUTES, FIRST, other, Portfolio(), HISTORY);
    ASSERT_EQ(p.buckets_.front().id_, "T31");
    ASSERT_NEAR(p.buckets_.front().dv01_, 82.955940791, 1.e-6);
    ASSERT_NEAR(p.total_, -646.717447067, 1.e-6);
    const auto net = ExplainTermPnl(ROUTES, FIRST, other, {{"a", FUTURE_COUPON}, {"b", FUTURE_COUPON, -1.}}, HISTORY);
    ASSERT_DOUBLE_EQ(net.total_, 0.);
    ASSERT_NEAR(net.delta_, 0., 1.e-9);
    for (const auto& bucket : net.buckets_)
        ASSERT_NEAR(bucket.dv01_, 0., 1.e-10);
}

TEST(RatePnlTest, TestFlatForwardWorldWithNoMarketSurprise) {
    const auto flat = [](const Date_& day) {
        const auto rate = [](double days, double r) { return std::expm1(r * days / 365.) * 360. / days; };
        return Snapshot(day, {rate(15., -.01), rate(45., -.01), rate(31., -.005)});
    };
    const auto p = ExplainTermPnl(ROUTES, flat(OPEN_DATE), flat(CLOSE_DATE), {{"held", FUTURE_COUPON}}, HISTORY);
    ASSERT_NEAR(p.interpolation_, 0., 1.e-7);
    ASSERT_NEAR(p.delta_, 0., 1.e-7);
    ASSERT_NEAR(p.fixing_, 0., 1.e-9);
    ASSERT_NEAR(p.residual_, 0., 1.e-7);
    ASSERT_NEAR(p.total_, p.theta_, 1.e-7);
}

TEST(RatePnlTest, TestFutureBasisAndOpeningFixing) {
    auto basis = BASIS;
    basis.fixing_ = basis.start_;
    auto fixed = FUTURE_COUPON;
    fixed.fixing_ = OPEN_DATE;
    const Dal::Handle_<MarketFixingSnapshot_> history(new MarketFixingSnapshot_({{TERM.FixingKey(), {{Dal::DateTime_(OPEN_DATE, 0.), .044}}}}));
    const Vector_<TermPnlPosition_> book{{"future", basis}, {"fixed", fixed, -1.}};
    const auto p = ExplainTermPnl(ROUTES, FIRST, LAST, book, history);
    ASSERT_DOUBLE_EQ(p.fixing_, 0.);
    for (size_t i = 0; i < SYNTHETIC.size(); ++i) {
        const auto value = [&](double shift) {
            auto bump = LAST;
            bump.quotes_ = SYNTHETIC;
            bump.quotes_[i] += shift;
            return ExplainTermPnl(ROUTES, FIRST, bump, book, history, false).closing_;
        };
        ASSERT_NEAR(p.buckets_[i].dv01_, 50. * (value(1.e-6) - value(-1.e-6)), 1.e-6);
    }
}

TEST(RatePnlTest, TestSnapshotAndAgreementChecks) {
    const auto run = [](const EventRateSnapshot_& last) { return ExplainTermPnl(ROUTES, FIRST, last, Portfolio(), HISTORY); };
    auto shortQuotes = LAST;
    shortQuotes.quotes_.pop_back();
    ASSERT_THROW((void)run(shortQuotes), Exception_);
    auto duplicate = LAST;
    duplicate.periods_[0].id_ = duplicate.periods_[1].id_;
    ASSERT_THROW((void)run(duplicate), Exception_);
    auto extended = LAST;
    const auto maturity = HORIZON.AddDays(1);
    extended.discount_ = Dal::PreparedEventCurve_(maturity, {{"D1", CLOSE_DATE}, {"D2", CLOSE_DATE.AddDays(15)}});
    extended.periods_[1].end_ = maturity;
    ASSERT_THROW((void)run(extended), Exception_);
    auto foreign = CASH;
    foreign.collateral_.agreement_ = "OTHER";
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, FIRST, LAST, {{"foreign", foreign}}, HISTORY), Exception_);
}

TEST(RatePnlTest, TestCallerRecordingIsPreserved) {
    Dal::AAD::RecordingScope_ recording;
    Dal::AAD::Number_ x;
    recording.RegisterInput(x, 3.);
    recording.StartRecording();
    Dal::AAD::Number_ square = x * x;
    ASSERT_THROW((void)ExplainTermPnl(ROUTES, FIRST, LAST, Portfolio(), HISTORY), Exception_);
    recording.FinishRecording();
    Dal::AAD::Adjoint(square) = 1.;
    recording.Reverse();
    ASSERT_DOUBLE_EQ(Dal::AAD::Adjoint(x), 6.);
}
