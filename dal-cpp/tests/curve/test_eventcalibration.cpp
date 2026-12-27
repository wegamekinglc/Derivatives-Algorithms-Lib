#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include <dal/curve/eventcalibration.hpp>
#include <dal/curve/termcurves.hpp>
#include <dal/math/aad/statistics.hpp>

namespace AAD = Dal::AAD;
using Dal::Date_;
using Dal::EventRatePeriod_;
using Dal::Exception_;
using Dal::PreparedEventCalibration_;
using Dal::PreparedEventCurve_;
using Dal::Vector_;

namespace {
    const Date_ TODAY(2029, 12, 3), START(2029, 12, 12), END(2030, 1, 14), PAY(2030, 1, 16);
    const PreparedEventCurve_
        DISCOUNT(PAY, {{"Before", TODAY}, {"After", Date_(2029, 12, 19)}}, {{"YearEnd", Date_(2029, 12, 31), Date_(2030, 1, 2)}});
    const PreparedEventCurve_ SPREAD(PAY, {{"Early", TODAY}, {"Late", Date_(2029, 12, 27)}});
    const Vector_<EventRatePeriod_> PERIODS{{"O1", TODAY, Date_(2029, 12, 17)},
                                            {"O2", TODAY, Date_(2029, 12, 28)},
                                            {"O3", TODAY, Date_(2030, 1, 9)},
                                            {"T1", TODAY, Date_(2030, 1, 3), true},
                                            {"T2", Date_(2029, 12, 10), Date_(2030, 1, 10), true}};
    const Vector_<> QUOTES{.040470169573663124, .039605049159934617, .039786419768397113, .041431576363259247, .041006919297828494};
    const Vector_<> RISK{.152029646, 6.457469724, -6.576360618, -37.918688259, 129.165238366};
    constexpr double PV = -1983.807750901;

    template <class T_> T_ Price(const Dal::EventCurveRates_<T_>& fit) {
        const auto d = DISCOUNT.Build("discount", "USD", fit.discount_);
        const auto p = SPREAD.Build("term", "USD", fit.spread_, d);
        return 1.e7 * (*d)(TODAY, PAY) * (1. / (*p)(START, END) - 1. - .043 * (END - START) / 360.);
    }

    const Dal::Ccy_ USD("USD");
    const Dal::TermCollateral_ CSA{USD, Dal::CollateralType_("OIS"), "CSA1"};
    const Dal::TermIndex_ BASE{USD, "BASE", Dal::PeriodLength_("1M")}, TERM{USD, "TERM1", Dal::PeriodLength_("1M")};

    Dal::TermCurveBook_ Market(const Dal::EventCurveRates_<>& fit) {
        const auto discount = DISCOUNT.Build("discount", "USD", fit.discount_);
        Dal::TermCurveBook_ book;
        book.AddDiscount(CSA, discount);
        book.AddProjection(CSA, BASE, discount);
        book.AddSpreadProjection(CSA, TERM, BASE, SPREAD.Build("spread", "USD", fit.spread_));
        return book;
    }

    Dal::CurveInstrumentGeometry_ Geometry(const PreparedEventCurve_& plan) {
        Dal::CurveInstrumentGeometry_ geometry;
        geometry.today_ = TODAY;
        geometry.knotDates_ = plan.KnotDates();
        geometry.parameterization_ = Dal::CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
        return geometry;
    }

    Dal::Handle_<Dal::CalibrationInstrument_> Contract(const EventRatePeriod_& period, const Date_& pay, double strike) {
        const Dal::TermCoupon_ coupon{CSA, period.projectTerm_ ? TERM : BASE, {},   period.start_, period.start_, period.end_,
                                      pay, Dal::DayBasis_("ACT_360"),         1.e7, strike};
        const auto instrument = Dal::NewTermCouponScriptInstrument(period.id_, coupon);
        return Dal::LoadCalibrationInstrumentJson(Dal::DumpCalibrationInstrumentJson(instrument));
    }

    Vector_<AAD::Number_> Inputs(AAD::RecordingScope_* recording) {
        Vector_<AAD::Number_> inputs(QUOTES.size());
        for (size_t i = 0; i < inputs.size(); ++i)
            recording->RegisterInput(inputs[i], QUOTES[i]);
        return inputs;
    }
} // namespace

