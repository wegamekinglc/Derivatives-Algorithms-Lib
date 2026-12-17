#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include <dal/platform/platform.hpp>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/xccycash.hpp>
#include <dal/curve/xccyscript.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/script/xccyobservations.hpp>

using Dal::AAD::Number_;
using Dal::Ccy_;
using Dal::CrossCurrencySwap_;
using Dal::CrossCurrencySwapConfig_;
using Dal::CurrencyPair_;
using Dal::Date_;
using Dal::DateTime_;
using Dal::Exception_;
using Dal::Handle_;
using Dal::PeriodLength_;
using Dal::Script::PreparedXccyCashScript_;
using Dal::String_;
using Dal::Vector_;
using Dal::XccyCashCollateral_;
using Dal::XccyCashCurveBook_;
using Dal::XccyCashSchedule_;
using Dal::XccyFxForward;

namespace {
    const Date_ TODAY(2026, 11, 4), SWITCH = TODAY.AddDays(180), END = TODAY.AddDays(365);
    const XccyCashCollateral_ USD(Ccy_("USD"), "OLD"), GBP(Ccy_("GBP"), "NEW");

    template <class T_> Handle_<Dal::Tape::DiscountCurve_<T_>> Flat(const String_& ccy, const T_& rate) {
        return Handle_<Dal::Tape::DiscountCurve_<T_>>(new Dal::Tape::DiscountPWC_<T_>("flat", ccy, {TODAY}, {rate}));
    }

    template <class T_> XccyCashCurveBook_<T_> Curves(const Vector_<T_>& rates) {
        XccyCashCurveBook_<T_> book;
        book.AddDiscount(USD, Flat("USD", rates[0]));
        book.AddDiscount(USD, Flat("EUR", rates[1]));
        book.AddDiscount(GBP, Flat("USD", rates[2]));
        book.AddDiscount(GBP, Flat("EUR", rates[3]));
        return book;
    }

    CrossCurrencySwapConfig_ Terms(const XccyCashSchedule_& schedule) {
        CrossCurrencySwapConfig_ terms;
        terms.cashCollateral_ = schedule.Collateral();
        terms.domesticNotional_ = 1.1e6;
        terms.foreignNotional_ = 1.e6;
        auto& c = terms.convention_;
        c.initialNotionalExchange_ = c.spreadOnForeignLeg_ = false;
        c.finalNotionalExchange_ = true;
        for (auto* leg : {&c.domesticLeg_, &c.foreignLeg_}) {
            leg->paymentFrequency_ = PeriodLength_("3M");
            leg->dayBasis_ = Dal::DayBasis_("ACT_360");
            leg->businessDayConvention_ = leg->paymentConvention_ = Dal::BizDayConvention_("Unadjusted");
        }
        for (auto* index : {&c.domesticIndex_, &c.foreignIndex_}) {
            index->forecastTenor_ = PeriodLength_("3M");
            index->dayBasis_ = Dal::DayBasis_("ACT_360");
            index->fixingLag_ = 2;
            index->useProjectionCurve_ = true;
        }
        c.domesticIndex_.fixingHolidays_ = Dal::Ccy::Conventions::LiborFixHolidays()(terms.pair_.domestic_);
        c.foreignIndex_.fixingHolidays_ = Dal::Ccy::Conventions::LiborFixHolidays()(terms.pair_.foreign_);
        terms.domesticRateFixing_ = {"IR:USD,LIBOR_3M_LCH", 0, 0};
        terms.foreignRateFixing_ = {"IR:EUR,LIBOR_3M_LCH", 0, 0};
        return terms;
    }

    const Date_ START(2027, 8, 4);

    auto Reload(const XccyCashSchedule_& schedule, const Date_& today) {
        const CrossCurrencySwap_ swap(today, START, END, 0., Terms(schedule));
        const auto source = NewXccyScriptInstrument(swap, {"trade", schedule.Collateral().Agreement()});
        return Dal::LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
    }

    template <class T_> XccyCashCurveBook_<T_> Market(const XccyCashSchedule_& schedule, const Date_& today, const Vector_<T_>& rates) {
        auto book = Curves(rates).Scheduled(schedule, CurrencyPair_(), today);
        book.AddProjection(schedule.Collateral(), PeriodLength_("3M"), Flat("USD", T_(0.)));
        book.AddProjection(schedule.Collateral(), PeriodLength_("3M"), Flat("EUR", T_(0.)));
        return book;
    }
} // namespace

