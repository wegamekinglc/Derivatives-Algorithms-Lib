#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/platform/platform.hpp>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/aadjacobian.hpp>
#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/tapeguard.hpp>
#include <dal/curve/xccycash.hpp>
#include <dal/curve/xccypricing.hpp>
#include <dal/curve/xccyscript.hpp>
#include <dal/indice/index/ir.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/script/calibrationmc.hpp>
#include <dal/script/event.hpp>
#include <dal/script/xccyobservations.hpp>
#include <dal/storage/_repository.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/dateutils.hpp>

using namespace Dal;

namespace {
    const Date_ XCCY_TODAY(2026, 10, 21), XCCY_END(2027, 10, 21);
    template <class T_> class ScriptFlatCurve_ : public Tape::DiscountCurve_<T_> {
        T_ rate_;

    public:
        ScriptFlatCurve_(const String_& currency, const T_& rate) : Tape::DiscountCurve_<T_>(currency, currency), rate_(rate) {}
        T_ operator()(const Date_& from, const Date_& to) const override {
            using std::exp;
            return exp(-rate_ * ((to - from) / 365.));
        }
        void Poll(Vector_<const YCComponent_*>* all) const override { all->push_back(this); }
        void Poll(std::map<const YCComponent_*, Handle_<YCComponent_>>*) const override {}
        std::unique_ptr<YCComponent_> Clone(const String_&, const YCComponent_::substitutions_t&) const override {
            return std::make_unique<ScriptFlatCurve_>(this->ccy_.String(), rate_);
        }
        void Write(Archive::Store_&) const override {}
    };
    template <class T_> struct ScriptXccyMarket_ {
        ScriptFlatCurve_<T_> domestic_, foreign_, basis_;
        Tape::JointCurveBlock_<T_> domesticBlock_, foreignBlock_;
        ScriptXccyMarket_(T_ domestic = .04, T_ foreign = .02, T_ basis = .003)
            : domestic_("USD", domestic), foreign_("EUR", foreign), basis_("USD", basis) {
            domesticBlock_.discountCurves[CollateralType_("OIS")] = &domestic_;
            foreignBlock_.discountCurves[CollateralType_("OIS")] = &foreign_;
            domesticBlock_.forwardCurves[PeriodLength_("3M")] = &domestic_;
            foreignBlock_.forwardCurves[PeriodLength_("6M")] = &foreign_;
        }
        XccyMarketView_<T_> View(const DateTime_& valuation = DateTime_(XCCY_TODAY)) const {
            return {valuation, CurrencyPair_(Ccy_("USD"), Ccy_("EUR")), Ccy_("USD"), T_(1.1), &domesticBlock_, &foreignBlock_, &basis_};
        }
    };
    CrossCurrencySwapConfig_ ScriptConfig(XccyNotionalMode_ mode = XccyNotionalMode_::Value_::FIXED) {
        CrossCurrencySwapConfig_ c;
        c.domesticNotional_ = 110.;
        c.foreignNotional_ = 100.;
        c.notionalMode_ = mode;
        c.convention_.initialNotionalExchange_ = c.convention_.finalNotionalExchange_ = true;
        c.convention_.domesticLeg_.paymentFrequency_ = PeriodLength_("3M");
        c.convention_.foreignLeg_.paymentFrequency_ = PeriodLength_("6M");
        c.convention_.foreignLeg_.paymentLag_ = 2;
        for (auto* leg : {&c.convention_.domesticLeg_, &c.convention_.foreignLeg_}) {
            leg->dayBasis_ = DayBasis_("ACT_360");
            leg->businessDayConvention_ = leg->paymentConvention_ = BizDayConvention_("Unadjusted");
        }
        for (auto* index : {&c.convention_.domesticIndex_, &c.convention_.foreignIndex_}) {
            index->useProjectionCurve_ = true;
            index->fixingLag_ = 2;
            index->dayBasis_ = DayBasis_("ACT_360");
        }
        c.convention_.domesticIndex_.forecastTenor_ = PeriodLength_("3M");
        c.convention_.foreignIndex_.forecastTenor_ = PeriodLength_("6M");
        c.convention_.domesticIndex_.fixingHolidays_ = Ccy::Conventions::LiborFixHolidays()(Ccy_("USD"));
        c.convention_.foreignIndex_.fixingHolidays_ = Ccy::Conventions::LiborFixHolidays()(Ccy_("EUR"));
        c.domesticRateFixing_ = {"IR:USD,LIBOR_3M_LCH", 0, 0};
        c.foreignRateFixing_ = {"IR:EUR,LIBOR_6M_LCH", 0, 0};
        c.fxReset_.fixingLag_ = 0;
        c.fxReset_.fixingHour_ = c.fxReset_.fixingMinute_ = 0;
        return c;
    }
    const Date_ XCCY_START(2027, 5, 4), XCCY_MATURITY(2027, 11, 4);
    CalibrationPreparationContext_ ScriptContext(const DateTime_& valuation = DateTime_(XCCY_TODAY),
                                                 const Handle_<MarketFixingSnapshot_>& fixings = {}) {
        CalibrationPreparationContext_ c;
        auto xccy = std::make_shared<XccyScriptContext_>();
        xccy->valuationTime_ = valuation;
        xccy->pair_ = CurrencyPair_(Ccy_("USD"), Ccy_("EUR"));
        xccy->collateralCurrency_ = Ccy_("USD");
        xccy->discountRoute_ = "USD.OIS";
        xccy->fixings_ = fixings;
        c.xccy_ = xccy;
        return c;
    }
} // namespace

namespace {
    double OracleDf(double rate, const Date_& date, const Date_& valuation = XCCY_TODAY) { return std::exp(-rate * (date - valuation) / 365.); }
    double OracleFx(const Vector_<>& p, const Date_& date, const Date_& valuation = XCCY_TODAY) {
        return p[3] * OracleDf(p[1], date, valuation) / (OracleDf(p[0], date, valuation) * OracleDf(p[2], date, valuation));
    }
    double OracleRate(double rate, const Date_& start, const Date_& end) {
        return (std::exp(rate * (end - start) / 365.) - 1.) / ((end - start) / 360.);
    }
    std::pair<double, double> CashflowOracle(const Vector_<>& p, XccyNotionalMode_ mode, bool foreignSpread, bool receive) {
        const Date_ reset(2027, 8, 4), foreignPayment(2027, 11, 8);
        const double laterNotional = mode == XccyNotionalMode_::Value_::FIXED ? 110. : 100. * OracleFx(p, reset);
        const double firstAnnuity = 110. * ((reset - XCCY_START) / 360.) * OracleDf(p[0], reset);
        const double secondAnnuity = laterNotional * ((XCCY_MATURITY - reset) / 360.) * OracleDf(p[0], XCCY_MATURITY);
        double domestic = firstAnnuity * OracleRate(p[0], XCCY_START, reset) + secondAnnuity * OracleRate(p[0], reset, XCCY_MATURITY);
        domestic += -110. * OracleDf(p[0], XCCY_START) + laterNotional * OracleDf(p[0], XCCY_MATURITY);
        if (mode == XccyNotionalMode_::Value_::MARK_TO_MARKET)
            domestic += (110. - laterNotional) * OracleDf(p[0], reset);
        const auto conversion = [&](const Date_& date) { return p[3] * OracleDf(p[1], date) / OracleDf(p[2], date); };
        const double foreignAnnuity = 100. * ((XCCY_MATURITY - XCCY_START) / 360.) * conversion(foreignPayment);
        const double foreign =
            foreignAnnuity * OracleRate(p[1], XCCY_START, XCCY_MATURITY) - 100. * conversion(XCCY_START) + 100. * conversion(XCCY_MATURITY);
        const double b = foreignSpread ? domestic - foreign : foreign - domestic;
        const double a = -(foreignSpread ? foreignAnnuity : firstAnnuity + secondAnnuity);
        return {(receive ? 1. : -1.) * (b + .001 * a), -b / a};
    }
    double TreeFixing(const Script::NodeFix_& node, const Vector_<>& p) {
        const auto date = *node.fixingDate_;
        const auto* libor = dynamic_cast<const Index::Libor_*>(node.index_.get());
        if (!libor)
            return OracleFx(p, date);
        const auto start = libor->StartDate(DateTime_(date));
        const auto end = Date::NominalMaturity(start, libor->tenor_.Period(), libor->ccy_);
        return OracleRate(libor->ccy_ == Ccy_("USD") ? p[0] : p[1], start, end);
    }
    void BindTree(Script::Node_* node, Vector_<Script::ObservationRequest_>* requests, Vector_<>* known, const Vector_<>& p) {
        if (auto* fix = dynamic_cast<Script::NodeFix_*>(node)) {
            fix->observationId_ = requests->size();
            requests->push_back({fix->index_, {fix->index_->Name(), DateTime_(*fix->fixingDate_)}, {}, known->size(), {}, true});
            known->push_back(TreeFixing(*fix, p));
        }
        for (const auto& child : node->arguments_)
            BindTree(child.get(), requests, known, p);
    }
    double OriginalTreePrice(const Handle_<CalibrationInstrument_>& instrument, const Vector_<>& p) {
        auto product = instrument->Product();
        product->IndexVariables();
        Vector_<Script::ObservationRequest_> requests;
        Vector_<> known;
        for (const auto& event : product->Events())
            for (const auto& node : event)
                BindTree(node.get(), &requests, &known, p);
        const Script::ObservationPlan_ observations(std::move(requests), std::move(known));
        Script::Evaluator_<double> evaluator(Vector_<>(product->VarNames().size(), 0.), product->ConstVarValues(), product->VectorCapacities());
        AAD::Scenario_<> path(product->Events().size());
        for (size_t i = 0; i < path.size(); ++i) {
            path[i].numeraire_ = 1. / OracleDf(p[0], product->EventDates()[i]);
            path[i].spot_ = OracleFx(p, product->EventDates()[i]);
        }
        evaluator.SetObservations(&observations);
        evaluator.SetScenario(&path);
        evaluator.Init();
        for (size_t i = 0; i < product->Events().size(); ++i) {
            evaluator.SetCurEvt(i);
            for (const auto& node : product->Events()[i])
                node->Accept(evaluator);
        }
        return evaluator.VarVals()[product->PayOffIdx()];
    }
    void AssertOracleCase(XccyNotionalMode_ mode, bool foreignSpread, bool receive) {
        auto config = ScriptConfig(mode);
        config.convention_.spreadOnForeignLeg_ = foreignSpread;
        const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
        const auto source = NewXccyScriptInstrument(native, {"oracle", "USD.OIS", receive});
        const auto price = PrepareCalibrationInstrument(source, "Price", ScriptContext());
        const auto spread = PrepareCalibrationInstrument(source, "BasisSpread", ScriptContext());
        const ScriptXccyMarket_<double> market;
        const auto view = market.View();
        const auto oracle = CashflowOracle({.04, .02, .003, 1.1}, mode, foreignSpread, receive);
        const auto nativePlan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
        const MarketFixingSnapshot_ empty;
        ASSERT_NEAR(EvaluateXccyScript(price, view), oracle.first, 1e-10);
        ASSERT_NEAR(EvaluateXccyScript(spread, view), oracle.second, 1e-12);
        ASSERT_NEAR(PriceXccyContract(nativePlan, view, empty, .001, foreignSpread, receive), oracle.first, 1e-10);
        ASSERT_NEAR(PriceXccyParSpread(nativePlan, view, empty), oracle.second, 1e-12);
        ASSERT_NEAR(OriginalTreePrice(source, {.04, .02, .003, 1.1}), oracle.first, 1e-10);
        ::testing::Test::RecordProperty("price", std::to_string(oracle.first));
        ::testing::Test::RecordProperty("spread", std::to_string(oracle.second));
    }
} // namespace

