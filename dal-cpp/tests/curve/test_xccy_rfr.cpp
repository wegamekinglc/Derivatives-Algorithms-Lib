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
