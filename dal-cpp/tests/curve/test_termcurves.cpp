#include <gtest/gtest.h>

#include <dal/curve/curvescriptevaluation.hpp>
#include <dal/curve/scriptcurvequoterisk.hpp>
#include <dal/curve/termcurves.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/math/aad/recording.hpp>

using namespace Dal;

namespace {
    const Date_ START(2027, 1, 4), END(2027, 4, 4);
    const Ccy_ USD("USD");
    const TermIndex_ A{USD, "A", PeriodLength_("3M")}, B{USD, "B", PeriodLength_("3M")};
    const TermCollateral_ OIS{USD, CollateralType_("OIS"), "CSA1"}, GC{USD, CollateralType_("GC"), "CSA2"};

    Handle_<DiscountCurve_> Flat(double rate, const String_& currency = "USD") {
        const auto definition = MakeCurveDefinition("flat", currency, CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD,
                                                    LogDfScheme_::Value_::LOG_LINEAR, {END}, START, DayBasis::Act365F());
        return Handle_<DiscountCurve_>(BuildDiscountCurveT<double>(definition, {rate}));
    }
    TermCoupon_ Coupon(const TermCollateral_& csa, const TermIndex_& index) {
        return {csa, index, {}, START, START, END, END, DayBasis_("ACT_360"), 1.e6, .035};
    }
    CurveInstrumentGeometry_ Geometry() {
        CurveInstrumentGeometry_ g;
        g.today_ = START;
        g.knotDates_ = {END};
        g.parameterization_ = CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
        return g;
    }
    CurveScriptEvaluationRequest_ Request(const CurveInstrumentCalibrationSpec_& spec, double rate, bool basis = false) {
        CurveScriptEvaluationRequest_ request;
        request.geometry_ = spec.geometry_;
        request.market_ = spec.market_;
        request.valuation_ = spec.valuation_;
        request.parameters_ = {rate};
        request.derivativeMethod_ = CalibrationDerivative_::Value_::AAD;
        if (basis)
            request.measureIds_ = {"Price", "BasisSpread"};
        return request;
    }
    Handle_<CalibrationInstrument_> Reload(const TermCoupon_& coupon) {
        return LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(NewTermCouponScriptInstrument("term", coupon)));
    }
    TermCoupon_ Basis() {
        auto coupon = Coupon(OIS, A);
        coupon.pay_ = B;
        coupon.strike_ = 0.;
        return coupon;
    }
    CurveInstrumentCalibrationSpec_ QuoteSpec(const TermIndex_& target, double quote) {
        TermCurveBook_ book;
        book.AddDiscount(OIS, Flat(.02));
        book.AddProjection(OIS, A, Flat(.04));
        book.AddProjection(OIS, B, Flat(.04));
        auto spec = book.Bind(OIS, target, Geometry());
        const auto contract = NewTermCouponScriptInstrument("calibration", Coupon(OIS, target));
        const auto input = NewCalibrationMarketQuote("q", quote, CalibrationValueUnit_::Parse("Rate"));
        spec.observations_ = {NewCalibrationObservation("rate", contract, "ParRate", input, 1.e-12)};
        return spec;
    }
    CurveInstrumentCalibrationOptions_ Options() {
        CurveInstrumentCalibrationOptions_ options;
        options.jacobianMode_ = CalibrationDerivative_::Value_::AAD;
        options.computeQuoteJacobian_ = true;
        return options;
    }
    void AssertScriptEngines(
        const Handle_<CalibrationInstrument_>& instrument, const CurveInstrumentCalibrationSpec_& spec, double rate, double pv, double delta) {
        const PreparedTermScript_ script(instrument, spec);
        for (const bool compiled : {false, true}) {
            ASSERT_NEAR(script.Price<double>({rate}, compiled), pv, 1.e-6);
            AAD::RecordingScope_ recording;
            Vector_<AAD::Number_> inputs(1);
            recording.RegisterInput(inputs[0], rate);
            recording.StartRecording();
            auto value = script.Price(inputs, compiled);
            recording.FinishRecording();
            ASSERT_NEAR(AAD::Value(value), pv, 1.e-6);
            AAD::Adjoint(value) = 1.;
            recording.Reverse();
            ASSERT_NEAR(1.e-4 * AAD::Adjoint(inputs[0]), delta, 1.e-6);
        }
    }
    double Sensitivity(const Handle_<CalibrationInstrument_>& instrument, CurveScriptEvaluationRequest_ request) {
        const auto result = EvaluateCurveScriptInstrument(instrument, request);
        const double aad = result.nativePartials_(0, 0) * 1.e-4;
        request.derivativeMethod_ = CalibrationDerivative_::Value_::None;
        request.parameters_[0] += 1.e-5;
        const double up = EvaluateCurveScriptInstrument(instrument, request).values_[0];
        request.parameters_[0] -= 2.e-5;
        const double down = EvaluateCurveScriptInstrument(instrument, request).values_[0];
        EXPECT_NEAR(aad, (up - down) * 5., 1.e-6);
        return aad;
    }
} // namespace