namespace {
    const XccyCashCollateral_ GBP_CSA(Ccy_("GBP"), "CSA1");
    const Date_ CASH_TODAY(2026, 11, 4);

    template <class T_> Handle_<Tape::DiscountCurve_<T_>> CashCurve(const String_& ccy, const T_& rate) {
        return Handle_<Tape::DiscountCurve_<T_>>(new ScriptFlatCurve_<T_>(ccy, rate));
    }

    template <class T_> void AddCashCurves(XccyCashCurveBook_<T_>* book, const XccyCashCollateral_& csa, const Vector_<T_>& p) {
        book->AddDiscount(csa, CashCurve("USD", p[0]));
        book->AddDiscount(csa, CashCurve("EUR", p[1]));
        book->AddProjection(csa, PeriodLength_("3M"), CashCurve("USD", p[2]));
        book->AddProjection(csa, PeriodLength_("6M"), CashCurve("EUR", p[3]));
    }

    XccyCashCurveBook_<> CashDiscountBook() {
        XccyCashCurveBook_<> book;
        book.AddDiscount(GBP_CSA, CashCurve("USD", .04));
        book.AddDiscount(GBP_CSA, CashCurve("EUR", .025));
        return book;
    }

    CrossCurrencySwapConfig_ CashTerms(const XccyCashCollateral_& csa) {
        auto terms = ScriptConfig();
        terms.cashCollateral_ = csa;
        terms.convention_.initialNotionalExchange_ = false;
        terms.convention_.spreadOnForeignLeg_ = false;
        terms.domesticNotional_ = 1100000.;
        terms.foreignNotional_ = 1000000.;
        return terms;
    }
} // namespace

TEST(XccyCashTest, TestThirdCurrencyAndDistinctAgreementsSelectBothEffectiveCurves) {
    const XccyCashCollateral_ other(Ccy_("GBP"), "CSA2");
    const XccyCashCollateral_ usd(Ccy_("USD"), "CSA1");
    XccyCashCurveBook_<> book;
    AddCashCurves(&book, GBP_CSA, {.04, .025, 0., 0.});
    AddCashCurves(&book, other, {.03, .03, 0., 0.});
    AddCashCurves(&book, usd, {.042, .03, 0., 0.});
    const auto price = [&](const XccyCashCollateral_& csa, double expected) {
        const auto terms = CashTerms(csa);
        const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
        const auto market = book.Bind(csa, terms.pair_, DateTime_(CASH_TODAY), 1.10);
        const double pv = PriceXccyContract(plan, market, MarketFixingSnapshot_(), 0., false, true);
        ASSERT_NEAR(pv, expected, 1.e-6);
        ASSERT_NEAR(PriceXccyContract(plan, market, MarketFixingSnapshot_(), 0., false, false), -pv, 1.e-9);
        const double fwd = XccyFxForward(market, XCCY_MATURITY);
        ASSERT_NEAR(XccyFxForward(market, XCCY_MATURITY, true), 1. / fwd, 1.e-14);
        ASSERT_NEAR(XccyFxForward(market, CASH_TODAY), 1.10, 1.e-14);
        ASSERT_NEAR(XccyFxForward(book.Bind(csa, terms.pair_.Reversed(), DateTime_(CASH_TODAY), 1. / 1.1), XCCY_MATURITY), 1. / fwd, 1.e-14);
    };
    price(GBP_CSA, 15972.520164);
    price(usd, 12733.328274);
    price(other, 0.);
}

TEST(XccyCashTest, TestCashMarketRefusesMissingMixedOrAdditionalCurves) {
    const XccyCashCollateral_ other(Ccy_("GBP"), "CSA2");
    const auto terms = CashTerms(GBP_CSA);
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
    XccyCashCurveBook_<> book;
    const auto bind = [&](const XccyCashCollateral_& csa) { return book.Bind(csa, terms.pair_, DateTime_(CASH_TODAY), 1.1); };
    ASSERT_THROW(XccyCashCollateral_(Ccy_("GBP"), "bad.id"), Exception_);
    ASSERT_THROW(bind(GBP_CSA), Exception_);
    const auto domestic = CashCurve("USD", .04);
    ASSERT_THROW(book.AddProjection(GBP_CSA, PeriodLength_("3M"), domestic), Exception_);
    book.AddDiscount(GBP_CSA, domestic);
    ASSERT_THROW(book.AddDiscount(GBP_CSA, domestic), Exception_);
    ASSERT_THROW(bind(GBP_CSA), Exception_);
    book.AddDiscount(GBP_CSA, CashCurve("EUR", .025));
    book.AddProjection(GBP_CSA, PeriodLength_("3M"), domestic);
    ASSERT_THROW(book.AddProjection(GBP_CSA, PeriodLength_("3M"), domestic), Exception_);
    ASSERT_THROW(PriceXccyParSpread(plan, bind(GBP_CSA), MarketFixingSnapshot_()), Exception_);
    book.AddProjection(GBP_CSA, PeriodLength_("6M"), CashCurve("EUR", .03));
    AddCashCurves(&book, other, {.042, .025, .04, .03});
    ASSERT_THROW(PriceXccyParSpread(plan, bind(other), MarketFixingSnapshot_()), Exception_);
    auto mixed = bind(GBP_CSA);
    mixed.foreign_ = bind(other).foreign_;
    ASSERT_THROW(XccyFxForward(mixed, XCCY_MATURITY), Exception_);
    ASSERT_THROW(PriceXccyParSpread(plan, mixed, MarketFixingSnapshot_()), Exception_);
    auto extra = bind(GBP_CSA);
    extra.basis_ = domestic.get();
    ASSERT_THROW(XccyFxForward(extra, XCCY_MATURITY), Exception_);
    ASSERT_THROW(PriceXccyParSpread(plan, extra, MarketFixingSnapshot_()), Exception_);
}

