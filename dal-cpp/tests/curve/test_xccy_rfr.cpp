#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/platform/platform.hpp>

#include <dal/curve/xccyrfr.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/script/xccyrfr.hpp>

using Dal::Ccy_;
using Dal::CurrencyPair_;
using Dal::Date_;
using Dal::DateTime_;
using Dal::DayBasis_;
using Dal::Exception_;
using Dal::Handle_;
using Dal::MarketFixingSnapshot_;
using Dal::PreparedXccyRfr_;
using Dal::String_;
using Dal::Vector_;
using Dal::XccyCashCollateral_;
using Dal::XccyCashCurveBook_;
using Dal::XccyRfrMarket_;
using Dal::XccyRfrSwap_;
using Dal::AAD::Number_;
using Dal::Script::DumpXccyRfrScriptJson;
using Dal::Script::LoadXccyRfrScriptJson;
using Dal::Script::PreparedXccyRfrScript_;

namespace {
    const Date_ FRIDAY(2027, 1, 8), MONDAY(2027, 1, 11), TUESDAY(2027, 1, 12), END(2027, 1, 13);
    const DateTime_ TODAY(TUESDAY, 10, 30);
    const XccyCashCollateral_ CSA(Ccy_("GBP"), "CASH");

    XccyRfrSwap_ Swap() {
        return {CSA,
                {Ccy_("USD"), 1.1e6, {"USD-ON", 11, 0}, DayBasis_("ACT_360"), {"US", {MONDAY}}, {FRIDAY, END}, 1},
                {Ccy_("EUR"), 1.e6, {"EUR-ON", 11, 0}, DayBasis_("ACT_360"), {"EU", {}}, {FRIDAY, END}, 2},
                .001};
    }

    MarketFixingSnapshot_ History() {
        return MarketFixingSnapshot_(
            {{"USD-ON", {{DateTime_(FRIDAY, 11, 0), .036}}}, {"EUR-ON", {{DateTime_(FRIDAY, 11, 0), .018}, {DateTime_(MONDAY, 11, 0), .022}}}});
    }

    template <class T_> Handle_<Dal::Tape::DiscountCurve_<T_>> Flat(const String_& ccy, const T_& rate) {
        return Handle_<Dal::Tape::DiscountCurve_<T_>>(new Dal::Tape::DiscountPWC_<T_>("flat", ccy, {FRIDAY}, {rate}));
    }

    template <class T_> XccyCashCurveBook_<T_> Book(const T_& usd, const T_& eur) {
        XccyCashCurveBook_<T_> book;
        book.AddDiscount(CSA, Flat("USD", usd));
        book.AddDiscount(CSA, Flat("EUR", eur));
        return book;
    }

    XccyRfrMarket_<> Market(const XccyCashCurveBook_<>& book, const DateTime_& time = TODAY) {
        return {book.Bind(CSA, CurrencyPair_(), time, 1.1), {{"USD-ON", Flat("USD", .045)}, {"EUR-ON", Flat("EUR", .027)}}};
    }
} // namespace

TEST(XccyRfrTest, TestSeparateCalendarsAndPaymentDates) {
    const PreparedXccyRfr_ plan(Swap(), TODAY, History());
    const auto book = Book(.04, .025);
    const auto market = Market(book);
    const auto& usd = plan.Observations(Ccy_("USD"));
    const auto& eur = plan.Observations(Ccy_("EUR"));
    ASSERT_EQ(usd.size(), 2U);
    ASSERT_EQ(eur.size(), 3U);
    ASSERT_EQ(usd[0].rateEnd_, TUESDAY);
    ASSERT_EQ(eur[0].rateEnd_, MONDAY);
    ASSERT_DOUBLE_EQ(usd[0].compoundingAccrual_, 4. / 360.);
    ASSERT_DOUBLE_EQ(eur[0].compoundingAccrual_, 3. / 360.);
    ASSERT_TRUE(eur[1].historicalRequired_);
    ASSERT_EQ(eur[1].fixingTime_, DateTime_(MONDAY, 11, 0));
    ASSERT_FALSE(usd[1].historicalRequired_);
    ASSERT_THROW((void)plan.Observations(Ccy_("GBP")), Exception_);
    const auto result = plan.Evaluate(market);
    ASSERT_EQ(result.payments_.size(), 2U);
    ASSERT_EQ(result.payments_[0].date_, END.AddDays(1));
    ASSERT_EQ(result.payments_[1].date_, END.AddDays(2));
    ASSERT_NEAR(result.payments_[0].discountedAmount_, -590.827315724, 1.e-8);
    ASSERT_NEAR(result.payments_[1].discountedAmount_, 313.557921348, 1.e-8);
    ASSERT_NEAR(result.pv_, -277.269394376, 1.e-8);
    ASSERT_NEAR(result.ParSpread() * 1.e4, -171.525203760, 1.e-6);
    ASSERT_NEAR(plan.Evaluate(market, result.ParSpread()).pv_, 0., 1.e-8);
}