TEST(TermCurveTest, TestSameTenorIndicesRetainTheirFamilyAndDates) {
    const String_ a = "IR[USD,TERM,A,3M,2027-01-04,2027-04-04,ACT_360]";
    const auto first = Index::Parse(a);
    ASSERT_EQ(first->Name(), a);
    ASSERT_EQ(Index::Clone(*first)->Name(), a);
    ASSERT_NE(first->Name(), Index::Parse("IR[USD,TERM,B,3M,2027-01-04,2027-04-04,ACT_360]")->Name());
}

TEST(TermCurveTest, TestAmbiguousDatesAndIncompleteIndicesAreRejected) {
    ASSERT_THROW(Index::Parse("IR[USD,TERM,A,3M,01/04/27,2027-04-04,ACT_360]"), Exception_);
    ASSERT_THROW(Index::Parse("IR[USD,TERM,A,3M,2027-04-04,2027-04-04,ACT_360]"), Exception_);
    ASSERT_THROW(Index::Parse("IR[USD,TERM,A,3M,2027-01-04,2027-04-04,ACT_ACT]"), Exception_);
    ASSERT_THROW(Index::Parse("IR[USD,TERM,A,3M,2027-01-04,2027-04-04]"), Exception_);
    ASSERT_THROW(Index::Parse("IR[USD,TERM,A,3M,2027-01-04,2027-04-04,ACT_360,EXTRA]"), Exception_);
    const TermIndex_ missing{USD, "A", {}};
    ASSERT_THROW((void)missing.FixingKey(), Exception_);
    auto wrong = Coupon(OIS, A);
    wrong.receive_.currency_ = Ccy_("EUR");
    ASSERT_THROW(NewTermCouponScriptInstrument("wrong", wrong), Exception_);
}

TEST(TermCurveTest, TestExactKeysAreRequired) {
    TermCurveBook_ book;
    const auto usd = Flat(.04);
    book.AddDiscount(OIS, usd);
    book.AddProjection(OIS, A, usd);
    ASSERT_THROW(book.AddDiscount(OIS, usd), Exception_);
    ASSERT_THROW(book.AddProjection(OIS, A, usd), Exception_);
    ASSERT_THROW(book.AddProjection(OIS, B, {}), Exception_);
    ASSERT_THROW(book.AddProjection(OIS, B, Flat(.05, "EUR")), Exception_);
    ASSERT_THROW((void)book.Bind(OIS, B, Geometry()), Exception_);
    ASSERT_THROW((void)book.Bind(OIS, TermIndex_{USD, "A", PeriodLength_("6M")}, Geometry()), Exception_);
    ASSERT_THROW((void)book.Discount({USD, OIS.type_, "OTHER"}, START, END), Exception_);
    ASSERT_THROW((void)book.Discount(GC, START, END), Exception_);
    ASSERT_THROW((void)book.Discount(OIS, START, END.AddDays(1)), Exception_);
    ASSERT_THROW(book.AddProjection(OIS, {USD, "a", A.tenor_}, usd), Exception_);
    ASSERT_THROW(book.AddProjection(OIS, {USD, "A.B", A.tenor_}, usd), Exception_);
}