TEST(XccyCashTest, TestScriptReloadAndResetPricesUseTheSelectedCashAgreement) {
    const Vector_<> inputs{.04, .025, .04, .025};
    XccyCashCurveBook_<> book;
    AddCashCurves(&book, GBP_CSA, inputs);
    const auto other = XccyCashCollateral_(Ccy_("GBP"), "CSA2");
    AddCashCurves(&book, other, inputs);
    for (const auto mode : {XccyNotionalMode_::Value_::FIXED, XccyNotionalMode_::Value_::RESETTABLE, XccyNotionalMode_::Value_::MARK_TO_MARKET}) {
        auto config = ScriptConfig(mode);
        config.cashCollateral_ = GBP_CSA;
        const CrossCurrencySwap_ swap(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
        const auto source = NewXccyScriptInstrument(swap, {"cash", "CSA1"});
        const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
        const auto context = XccyCashScriptContext(GBP_CSA, config.pair_, DateTime_(XCCY_TODAY));
        const auto price = PrepareCalibrationInstrument(restored, "Price", context);
        const auto spread = PrepareCalibrationInstrument(restored, "BasisSpread", context);
        const auto market = book.Bind(GBP_CSA, config.pair_, DateTime_(XCCY_TODAY), 1.1);
        const auto oracle = CashflowOracle({.04, .025, 0., 1.1}, mode, true, true);
        ASSERT_NEAR(EvaluateXccyScript(price, market), oracle.first, 1.e-10);
        ASSERT_NEAR(EvaluateXccyScript(spread, market), oracle.second, 1.e-12);
        const Script::PreparedXccyCashScript_ script(restored, context);
        for (bool compiled : {false, true}) {
            double sum = 0.;
            for (const auto& payment : script.EvaluatePayments(market, compiled))
                sum += payment.discountedAmount_;
            ASSERT_NEAR(sum, oracle.first, 1.e-10);
        }
        const auto wrong = book.Bind(other, config.pair_, DateTime_(XCCY_TODAY), 1.1);
        ASSERT_THROW(EvaluateXccyScript(price, wrong), CalibrationError_);
        ASSERT_THROW(static_cast<void>(script.EvaluatePayments(wrong, true)), CalibrationError_);
        auto invalid = market;
        invalid.fxSpot_ = 0.;
        ASSERT_THROW(EvaluateXccyScript(price, invalid), CalibrationError_);
        ASSERT_THROW(static_cast<void>(script.EvaluatePayments(invalid, false)), CalibrationError_);
        ASSERT_THROW(NewXccyScriptInstrument(swap, {"cash", "CSA2"}), CalibrationError_);
        ASSERT_THROW(PrepareCalibrationInstrument(restored, "Price", XccyCashScriptContext(other, config.pair_, DateTime_(XCCY_TODAY))),
                     CalibrationError_);
        const XccyCashCollateral_ usd(Ccy_("USD"), "CSA1");
        ASSERT_THROW(PrepareCalibrationInstrument(restored, "Price", XccyCashScriptContext(usd, config.pair_, DateTime_(XCCY_TODAY))),
                     CalibrationError_);
    }
}

TEST(XccyCashTest, TestActiveCashRiskMatchesNativeBumpsOnAllFiveInputs) {
    auto config = ScriptConfig(XccyNotionalMode_::Value_::MARK_TO_MARKET);
    config.cashCollateral_ = GBP_CSA;
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
    const CrossCurrencySwap_ swap(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    const auto source = NewXccyScriptInstrument(swap, {"risk", "CSA1"});
    const auto context = XccyCashScriptContext(GBP_CSA, config.pair_, DateTime_(XCCY_TODAY));
    const auto price = PrepareCalibrationInstrument(source, "Price", context);
    const auto spread = PrepareCalibrationInstrument(source, "BasisSpread", context);
    const Script::PreparedXccyCashScript_ script(source, context);
    const Vector_<> parameters{.04, .025, .041, .03, 1.12, .039};
    const auto native = [&](const Vector_<>& p) {
        XccyCashCurveBook_<> book;
        AddCashCurves(&book, GBP_CSA, p);
        const auto market = book.Bind(GBP_CSA, config.pair_, DateTime_(XCCY_TODAY), p[4]);
        return std::make_pair(PriceXccyContract(plan, market, MarketFixingSnapshot_(), .001, true, true),
                              PriceXccyParSpread(plan, market, MarketFixingSnapshot_()));
    };
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    TapeGuard_ scope(tape);
    auto p = RegisterCurveParameters(parameters);
    AAD::NewRecording(*tape);
    XccyCashCurveBook_<AAD::Number_> book;
    AddCashCurves(&book, GBP_CSA, p);
    book.AddDiscount(XccyCashCollateral_(Ccy_("GBP"), "OTHER"), CashCurve("USD", p[5]));
    const auto market = book.Bind(GBP_CSA, config.pair_, DateTime_(XCCY_TODAY), p[4]);
    Vector_<AAD::Number_> values{EvaluateXccyScript(spread, market), EvaluateXccyScript(price, market),
                                 PriceXccyContract(plan, market, MarketFixingSnapshot_(), .001, true, true)};
    for (bool compiled : {false, true}) {
        AAD::Number_ sum(0.);
        for (const auto& payment : script.EvaluatePayments(market, compiled))
            sum += payment.discountedAmount_;
        values.push_back(sum);
    }
    const auto expected = native(parameters);
    for (size_t i = 0; i < values.size(); ++i)
        ASSERT_NEAR(AAD::Value(values[i]), i == 0 ? expected.second : expected.first, 1.e-11);
    const auto jacobian = HarvestCurveJacobian(*tape, p, values);
    for (int j = 0; j < jacobian.Cols(); ++j) {
        auto up = parameters, down = parameters;
        up[j] += 1.e-6;
        down[j] -= 1.e-6;
        const auto a = native(up), b = native(down);
        ASSERT_NEAR(jacobian(0, j), (a.second - b.second) / 2.e-6, 1.e-8);
        for (int i = 1; i < jacobian.Rows(); ++i)
            ASSERT_NEAR(jacobian(i, j), (a.first - b.first) / 2.e-6, 1.e-7) << i << " " << j;
    }
}

TEST(XccyCashTest, TestDomesticEffectiveDiscountIncludesBasisExactlyOnce) {
    const XccyCashCollateral_ usd(Ccy_("USD"), "CSA1");
    XccyCashCurveBook_<> book;
    AddCashCurves(&book, usd, {.04, .017, .04, .02});
    auto terms = ScriptConfig(XccyNotionalMode_::Value_::MARK_TO_MARKET);
    const auto legacy = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
    const ScriptXccyMarket_<double> separate(.04, .02, .003);
    const auto context = XccyCashScriptContext(usd, terms.pair_, DateTime_(XCCY_TODAY));
    const auto oldSource = NewXccyScriptInstrument(CrossCurrencySwap_(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, terms), {"old", "CSA1"});
    ASSERT_THROW(PrepareCalibrationInstrument(oldSource, "Price", context), CalibrationError_);
    terms.cashCollateral_ = usd;
    const auto market = book.Bind(usd, terms.pair_, DateTime_(XCCY_TODAY), 1.1);
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
    const auto source = NewXccyScriptInstrument(CrossCurrencySwap_(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, terms), {"cash", "CSA1"});
    const auto cache = std::make_shared<CalibrationPreparationCache_>();
    const auto prepared = PrepareCalibrationInstrument(source, "Price", context, {}, cache);
    auto changed = context;
    changed.conventionState_ = "dal.fixed-dates/1";
    ASSERT_THROW(prepared.RequireCompatible(source, changed), CalibrationError_);
    ASSERT_THROW(PrepareCalibrationInstrument(source, "Price", changed, {}, cache), CalibrationError_);
    const MarketFixingSnapshot_ empty;
    const double expected = PriceXccyContract(legacy, separate.View(), empty, .001, true, true);
    ASSERT_NEAR(XccyFxForward(market, XCCY_MATURITY), XccyFxForward(separate.View(), XCCY_MATURITY), 1.e-14);
    ASSERT_NEAR(PriceXccyContract(plan, market, empty, .001, true, true), expected, 1.e-11);
    ASSERT_NEAR(EvaluateXccyScript(prepared, market), expected, 1.e-11);
    ASSERT_THROW(PriceXccyParSpread(legacy, market, empty), Exception_);
    ASSERT_THROW(PriceXccyParSpread(plan, separate.View(), empty), Exception_);
    ASSERT_THROW(static_cast<void>(Script::PreparedXccyScript_(source, context, {})), CalibrationError_);
    terms.convention_.foreignIndex_.useProjectionCurve_ = false;
    ASSERT_THROW(BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms), Exception_);
}

TEST(XccyScriptTest, TestMtmRepaysAndRedrawsPrincipalAtEachReset) {
    auto config = ScriptConfig(XccyNotionalMode_::Value_::MARK_TO_MARKET);
    config.convention_.foreignLeg_.paymentLag_ = 0;
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, 0., config);
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
    const auto source = NewXccyScriptInstrument(native, {"rolling", "USD.OIS"});
    const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
    const auto price = PrepareCalibrationInstrument(restored, "Price", ScriptContext());
    for (const double rate : {-.02, 0., .04}) {
        const ScriptXccyMarket_<double> market(rate, 0., 0.);
        const auto view = market.View();
        const auto resolved = ResolveXccyNotionals(plan, view, MarketFixingSnapshot_());
        ASSERT_EQ(resolved.mtmDeltas_.size(), 1U);
        ASSERT_NEAR(resolved.mtmDeltas_[0], 110. / OracleDf(rate, Date_(2027, 8, 4)) - 110., 1e-12);
        // With matched projection and discounting each floating loan is worth zero.
        ASSERT_NEAR(PriceXccyContract(plan, view, MarketFixingSnapshot_(), 0., true, true), 0., 1e-10);
        ASSERT_NEAR(EvaluateXccyScript(price, view), 0., 1e-10);
        ASSERT_NEAR(OriginalTreePrice(source, {rate, 0., 0., 1.1}), 0., 1e-10);
    }
}

TEST(XccyScriptTest, TestIndependentCashflowOracleAllModesAndDirections) {
    for (const auto mode : {XccyNotionalMode_::Value_::FIXED, XccyNotionalMode_::Value_::RESETTABLE, XccyNotionalMode_::Value_::MARK_TO_MARKET})
        for (bool foreign : {false, true})
            for (bool receive : {false, true})
                AssertOracleCase(mode, foreign, receive);
}

TEST(XccyScriptTest, TestRawAadAndRefinedFdAtNonroot) {
    const auto mode = XccyNotionalMode_::Value_::MARK_TO_MARKET;
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig(mode));
    const auto instrument = NewXccyScriptInstrument(native, {"raw-aad", "USD.OIS"});
    const auto price = PrepareCalibrationInstrument(instrument, "Price", ScriptContext());
    const auto spread = PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext());
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    {
        TapeGuard_ scope(tape);
        auto p = RegisterCurveParameters({.045, .018, .004, 1.12});
        AAD::NewRecording(*tape);
        const ScriptXccyMarket_<AAD::Number_> market(p[0], p[1], p[2]);
        auto view = market.View();
        view.fxSpot_ = p[3];
        Vector_<AAD::Number_> values{EvaluateXccyScript(price, view), EvaluateXccyScript(spread, view)};
        const auto jacobian = HarvestCurveJacobian(*tape, p, values);
        for (size_t j = 0; j < p.size(); ++j) {
            for (double h : {1e-5, 5e-6}) {
                Vector_<> up{.045, .018, .004, 1.12}, down = up;
                up[j] += h;
                down[j] -= h;
                const auto plus = CashflowOracle(up, mode, true, true), minus = CashflowOracle(down, mode, true, true);
                ASSERT_NEAR(jacobian(0, static_cast<int>(j)), (plus.first - minus.first) / (2. * h), 1e-8);
                ASSERT_NEAR(jacobian(1, static_cast<int>(j)), (plus.second - minus.second) / (2. * h), 1e-8);
            }
        }
    }
    AAD::Clear(*tape);
}

TEST(XccyScriptTest, TestFutureFxDirectionBasisAndReciprocal) {
    const ScriptXccyMarket_<double> market;
    const auto view = market.View();
    const double expected = 1.1 * std::exp(-.02) / (std::exp(-.04) * std::exp(-.003));
    ASSERT_NEAR(XccyFxForward(view, XCCY_END), expected, 1e-12);
    ASSERT_NEAR(XccyFxForward(view, XCCY_END, true), 1. / expected, 1e-12);
}