TEST(XccyRfrTest, TestReplayedPaymentsAndSpreadRisk) {
    const auto source = DumpXccyRfrScriptJson(Swap());
    ASSERT_NE(source.find("FIX(IR[USD,ON2"), String_::npos);
    ASSERT_NE(source.find("SPOT()"), String_::npos);
    const auto trade = LoadXccyRfrScriptJson(source);
    ASSERT_EQ(DumpXccyRfrScriptJson(trade), source);
    const PreparedXccyRfr_ native(Swap(), TODAY, History());
    const PreparedXccyRfr_ fast(trade, TODAY, History());
    const PreparedXccyRfrScript_ script(fast);
    const Vector_<> values{.04, .025, .045, .027, 1.1, .001};
    const Vector_<> expected{.000323741, -.000257719, -.301461515, .301393850, 285.052655727, -1.527442959};
    for (int mode = 0; mode < 4; ++mode) {
        Dal::AAD::RecordingScope_ tape;
        Vector_<Number_> x(values.size());
        for (size_t i = 0; i < x.size(); ++i)
            tape.RegisterInput(x[i], values[i]);
        tape.StartRecording();
        const auto book = Book(x[0], x[1]);
        const XccyRfrMarket_<Number_> market{book.Bind(CSA, CurrencyPair_(), TODAY, x[4]),
                                             {{"USD-ON", Flat("USD", x[2])}, {"EUR-ON", Flat("EUR", x[3])}}};
        auto result = mode < 2 ? (mode == 0 ? native : fast).Evaluate(market, x[5]) : script.Evaluate(market, mode == 3, x[5]);
        const Number_ par = result.ParSpread();
        tape.FinishRecording();
        Dal::AAD::Adjoint(result.pv_) = 1.;
        tape.Reverse();
        ASSERT_NEAR(Dal::AAD::Value(result.pv_), -277.269394376, 1.e-8);
        ASSERT_NEAR(Dal::AAD::Value(par) * 1.e4, -171.525203760, 1.e-6);
        ASSERT_EQ(result.payments_.size(), 2U);
        ASSERT_NEAR(Dal::AAD::Value(result.payments_[0].discountedAmount_), -590.827315724, 1.e-8);
        ASSERT_NEAR(Dal::AAD::Value(result.payments_[1].discountedAmount_), 313.557921348, 1.e-8);
        for (size_t i = 0; i < x.size(); ++i)
            ASSERT_NEAR(Dal::AAD::AdjointValue(x[i]) * (i == 4 ? 1. : 1.e-4), expected[i], 1.e-6) << mode << " " << i;
    }
}

TEST(XccyRfrTest, TestPublicationAtTheExactTimestampAndIndependentClocks) {
    const auto book = Book(.04, .025);
    auto trade = Swap();
    trade.foreign_.fixing_.fixingHour_ = 12;
    auto values = History().Values();
    values["EUR-ON"] = {{DateTime_(FRIDAY, 12, 0), .018}, {DateTime_(MONDAY, 12, 0), .022}};
    const DateTime_ publication(TUESDAY, 11, 0);
    const PreparedXccyRfr_ missing(trade, publication, MarketFixingSnapshot_(values));
    ASSERT_NEAR(missing.Evaluate(Market(book, publication)).pv_, -277.269394376, 1.e-8);
    const DateTime_ later(TUESDAY, 11, 1);
    values["USD-ON"][later] = .08;
    ASSERT_THROW((void)PreparedXccyRfr_(trade, later, MarketFixingSnapshot_(values)), Exception_);
    values["USD-ON"][publication] = -.01;
    values["EUR-ON"][DateTime_(TUESDAY, 12, 0)] = .09;
    const MarketFixingSnapshot_ snapshot(values);
    const PreparedXccyRfr_ early(trade, TODAY, snapshot);
    ASSERT_NEAR(early.Evaluate(Market(book)).pv_, -277.269394376, 1.e-8);
    const double expected =
        313.557921348 - 1.1e6 * ((1. + .036 * 4. / 360.) * (1. - .01 / 360.) - 1. + .001 * 5. / 360.) * std::exp(-.04 * 2. / 365.);
    for (const auto& time : {publication, later}) {
        const PreparedXccyRfr_ plan(trade, time, snapshot);
        auto market = Market(book, time);
        market.projections_.erase("USD-ON");
        ASSERT_NEAR(plan.Evaluate(market).pv_, expected, 1.e-8);
        const PreparedXccyRfrScript_ script(plan);
        for (bool compiled : {false, true})
            ASSERT_NEAR(script.Evaluate(market, compiled).pv_, expected, 1.e-8);
    }
}

