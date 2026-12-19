#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/curve/eventcurve.hpp>
#include <dal/curve/termcurves.hpp>
#include <dal/math/aad/recording.hpp>

namespace AAD = Dal::AAD;
using Dal::Date_;
using Dal::Exception_;
using Dal::PreparedEventCurve_;
using Dal::Vector_;

namespace {
    const Date_ TODAY(2029, 12, 3), START(2029, 12, 12), END(2030, 1, 14), PAY(2030, 1, 16);
    const PreparedEventCurve_
        DISCOUNT(PAY, {{"Before", TODAY}, {"After", Date_(2029, 12, 19)}}, {{"YearEnd", Date_(2029, 12, 31), Date_(2030, 1, 2)}});
    const PreparedEventCurve_ SPREAD(PAY, {{"Early", TODAY}, {"Late", Date_(2029, 12, 27)}});
    const Vector_<> INPUTS{.041, .0385, .0125, .0012, .0018};
    const Vector_<> RISK{19.166003707, 71.170932058, 5.474603465, 41.051373350, 49.261648020};
    constexpr double PV = -1983.807750901;

    template <class T_> T_ Native(const Vector_<T_>& x) {
        const auto discount = DISCOUNT.Build<T_>("OIS", "USD", {x[0], x[1], x[2]});
        const auto projection = SPREAD.Build<T_>("1M", "USD", {x[3], x[4]}, discount);
        return 1.e7 * (*discount)(TODAY, PAY) * (1. / (*projection)(START, END) - 1. - .043 * (END - START) / 360.);
    }

    template <class F_> void CheckRisk(const Vector_<>& rates, size_t offset, const F_& price) {
        ASSERT_NEAR(price(rates), PV, 1.e-6);
        AAD::RecordingScope_ recording;
        Vector_<AAD::Number_> inputs(rates.size());
        for (size_t i = 0; i < rates.size(); ++i)
            recording.RegisterInput(inputs[i], rates[i]);
        recording.StartRecording();
        auto result = price(inputs);
        recording.FinishRecording();
        ASSERT_NEAR(AAD::Value(result), PV, 1.e-6);
        AAD::Adjoint(result) = 1.;
        recording.Reverse();
        for (size_t i = 0; i < rates.size(); ++i) {
            const double risk = 1.e-4 * AAD::Adjoint(inputs[i]);
            ASSERT_NEAR(risk, RISK[offset + i], 1.e-8);
            auto up = rates, down = rates;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            ASSERT_NEAR(risk, (price(up) - price(down)) * 50., 1.e-6);
        }
    }
} // namespace

TEST(EventCurveTest, TestMeetingAndYearEndUseDistinctParameters) {
    const Date_ today(2029, 12, 3), meeting(2029, 12, 19), start(2029, 12, 31), end(2030, 1, 2), payment(2030, 1, 16);
    const PreparedEventCurve_ plan(payment, {{"Before", today}, {"After", meeting}}, {{"YearEnd", start, end}});
    const Vector_<> rates{.041, .0385, .0125};
    ASSERT_EQ(plan.ParameterIds(), (Vector_<Dal::String_>{"Before", "After", "YearEnd"}));
    ASSERT_EQ(plan.KnotDates(), (Vector_<Date_>{today, meeting, start, end, payment}));
    const auto curve = plan.Build("OIS", "USD", rates);
    ASSERT_NEAR((*curve)(today, payment), std::exp(-(.041 * 16 + .0385 * 28 + .0125 * 2) / 365.), 1.e-14);
    ASSERT_NEAR((*curve)(end, payment), std::exp(-.0385 * 14 / 365.), 1.e-14);
}