TEST(XccyScriptTest, TestNativeExportAndSharedPreparation) {
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig());
    const auto instrument = NewXccyScriptInstrument(native, {"xccy", "USD.OIS"});
    const auto prepared = PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext());
    ASSERT_EQ(prepared.Capability().ruleId_, "dal.xccy-cashflows/1");
    const auto& descriptor = *std::get<CalibrationXccy_>(prepared.Descriptor());
    ASSERT_EQ(descriptor.plan_.domesticPeriods_.size(), 2U);
    ASSERT_EQ(descriptor.plan_.foreignPeriods_.size(), 1U);
    ASSERT_EQ(descriptor.plan_.config_.domesticNotional_, 110.);
    ASSERT_EQ(descriptor.plan_.config_.foreignNotional_, 100.);
}

TEST(XccyScriptTest, TestMovedMtmExchangeRejected) {
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig(XccyNotionalMode_::Value_::MARK_TO_MARKET));
    auto spec = NewXccyScriptInstrument(native, {"mtm", "USD.OIS"})->Definition()->Spec();
    spec.source_.rows_.back().key_ = "2027-08-05";
    const auto changed = NewScriptCalibrationInstrument({"moved-principal", NewScriptInstrumentDefinition(spec)});
    ASSERT_THROW(PrepareCalibrationInstrument(changed, "Price", ScriptContext()), CalibrationError_);
}

TEST(XccyScriptTest, TestPriceCannotSmuggleBondPriceSpread) {
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig());
    auto spec = NewXccyScriptInstrument(native, {"units", "USD.OIS"})->Definition()->Spec();
    spec.parameters_[1].unit_ = CalibrationValueUnit_::Parse("BondPrice");
    spec.parameters_[1].role_ = ScriptParameterRole_::Value_::Strike;
    spec.measures_ = {spec.measures_[0]};
    const auto changed = NewScriptCalibrationInstrument({"wrong-unit", NewScriptInstrumentDefinition(spec)});
    ASSERT_THROW(PrepareCalibrationInstrument(changed, "Price", ScriptContext()), CalibrationError_);
}

TEST(XccyScriptTest, TestPriceRejectsOverflow) {
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig());
    const auto price = PrepareCalibrationInstrument(NewXccyScriptInstrument(native, {"overflow", "USD.OIS"}), "Price", ScriptContext());
    const ScriptXccyMarket_<double> market;
    auto view = market.View();
    view.fxSpot_ = std::numeric_limits<double>::max();
    ASSERT_THROW(EvaluateXccyScript(price, view), CalibrationError_);
}

TEST(XccyScriptTest, TestDeclaredAnnuitySignCheckedDuringPreparation) {
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig());
    auto spec = NewXccyScriptInstrument(native, {"sign", "USD.OIS"})->Definition()->Spec();
    spec.measures_[1].annuitySign_ = 1;
    const auto changed = NewScriptCalibrationInstrument({"wrong-annuity-sign", NewScriptInstrumentDefinition(spec)});
    ASSERT_THROW(PrepareCalibrationInstrument(changed, "BasisSpread", ScriptContext()), CalibrationError_);
}

namespace {
    template <class F_> void AssertCode(const F_& action, const String_& code) {
        try {
            action();
            FAIL() << "expected " << code;
        } catch (const CalibrationError_& error) {
            ASSERT_EQ(error.Failure().diagnostic_.code_, code) << error.what();
        }
    }
    Handle_<CalibrationInstrument_> TimestampInstrument(XccyNotionalMode_ mode = XccyNotionalMode_::Value_::MARK_TO_MARKET) {
        const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig(mode));
        return NewXccyScriptInstrument(native, {"timestamp", "USD.OIS"});
    }
    MarketFixingSnapshot_::values_t HistoricalValues() {
        MarketFixingSnapshot_::values_t values;
        values["IR:USD,LIBOR_3M_LCH"][DateTime_(Date_(2027, 4, 30))] = .04;
        values["IR:USD,LIBOR_3M_LCH"][DateTime_(Date_(2027, 8, 2))] = .045;
        values["IR:EUR,LIBOR_6M_LCH"][DateTime_(Date_(2027, 4, 30))] = .02;
        return values;
    }
    double TimestampOracle(double notional, const Date_& valuation) {
        const Vector_<> p{.04, .02, .003, 1.1};
        const Date_ reset(2027, 8, 4), foreignPayment(2027, 11, 8);
        const double firstAlpha = (reset - XCCY_START) / 360., secondAlpha = (XCCY_MATURITY - reset) / 360.;
        const auto discount = [&](const Date_& date) { return OracleDf(p[0], date, valuation); };
        double domestic = 110. * firstAlpha * .04 * discount(reset) + notional * secondAlpha * .045 * discount(XCCY_MATURITY);
        domestic += (110. - notional) * discount(reset) + notional * discount(XCCY_MATURITY);
        const auto conversion = [&](const Date_& date) { return p[3] * OracleDf(p[1], date, valuation) / OracleDf(p[2], date, valuation); };
        const double annuity = 100. * ((XCCY_MATURITY - XCCY_START) / 360.) * conversion(foreignPayment);
        const double foreign = annuity * .02 + 100. * conversion(XCCY_MATURITY);
        return (domestic - foreign) / annuity;
    }
    struct HistoriesScope_ {
        std::map<String_, FixHistory_> originals_;
        explicit HistoriesScope_(const MarketFixingSnapshot_::values_t& values) {
            for (const auto& index : values) {
                originals_[index.first] = Global::Fixings_().History(index.first);
                FixHistory_ history;
                for (const auto& value : index.second)
                    history.vals_.push_back(value);
                XGLOBAL::StoreFixings(index.first, history, false);
            }
        }
        ~HistoriesScope_() {
            for (const auto& original : originals_) {
                if (!original.second.vals_.empty())
                    XGLOBAL::StoreFixings(original.first, original.second, false);
                else
                    for (const auto& object : ObjectAccess_::Find(".*"))
                        if (object->Name() == "##GLOBAL##FixingsFor:" + original.first)
                            static_cast<void>(ObjectAccess_::Erase(*object));
            }
        }
    };
} // namespace

TEST(XccyScriptTest, TestSameTimestampFxSuppliedEmptyAndReverseSnapshot) {
    const auto instrument = TimestampInstrument();
    const Date_ today(2027, 8, 4);
    const ScriptXccyMarket_<double> market;
    for (bool supplied : {false, true}) {
        auto values = HistoricalValues();
        if (supplied)
            values["FX[USD/EUR]"][DateTime_(today)] = 1. / 1.25;
        const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(values));
        const auto prepared = PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext(DateTime_(today), snapshot));
        ASSERT_NEAR(EvaluateXccyScript(prepared, market.View(DateTime_(today))), TimestampOracle(supplied ? 125. : 110., today), 1e-12);
    }
}

TEST(XccyScriptTest, TestOmittedSnapshotCapturesOnlyStrictHistoryAndFreezes) {
    auto values = HistoricalValues();
    const DateTime_ valuation(Date_(2027, 8, 4));
    values["FX[EUR/USD]"][valuation] = 1.99;
    const HistoriesScope_ histories(values);
    const auto instrument = TimestampInstrument();
    const auto context = ScriptContext(valuation);
    const auto prepared = PrepareCalibrationInstrument(instrument, "BasisSpread", context);
    const auto& captured = *std::get<CalibrationXccy_>(prepared.Descriptor())->fixings_;
    ASSERT_FALSE(captured.Find("FX[EUR/USD]", valuation));
    const ScriptXccyMarket_<double> market;
    const double before = EvaluateXccyScript(prepared, market.View(valuation));
    FixHistory_ changed;
    changed.vals_ = {{DateTime_(Date_(2027, 4, 30)), .9}, {DateTime_(Date_(2027, 8, 2)), .8}};
    XGLOBAL::StoreFixings("IR:USD,LIBOR_3M_LCH", changed, false);
    prepared.RequireCompatible(instrument, context);
    ASSERT_DOUBLE_EQ(EvaluateXccyScript(prepared, market.View(valuation)), before);
    ASSERT_NEAR(before, TimestampOracle(110., valuation.Date()), 1e-12);
    const Handle_<MarketFixingSnapshot_> empty(new MarketFixingSnapshot_());
    AssertCode([&] { PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext(valuation, empty)); }, "MissingFixing");
}

TEST(XccyScriptTest, TestFutureSnapshotEntriesIgnored) {
    const Date_ today(2027, 8, 3), reset(2027, 8, 4);
    auto values = HistoricalValues();
    values["FX[EUR/USD]"][DateTime_(reset)] = 9.;
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(values));
    const auto prepared = PrepareCalibrationInstrument(TimestampInstrument(), "BasisSpread", ScriptContext(DateTime_(today), snapshot));
    const ScriptXccyMarket_<double> market;
    ASSERT_NEAR(EvaluateXccyScript(prepared, market.View(DateTime_(today))),
                TimestampOracle(100. * OracleFx({.04, .02, .003, 1.1}, reset, today), today), 1e-12);
}

TEST(XccyScriptTest, TestSameTimestampRatesSuppliedOrActiveAndFutureIgnored) {
    const DateTime_ valuation(Date_(2027, 4, 30));
    const auto instrument = TimestampInstrument(XccyNotionalMode_::Value_::FIXED);
    const ScriptXccyMarket_<double> market;
    for (bool supplied : {false, true}) {
        auto values = MarketFixingSnapshot_::values_t{};
        if (supplied) {
            values["IR:USD,LIBOR_3M_LCH"][valuation] = .07;
            values["IR:EUR,LIBOR_6M_LCH"][valuation] = -.01;
        }
        values["IR:USD,LIBOR_3M_LCH"][DateTime_(Date_(2027, 8, 2))] = 9.;
        const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(values));
        const auto prepared = PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext(valuation, snapshot));
        const auto native = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, ScriptConfig());
        ASSERT_NEAR(EvaluateXccyScript(prepared, market.View(valuation)), PriceXccyParSpread(native, market.View(valuation), *snapshot), 1e-12);
    }
    const Handle_<MarketFixingSnapshot_> empty(new MarketFixingSnapshot_());
    const auto omitted = PrepareCalibrationInstrument(instrument, "Price", ScriptContext());
    const auto explicitEmpty = PrepareCalibrationInstrument(instrument, "Price", ScriptContext(DateTime_(XCCY_TODAY), empty));
    ASSERT_NE(omitted.PlanIdentity(), explicitEmpty.PlanIdentity());
}