TEST(XccyRfrTest, TestPaymentDayRequiresOnlyUnsettledFixings) {
    const auto book = Book(.04, .025);
    auto values = History().Values();
    for (auto key : {"USD-ON", "EUR-ON"})
        values[key][DateTime_(TUESDAY, 11, 0)] = .01;
    const MarketFixingSnapshot_ both(values);
    values.erase("USD-ON");
    const MarketFixingSnapshot_ eurOnly(values), settled;
    int lag = 0;
    for (const auto* snapshot : {&both, &eurOnly, &settled}) {
        ++lag;
        const DateTime_ time(END.AddDays(lag), 16, 0);
        const PreparedXccyRfr_ plan(Swap(), time, *snapshot);
        const XccyRfrMarket_<> market{book.Bind(CSA, CurrencyPair_(), time, 1.1), {}};
        const auto result = plan.Evaluate(market);
        ASSERT_EQ(result.payments_.size(), static_cast<size_t>(3 - lag));
        if (lag > 1)
            ASSERT_THROW((void)result.ParSpread(), Exception_);
        if (lag == 2) {
            const double amount = 1.1e6 * ((1. + .018 * 3. / 360.) * (1. + .022 / 360.) * (1. + .01 / 360.) - 1.);
            ASSERT_NEAR(result.pv_, amount, 1.e-8);
        }
        if (lag == 3)
            ASSERT_DOUBLE_EQ(result.pv_, 0.);
        const PreparedXccyRfrScript_ script(plan);
        for (bool compiled : {false, true})
            ASSERT_NEAR(script.Evaluate(market, compiled).pv_, result.pv_, 1.e-8);
    }
}

TEST(XccyRfrTest, TestZeroBasisWithBothExchangesAndDifferentCouponFrequencies) {
    auto trade = Swap();
    trade.spread_ = 0.;
    trade.initialNotionalExchange_ = trade.finalNotionalExchange_ = true;
    trade.domestic_.paymentLag_ = trade.foreign_.paymentLag_ = 0;
    trade.foreign_.boundaries_ = {FRIDAY, MONDAY, TUESDAY, END};
    trade.domestic_.basis_ = DayBasis_("ACT_365F");
    const auto book = Book(.04, .025);
    const DateTime_ time(FRIDAY);
    const XccyRfrMarket_<> market{book.Bind(CSA, CurrencyPair_(), time, 1.1), {{"USD-ON", Flat("USD", .04)}, {"EUR-ON", Flat("EUR", .025)}}};
    for (bool foreign : {false, true}) {
        trade.spreadOnForeignLeg_ = foreign;
        const PreparedXccyRfr_ plan(LoadXccyRfrScriptJson(DumpXccyRfrScriptJson(trade)), time, MarketFixingSnapshot_());
        const auto result = plan.Evaluate(market);
        ASSERT_EQ(result.payments_.size(), 8U);
        ASSERT_NEAR(result.pv_, 0., 1.e-8);
        ASSERT_NEAR(result.ParSpread(), 0., 1.e-12);
        ASSERT_NEAR(result.payments_[0].discountedAmount_, foreign ? -1.1e6 : 1.1e6, 1.e-8);
        const PreparedXccyRfrScript_ script(plan);
        for (bool compiled : {false, true}) {
            const auto replay = script.Evaluate(market, compiled);
            ASSERT_EQ(replay.payments_.size(), result.payments_.size());
            for (size_t i = 0; i < result.payments_.size(); ++i) {
                ASSERT_EQ(replay.payments_[i].date_, result.payments_[i].date_);
                ASSERT_NEAR(replay.payments_[i].discountedAmount_, result.payments_[i].discountedAmount_, 1.e-8);
            }
            ASSERT_NEAR(replay.pv_, 0., 1.e-8);
        }
    }
}