TEST(EventCalibrationTest, TestRecoverAllFiveNamedRatesFromOffKnotQuotes) {
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto fit = plan.Fit(QUOTES);
    ASSERT_EQ(fit.discount_.size(), 3U);
    ASSERT_EQ(fit.spread_.size(), 2U);
    ASSERT_NEAR(fit.discount_[0], .041, 1.e-11);
    ASSERT_NEAR(fit.discount_[1], .0385, 1.e-11);
    ASSERT_NEAR(fit.discount_[2], .0125, 1.e-11);
    ASSERT_NEAR(fit.spread_[0], .0012, 1.e-11);
    ASSERT_NEAR(fit.spread_[1], .0018, 1.e-11);
    ASSERT_GT(plan.ReciprocalCondition(), 1.e-5);
    ASSERT_EQ(plan.QuoteIds(), (Vector_<Dal::String_>{"O1", "O2", "O3", "T1", "T2"}));
}

TEST(EventCalibrationTest, TestIntegralWeightsClipOverlappingTurns) {
    const auto a = TODAY, b = a.AddDays(2), c = a.AddDays(5), d = a.AddDays(7);
    const PreparedEventCurve_ plan(d, {{"L", a}, {"R", c}}, {{"X", a, c}, {"Y", b, d}});
    ASSERT_EQ(plan.IntegralWeights(a.AddDays(1), d.AddDays(-1)), (Vector_<>{4. / 365., 1. / 365., 4. / 365., 4. / 365.}));
    ASSERT_EQ(plan.IntegralWeights(b, b), Vector_<>(4, 0.));
    ASSERT_THROW((void)plan.IntegralWeights(c, b), Exception_);
    ASSERT_THROW((void)plan.IntegralWeights(a.AddDays(-1), b), Exception_);
    ASSERT_THROW((void)plan.IntegralWeights(a, d.AddDays(1)), Exception_);
}

TEST(EventCalibrationTest, TestQuoteOrderAndNegativeRates) {
    auto periods = PERIODS;
    auto quotes = QUOTES;
    std::reverse(periods.begin(), periods.end());
    std::reverse(quotes.begin(), quotes.end());
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, periods);
    const auto fit = plan.Fit(quotes);
    ASSERT_NEAR(fit.discount_[2], .0125, 1.e-11);
    ASSERT_NEAR(fit.spread_[1], .0018, 1.e-11);
    const auto d = DISCOUNT.Build("discount", "USD", fit.discount_);
    const auto p = SPREAD.Build("term", "USD", fit.spread_, d);
    for (size_t i = 0; i < periods.size(); ++i) {
        const auto& row = periods[i];
        const auto& curve = row.projectTerm_ ? p : d;
        const double rate = (1. / (*curve)(row.start_, row.end_) - 1.) * 360. / (row.end_ - row.start_);
        ASSERT_NEAR(rate, quotes[i], 1.e-13);
    }
    const PreparedEventCurve_ flat(PAY, {{"Flat", TODAY}});
    const PreparedEventCalibration_ pair(flat, flat, {{"O", TODAY, PAY}, {"T", TODAY, PAY, true}});
    const auto zero = pair.Fit({0., 0.});
    ASSERT_DOUBLE_EQ(zero.discount_[0], 0.);
    const auto negative = pair.Fit({-.01, -.02});
    ASSERT_LT(negative.discount_[0], 0.);
    ASSERT_LT(negative.spread_[0], 0.);
}