TEST(TermCurveTest, TestIndependentProjectionAndDiscountSensitivities) {
    TermCurveBook_ book;
    book.AddDiscount(OIS, Flat(.02));
    book.AddDiscount(GC, Flat(.03));
    book.AddProjection(OIS, A, Flat(.04));
    book.AddProjection(OIS, B, Flat(.05));
    book.AddProjection(GC, A, Flat(.041));
    book.AddProjection(GC, B, Flat(.051));
    const double t = 90. / 365.;
    for (const auto& csa : {OIS, GC}) {
        const double d = csa.type_ == OIS.type_ ? .02 : .03;
        for (const auto& index : {A, B}) {
            const double f = (index.family_ == "A" ? .04 : .05) + (d - .02) * .1;
            const double pv = 1.e6 * std::exp(-d * t) * (std::expm1(f * t) - .035 * .25);
            const auto coupon = Coupon(csa, index);
            const auto spec = book.Bind(csa, index, Geometry());
            ASSERT_NEAR(book.Price(coupon, spec.valuation_), pv, 1.e-6);
            const auto instrument = Reload(coupon);
            AssertScriptEngines(instrument, spec, f, pv, 100. * t * std::exp((f - d) * t));
            AssertScriptEngines(instrument, book.Bind(csa, {}, Geometry()), d, pv, -1.e-4 * t * pv);
            const auto projection = EvaluateCurveScriptInstrument(instrument, Request(spec, f));
            const auto discount = EvaluateCurveScriptInstrument(instrument, Request(book.Bind(csa, {}, Geometry()), d));
            ASSERT_NEAR(projection.values_[0], pv, 1.e-6);
            ASSERT_NEAR(projection.values_[1], std::expm1(f * t) / .25, 1.e-12);
            ASSERT_NEAR(discount.values_[0], pv, 1.e-6);
            ASSERT_NEAR(projection.nativePartials_(0, 0) * 1.e-4, 100. * t * std::exp((f - d) * t), 1.e-6);
            ASSERT_NEAR(discount.nativePartials_(0, 0) * 1.e-4, -1.e-4 * t * pv, 1.e-6);
            ASSERT_EQ(projection.observations_.size(), 1U);
            ASSERT_EQ(projection.observations_[0].projectionRoute_, csa.ProjectionRoute(index));
        }
    }
}

TEST(TermCurveTest, TestSignedBasisAndSharedSpreadRisk) {
    const double t = 90. / 365., discount = std::exp(-.02 * t);
    const double pv = 1.e6 * discount * (std::exp(.04 * t) - std::exp(.05 * t));
    const auto instrument = Reload(Basis());
    for (const bool spread : {false, true}) {
        TermCurveBook_ book;
        book.AddDiscount(OIS, Flat(.02));
        book.AddProjection(OIS, A, Flat(.04));
        if (spread)
            book.AddSpreadProjection(OIS, B, A, Flat(.01));
        else
            book.AddProjection(OIS, B, Flat(.05));
        const auto spec = book.Bind(OIS, A, Geometry());
        ASSERT_NEAR(book.Price(Basis(), spec.valuation_), pv, 1.e-6);
        const auto request = Request(spec, .04, true);
        const auto result = EvaluateCurveScriptInstrument(instrument, request);
        ASSERT_NEAR(result.values_[0], pv, 1.e-6);
        ASSERT_NEAR(result.values_[1], pv / (250000. * discount), 1.e-12);
        const double a = 100. * t * std::exp(.02 * t), b = -100. * t * std::exp(.03 * t);
        AssertScriptEngines(instrument, spec, .04, pv, spread ? a + b : a);
        ASSERT_NEAR(Sensitivity(instrument, request), spread ? a + b : a, 1.e-6);
        ASSERT_NEAR(Sensitivity(instrument, Request(book.Bind(OIS, B, Geometry()), spread ? .01 : .05, true)), b, 1.e-6);
        ASSERT_NEAR(Sensitivity(instrument, Request(book.Bind(OIS, {}, Geometry()), .02, true)), -1.e-4 * t * pv, 1.e-6);
    }
}

TEST(TermCurveTest, TestSharedHandlesAndEqualNodesHaveDifferentAxes) {
    const auto curve = Flat(.04);
    const auto basis = Reload(Basis()), single = Reload(Coupon(OIS, A));
    for (const bool shared : {true, false}) {
        TermCurveBook_ book;
        book.AddDiscount(OIS, Flat(.02));
        book.AddProjection(OIS, B, shared ? curve : Flat(.04));
        book.AddProjection(OIS, A, curve);
        const auto a = book.Bind(OIS, A, Geometry()), b = book.Bind(OIS, B, Geometry());
        const auto onA = EvaluateCurveScriptInstrument(single, Request(a, .04));
        const auto onB = EvaluateCurveScriptInstrument(single, Request(b, .04));
        ASSERT_NE(onA.contextIdentity_, onB.contextIdentity_);
        ASSERT_NE(onA.candidateIdentity_, onB.candidateIdentity_);
        ASSERT_DOUBLE_EQ(onB.nativePartials_(0, 0), shared ? onA.nativePartials_(0, 0) : 0.);
        ASSERT_NEAR(Sensitivity(basis, Request(a, .04, true)), shared ? 0. : 24.779433, 1.e-6);
    }
}