TEST(XccySwitchTest, TestEachPaymentCurrencySwitchesAtTheBoundary) {
    const XccyCashSchedule_ schedule({{TODAY, SWITCH, USD}, {SWITCH, END, GBP}});
    const auto book = Curves<double>({.042, .03, .04, .025}).Scheduled(schedule, CurrencyPair_(), TODAY);
    const auto market = book.Bind(schedule.Collateral(), CurrencyPair_(), DateTime_(TODAY), 1.1);
    for (int day : {0, 179, 180, 181, 365}) {
        const double first = std::min(day, 180) / 365., second = std::max(day - 180, 0) / 365.;
        const double domestic = std::exp(-.042 * first - .04 * second);
        const double foreign = std::exp(-.03 * first - .025 * second);
        ASSERT_NEAR(XccyFxForward(market, TODAY.AddDays(day)), 1.1 * foreign / domestic, 1.e-14);
    }
}

TEST(XccySwitchTest, TestArchivedScriptRetainsAllAgreementsAndDates) {
    const XccyCashSchedule_ schedule({{TODAY, SWITCH, USD}, {SWITCH, END, GBP}});
    const auto restored = Reload(schedule, TODAY);
    const auto context = XccyCashScriptContext(schedule.Collateral(), CurrencyPair_(), DateTime_(TODAY));
    const auto fast = PrepareCalibrationInstrument(restored, "Price", context);
    const PreparedXccyCashScript_ script(restored, context);
    const auto book = Market<double>(schedule, TODAY, {.042, .03, .04, .025});
    const auto market = book.Bind(schedule.Collateral(), CurrencyPair_(), DateTime_(TODAY), 1.1);
    ASSERT_NEAR(EvaluateXccyScript(fast, market), 14372.294605, 1.e-6);
    for (bool compiled : {false, true}) {
        double pv = 0.;
        for (const auto& payment : script.EvaluatePayments(market, compiled))
            pv += payment.discountedAmount_;
        ASSERT_NEAR(pv, 14372.294605, 1.e-6);
    }
}

TEST(XccySwitchTest, TestNativeAndScriptAdjointsOnBothSidesOfSwitch) {
    const Vector_<> inputs{.042, .03, .04, .025};
    for (int day : {179, 180, 181, 365}) {
        const auto today = END.AddDays(-day);
        const auto boundary = today.AddDays(180);
        const XccyCashSchedule_ schedule({{today, boundary, USD}, {boundary, END.AddDays(30), GBP}});
        const auto plan = BuildXccyCashflowPlan(START, END, Terms(schedule));
        const auto source = Reload(schedule, today);
        const auto context = XccyCashScriptContext(schedule.Collateral(), CurrencyPair_(), DateTime_(today));
        const auto fast = PrepareCalibrationInstrument(source, "Price", context);
        const PreparedXccyCashScript_ script(source, context);
        const double first = std::min(day, 180) / 365., second = std::max(day - 180, 0) / 365.;
        const double domestic = 1.1e6 * std::exp(-.042 * first - .04 * second);
        const double foreign = 1.1e6 * std::exp(-.03 * first - .025 * second);
        const Vector_<> expected{first * domestic, -first * foreign, second * domestic, -second * foreign};
        for (int mode = 0; mode < 4; ++mode) {
            Dal::AAD::RecordingScope_ recording;
            Vector_<Number_> rates(4);
            Number_ spot;
            for (size_t i = 0; i < rates.size(); ++i)
                recording.RegisterInput(rates[i], inputs[i]);
            recording.RegisterInput(spot, 1.1);
            recording.StartRecording();
            const auto book = Market(schedule, today, rates);
            const auto market = book.Bind(schedule.Collateral(), CurrencyPair_(), DateTime_(today), spot);
            Number_ pv(0.);
            if (mode == 0)
                pv = PriceXccyContract(plan, market, Dal::MarketFixingSnapshot_(), 0., false, true);
            else if (mode == 1)
                pv = EvaluateXccyScript(fast, market);
            else
                for (const auto& payment : script.EvaluatePayments(market, mode == 3))
                    pv += payment.discountedAmount_;
            recording.FinishRecording();
            Dal::AAD::Adjoint(pv) = 1.;
            recording.Reverse();
            ASSERT_NEAR(Dal::AAD::Value(pv), foreign - domestic, 1.e-8);
            for (size_t i = 0; i < rates.size(); ++i)
                ASSERT_NEAR(Dal::AAD::AdjointValue(rates[i]), expected[i], 1.e-8);
            ASSERT_NEAR(Dal::AAD::AdjointValue(spot), foreign / 1.1, 1.e-8);
        }
    }
}