TEST(XccyScriptTest, TestExactHistoryDoesNotCopyIntradayValueToMidnight) {
    auto values = HistoricalValues();
    values["IR:USD,LIBOR_3M_LCH"].erase(DateTime_(Date_(2027, 4, 30)));
    values["IR:USD,LIBOR_3M_LCH"][DateTime_(Date_(2027, 4, 30), 11, 0)] = .9;
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(values));
    AssertCode([&] { PrepareCalibrationInstrument(TimestampInstrument(), "Price", ScriptContext(DateTime_(Date_(2027, 8, 4)), snapshot)); },
               "MissingFixing");
}

TEST(XccyScriptTest, TestIntradayAndSameDayEarlierValuationRejected) {
    const auto instrument = TimestampInstrument();
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(HistoricalValues()));
    for (const auto date : {XCCY_TODAY, Date_(2027, 4, 30)})
        AssertCode([&] { PrepareCalibrationInstrument(instrument, "Price", ScriptContext(DateTime_(date, 9, 0), snapshot)); },
                   "UnsupportedCalibrationFixingTime");
}

TEST(XccyScriptTest, TestGenericTodayOverridesRejected) {
    const auto instrument = TimestampInstrument();
    for (const auto policy : {TodayFixingPolicy_::Value_::MODEL, TodayFixingPolicy_::Value_::REQUIREHISTORICAL}) {
        auto context = ScriptContext();
        auto xccy = std::make_shared<XccyScriptContext_>(*context.xccy_);
        xccy->todayFixingOverride_ = TodayFixingPolicy_(policy);
        context.xccy_ = xccy;
        AssertCode([&] { PrepareCalibrationInstrument(instrument, "Price", context); }, "InvalidCalibrationFixingPolicy");
    }
    auto context = ScriptContext();
    context.valuation_.todayFixingPolicy_ = TodayFixingPolicy_::Value_::REQUIREHISTORICAL;
    AssertCode([&] { PrepareCalibrationInstrument(instrument, "Price", context); }, "InvalidCalibrationFixingPolicy");
}

TEST(XccyScriptTest, TestCustomNativeIdentityRejectedWithOwnedDiagnostic) {
    auto config = ScriptConfig();
    config.domesticRateFixing_.indexName_ = "CUSTOM-USD";
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    AssertCode([&] { NewXccyScriptInstrument(native, {"custom", "USD.OIS"}); }, "UnsupportedCalibrationFixingTime");
}

TEST(XccyScriptTest, TestIntradayNativeFixingAndResetRejected) {
    auto config = ScriptConfig();
    config.domesticRateFixing_.fixingHour_ = 11;
    const CrossCurrencySwap_ rate(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    AssertCode([&] { NewXccyScriptInstrument(rate, {"intraday-rate", "USD.OIS"}); }, "UnsupportedCalibrationFixingTime");
    config = ScriptConfig(XccyNotionalMode_::Value_::RESETTABLE);
    config.fxReset_.fixingHour_ = 10;
    const CrossCurrencySwap_ reset(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    AssertCode([&] { NewXccyScriptInstrument(reset, {"intraday-reset", "USD.OIS"}); }, "UnsupportedCalibrationFixingTime");
}

TEST(XccyScriptTest, TestMissingOmittedHistoryHasCalibrationDiagnostic) {
    auto values = HistoricalValues();
    values["IR:USD,LIBOR_3M_LCH"] = {{DateTime_(Date_(2025, 1, 1)), .03}};
    values["IR:EUR,LIBOR_6M_LCH"] = {{DateTime_(Date_(2025, 1, 1)), .02}};
    const HistoriesScope_ histories(values);
    AssertCode([&] { PrepareCalibrationInstrument(TimestampInstrument(), "Price", ScriptContext(DateTime_(Date_(2027, 8, 4)))); }, "MissingFixing");
}

TEST(XccyCashTest, TestObservedCashCouponsNeedNoProjectionAndUsePaymentFx) {
    const DateTime_ valuation(Date_(2027, 8, 4));
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(HistoricalValues()));
    const auto terms = CashTerms(GBP_CSA);
    const CrossCurrencySwap_ swap(XCCY_TODAY, XCCY_START, XCCY_MATURITY, 0., terms);
    const auto source = NewXccyScriptInstrument(swap, {"history", "CSA1"});
    const auto context = XccyCashScriptContext(GBP_CSA, terms.pair_, valuation, snapshot);
    const auto prepared = PrepareCalibrationInstrument(source, "Price", context);
    const Script::PreparedXccyCashScript_ script(source, context);
    const auto book = CashDiscountBook();
    const auto market = book.Bind(GBP_CSA, terms.pair_, valuation, 1.1);
    const auto df = [&](double r, const Date_& date) { return OracleDf(r, date, valuation.Date()); };
    const double usd = 1.1e6 * (92. / 360. * .04 + (1. + 92. / 360. * .045) * df(.04, XCCY_MATURITY));
    const double eur = 1.e6 * (184. / 360. * .02 * df(.025, Date_(2027, 11, 8)) + df(.025, XCCY_MATURITY));
    const double expected = 1.1 * eur - usd;
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
    ASSERT_NEAR(PriceXccyContract(plan, market, *snapshot, 0., false, true), expected, 1.e-8);
    ASSERT_NEAR(EvaluateXccyScript(prepared, market), expected, 1.e-8);
    for (bool compiled : {false, true}) {
        double sum = 0.;
        const auto payments = script.EvaluatePayments(market, compiled);
        ASSERT_EQ(payments.size(), 5U);
        for (const auto& payment : payments)
            sum += payment.discountedAmount_;
        ASSERT_NEAR(sum, expected, 1.e-8);
    }
}

TEST(XccyCashTest, TestLastForeignCouponRetainsDiscountAndSpotRiskAfterDomesticSettlement) {
    const DateTime_ valuation(Date_(2027, 11, 5));
    const Date_ payment(2027, 11, 8);
    MarketFixingSnapshot_::values_t history;
    history["IR:EUR,LIBOR_6M_LCH"][DateTime_(Date_(2027, 4, 30))] = .02;
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(history));
    const auto terms = CashTerms(GBP_CSA);
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
    const CrossCurrencySwap_ swap(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, terms);
    const auto source = NewXccyScriptInstrument(swap, {"last", "CSA1"});
    const auto context = XccyCashScriptContext(GBP_CSA, terms.pair_, valuation, snapshot);
    const auto price = PrepareCalibrationInstrument(source, "Price", context);
    const auto spread = PrepareCalibrationInstrument(source, "BasisSpread", context);
    const Script::PreparedXccyCashScript_ script(source, context);

    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    TapeGuard_ scope(tape);
    auto p = RegisterCurveParameters(Vector_<>{.04, .025, 1.1});
    AAD::NewRecording(*tape);
    XccyCashCurveBook_<AAD::Number_> book;
    book.AddDiscount(GBP_CSA, CashCurve("USD", p[0]));
    book.AddDiscount(GBP_CSA, CashCurve("EUR", p[1]));
    const auto market = book.Bind(GBP_CSA, terms.pair_, valuation, p[2]);
    Vector_<AAD::Number_> values;
    for (bool compiled : {false, true}) {
        const auto payments = script.EvaluatePayments(market, compiled);
        ASSERT_EQ(payments.size(), 1U);
        ASSERT_EQ(payments[0].date_, payment);
        values.push_back(payments[0].discountedAmount_);
    }
    values.push_back(PriceXccyContract(plan, market, *snapshot, .001, false, true));
    values.push_back(EvaluateXccyScript(price, market));
    const double eur = 1.e6 * 184. / 360. * .02 * std::exp(-.025 * 3. / 365.);
    const auto jacobian = HarvestCurveJacobian(*tape, p, values);
    for (int i = 0; i < jacobian.Rows(); ++i) {
        ASSERT_NEAR(AAD::Value(values[i]), 1.1 * eur, 1.e-8);
        ASSERT_NEAR(jacobian(i, 0), 0., 1.e-9);
        ASSERT_NEAR(jacobian(i, 1), -1.1 * eur * 3. / 365., 1.e-9);
        ASSERT_NEAR(jacobian(i, 2), eur, 1.e-8);
    }
    ASSERT_THROW(static_cast<void>(PriceXccyParSpread(plan, market, *snapshot)), Exception_);
    AssertCode([&] { EvaluateXccyScript(spread, market); }, "InvalidCalibrationAnnuity");
}

TEST(XccyCashTest, TestSpreadUsesOutstandingCouponOnPaymentDate) {
    const DateTime_ valuation(Date_(2027, 11, 8));
    auto terms = CashTerms(GBP_CSA);
    terms.convention_.spreadOnForeignLeg_ = true;
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
    const CrossCurrencySwap_ swap(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, terms);
    const auto source = NewXccyScriptInstrument(swap, {"last", "CSA1"});
    MarketFixingSnapshot_::values_t history;
    history["IR:EUR,LIBOR_6M_LCH"][DateTime_(Date_(2027, 4, 30))] = .02;
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(history));
    const auto book = CashDiscountBook();
    const auto market = book.Bind(GBP_CSA, terms.pair_, valuation, 1.1);
    const auto context = XccyCashScriptContext(GBP_CSA, terms.pair_, valuation, snapshot);
    const auto price = PrepareCalibrationInstrument(source, "Price", context);
    const auto spread = PrepareCalibrationInstrument(source, "BasisSpread", context);
    const Script::PreparedXccyCashScript_ script(source, context);
    const double expected = -1.1e6 * 184. / 360. * .021;
    ASSERT_NEAR(PriceXccyContract(plan, market, *snapshot, .001, true, true), expected, 1.e-8);
    ASSERT_NEAR(EvaluateXccyScript(price, market), expected, 1.e-8);
    ASSERT_NEAR(PriceXccyParSpread(plan, market, *snapshot), -.02, 1.e-12);
    ASSERT_NEAR(EvaluateXccyScript(spread, market), -.02, 1.e-12);
    for (bool compiled : {false, true}) {
        const auto payments = script.EvaluatePayments(market, compiled);
        ASSERT_EQ(payments.size(), 1U);
        ASSERT_EQ(payments[0].date_, valuation.Date());
        ASSERT_NEAR(payments[0].discountedAmount_, expected, 1.e-8);
    }
}