TEST(XccyRfrTest, TestScheduledCollateralAndReversedSpreadLeg) {
    auto trade = Swap();
    const XccyCashCollateral_ next(Ccy_("USD"), "NEXT");
    const Dal::XccyCashSchedule_ schedule({{FRIDAY, END.AddDays(1), CSA}, {END.AddDays(1), END.AddDays(2), next}});
    trade.collateral_ = schedule.Collateral();
    trade.spreadOnForeignLeg_ = true;
    auto inputs = Book(.04, .025);
    inputs.AddDiscount(next, Flat("USD", .03));
    inputs.AddDiscount(next, Flat("EUR", .02));
    const auto book = inputs.Scheduled(schedule, trade.Pair(), TUESDAY);
    auto market = Market(inputs);
    market.cash_ = book.Bind(trade.collateral_, trade.Pair(), TODAY, 1.1);
    const double domestic = (1. + .036 * 4. / 360.) * std::exp(.045 / 365.) - 1.;
    const double foreign = (1. + .018 * 3. / 360.) * (1. + .022 / 360.) * std::exp(.027 / 365.) - 1. + .001 * 5. / 360.;
    const double reference = 1.1e6 * (domestic * std::exp(-.08 / 365.) - foreign * std::exp(-.07 / 365.));
    for (bool paySpread : {false, true}) {
        trade.receiveNonSpreadPaySpread_ = paySpread;
        const auto restored = LoadXccyRfrScriptJson(DumpXccyRfrScriptJson(trade));
        const PreparedXccyRfr_ plan(restored, TODAY, History());
        const auto native = plan.Evaluate(market);
        ASSERT_NEAR(native.pv_, paySpread ? reference : -reference, 1.e-8);
        const PreparedXccyRfrScript_ script(plan);
        for (bool compiled : {false, true}) {
            ASSERT_NEAR(script.Evaluate(market, compiled).pv_, native.pv_, 1.e-8);
            ASSERT_NEAR(script.Evaluate(market, compiled, native.ParSpread()).pv_, 0., 1.e-8);
            ASSERT_THROW((void)script.Evaluate(Market(inputs), compiled), Exception_);
        }
    }
}

TEST(XccyRfrTest, TestMissingOrInconsistentInputsDoNotFallBackToDiscounting) {
    const auto book = Book(.04, .025);
    const PreparedXccyRfr_ plan(Swap(), TODAY, History());
    const PreparedXccyRfrScript_ script(plan);
    const auto reject = [&](const XccyRfrMarket_<>& market) {
        ASSERT_THROW((void)plan.Evaluate(market), Exception_);
        ASSERT_THROW((void)script.Evaluate(market, true), Exception_);
    };
    reject(Market(book, DateTime_(TUESDAY, 10, 31)));
    auto market = Market(book);
    market.projections_.erase("USD-ON");
    reject(market);
    market.projections_["USD-ON"] = Flat("EUR", .04);
    reject(market);
    market = Market(book);
    market.cash_.basis_ = market.projections_.begin()->second.get();
    reject(market);
    market = Market(book);
    market.cash_.fxSpot_ = 0.;
    reject(market);
    ASSERT_THROW((void)plan.Evaluate(Market(book), std::numeric_limits<double>::infinity()), Exception_);
    ASSERT_THROW((void)PreparedXccyRfr_(Swap(), TODAY, MarketFixingSnapshot_()), Exception_);
    auto values = History().Values();
    values["USD-ON"][DateTime_(FRIDAY, 11, 0)] = -90.;
    ASSERT_THROW((void)PreparedXccyRfr_(Swap(), TODAY, MarketFixingSnapshot_(values)), Exception_);
}

TEST(XccyRfrTest, TestInvalidTermsAndModifiedSourceAreRejected) {
    const auto reject = [](const XccyRfrSwap_& trade) {
        ASSERT_THROW((void)PreparedXccyRfr_(trade, TODAY, History()), Exception_);
        ASSERT_THROW((void)DumpXccyRfrScriptJson(trade), Exception_);
    };
    auto trade = Swap();
    trade.domestic_.boundaries_ = {};
    reject(trade);
    trade = Swap();
    trade.domestic_.boundaries_ = {FRIDAY, MONDAY, END};
    reject(trade);
    trade = Swap();
    trade.foreign_.boundaries_.push_back(END);
    reject(trade);
    trade = Swap();
    trade.foreign_.boundaries_.back() = END.AddDays(1);
    reject(trade);
    trade = Swap();
    trade.foreign_.notional_ = std::numeric_limits<double>::quiet_NaN();
    reject(trade);
    trade = Swap();
    trade.foreign_.calendar_.holidays_ = {TUESDAY, MONDAY};
    reject(trade);
    trade = Swap();
    trade.domestic_.fixing_.fixingHour_ = 24;
    reject(trade);
    trade = Swap();
    trade.domestic_.paymentLag_ = -1;
    reject(trade);
    trade = Swap();
    trade.foreign_.fixing_.indexName_ = trade.domestic_.fixing_.indexName_;
    reject(trade);
    trade = Swap();
    trade.foreign_.currency_ = trade.domestic_.currency_;
    reject(trade);
    const auto source = DumpXccyRfrScriptJson(Swap());
    const auto modified = [&](const String_& from, const String_& to) {
        auto changed = source;
        const auto pos = changed.find(from);
        ASSERT_NE(pos, String_::npos);
        changed.replace(pos, from.size(), to);
        ASSERT_THROW((void)LoadXccyRfrScriptJson(changed), Exception_);
    };
    modified("SPOT()", "1");
    modified("dal.xccy-rfr/1", "dal.xccy-rfr/2");
    modified("USD-ON", "USD-ALT");
    modified("\"payment_lag\":1", "\"payment_lag\":1.5");
}