TEST(EventCurveTest, TestOverlappingTurnsAcrossMeetingAndSharedEndpoints) {
    const Date_ a(2030, 1, 1), b(2030, 1, 2), c(2030, 1, 3), d(2030, 1, 4), e(2030, 1, 5);
    const PreparedEventCurve_ plan(e, {{"A", a}, {"D", d}}, {{"Late", c, e}, {"Early", a, c}, {"Across", b, e}});
    const Vector_<> rates{.02, .03, -.01, .007, -.012};
    const auto curve = plan.Build("discount", "EUR", rates);
    const auto right = plan.Forwards(rates);
    const Vector_<> expected{.027, .015, -.002, .008, .03};
    ASSERT_EQ(right.size(), expected.size());
    double product = 1.;
    for (size_t i = 0; i < right.size(); ++i) {
        ASSERT_NEAR(right[i], expected[i], 1.e-16);
        if (i + 1 < right.size()) {
            const auto factor = std::exp(-expected[i] / 365.);
            ASSERT_NEAR((*curve)(plan.KnotDates()[i], plan.KnotDates()[i + 1]), factor, 1.e-14);
            product *= factor;
        }
    }
    ASSERT_NEAR((*curve)(a, e), product, 1.e-14);
    ASSERT_NEAR((*curve)(e, a), 1. / product, 1.e-14);
    ASSERT_DOUBLE_EQ((*curve)(c, c), 1.);
}

TEST(EventCurveTest, TestRejectInvalidLevelAndHorizonDates) {
    const Date_ a(2029, 12, 3), b(2029, 12, 4), c(2029, 12, 5);
    ASSERT_THROW(PreparedEventCurve_(c, {}), Exception_);
    ASSERT_THROW(PreparedEventCurve_(c, {{"A", {}}}), Exception_);
    ASSERT_THROW(PreparedEventCurve_({}, {{"A", a}}), Exception_);
    ASSERT_THROW(PreparedEventCurve_(c, {{"A", a}, {"B", a}}), Exception_);
    ASSERT_THROW(PreparedEventCurve_(c, {{"A", b}, {"B", a}}), Exception_);
    ASSERT_THROW(PreparedEventCurve_(c, {{"A", a}, {"B", c}}), Exception_);
}

TEST(EventCurveTest, TestRejectInvalidTurns) {
    const Date_ a(2029, 12, 3), b(2029, 12, 4), c(2029, 12, 5);
    for (const auto& turn : Vector_<Dal::ForwardTurn_>{{"T", {}, b}, {"T", b, {}}, {"T", b, b}, {"T", c, b}, {"T", a, c}, {"T", b, c.AddDays(1)}})
        ASSERT_THROW(PreparedEventCurve_(c, {{"A", b}}, {turn}), Exception_);
}

TEST(EventCurveTest, TestRejectAmbiguousParameterNames) {
    const Date_ a(2029, 12, 3), b(2029, 12, 4), c(2029, 12, 5);
    ASSERT_THROW(PreparedEventCurve_(c, {{"", a}}), Exception_);
    ASSERT_THROW(PreparedEventCurve_(c, {{"A", a}}, {{" ", b, c}}), Exception_);
    ASSERT_THROW(PreparedEventCurve_(c, {{"A", a}}, {{"a", b, c}}), Exception_);
    ASSERT_THROW(PreparedEventCurve_(c, {{"A", a}}, {{"B", b, c}, {"B", a, b}}), Exception_);
}

TEST(EventCurveTest, TestRejectInvalidParametersAndWrongBaseCurrency) {
    const Date_ a(2029, 12, 3), b(2029, 12, 4), c(2029, 12, 5);
    const PreparedEventCurve_ plan(c, {{"A", a}}, {{"T", b, c}});
    using Limits = std::numeric_limits<double>;
    for (const auto& input :
         Vector_<Vector_<>>{{.05}, {.05, 0., 0.}, {Limits::infinity(), 0.}, {.05, Limits::quiet_NaN()}, {Limits::max(), Limits::max()}})
        ASSERT_THROW((void)plan.Forwards(input), Exception_);
    ASSERT_THROW((void)plan.Build<double>("discount", "", {.04, .01}), Exception_);
    const auto base = plan.Build<double>("discount", "USD", {.04, .01});
    ASSERT_THROW((void)plan.Build<double>("projection", "EUR", {.01, 0.}, base), Exception_);
}