TEST(EventCalibrationTest, TestTinyAccrualPreservesRateAndQuoteDerivative) {
    const PreparedEventCurve_ flat(PAY, {{"F", TODAY}});
    const PreparedEventCalibration_ pair(flat, flat, {{"O", TODAY, TODAY.AddDays(1)}, {"T", TODAY, TODAY.AddDays(1), true}});
    constexpr double tiny = 1.e-16;
    const auto plain = pair.Fit({tiny, -tiny});
    ASSERT_NEAR(plain.discount_[0], tiny * 365. / 360., 1.e-30);
    AAD::RecordingScope_ recording;
    Vector_<AAD::Number_> inputs(2);
    recording.RegisterInput(inputs[0], tiny);
    recording.RegisterInput(inputs[1], -tiny);
    recording.StartRecording();
    auto fit = pair.Record(&recording, inputs);
    recording.FinishRecording();
    ASSERT_NEAR(AAD::Value(fit.spread_[0]), -2. * tiny * 365. / 360., 1.e-30);
    AAD::Adjoint(fit.spread_[0]) = 1.;
    recording.Reverse();
    ASSERT_NEAR(AAD::Adjoint(inputs[0]), -365. / 360., 1.e-12);
    ASSERT_NEAR(AAD::Adjoint(inputs[1]), 365. / 360., 1.e-12);
}

TEST(EventCalibrationTest, TestInvalidQuoteIdentitiesAndDates) {
    auto rows = PERIODS;
    rows[0].id_ = "o2";
    ASSERT_THROW(PreparedEventCalibration_(DISCOUNT, SPREAD, rows), Exception_);
    rows[0].id_ = " ";
    ASSERT_THROW(PreparedEventCalibration_(DISCOUNT, SPREAD, rows), Exception_);
    rows[0] = PERIODS[0];
    rows[0].end_ = TODAY;
    ASSERT_THROW(PreparedEventCalibration_(DISCOUNT, SPREAD, rows), Exception_);
    rows[0].end_ = PAY.AddDays(1);
    ASSERT_THROW(PreparedEventCalibration_(DISCOUNT, SPREAD, rows), Exception_);
    ASSERT_THROW(PreparedEventCalibration_(DISCOUNT, SPREAD, {}), Exception_);
}

TEST(EventCalibrationTest, TestUnobservedTurnReportsItsName) {
    auto rows = PERIODS;
    for (auto& row : rows)
        row.end_ = std::min(row.end_, Date_(2029, 12, 31));
    try {
        const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, rows);
        FAIL() << "Missing turn coverage accepted";
    } catch (const Exception_& e) {
        ASSERT_NE(std::string(e.what()).find("YearEnd"), std::string::npos);
    }
}

TEST(EventCalibrationTest, TestDependentEquationsFailWithDistinctQuoteIds) {
    auto rows = PERIODS;
    rows[1].end_ = rows[0].end_;
    ASSERT_THROW(PreparedEventCalibration_(DISCOUNT, SPREAD, rows), Exception_);
}