namespace {
    using ObservationMode_ = Dal::CompoundedOisObservationMode_::Value_;

    MarketFixingSnapshot_ ExtendedHistory() {
        auto values = History().Values();
        values["USD-ON"][DateTime_(FRIDAY.AddDays(-1), 11, 0)] = .031;
        values["EUR-ON"][DateTime_(FRIDAY.AddDays(-1), 11, 0)] = .017;
        return MarketFixingSnapshot_(values);
    }
} // namespace

TEST(XccyRfrTest, TestLookbackShiftAndLockoutUseSeparateRateAndWeightDates) {
    auto trade = Swap();
    const auto book = Book(.04, .025);
    const auto market = Market(book);
    struct Case_ {
        Dal::CompoundedOisObservationConvention_ rule_;
        int firstDay_, secondDay_, weight_;
        double rate_, nextRate_;
    };
    const Case_ cases[] = {{{ObservationMode_::Lookback, 1, 0}, 7, 8, 4, .031, .036},
                           {{ObservationMode_::ObservationShift, 1, 0}, 7, 8, 1, .031, .036},
                           {{ObservationMode_::Lockout, 0, 1}, 8, 8, 4, .036, .036}};
    for (const auto& c : cases) {
        trade.domestic_.observation_ = c.rule_;
        const auto source = DumpXccyRfrScriptJson(trade);
        const PreparedXccyRfr_ plan(LoadXccyRfrScriptJson(source), TODAY, ExtendedHistory());
        const auto& rows = plan.Observations(Ccy_("USD"));
        ASSERT_EQ(rows.size(), 2U);
        ASSERT_EQ(rows[0].rateStart_, Date_(2027, 1, c.firstDay_));
        ASSERT_EQ(rows[1].rateStart_, Date_(2027, 1, c.secondDay_));
        ASSERT_EQ(rows[0].weightEnd_ - rows[0].weightStart_, c.weight_);
        const double interest = (1. + c.rate_ * c.weight_ / 360.) * (1. + c.nextRate_ * (5 - c.weight_) / 360.) - 1. + .001 * 5. / 360.;
        const double ref = 313.557921348 - 1.1e6 * interest * std::exp(-.04 * 2. / 365.);
        ASSERT_NEAR(plan.Evaluate(market).pv_, ref, 1.e-8);
        const PreparedXccyRfrScript_ script(plan);
        for (bool compiled : {false, true})
            ASSERT_NEAR(script.Evaluate(market, compiled).pv_, ref, 1.e-8);
    }
}

namespace {
    using Notional_ = Dal::XccyNotionalMode_::Value_;
    const Date_ SECOND_END(2027, 1, 18), MATURITY(2027, 1, 22);
    const DateTime_ FX_FIRST(TUESDAY, 10, 0), FX_SECOND(END.AddDays(2), 10, 0), LATER(END.AddDays(2), 10, 30);

    XccyRfrSwap_ ResetSwap() {
        auto trade = Swap();
        trade.domestic_.boundaries_ = trade.foreign_.boundaries_ = {FRIDAY, END, SECOND_END, MATURITY};
        trade.notionalMode_ = Notional_::MARK_TO_MARKET;
        trade.fxFixingTimes_ = {FX_FIRST, FX_SECOND};
        trade.finalNotionalExchange_ = true;
        return trade;
    }

    MarketFixingSnapshot_ ResetHistory() {
        auto values = ExtendedHistory().Values();
        values[Dal::FxIndexName(CurrencyPair_())] = {{FX_FIRST, 1.09}, {FX_SECOND, 1.12}};
        const Vector_<> usd{.039, .038, .037}, eur{.023, .021, .020};
        for (int i = 0; i < 3; ++i) {
            const DateTime_ time(TUESDAY.AddDays(i), 11, 0);
            values["USD-ON"][time] = usd[i];
            values["EUR-ON"][time] = eur[i];
        }
        return MarketFixingSnapshot_(values);
    }
} // namespace