TEST(XccySwitchTest, TestRepricingAtSwitchDropsOldCurveRequirements) {
    const XccyCashSchedule_ schedule({{TODAY, SWITCH, USD}, {SWITCH, END, GBP}});
    XccyCashCurveBook_<> input;
    input.AddDiscount(GBP, Flat("USD", .04));
    input.AddDiscount(GBP, Flat("EUR", .025));
    ASSERT_THROW((void)input.Scheduled(schedule, CurrencyPair_(), TODAY), Exception_);
    for (const auto& date : {SWITCH, SWITCH.AddDays(1), END}) {
        const auto book = input.Scheduled(schedule, CurrencyPair_(), date);
        const auto market = book.Bind(schedule.Collateral(), CurrencyPair_(), DateTime_(date), 1.1);
        ASSERT_NEAR(XccyFxForward(market, END), 1.1 * std::exp(.015 * (END - date) / 365.), 1.e-14);
        ASSERT_THROW(XccyFxForward(market, END.AddDays(1)), Exception_);
        ASSERT_THROW((void)book.Bind(schedule.Collateral(), CurrencyPair_(), DateTime_(TODAY), 1.1), Exception_);
    }
}

TEST(XccySwitchTest, TestRepeatedAndReturningAgreementsWithNonFlatRates) {
    const Date_ a = TODAY.AddDays(60), b = TODAY.AddDays(100);
    const Handle_<Dal::DiscountCurve_> usd(new Dal::Tape::DiscountPWC_<double>("usd", "USD", {TODAY, b}, {-.01, .06}));
    XccyCashCurveBook_<> input;
    input.AddDiscount(USD, usd);
    input.AddDiscount(USD, Flat("EUR", .02));
    input.AddDiscount(GBP, Flat("USD", .01));
    input.AddDiscount(GBP, Flat("EUR", .03));
    const auto forward = [&](const XccyCashSchedule_& schedule) {
        const auto book = input.Scheduled(schedule, CurrencyPair_(), TODAY);
        return XccyFxForward(book.Bind(schedule.Collateral(), CurrencyPair_(), DateTime_(TODAY), 1.1), END);
    };
    const double single = XccyFxForward(input.Bind(USD, CurrencyPair_(), DateTime_(TODAY), 1.1), END);
    ASSERT_NEAR(forward(XccyCashSchedule_({{TODAY, END, USD}})), single, 1.e-14);
    ASSERT_NEAR(forward(XccyCashSchedule_({{TODAY, a, USD}, {a, END, USD}})), single, 1.e-14);
    const XccyCashSchedule_ multiple({{TODAY, a, USD}, {a, SWITCH, GBP}, {SWITCH, END, USD}});
    const double expected = 1.1 * std::exp((-.03 * 60. - .02 * 120. + .04 * 185.) / 365.);
    ASSERT_NEAR(forward(multiple), expected, 1.e-14);
    const auto restored = XccyCashSchedule_::FromRoute(multiple.Collateral().Agreement());
    ASSERT_EQ(restored.Periods().size(), 3);
    ASSERT_EQ(restored.Periods()[1].start_, a);
    ASSERT_EQ(restored.Periods()[1].collateral_, GBP);
    ASSERT_EQ(restored.Periods().back().end_, END);
    ASSERT_NEAR(forward(restored), expected, 1.e-14);
}