TEST(XccyCashTest, TestSettledSwapNeedsNoFixingsAndHasNoParSpread) {
    const DateTime_ valuation(Date_(2027, 11, 9));
    auto terms = CashTerms(GBP_CSA);
    terms.convention_.spreadOnForeignLeg_ = true;
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, terms);
    const CrossCurrencySwap_ swap(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, terms);
    const auto source = NewXccyScriptInstrument(swap, {"settled", "CSA1"});
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_());
    const auto context = XccyCashScriptContext(GBP_CSA, terms.pair_, valuation, snapshot);
    const auto price = PrepareCalibrationInstrument(source, "Price", context);
    const auto spread = PrepareCalibrationInstrument(source, "BasisSpread", context);
    const Script::PreparedXccyCashScript_ script(source, context);
    const auto book = CashDiscountBook();
    const auto market = book.Bind(GBP_CSA, terms.pair_, valuation, 1.1);
    ASSERT_EQ(PriceXccyContract(plan, market, *snapshot, .001, true, true), 0.);
    ASSERT_EQ(EvaluateXccyScript(price, market), 0.);
    ASSERT_THROW(static_cast<void>(PriceXccyParSpread(plan, market, *snapshot)), Exception_);
    AssertCode([&] { EvaluateXccyScript(spread, market); }, "InvalidCalibrationAnnuity");
    const auto invalid = book.Bind(GBP_CSA, terms.pair_, valuation, 0.);
    ASSERT_THROW(EvaluateXccyScript(price, invalid), CalibrationError_);
    for (bool compiled : {false, true}) {
        ASSERT_TRUE(script.EvaluatePayments(market, compiled).empty());
        ASSERT_THROW(static_cast<void>(script.EvaluatePayments(invalid, compiled)), CalibrationError_);
    }
}

TEST(XccyScriptTest, TestHistoricalCouponsDoNotRequireUnusedProjectionRoutes) {
    const DateTime_ valuation(Date_(2027, 8, 4));
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(HistoricalValues()));
    const auto prepared = PrepareCalibrationInstrument(TimestampInstrument(), "BasisSpread", ScriptContext(valuation, snapshot));
    ScriptXccyMarket_<double> market;
    market.domesticBlock_.forwardCurves.clear();
    market.foreignBlock_.forwardCurves.clear();
    ASSERT_NEAR(EvaluateXccyScript(prepared, market.View(valuation)), TimestampOracle(110., valuation.Date()), 1e-12);
}

TEST(XccyScriptTest, TestCanonicalConventionChangeInvalidatesPlan) {
    const auto instrument = TimestampInstrument();
    const auto context = ScriptContext();
    const auto prepared = PrepareCalibrationInstrument(instrument, "Price", context);
    const Ccy_ usd("USD");
    struct Restore_ {
        int old_ = Ccy::Conventions::LiborFixDays()(Ccy_("USD"));
        ~Restore_() { Ccy::Conventions::LiborFixDays().XWrite()(Ccy_("USD"), old_); }
    } restore;
    Ccy::Conventions::LiborFixDays().XWrite()(usd, restore.old_ + 1);
    AssertCode([&] { prepared.RequireCompatible(instrument, context); }, "CalibrationContextMismatch");
}

TEST(XccyScriptTest, TestSourceFxPrincipalAndCurrencyMutationsRejected) {
    const auto original = TimestampInstrument();
    const auto base = original->Definition()->Spec();
    for (const auto& replacement : {String_("(1/SPOT())"), String_("(SPOT()+1)")}) {
        auto spec = base;
        for (auto& row : spec.source_.rows_) {
            const auto offset = row.text_.find("SPOT()");
            if (offset != String_::npos) {
                row.text_.replace(offset, 6, replacement);
                break;
            }
        }
        const auto changed = NewScriptCalibrationInstrument({"bad-conversion", NewScriptInstrumentDefinition(spec)});
        ASSERT_THROW(PrepareCalibrationInstrument(changed, "Price", ScriptContext()), CalibrationError_);
    }
    {
        auto spec = base;
        spec.source_.rows_.back().text_ = "PAY PAYS N*(-1*(1-1)*1)";
        const auto changed = NewScriptCalibrationInstrument({"bad-principal", NewScriptInstrumentDefinition(spec)});
        ASSERT_THROW(PrepareCalibrationInstrument(changed, "Price", ScriptContext()), CalibrationError_);
    }
    {
        auto context = ScriptContext();
        auto xccy = std::make_shared<XccyScriptContext_>(*context.xccy_);
        xccy->pair_ = CurrencyPair_(Ccy_("USD"), Ccy_("GBP"));
        context.xccy_ = xccy;
        ASSERT_THROW(PrepareCalibrationInstrument(original, "Price", context), CalibrationError_);
    }
}

TEST(XccyScriptTest, TestRebindingPersistenceAndChangedPaymentDriveNewPlans) {
    const auto original = TimestampInstrument();
    const auto rebound = BindCalibrationInstrumentParameters(original, {{{"N", 220., CalibrationValueUnit_::Parse("Price:USD")}}, {}});
    const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(rebound));
    ASSERT_EQ(restored->InstrumentIdentity(), rebound->InstrumentIdentity());
    const auto first = PrepareCalibrationInstrument(original, "Price", ScriptContext());
    const auto second = PrepareCalibrationInstrument(restored, "Price", ScriptContext());
    const ScriptXccyMarket_<double> market;
    ASSERT_NEAR(EvaluateXccyScript(second, market.View()), 2. * EvaluateXccyScript(first, market.View()), 1e-10);
    ASSERT_THROW(first.RequireCompatible(restored, ScriptContext()), CalibrationError_);
    auto spec = original->Definition()->Spec();
    for (auto& row : spec.source_.rows_)
        if (row.key_ == "2027-11-08")
            row.key_ = "2027-11-09";
    const auto changed = NewScriptCalibrationInstrument({"new-payment", NewScriptInstrumentDefinition(spec)});
    const auto moved = PrepareCalibrationInstrument(changed, "Price", ScriptContext());
    ASSERT_NE(moved.PlanIdentity(), first.PlanIdentity());
    ASSERT_NE(EvaluateXccyScript(moved, market.View()), EvaluateXccyScript(first, market.View()));
    ASSERT_NEAR(EvaluateXccyScript(moved, market.View()), OriginalTreePrice(changed, {.04, .02, .003, 1.1}), 1e-10);
}

TEST(XccyScriptTest, TestMarketCurrencyCollateralBasisAndProjectionRoutesRejected) {
    const auto prepared = PrepareCalibrationInstrument(TimestampInstrument(), "Price", ScriptContext());
    ScriptXccyMarket_<double> market;
    {
        auto view = market.View();
        view.pair_ = view.pair_.Reversed();
        AssertCode([&] { EvaluateXccyScript(prepared, view); }, "CalibrationContextMismatch");
        view = market.View();
        view.collateralCurrency_ = Ccy_("EUR");
        AssertCode([&] { EvaluateXccyScript(prepared, view); }, "CalibrationContextMismatch");
        view = market.View();
        view.basis_ = &market.foreign_;
        AssertCode([&] { EvaluateXccyScript(prepared, view); }, "CalibrationNumericalFailure");
    }
    market.domesticBlock_.forwardCurves[PeriodLength_("3M")] = &market.foreign_;
    AssertCode([&] { EvaluateXccyScript(prepared, market.View()); }, "CalibrationContextMismatch");
    market.domesticBlock_.forwardCurves.clear();
    AssertCode([&] { EvaluateXccyScript(prepared, market.View()); }, "CalibrationContextMismatch");
}

TEST(XccyScriptTest, TestNoMatchingStochasticModelAndUnavailableMethodsFailExplicitly) {
    const auto instrument = TimestampInstrument();
    CalibrationEvaluationOptions_ options;
    options.evaluation_ = CalibrationEvaluation_::Value_::ScriptMC;
    options.allowMonteCarloCalibration_ = true;
    options.sampling_ = CalibrationSamplingSpec_{1024, 17, "irn"};
    AssertCode([&] { PrepareCalibrationInstrument(instrument, "Price", ScriptContext(), options); }, "MCCrossCurrencyUnsupported");
    options = {};
    options.evaluation_ = CalibrationEvaluation_::Value_::GenericDeterministic;
    AssertCode([&] { PrepareCalibrationInstrument(instrument, "Price", ScriptContext(), options); }, "UnsupportedFastEvaluator");
    options = {};
    options.derivativeMethod_ = CalibrationDerivative_::Value_::Analytic;
    AssertCode([&] { PrepareCalibrationInstrument(instrument, "Price", ScriptContext(), options); }, "DerivativeUnavailable");
}

TEST(XccyScriptTest, TestTodayFxConversionStaysActiveModelSpot) {
    const auto instrument = TimestampInstrument(XccyNotionalMode_::Value_::FIXED);
    auto values = HistoricalValues();
    values["FX[EUR/USD]"][DateTime_(XCCY_START)] = 9.;
    const Handle_<MarketFixingSnapshot_> supplied(new MarketFixingSnapshot_(values));
    const auto prepared = PrepareCalibrationInstrument(instrument, "Price", ScriptContext(DateTime_(XCCY_START), supplied));
    const ScriptXccyMarket_<double> market;
    const auto native = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, ScriptConfig());
    ASSERT_NEAR(EvaluateXccyScript(prepared, market.View(DateTime_(XCCY_START))),
                PriceXccyContract(native, market.View(DateTime_(XCCY_START)), *supplied, .001, true, true), 1e-10);
}