TEST(XccyRfrTest, TestKnownAndProjectedNotionalsAndNetPrincipalExchanges) {
    auto trade = ResetSwap();
    const auto book = Book(.04, .025);
    const auto market = Market(book);
    const PreparedXccyRfr_ plan(trade, TODAY, ResetHistory());
    const auto result = plan.Evaluate(market);
    ASSERT_EQ(result.payments_.size(), 10U);
    ASSERT_EQ(result.payments_[0].date_, END);
    ASSERT_EQ(result.payments_[3].date_, SECOND_END);
    ASSERT_NEAR(result.payments_[0].discountedAmount_, -9998.904169636, 1.e-8);
    ASSERT_NEAR(result.payments_[3].discountedAmount_, 10128.962468797, 1.e-8);
    ASSERT_NEAR(result.payments_[6].discountedAmount_, -1098930.657093517, 1.e-8);
    ASSERT_NEAR(result.pv_, -339.954642239, 1.e-8);
    ASSERT_NEAR(result.ParSpread() * 1.e4, -69.786507516, 1.e-6);
    ASSERT_NEAR(plan.Evaluate(market, result.ParSpread()).pv_, 0., 1.e-8);

    trade.notionalMode_ = Notional_::RESETTABLE;
    const PreparedXccyRfr_ noExchange(trade, TODAY, ResetHistory());
    const auto coupons = noExchange.Evaluate(market);
    ASSERT_EQ(coupons.payments_.size(), 8U);
    ASSERT_NEAR(coupons.pv_, result.pv_ - 130.058299161, 1.e-8);

    const PreparedXccyRfr_ later(ResetSwap(), LATER, ResetHistory());
    const auto remaining = later.Evaluate(Market(book, LATER));
    ASSERT_EQ(remaining.payments_.size(), 8U);
    ASSERT_EQ(remaining.payments_[0].date_, LATER.Date());
    ASSERT_EQ(remaining.payments_[0].currency_, Ccy_("EUR"));
    ASSERT_NEAR(remaining.payments_[1].discountedAmount_, 29990.138607441, 1.e-8);
    ASSERT_NEAR(remaining.pv_, 10109.291987388, 1.e-8);
}

namespace {
    void CheckResetReplay(const XccyRfrSwap_& trade, const DateTime_& time, double target) {
        const auto json = DumpXccyRfrScriptJson(trade);
        ASSERT_NE(json.find("FIX(FX[EUR/USD],2027-01-12)"), String_::npos);
        const auto replay = LoadXccyRfrScriptJson(json);
        ASSERT_EQ(replay.fxFixingTimes_, trade.fxFixingTimes_);
        const PreparedXccyRfr_ plan(replay, time, ResetHistory());
        const PreparedXccyRfrScript_ script(plan);
        const auto book = Book(.04, .025);
        const auto market = Market(book, time);
        const auto native = plan.Evaluate(market);
        ASSERT_NEAR(native.pv_, target, 1.e-8);
        for (bool compiled : {false, true}) {
            const auto result = script.Evaluate(market, compiled);
            ASSERT_EQ(result.payments_.size(), native.payments_.size());
            for (size_t i = 0; i < native.payments_.size(); ++i) {
                ASSERT_EQ(result.payments_[i].currency_, native.payments_[i].currency_);
                ASSERT_EQ(result.payments_[i].date_, native.payments_[i].date_);
                ASSERT_NEAR(result.payments_[i].discountedAmount_, native.payments_[i].discountedAmount_, 1.e-8);
            }
            ASSERT_NEAR(result.pv_, target, 1.e-8);
            ASSERT_NEAR(script.Evaluate(market, compiled, result.ParSpread()).pv_, 0., 1.e-8);
        }
    }
} // namespace

TEST(XccyRfrTest, TestFxFixingsAndIndependentObservationConventionsReplay) {
    auto trade = ResetSwap();
    CheckResetReplay(trade, TODAY, -339.954642239);
    CheckResetReplay(trade, LATER, 10109.291987388);
    trade.notionalMode_ = Notional_::RESETTABLE;
    CheckResetReplay(trade, TODAY, -470.012941400);
    trade.notionalMode_ = Notional_::MARK_TO_MARKET;
    trade.domestic_.observation_ = trade.foreign_.observation_ = {ObservationMode_::Lookback, 1, 0};
    CheckResetReplay(trade, TODAY, -288.739263950);
    CheckResetReplay(trade, LATER, 10094.279509887);
    trade.domestic_.observation_ = trade.foreign_.observation_ = {ObservationMode_::ObservationShift, 1, 0};
    CheckResetReplay(trade, TODAY, -330.881749761);
    CheckResetReplay(trade, LATER, 10088.857260627);
    trade.domestic_.observation_ = trade.foreign_.observation_ = {ObservationMode_::Lockout, 0, 1};
    CheckResetReplay(trade, TODAY, -328.444307840);
    CheckResetReplay(trade, LATER, 10112.572812674);
    trade.receiveNonSpreadPaySpread_ = false;
    CheckResetReplay(trade, TODAY, 328.444307840);
}