TEST(EventCalibrationTest, TestRejectBadQuoteSizesAndCompoundingFactors) {
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    ASSERT_THROW((void)plan.Fit({.01}), Exception_);
    for (const auto q : {-100., std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        auto values = QUOTES;
        values[0] = q;
        ASSERT_THROW((void)plan.Fit(values), Exception_);
    }
}

TEST(EventCalibrationTest, TestRecordedJointSolveMatchesEveryQuoteBumpAndRefit) {
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto plain = plan.Fit(QUOTES);
    ASSERT_NEAR(Price(plain), PV, 1.e-6);
    AAD::RecordingScope_ recording;
    auto inputs = Inputs(&recording);
    recording.StartRecording();
    const auto fit = plan.Record(&recording, inputs);
    auto price = Price(fit);
    recording.FinishRecording();
    ASSERT_NEAR(AAD::Value(price), PV, 1.e-6);
    ASSERT_EQ(AAD::MeasureTape(*AAD::Tape()).reverseEvents_, 1U);
    AAD::Adjoint(price) = 1.;
    recording.Reverse();
    for (size_t i = 0; i < QUOTES.size(); ++i) {
        auto up = QUOTES, down = QUOTES;
        up[i] += 1.e-6;
        down[i] -= 1.e-6;
        const double fd = 50. * (Price(plan.Fit(up)) - Price(plan.Fit(down)));
        const double risk = 1.e-4 * AAD::Adjoint(inputs[i]);
        ASSERT_NEAR(risk, RISK[i], 1.e-7);
        ASSERT_NEAR(risk, fd, 1.e-6);
    }
}

TEST(EventCalibrationTest, TestRepriceFiveSinglePeriodScriptsAtPar) {
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto fit = plan.Fit(QUOTES);
    const auto spec = Market(fit).Bind(CSA, {}, Geometry(DISCOUNT));
    for (size_t i = 0; i < PERIODS.size(); ++i) {
        const Dal::PreparedTermScript_ script(Contract(PERIODS[i], PERIODS[i].end_, QUOTES[i]), spec);
        for (bool compiled : {false, true})
            ASSERT_NEAR(script.Price(DISCOUNT.Forwards(fit.discount_), compiled), 0., 1.e-6);
    }
}

TEST(EventCalibrationTest, TestScriptDiscountAndSpreadSeedOneRecordedSolve) {
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto book = Market(plan.Fit(QUOTES));
    const auto contract = Contract({"Trade", START, END, true}, PAY, .043);
    const Dal::PreparedTermScript_ discount(contract, book.Bind(CSA, {}, Geometry(DISCOUNT)));
    const Dal::PreparedTermScript_ spread(contract, book.Bind(CSA, TERM, Geometry(SPREAD)));
    for (bool compiled : {false, true}) {
        AAD::RecordingScope_ recording;
        auto inputs = Inputs(&recording);
        recording.StartRecording();
        const auto fit = plan.Record(&recording, inputs);
        auto d = discount.Price(DISCOUNT.Forwards(fit.discount_), compiled);
        auto s = spread.Price(SPREAD.Forwards(fit.spread_), compiled);
        recording.FinishRecording();
        ASSERT_NEAR(AAD::Value(d), PV, 1.e-6);
        ASSERT_NEAR(AAD::Value(s), PV, 1.e-6);
        AAD::Adjoint(d) = 1.;
        AAD::Adjoint(s) = 1.;
        recording.Reverse();
        for (size_t i = 0; i < QUOTES.size(); ++i)
            ASSERT_NEAR(1.e-4 * AAD::Adjoint(inputs[i]), RISK[i], 1.e-7);
    }
}

TEST(EventCalibrationTest, TestRecordedSolveRequiresLiveQuoteSlotsAndValidFactors) {
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    AAD::RecordingScope_ recording;
    auto inputs = Inputs(&recording);
    ASSERT_THROW((void)plan.Record(nullptr, inputs), Exception_);
    ASSERT_THROW((void)plan.Record(&recording, inputs), Exception_);
    recording.StartRecording();
    ASSERT_THROW((void)plan.Record(&recording, Vector_<AAD::Number_>(QUOTES.size())), Exception_);
    auto bad = inputs;
    bad[0] = inputs[0] - 100.;
    ASSERT_THROW((void)plan.Record(&recording, bad), Exception_);
    ASSERT_THROW((void)plan.Record(&recording, {}), Exception_);
    const auto fit = plan.Record(&recording, inputs);
    auto price = Price(fit);
    recording.FinishRecording();
    ASSERT_NEAR(AAD::Value(price), PV, 1.e-6);
    ASSERT_EQ(AAD::MeasureTape(*AAD::Tape()).reverseEvents_, 1U);
}

TEST(EventCalibrationTest, TestCachedFactorizationRepeatedFitsMatchExactRates) {
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto baseline = plan.Fit(QUOTES);
    auto perturbed = QUOTES;
    for (int k = 0; k < 5; ++k) {
        perturbed[0] = QUOTES[0] + 1.e-4 * static_cast<double>(k + 1);
        const auto fit = plan.Fit(perturbed);
        const auto d = DISCOUNT.Build("discount", "USD", fit.discount_);
        const auto p = SPREAD.Build("term", "USD", fit.spread_, d);
        for (size_t i = 0; i < PERIODS.size(); ++i) {
            const auto& row = PERIODS[i];
            const auto& curve = row.projectTerm_ ? p : d;
            const double rate = (1. / (*curve)(row.start_, row.end_) - 1.) * 360. / (row.end_ - row.start_);
            ASSERT_NEAR(rate, perturbed[i], 1.e-13);
        }
    }
    const auto repeat = plan.Fit(QUOTES);
    ASSERT_EQ(repeat.discount_, baseline.discount_);
    ASSERT_EQ(repeat.spread_, baseline.spread_);
}