TEST(XccyScriptTest, TestGlobalSnapshotFailureKeepsOwnedDiagnostic) {
    auto values = HistoricalValues();
    values["IR:USD,LIBOR_3M_LCH"][DateTime_(Date_(2027, 4, 30))] = std::numeric_limits<double>::quiet_NaN();
    const HistoriesScope_ histories(values);
    AssertCode([&] { PrepareCalibrationInstrument(TimestampInstrument(), "Price", ScriptContext(DateTime_(Date_(2027, 8, 4)))); },
               "CalibrationNumericalFailure");
}

TEST(XccyScriptTest, TestStartedMultiResetUsesOnlyUnsettledDependencyClosure) {
    const Date_ end(2028, 5, 4), valuation(2028, 2, 5);
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, end, .001, ScriptConfig(XccyNotionalMode_::Value_::MARK_TO_MARKET));
    const auto instrument = NewXccyScriptInstrument(native, {"multi-reset", "USD.OIS"});
    MarketFixingSnapshot_::values_t values;
    values["IR:USD,LIBOR_3M_LCH"][DateTime_(Date_(2028, 2, 2))] = .05;
    values["IR:EUR,LIBOR_6M_LCH"][DateTime_(Date_(2027, 11, 2))] = .025;
    values["FX[EUR/USD]"][DateTime_(Date_(2028, 2, 4))] = 1.2;
    const Handle_<MarketFixingSnapshot_> snapshot(new MarketFixingSnapshot_(values));
    const auto plan = PrepareCalibrationInstrument(instrument, "Price", ScriptContext(DateTime_(valuation), snapshot));
    ASSERT_EQ(std::get<CalibrationXccy_>(plan.Descriptor())->plan_.resets_.size(), 3U);
    const auto discount = [&](double rate, const Date_& date) { return OracleDf(rate, date, valuation); };
    const double domestic = 120. * (1. + ((end - Date_(2028, 2, 4)) / 360.) * .05) * discount(.04, end);
    const auto conversion = [&](const Date_& date) { return 1.1 * discount(.02, date) / discount(.003, date); };
    const double annuity = 100. * ((end - Date_(2027, 11, 4)) / 360.) * conversion(Date_(2028, 5, 8));
    const double foreign = .025 * annuity + 100. * conversion(end);
    const ScriptXccyMarket_<double> market;
    ASSERT_NEAR(EvaluateXccyScript(plan, market.View(DateTime_(valuation))), domestic - foreign - .001 * annuity, 1e-10);
}

TEST(XccyScriptTest, TestLegacyAnonymousIdentityRemainsOutsideSharedAdmission) {
    auto config = ScriptConfig();
    config.domesticRateFixing_ = {};
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    AssertCode([&] { NewXccyScriptInstrument(native, {"legacy-anonymous", "USD.OIS"}); }, "UnsupportedCalibrationFixingTime");
    const ScriptXccyMarket_<double> market;
    ASSERT_TRUE(std::isfinite(PriceXccyParSpread(BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config), market.View(), MarketFixingSnapshot_())));
}

TEST(XccyScriptTest, TestMonteCarloEntryRejectsCrossCurrencyBeforeModelExecution) {
    CalibrationMcSettings_ settings;
    settings.allowMonteCarloCalibration_ = true;
    settings.fitBatches_ = settings.validationBatches_ = 2;
    settings.fitPathsPerBatch_ = 64;
    settings.validationPathsPerBatch_ = 128;
    settings.maxPathsPerView_ = 384;
    AssertCode([&] { PrepareCalibrationMc(TimestampInstrument(), "Price", ScriptContext(), settings); }, "MCCrossCurrencyUnsupported");
}

TEST(XccyScriptTest, TestFutureFxRejectsSameCurrencyPair) {
    const ScriptXccyMarket_<double> market;
    auto view = market.View();
    view.pair_.foreign_ = Ccy_("USD");
    view.foreign_ = view.domestic_;
    ASSERT_THROW(XccyFxForward(view, XCCY_END), Exception_);
}

TEST(XccyScriptTest, TestFutureFxRejectsNonFiniteResult) {
    const ScriptXccyMarket_<double> market;
    auto view = market.View();
    view.fxSpot_ = std::numeric_limits<double>::max();
    ASSERT_THROW(XccyFxForward(view, XCCY_END), Exception_);
}

namespace {
    template <class T_> std::optional<CalibrationError_> CaptureCoefficientOverflow(const String_& measure, bool intercept = false) {
        auto config = ScriptConfig();
        config.domesticNotional_ = config.foreignNotional_ = 1e308;
        config.convention_.initialNotionalExchange_ = config.convention_.finalNotionalExchange_ = false;
        config.convention_.spreadOnForeignLeg_ = false;
        const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
        const auto instrument = NewXccyScriptInstrument(native, {"coefficient-overflow", "USD.OIS"});
        const auto prepared = PrepareCalibrationInstrument(instrument, measure, ScriptContext());
        TapeGuard_ scope(AAD::Tape());
        const auto parameters = RegisterCurveParameters({intercept ? 10. : 0., .02, .003, intercept ? .04 : -1.5});
        AAD::NewRecording(*AAD::Tape());
        const ScriptXccyMarket_<T_> market{T_(parameters[0]), T_(parameters[1]), T_(parameters[2])};
        const ScriptFlatCurve_<T_> discount("USD", T_(parameters[3]));
        auto view = market.View();
        auto domestic = *view.domestic_;
        domestic.discountCurves[CollateralType_("OIS")] = &discount;
        view.domestic_ = &domestic;
        try {
            static_cast<void>(EvaluateXccyScript(prepared, view));
        } catch (const CalibrationError_& error) {
            return error;
        }
        return {};
    }
    void AssertCoefficientFailure(const CalibrationError_& error, const String_& measure, const String_& field) {
        const auto& failure = error.Failure();
        const auto& d = failure.diagnostic_;
        ASSERT_EQ(d.code_, "CalibrationNumericalFailure");
        ASSERT_EQ(d.stage_, CalibrationStage_::Value_::Evaluate);
        ASSERT_EQ(d.instrumentId_, "coefficient-overflow");
        ASSERT_EQ(d.measureId_, measure);
        ASSERT_EQ(d.field_, field);
        ASSERT_TRUE(d.expected_);
        ASSERT_TRUE(d.actual_);
        ASSERT_NE(d.actual_->find("Infinity"), String_::npos);
        ASSERT_NE(String_(error.what()).find(*d.actual_), String_::npos);
        ASSERT_TRUE(failure.report_);
        ASSERT_EQ(failure.report_->Stage(), CalibrationStage_::Value_::Evaluate);
        ASSERT_EQ(failure.report_->Errors().size(), 1U);
        ASSERT_EQ(failure.report_->Errors()[0].message_, d.message_);
        ASSERT_FALSE(failure.candidate_);
    }
} // namespace

TEST(XccyScriptRepairTest, TestNonfiniteAnnuityOwnsFailureAfterInputsDie) {
    for (const String_& measure : {String_("Price"), String_("BasisSpread")}) {
        const auto failure = CaptureCoefficientOverflow<double>(measure);
        ASSERT_TRUE(failure) << "nonfinite A was accepted for " << measure;
        AssertCoefficientFailure(*failure, measure, "/affine/a");
    }
}

TEST(XccyScriptRepairTest, TestNonfiniteCoefficientsAadAndInterceptKeepOwnedCause) {
    AAD::Clear(*AAD::Tape());
    for (const String_& measure : {String_("Price"), String_("BasisSpread")}) {
        const auto annuity = CaptureCoefficientOverflow<AAD::Number_>(measure);
        ASSERT_TRUE(annuity);
        AssertCoefficientFailure(*annuity, measure, "/affine/a");
        for (const auto& failure : {CaptureCoefficientOverflow<double>(measure, true), CaptureCoefficientOverflow<AAD::Number_>(measure, true)}) {
            ASSERT_TRUE(failure);
            AssertCoefficientFailure(*failure, measure, "/affine/b");
        }
    }
    ASSERT_EQ(AAD::Tape()->nodes_.OccupiedSlots(), 0U);
    ASSERT_FALSE(AAD::LastRecordingCleanupFailure());
}

TEST(XccyScriptRepairTest, TestLegacyOverflowAndNormalScaleArePreserved) {
    auto config = ScriptConfig();
    config.domesticNotional_ = config.foreignNotional_ = 1.;
    config.convention_.initialNotionalExchange_ = config.convention_.finalNotionalExchange_ = false;
    config.convention_.spreadOnForeignLeg_ = false;
    const ScriptXccyMarket_<double> market(0., .02, .003);
    const ScriptFlatCurve_<double> discount("USD", -1.5);
    auto view = market.View();
    auto domestic = *view.domestic_;
    domestic.discountCurves[CollateralType_("OIS")] = &discount;
    view.domestic_ = &domestic;
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    const auto instrument = NewXccyScriptInstrument(native, {"normal-coefficients", "USD.OIS"});
    const auto spread = PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext());
    const double oracle = .0053559072433565372;
    ASSERT_NEAR(EvaluateXccyScript(spread, view), oracle, 1e-12);
    const auto price = PrepareCalibrationInstrument(instrument, "Price", ScriptContext());
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
    ASSERT_NEAR(EvaluateXccyScript(price, view), PriceXccyContract(plan, view, MarketFixingSnapshot_(), .001, false, true), 1e-10);
    config.domesticNotional_ = config.foreignNotional_ = 1e308;
    const auto large = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
    const auto values = XccyContractValues(large, view, MarketFixingSnapshot_());
    ASSERT_TRUE(std::isinf(values.domesticSpreadAnnuity_));
    ASSERT_TRUE(std::isfinite(values.foreignPv_));
    for (const auto& period : large.domesticPeriods_)
        ASSERT_TRUE(std::isfinite(config.domesticNotional_ * period.accrual_.dcf_ * discount(XCCY_TODAY, period.schedule_.paymentDate_)));
    ASSERT_DOUBLE_EQ(PriceXccyParSpread(large, view, MarketFixingSnapshot_()), 0.);
}