TEST(XccyRfrTest, TestResetPublicationAndLaggedCouponDependencies) {
    const auto trade = ResetSwap();
    const auto key = Dal::FxIndexName(trade.Pair());
    auto values = ResetHistory().Values();
    values[key].erase(FX_FIRST);
    const MarketFixingSnapshot_ missing(values);
    ASSERT_THROW((void)PreparedXccyRfr_(trade, TODAY, missing), Exception_);
    const auto book = Book(.04, .025);
    const DateTime_ before(TUESDAY, 9, 59);
    const auto firstPv = [&](const DateTime_& time, const MarketFixingSnapshot_& history) {
        const PreparedXccyRfr_ plan(trade, time, history);
        return PreparedXccyRfrScript_(plan).Evaluate(Market(book, time), true).payments_[0].discountedAmount_;
    };
    ASSERT_NEAR(firstPv(before, ResetHistory()), 0., 1.e-8);
    ASSERT_NEAR(firstPv(FX_FIRST, missing), 0., 1.e-8);
    ASSERT_NEAR(firstPv(FX_FIRST, ResetHistory()), -9998.904169636, 1.e-8);
    for (auto index : {"USD-ON", "EUR-ON"}) {
        values[index][DateTime_(FX_SECOND.Date(), 11)] = .025;
        values[index][DateTime_(SECOND_END, 11)] = .026;
        values[index][DateTime_(SECOND_END.AddDays(1), 11)] = .027;
    }
    const MarketFixingSnapshot_ partial(values);
    const DateTime_ due(SECOND_END.AddDays(1)), settled(SECOND_END.AddDays(2));
    ASSERT_THROW((void)PreparedXccyRfr_(trade, due, partial), Exception_);
    const PreparedXccyRfr_ after(trade, settled, partial);
    const auto market = Market(book, settled);
    const auto script = PreparedXccyRfrScript_(after);
    ASSERT_NEAR(script.Evaluate(market, true).pv_, after.Evaluate(market).pv_, 1.e-8);
    const DateTime_ done(MATURITY.AddDays(5));
    const PreparedXccyRfr_ expired(trade, done, MarketFixingSnapshot_());
    ASSERT_DOUBLE_EQ(PreparedXccyRfrScript_(expired).Evaluate(Market(book, done), false).pv_, 0.);
}

TEST(XccyRfrTest, TestRejectInvalidResetsObservationsAndModifiedArchive) {
    const auto reject = [](const XccyRfrSwap_& trade) {
        ASSERT_THROW((void)PreparedXccyRfr_(trade, TODAY, ResetHistory()), Exception_);
        ASSERT_THROW((void)DumpXccyRfrScriptJson(trade), Exception_);
    };
    auto trade = ResetSwap();
    trade.notionalMode_ = Notional_::FIXED;
    reject(trade);
    trade = ResetSwap();
    trade.fxFixingTimes_.pop_back();
    reject(trade);
    trade.fxFixingTimes_ = {FX_FIRST, FX_FIRST};
    reject(trade);
    trade.fxFixingTimes_ = {FX_FIRST, DateTime_(MATURITY)};
    reject(trade);
    trade = ResetSwap();
    trade.domestic_.observation_ = {ObservationMode_::Lookback, 0, 0};
    reject(trade);
    trade.domestic_.observation_ = {ObservationMode_::ObservationShift, 1, 1};
    reject(trade);
    trade.domestic_.observation_ = {ObservationMode_::Lockout, 0, 2};
    reject(trade);
    trade = ResetSwap();
    auto values = ResetHistory().Values();
    values[Dal::FxIndexName(trade.Pair())][FX_FIRST] = 0.;
    ASSERT_THROW((void)PreparedXccyRfr_(trade, TODAY, MarketFixingSnapshot_(values)), Exception_);
    const auto json = DumpXccyRfrScriptJson(trade);
    const auto tamper = [&](const String_& from, const String_& to) {
        auto changed = json;
        const auto pos = changed.find(from);
        ASSERT_NE(pos, String_::npos);
        changed.replace(pos, from.size(), to);
        ASSERT_THROW((void)LoadXccyRfrScriptJson(changed), Exception_);
    };
    tamper("FIX(FX[EUR/USD]", "FIX(FX[USD/EUR]");
    tamper("dal.xccy-rfr/2", "dal.xccy-rfr/1");
    tamper("fx_fixings", "unknown_field");
    tamper("lookback_business_days\":0", "lookback_business_days\":0.5");
    ASSERT_THROW((void)LoadXccyRfrScriptJson("{}"), Exception_);
}