TEST(XccySwitchTest, TestRejectsMissingOrOverlappingPeriodsAndMalformedRoutes) {
    ASSERT_THROW((void)XccyCashSchedule_(Vector_<Dal::XccyCashPeriod_>()), Exception_);
    ASSERT_THROW(XccyCashSchedule_({{Date_(), END, USD}}), Exception_);
    ASSERT_THROW(XccyCashSchedule_({{SWITCH, TODAY, USD}}), Exception_);
    ASSERT_THROW(XccyCashSchedule_({{TODAY, SWITCH, USD}, {SWITCH, SWITCH, GBP}}), Exception_);
    ASSERT_THROW(XccyCashSchedule_({{TODAY, SWITCH, USD}, {SWITCH.AddDays(-1), END, GBP}}), Exception_);
    ASSERT_THROW(XccyCashSchedule_({{TODAY, SWITCH, USD}, {SWITCH.AddDays(1), END, GBP}}), Exception_);
    const XccyCashSchedule_ schedule({{TODAY, SWITCH, USD}, {SWITCH, END, GBP}});
    ASSERT_THROW(XccyCashSchedule_({{TODAY, END, schedule.Collateral()}}), Exception_);
    ASSERT_THROW((void)XccyCashCollateral_::FromRoute(Ccy_("GBP"), schedule.Collateral().Agreement()), Exception_);
    for (const auto* route : {"SWITCH/1", "SWITCH/2/2026-11-04/USD/OLD/2027-11-04", "SWITCH/1/2026-11-04/USD/OLD/2026-11-04",
                              "SWITCH/1/2026-11-04/USD//2027-11-04", "switch/1/2026-11-04/USD/OLD/2027-11-04",
                              "SWITCH/1/2026-11-04/usd/OLD/2027-11-04", "SWITCH/1/2026-11-04/USD/OLD/2027-11-04/"})
        ASSERT_THROW((void)XccyCashSchedule_::FromRoute(route), Exception_);
}

TEST(XccySwitchTest, TestCannotSubstituteSingleOrDifferentScheduleForArchivedTrade) {
    const XccyCashSchedule_ schedule({{TODAY, SWITCH, USD}, {SWITCH, END, GBP}});
    const auto terms = Terms(schedule);
    const auto plan = BuildXccyCashflowPlan(START, END, terms);
    auto mtm = terms;
    mtm.notionalMode_ = Dal::XccyNotionalMode_::Value_::MARK_TO_MARKET;
    mtm.fxReset_.fixingHour_ = mtm.fxReset_.fixingMinute_ = mtm.fxReset_.fixingLag_ = 0;
    const auto resetPlan = BuildXccyCashflowPlan(SWITCH, END, mtm);
    ASSERT_FALSE(resetPlan.resets_.empty());
    const auto restored = Reload(schedule, TODAY);
    const auto context = XccyCashScriptContext(schedule.Collateral(), terms.pair_, DateTime_(TODAY));
    const auto fast = PrepareCalibrationInstrument(restored, "Price", context);
    const PreparedXccyCashScript_ script(restored, context);
    auto input = Curves<double>({.042, .03, .04, .025});
    ASSERT_THROW(input.AddDiscount(schedule.Collateral(), Flat("USD", .01)), Exception_);
    ASSERT_THROW((void)input.Scheduled(schedule, terms.pair_, TODAY.AddDays(-1)), Exception_);
    ASSERT_THROW((void)input.Scheduled(schedule, terms.pair_, END.AddDays(1)), Exception_);
    const auto check = [&](const XccyCashCollateral_& other, const XccyCashCurveBook_<>& book) {
        const auto changed = XccyCashScriptContext(other, terms.pair_, DateTime_(TODAY));
        ASSERT_THROW(PrepareCalibrationInstrument(restored, "Price", changed), Dal::CalibrationError_);
        const auto market = book.Bind(other, terms.pair_, DateTime_(TODAY), 1.1);
        ASSERT_THROW(PriceXccyContract(plan, market, Dal::MarketFixingSnapshot_(), 0., false, true), Exception_);
        ASSERT_THROW((void)ResolveXccyNotionals(resetPlan, market, Dal::MarketFixingSnapshot_()), Exception_);
        ASSERT_THROW(PriceXccyContract(resetPlan, market, Dal::MarketFixingSnapshot_(), 0., false, true), Exception_);
        ASSERT_THROW(EvaluateXccyScript(fast, market), Dal::CalibrationError_);
        ASSERT_THROW((void)script.EvaluatePayments(market, true), Dal::CalibrationError_);
    };
    check(USD, input);
    const auto later = SWITCH.AddDays(1);
    const XccyCashSchedule_ shifted({{TODAY, later, USD}, {later, END, GBP}});
    check(shifted.Collateral(), Market<double>(shifted, TODAY, {.042, .03, .04, .025}));
    const XccyCashSchedule_ replaced({{TODAY, SWITCH, USD}, {SWITCH, END, USD}});
    check(replaced.Collateral(), Market<double>(replaced, TODAY, {.042, .03, .04, .025}));
}