TEST(XccyScriptRepairTest, TestSmallNotionalRatioImportsAndReloads) {
    auto config = ScriptConfig();
    config.domesticNotional_ = 1e9;
    config.foreignNotional_ = 100.;
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    const auto instrument = NewXccyScriptInstrument(native, {"small-ratio", "USD.OIS"});
    const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(instrument));
    ASSERT_EQ(restored->InstrumentIdentity(), instrument->InstrumentIdentity());
    const ScriptXccyMarket_<double> market;
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
    const double price = PriceXccyContract(plan, market.View(), MarketFixingSnapshot_(), .001, true, true);
    const double par = PriceXccyParSpread(plan, market.View(), MarketFixingSnapshot_());
    ASSERT_NEAR(par, -.0029834908373643772, 1e-8);
    ASSERT_NEAR(EvaluateXccyScript(PrepareCalibrationInstrument(restored, "Price", ScriptContext()), market.View()), price, 1e-10);
    ASSERT_NEAR(EvaluateXccyScript(PrepareCalibrationInstrument(restored, "BasisSpread", ScriptContext()), market.View()), par, 1e-8);
}

TEST(XccyScriptRepairTest, TestExponentMagnitudeAndMantissaAcrossResetModes) {
    const ScriptXccyMarket_<double> market;
    for (const auto mode : {XccyNotionalMode_::Value_::FIXED, XccyNotionalMode_::Value_::RESETTABLE, XccyNotionalMode_::Value_::MARK_TO_MARKET}) {
        for (const auto notionals : {std::pair<double, double>{1e10, 100.}, {1e9, 128.}, {1e-20, 100.}}) {
            auto config = ScriptConfig(mode);
            config.domesticNotional_ = notionals.first;
            config.foreignNotional_ = notionals.second;
            const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
            const auto instrument = NewXccyScriptInstrument(native, {"ratio-range", "USD.OIS"});
            const auto prepared = PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext());
            const auto& lowered = std::get<CalibrationXccy_>(prepared.Descriptor())->plan_.config_;
            ASSERT_DOUBLE_EQ(lowered.foreignNotional_ / lowered.domesticNotional_, config.foreignNotional_ / config.domesticNotional_);
            const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
            const double price = PriceXccyContract(plan, market.View(), MarketFixingSnapshot_(), .001, true, true);
            const double par = PriceXccyParSpread(plan, market.View(), MarketFixingSnapshot_());
            ASSERT_NEAR(EvaluateXccyScript(prepared, market.View()), par, 1e-12);
            ASSERT_NEAR(EvaluateXccyScript(PrepareCalibrationInstrument(instrument, "Price", ScriptContext()), market.View()), price, 1e-10);
            const auto rebound = BindCalibrationInstrumentParameters(
                instrument, {{{"N", 2. * config.domesticNotional_, CalibrationValueUnit_::Parse("Price:USD")}}, {}});
            const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(rebound));
            ASSERT_EQ(restored->InstrumentIdentity(), rebound->InstrumentIdentity());
            ASSERT_NEAR(EvaluateXccyScript(PrepareCalibrationInstrument(restored, "BasisSpread", ScriptContext()), market.View()), par, 1e-12);
            ASSERT_NEAR(EvaluateXccyScript(PrepareCalibrationInstrument(restored, "Price", ScriptContext()), market.View()), 2. * price, 1e-10);
        }
    }
}

TEST(XccyScriptRepairTest, TestFullScientificMantissaRoundTripsAtOrdinaryParScale) {
    auto config = ScriptConfig();
    config.domesticNotional_ = 1e9;
    config.foreignNotional_ = 123.45678901234567;
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, config);
    const auto instrument = NewXccyScriptInstrument(native, {"mantissa", "USD.OIS"});
    const auto prepared = PrepareCalibrationInstrument(instrument, "BasisSpread", ScriptContext());
    const auto& lowered = std::get<CalibrationXccy_>(prepared.Descriptor())->plan_.config_;
    ASSERT_EQ(lowered.foreignNotional_ / lowered.domesticNotional_, config.foreignNotional_ / config.domesticNotional_);
    const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(instrument));
    ASSERT_EQ(restored->InstrumentIdentity(), instrument->InstrumentIdentity());
    const ScriptXccyMarket_<double> market;
    const auto plan = BuildXccyCashflowPlan(XCCY_START, XCCY_MATURITY, config);
    ASSERT_NEAR(EvaluateXccyScript(PrepareCalibrationInstrument(restored, "Price", ScriptContext()), market.View()),
                PriceXccyContract(plan, market.View(), MarketFixingSnapshot_(), .001, true, true), 1e-10);
    ASSERT_NEAR(EvaluateXccyScript(PrepareCalibrationInstrument(restored, "BasisSpread", ScriptContext()), market.View()),
                PriceXccyParSpread(plan, market.View(), MarketFixingSnapshot_()), 1e-12);
}

TEST(XccyScriptIntegrationTest, TestGeneralMcAdmissionDoesNotEscapeIntoXccyContext) {
    const CrossCurrencySwap_ native(XCCY_TODAY, XCCY_START, XCCY_MATURITY, .001, ScriptConfig());
    const auto xccy = NewXccyScriptInstrument(native, {"xccy", "USD.OIS"});
    const ScriptXccyMarket_<double> market;
    const auto reference = CashflowOracle({.04, .02, .003, 1.1}, XccyNotionalMode_::Value_::FIXED, true, true);
    for (const auto method : {CalibrationEvaluation_::Value_::AutoFast, CalibrationEvaluation_::Value_::RequireFast}) {
        CalibrationEvaluationOptions_ fast;
        fast.evaluation_ = method;
        const auto price = PrepareCalibrationInstrument(xccy, "Price", ScriptContext(), fast);
        const auto spread = PrepareCalibrationInstrument(xccy, "BasisSpread", ScriptContext(), fast);
        ASSERT_TRUE(std::holds_alternative<CalibrationXccy_>(price.Descriptor()));
        ASSERT_EQ(price.Capability().backend_, CalibrationBackend_::Value_::FastDeterministic);
        ASSERT_NEAR(EvaluateXccyScript(price, market.View()), reference.first, 1e-10);
        ASSERT_NEAR(EvaluateXccyScript(spread, market.View()), reference.second, 1e-12);
    }

    CalibrationPreparationContext_ gaussian;
    gaussian.valuation_.evaluationDate_ = XCCY_TODAY;
    gaussian.valuation_.fixings_.reset(new MarketFixingSnapshot_());
    gaussian.currency_ = Ccy_("USD");
    gaussian.discountRoute_ = "USD.OIS";
    gaussian.curve_.reset(new GSRCurveData_("curve", XCCY_TODAY, "USD", {XCCY_TODAY, XCCY_END, Date_(2028, 10, 21)}, {0., -.04, -.08}, {}, {}));
    const Handle_<MultiFactorGSRVolData_> vol(
        new MultiFactorGSRVolData_("vol", {"f"}, {XCCY_TODAY}, Matrix_<>(1, 1, .02), {XCCY_TODAY}, Matrix_<>(1, 1, 1.), Matrix_<>(1, 1, 1.)));
    gaussian.model_.reset(new MultiFactorGSRModelData_("model", gaussian.curve_, vol));
    const auto amount = CalibrationValueUnit_::Parse("Price:USD");
    ScriptInstrumentDefinitionSpec_ spec;
    spec.header_.payCurrency_ = spec.header_.resultCurrency_ = spec.header_.collateralCurrency_ = Ccy_("USD");
    spec.header_.discountRoute_ = "USD.OIS";
    spec.source_.rows_ = {{ScriptSourceRowKind_::Value_::Definition, "N", "100"},
                          {ScriptSourceRowKind_::Value_::Definition, "K", ".04"},
                          {ScriptSourceRowKind_::Value_::Event, "2027-10-21", "avg = .5*FIX(IR[USD,LIBOR_6M_LCH,2027-10-21])"},
                          {ScriptSourceRowKind_::Value_::Event, "2028-04-21", "avg = avg+.5*FIX(IR[USD,LIBOR_6M_LCH,2028-04-21])"},
                          {ScriptSourceRowKind_::Value_::Event, "2028-10-21", "pay PAYS N*MAX(avg-K,0)"}};
    spec.parameters_ = {
        {"N", ScriptParameterType_::Value_::Real, amount, ScriptParameterRole_::Value_::Notional, true, 0., {}, false, true},
        {"K", ScriptParameterType_::Value_::Real, CalibrationValueUnit_::Parse("Rate"), ScriptParameterRole_::Value_::RateStrike, true}};
    spec.measures_ = {{"Price", CalibrationMeasureKind_::Value_::Price, "PAY", {}, amount, {}, {}}};
    CalibrationEvaluationOptions_ mc;
    mc.evaluation_ = CalibrationEvaluation_::Value_::ScriptMC;
    mc.derivativeMethod_ = CalibrationDerivative_::Value_::None;
    mc.allowMonteCarloCalibration_ = true;
    mc.sampling_ = CalibrationSamplingSpec_{64, 1024, "mrg32"};
    for (const auto role : {ScriptParameterRole_::Value_::RateStrike, ScriptParameterRole_::Value_::Coupon}) {
        spec.parameters_[1].role_ = role;
        const auto average = NewScriptCalibrationInstrument({"average", NewScriptInstrumentDefinition(spec)});
        const auto general = PrepareCalibrationInstrument(average, "Price", gaussian, mc);
        ASSERT_EQ(general.Capability().ruleId_, "dal.gaussian-script-price/1");
        ASSERT_EQ(general.Capability().backend_, CalibrationBackend_::Value_::ScriptMC);
        ASSERT_FALSE(general.Capability().affine_);
        ASSERT_NO_THROW(general.RequireCompatible(average, gaussian));
        AssertCode([&] { general.RequireCompatible(average, ScriptContext()); }, "CalibrationContextMismatch");
        AssertCode([&] { PrepareCalibrationInstrument(xccy, "Price", ScriptContext(), mc); }, "MCCrossCurrencyUnsupported");
        AssertCode([&] { PrepareCalibrationInstrument(average, "Price", ScriptContext(), mc); }, "MCCrossCurrencyUnsupported");
        auto mixed = gaussian;
        mixed.xccy_ = ScriptContext().xccy_;
        AssertCode([&] { PrepareCalibrationInstrument(xccy, "Price", mixed, mc); }, "InvalidCalibrationFixingPolicy");
    }
}