TEST(TermCurveTest, TestHistoricalRatesUseFamilyWithoutCollateral) {
    TermCurveBook_ book;
    book.AddDiscount(OIS, Flat(.02));
    auto spec = book.Bind(OIS, {}, Geometry());
    spec.valuation_.todayFixingPolicy_ = TodayFixingPolicy_::Value_::REQUIREHISTORICAL;
    const auto instrument = Reload(Basis());
    ASSERT_THROW(EvaluateCurveScriptInstrument(instrument, Request(spec, .02, true)), CalibrationError_);
    const DateTime_ fixing(START, 0.);
    const MarketFixingSnapshot_::values_t values{{A.FixingKey(), {{fixing, .052}}}, {B.FixingKey(), {{fixing, .042}}}};
    spec.valuation_.fixings_.reset(new MarketFixingSnapshot_(values));
    const auto result = EvaluateCurveScriptInstrument(instrument, Request(spec, .02, true));
    ASSERT_NEAR(result.values_[0], 2500. * std::exp(-.02 * 90. / 365.), 1.e-6);
    ASSERT_NEAR(result.values_[0], book.Price(Basis(), spec.valuation_), 1.e-6);
    ASSERT_EQ(result.observations_.size(), 2U);
    ASSERT_EQ(result.observations_[0].source_, "Historical");
    ASSERT_EQ(result.observations_[1].fixingIndex_, B.FixingKey());
    AssertScriptEngines(instrument, spec, .02, result.values_[0], -1.e-4 * 90. / 365. * result.values_[0]);
}

TEST(TermCurveTest, TestSignedQuoteDv01AndContextIsolation) {
    const auto instrument = Reload(Basis());
    const double pricePerBp = 25. * std::exp(-.02 * 90. / 365.);
    const auto options = Options();
    for (const auto& index : {B, A}) {
        const auto spec = QuoteSpec(index, .045);
        const auto fit = CalibrateCurveInstruments(spec, options);
        const auto snapshot = NewScriptCurveQuoteRiskSnapshot(fit, {{1.e-12}, 1.e-10, 1.e-12});
        ASSERT_TRUE(snapshot.RiskAvailable());
        const auto result = ValueCalibrationInstrumentWithQuoteRisk(instrument, snapshot, spec);
        ASSERT_TRUE(result.Available());
        ASSERT_NEAR(result.DV01()[0], index.family_ == "A" ? pricePerBp : -pricePerBp, 1.e-6);
        const auto refit = [&](double quote) {
            const auto shifted = QuoteSpec(index, quote);
            const auto bumped = CalibrateCurveInstruments(shifted, options);
            return EvaluateCurveScriptInstrument(instrument, Request(shifted, bumped.parameters_[0], true)).values_[0];
        };
        ASSERT_NEAR(result.DV01()[0], (refit(.04501) - refit(.04499)) * 5., 1.e-6);
        auto changed = spec;
        changed.market_ = QuoteSpec(index.family_ == "A" ? B : A, .045).market_;
        ASSERT_FALSE(snapshot.ValidateContext(changed).Passed());
    }
}

TEST(TermCurveTest, TestMissingRoutesMixedMarketAndWrongAgreementsFail) {
    TermCurveBook_ book;
    book.AddDiscount(OIS, Flat(.02));
    book.AddProjection(OIS, A, Flat(.04));
    const auto wrong = Reload(Coupon({USD, OIS.type_, "OTHER"}, A));
    auto spec = book.Bind(OIS, A, Geometry());
    ASSERT_THROW(EvaluateCurveScriptInstrument(wrong, Request(spec, .04)), CalibrationError_);
    ASSERT_THROW(EvaluateCurveScriptInstrument(Reload(Basis()), Request(spec, .04, true)), CalibrationError_);
    spec.market_.forwardCurves_[A.tenor_] = Flat(.05);
    const auto instrument = Reload(Coupon(OIS, A));
    ASSERT_THROW(EvaluateCurveScriptInstrument(instrument, Request(spec, .04)), CalibrationError_);
    spec.market_.forwardCurves_.clear();
    ASSERT_THROW(CalibrateCurveInstruments(MultiCurveInstrumentCalibrationSpec_{{spec}}), CalibrationError_);
    spec.market_.routes_.back().id_ = OIS.ProjectionRoute(B);
    ASSERT_THROW(EvaluateCurveScriptInstrument(instrument, Request(spec, .04)), CalibrationError_);
}