TEST(EventCurveTest, TestZeroTurnSpanningAMeetingKeepsItsOwnRisk) {
    const Date_ a(2030, 1, 1), b(2030, 1, 2), c(2030, 1, 3), d(2030, 1, 5);
    const PreparedEventCurve_ plan(d, {{"A", a}, {"B", c}}, {{"Zero", b, d}});
    AAD::RecordingScope_ recording;
    Vector_<AAD::Number_> x(3);
    recording.RegisterInput(x[0], .02);
    recording.RegisterInput(x[1], .02);
    recording.RegisterInput(x[2], 0.);
    recording.StartRecording();
    const auto curve = plan.Build("discount", "USD", x);
    auto df = (*curve)(a, d);
    recording.FinishRecording();
    AAD::Adjoint(df) = 1.;
    recording.Reverse();
    const double daily = -std::exp(-.02 * 4 / 365.) / 365.;
    ASSERT_NEAR(AAD::Adjoint(x[0]), 2 * daily, 1.e-14);
    ASSERT_NEAR(AAD::Adjoint(x[1]), 2 * daily, 1.e-14);
    ASSERT_NEAR(AAD::Adjoint(x[2]), 3 * daily, 1.e-14);
}

TEST(EventCurveTest, TestActiveBaseAndSpreadShareYearEndRisk) {
    CheckRisk(INPUTS, 0, [](const auto& rates) { return Native(rates); });
    auto withoutTurn = INPUTS;
    withoutTurn[2] = 0.;
    ASSERT_NEAR(Native(INPUTS) - Native(withoutTurn), 684.348869417, 1.e-6);
}

TEST(EventCurveTest, TestReloadedTermScriptReplaysEachNamedAxis) {
    const Dal::Ccy_ usd("USD");
    const Dal::TermCollateral_ csa{usd, Dal::CollateralType_("OIS"), "CSA1"};
    const Dal::TermIndex_ base{usd, "BASE", Dal::PeriodLength_("1M")}, term{usd, "TERM1", Dal::PeriodLength_("1M")};
    const Dal::TermCoupon_ trade{csa, term, {}, START, START, END, PAY, Dal::DayBasis_("ACT_360"), 1.e7, .043};
    const auto contract = Dal::NewTermCouponScriptInstrument("term", trade);
    const auto reloaded = Dal::LoadCalibrationInstrumentJson(Dal::DumpCalibrationInstrumentJson(contract));
    const Vector_<> overnight(INPUTS.begin(), INPUTS.begin() + 3), spreads(INPUTS.begin() + 3, INPUTS.end());
    Dal::TermCurveBook_ book;
    const auto discount = DISCOUNT.Build("OIS", "USD", overnight);
    book.AddDiscount(csa, discount);
    book.AddProjection(csa, base, discount);
    book.AddSpreadProjection(csa, term, base, SPREAD.Build("spread", "USD", spreads));
    for (const bool project : {false, true}) {
        const auto& plan = project ? SPREAD : DISCOUNT;
        Dal::CurveInstrumentGeometry_ geometry;
        geometry.today_ = TODAY;
        geometry.knotDates_ = plan.KnotDates();
        geometry.parameterization_ = Dal::CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
        const auto spec = book.Bind(csa, project ? std::optional<Dal::TermIndex_>(term) : std::nullopt, geometry);
        ASSERT_NEAR(book.Price(trade, spec.valuation_), PV, 1.e-6);
        const Dal::PreparedTermScript_ script(reloaded, spec);
        for (const bool compiled : {false, true})
            CheckRisk(project ? spreads : overnight, project ? 3 : 0,
                      [&](const auto& rates) { return script.Price(plan.Forwards(rates), compiled); });
    }
}