TEST(XccySwitchTest, TestMissingPaymentCurrencyAndForecastFailSeparately) {
    const XccyCashSchedule_ schedule({{TODAY, SWITCH, USD}, {SWITCH, END, GBP}});
    XccyCashCurveBook_<> input;
    input.AddDiscount(USD, Flat("USD", .042));
    input.AddDiscount(USD, Flat("EUR", .03));
    input.AddDiscount(GBP, Flat("USD", .04));
    ASSERT_THROW((void)input.Scheduled(schedule, CurrencyPair_(), TODAY), Exception_);
    input.AddDiscount(GBP, Flat("EUR", .025));
    input.AddProjection(USD, PeriodLength_("3M"), Flat("USD", .02));
    input.AddProjection(GBP, PeriodLength_("3M"), Flat("EUR", .01));
    const auto book = input.Scheduled(schedule, CurrencyPair_(), TODAY);
    const auto market = book.Bind(schedule.Collateral(), CurrencyPair_(), DateTime_(TODAY), 1.1);
    const auto plan = BuildXccyCashflowPlan(START, END, Terms(schedule));
    ASSERT_THROW(PriceXccyContract(plan, market, Dal::MarketFixingSnapshot_(), 0., false, true), Exception_);
}

TEST(XccySwitchTest, TestLaggedCouponUsesPaymentDateAndExplicitForecast) {
    const XccyCashSchedule_ schedule({{TODAY, END, USD}, {END, END.AddDays(10), GBP}});
    auto terms = Terms(schedule);
    terms.convention_.finalNotionalExchange_ = false;
    terms.convention_.foreignLeg_.paymentLag_ = 2;
    const auto plan = BuildXccyCashflowPlan(START, END, terms);
    const auto payment = plan.foreignPeriods_.back().schedule_.paymentDate_;
    ASSERT_GT(payment, END);
    const auto input = Curves<double>({.042, .03, .04, .025});
    auto book = input.Scheduled(schedule, terms.pair_, TODAY);
    const auto& route = schedule.Collateral();
    book.AddProjection(route, PeriodLength_("3M"), Flat("USD", 0.));
    book.AddProjection(route, PeriodLength_("3M"), Flat("EUR", .02));
    const auto market = book.Bind(route, terms.pair_, DateTime_(TODAY), 1.1);
    const CrossCurrencySwap_ swap(TODAY, START, END, 0., terms);
    const auto source = NewXccyScriptInstrument(swap, {"coupon", route.Agreement()});
    const auto context = XccyCashScriptContext(route, terms.pair_, DateTime_(TODAY));
    const auto fast = PrepareCalibrationInstrument(source, "Price", context);
    const auto par = PrepareCalibrationInstrument(source, "BasisSpread", context);
    const PreparedXccyCashScript_ script(source, context);
    const double interest = 1.e6 * std::expm1(.02 * (END - START) / 365.);
    const double expected = 1.1 * interest * std::exp(-.03 - .025 * (payment - END) / 365.);
    const Dal::MarketFixingSnapshot_ empty;
    ASSERT_NEAR(PriceXccyContract(plan, market, empty, 0., false, true), expected, 1.e-8);
    ASSERT_NEAR(EvaluateXccyScript(fast, market), expected, 1.e-8);
    ASSERT_NEAR(EvaluateXccyScript(par, market), PriceXccyParSpread(plan, market, empty), 1.e-12);
    for (bool compiled : {false, true}) {
        double pv = 0.;
        for (const auto& flow : script.EvaluatePayments(market, compiled))
            pv += flow.discountedAmount_;
        ASSERT_NEAR(pv, expected, 1.e-8);
    }
}