namespace {
    void CheckResetRisk(const XccyRfrSwap_& trade, const DateTime_& time, const Vector_<>& expected) {
        const auto replay = LoadXccyRfrScriptJson(DumpXccyRfrScriptJson(trade));
        const PreparedXccyRfr_ plan(replay, time, ResetHistory());
        const PreparedXccyRfrScript_ script(plan);
        const Vector_<> values{.04, .025, .045, .027, 1.1, .001};
        for (int mode = 0; mode < 3; ++mode) {
            Dal::AAD::RecordingScope_ tape;
            Vector_<Number_> x(values.size());
            for (size_t i = 0; i < x.size(); ++i)
                tape.RegisterInput(x[i], values[i]);
            tape.StartRecording();
            const auto book = Book(x[0], x[1]);
            const XccyRfrMarket_<Number_> market{book.Bind(CSA, trade.Pair(), time, x[4]),
                                                 {{"USD-ON", Flat("USD", x[2])}, {"EUR-ON", Flat("EUR", x[3])}}};
            auto result = mode == 0 ? plan.Evaluate(market, x[5]) : script.Evaluate(market, mode == 2, x[5]);
            tape.FinishRecording();
            Dal::AAD::Adjoint(result.pv_) = 1.;
            tape.Reverse();
            for (size_t i = 0; i < x.size(); ++i) {
                const auto sensitivity = Dal::AAD::AdjointValue(x[i]);
                ASSERT_NEAR(sensitivity * (i == 4 ? 1. : 1.e-4), expected[i], i == 4 ? 1.e-3 : 1.e-6) << mode << " " << i;
            }
            ASSERT_NEAR(Dal::AAD::AdjointValue(x[5]), Dal::AAD::Value(result.spreadSensitivity_), 1.e-8);
        }
    }
} // namespace

TEST(XccyRfrTest, TestResetAdjointsThroughPublishedAndProjectedFxAndReusedFixings) {
    auto trade = ResetSwap();
    CheckResetRisk(trade, TODAY, {3.000412870, -3.013972295, -2.998892800, 3.012655339, 1000200.033294050, -4.260803647});
    CheckResetRisk(trade, LATER, {2.123901808, -2.110064057, -2.122673392, 2.109031604, 1000427.141511864, -2.756306829});
    trade.domestic_.observation_ = trade.foreign_.observation_ = {ObservationMode_::Lockout, 0, 1};
    CheckResetRisk(trade, TODAY, {3.000398738, -3.013960611, -2.697210388, 2.711127723, 1000187.152862333, -4.260803647});
    trade.domestic_.observation_ = trade.foreign_.observation_ = {ObservationMode_::ObservationShift, 1, 0};
    CheckResetRisk(trade, TODAY, {3.000617753, -3.013992554, -2.702738465, 2.711102930, 999926.823958057, -4.260803647});
    trade.domestic_.observation_ = trade.foreign_.observation_ = {ObservationMode_::Lookback, 1, 0};
    CheckResetRisk(trade, LATER, {2.123834927, -2.109993357, -1.226733320, 1.204972602, 1000357.990285011, -2.756306829});
}

TEST(XccyRfrTest, TestResetPrincipalTelescopesWithZeroBasisAndNoPaymentLag) {
    auto trade = ResetSwap();
    trade.initialNotionalExchange_ = true;
    trade.spread_ = 0.;
    trade.domestic_.paymentLag_ = trade.foreign_.paymentLag_ = 0;
    trade.foreign_.boundaries_ = {FRIDAY, MATURITY};
    const auto book = Book(.04, .025);
    const DateTime_ time(FRIDAY);
    const XccyRfrMarket_<> market{book.Bind(CSA, trade.Pair(), time, 1.1), {{"USD-ON", Flat("USD", .04)}, {"EUR-ON", Flat("EUR", .025)}}};
    for (bool foreign : {false, true}) {
        trade.spreadOnForeignLeg_ = foreign;
        const PreparedXccyRfr_ plan(trade, time, MarketFixingSnapshot_());
        const PreparedXccyRfrScript_ script(plan);
        const auto result = plan.Evaluate(market);
        ASSERT_NEAR(result.pv_, 0., 1.e-8);
        ASSERT_NEAR(result.ParSpread(), 0., 1.e-12);
        for (bool compiled : {false, true}) {
            const auto replay = script.Evaluate(market, compiled, .002);
            ASSERT_NEAR(replay.pv_, .002 * result.spreadSensitivity_, 1.e-8);
            ASSERT_NEAR(replay.ParSpread(), 0., 1.e-12);
        }
    }
}