TEST(TermCurveTest, TestTwoNodesAndQuoteOrderPreserveRisk) {
    auto spec = QuoteSpec(A, .04);
    const Date_ middle = START.AddDays(30);
    spec.geometry_.parameterization_ = CurveParameterization_::Value_::LOG_DISCOUNT;
    spec.geometry_.knotDates_ = {START, middle, END};
    auto shortCoupon = Coupon(OIS, A);
    shortCoupon.end_ = shortCoupon.payment_ = middle;
    const auto shortRate = NewTermCouponScriptInstrument("stub", shortCoupon);
    const auto quote = NewCalibrationMarketQuote("short", .035, CalibrationValueUnit_::Parse("Rate"));
    spec.observations_.push_back(NewCalibrationObservation("short", shortRate, "ParRate", quote, 1.e-12));
    auto options = Options();
    options.preparationCache_ = std::make_shared<CalibrationPreparationCache_>();
    auto forward = Basis();
    forward.start_ = middle;
    const auto contract = Reload(forward);
    for (int order = 0; order < 2; ++order) {
        const auto fit = CalibrateCurveInstruments(spec, options);
        const auto snapshot = NewScriptCurveQuoteRiskSnapshot(fit, {{1.e-12, 1.e-12}, 1.e-10, 1.e-12});
        const auto risk = ValueCalibrationInstrumentWithQuoteRisk(contract, snapshot, spec);
        ASSERT_TRUE(risk.Available());
        const auto script = PreparedTermScript_(contract, spec);
        ASSERT_NEAR(script.Price(fit.parameters_, true), risk.PV(), 1.e-6);
        for (size_t i = 0; i < 2; ++i) {
            auto bumped = fit.parameters_;
            bumped[i] += 1.e-5;
            const double up = script.Price(bumped, false);
            bumped[i] -= 2.e-5;
            const double down = script.Price(bumped, false);
            ASSERT_NEAR(1.e-4 * risk.NativeGradient()[i], (up - down) * 5., 1.e-6);
            const double stub = 1. + .035 / 12.;
            const double dq = risk.Axes().quotes_[i].id_ == "short" ? -(1. + .04 / 4.) / (12. * stub * stub) : .25 / stub;
            const double expected = 100. * dq * std::exp(-.02 * 90. / 365.);
            ASSERT_NEAR(risk.DV01()[i], expected, 1.e-6);
        }
        std::reverse(spec.observations_.begin(), spec.observations_.end());
    }
}

TEST(TermCurveTest, TestSharedDiscountAndIndexAccumulateOnceAtZeroStrike) {
    const auto shared = Flat(.04);
    TermCurveBook_ book;
    book.AddDiscount(OIS, shared);
    book.AddProjection(OIS, A, shared);
    auto coupon = Coupon(OIS, A);
    coupon.strike_ = 0.;
    const double t = 90. / 365., pv = 1.e6 * (1. - std::exp(-.04 * t)), delta = 100. * t * std::exp(-.04 * t);
    const auto instrument = Reload(coupon);
    for (const auto& spec : {book.Bind(OIS, A, Geometry()), book.Bind(OIS, {}, Geometry())}) {
        ASSERT_NEAR(Sensitivity(instrument, Request(spec, .04)), delta, 1.e-6);
        AssertScriptEngines(instrument, spec, .04, pv, delta);
    }
}

TEST(TermCurveTest, TestOpaqueBasesCannotHideAProjectionDependency) {
    TermCurveBook_ book;
    const auto base = Flat(.04);
    book.AddProjection(OIS, A, base);
    const auto definition = MakeCurveDefinition("spread", "USD", CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD,
                                                LogDfScheme_::Value_::LOG_LINEAR, {END}, START, DayBasis::Act365F());
    const Handle_<DiscountCurve_> opaque(BuildDiscountCurveT<double>(definition, {.01}, base));
    ASSERT_THROW(book.AddProjection(OIS, B, opaque), Exception_);
    ASSERT_THROW(book.AddDiscount(OIS, opaque), Exception_);
    ASSERT_THROW(book.AddSpreadProjection(OIS, B, A, base), Exception_);
}
