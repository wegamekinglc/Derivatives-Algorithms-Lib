#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/xccybasiscalibration.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 10, 21), START(2027, 5, 4), END(2027, 11, 4);
    const CollateralType_ OIS("OIS");

    Handle_<DiscountCurve_> Flat(const String_& ccy, double rate) {
        const auto definition = MakeCurveDefinition(ccy, ccy, CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD,
                                                    LogDfScheme_::Value_::LOG_LINEAR, {END}, TODAY, DayBasis::Act365F());
        return Handle_<DiscountCurve_>(BuildDiscountCurveT<double>(definition, {rate}));
    }

    CrossCurrencySwapConfig_ Terms() {
        CrossCurrencySwapConfig_ terms;
        terms.domesticNotional_ = 110.;
        terms.foreignNotional_ = 100.;
        auto& c = terms.convention_;
        c.initialNotionalExchange_ = c.finalNotionalExchange_ = true;
        const auto setup = [](const Ccy_& ccy, const PeriodLength_& tenor, RateLegConvention_* leg, RateIndexConvention_* index) {
            leg->paymentFrequency_ = index->forecastTenor_ = tenor;
            leg->businessDayConvention_ = leg->paymentConvention_ = BizDayConvention_("Unadjusted");
            leg->dayBasis_ = index->dayBasis_ = DayBasis_("ACT_360");
            index->fixingHolidays_ = Ccy::Conventions::LiborFixHolidays()(ccy);
            index->fixingLag_ = 2;
            index->useProjectionCurve_ = true;
        };
        setup(terms.pair_.domestic_, PeriodLength_("3M"), &c.domesticLeg_, &c.domesticIndex_);
        setup(terms.pair_.foreign_, PeriodLength_("6M"), &c.foreignLeg_, &c.foreignIndex_);
        terms.domesticRateFixing_ = {"IR:USD,LIBOR_3M_LCH", 0, 0};
        terms.foreignRateFixing_ = {"IR:EUR,LIBOR_6M_LCH", 0, 0};
        return terms;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto usd = Flat("USD", .04);
    const PeriodLength_ three("3M"), six("6M");
    const CurveBlock_ single(usd);
    const CurveBlock_ incomplete("usd", "USD", {{OIS, usd}}, {}, DayBasis::Act365F(), true);
    REQUIRE(single.HasForward(three) && !incomplete.HasForward(three), "Expected a missing USD 3M route");
    std::cout << "USD 3M from OIS only     default " << ExampleFloat(100. * single.FwdLibor(three, START), 6) << "%    strict missing\n";

    const auto terms = Terms();
    const CrossCurrencySwap_ swap(TODAY, START, END, .001, terms);
    XccyInstrumentCalibrationSpec_ spec;
    spec.context_.valuationTime_ = DateTime_(TODAY);
    spec.context_.pair_ = terms.pair_;
    spec.context_.collateralCurrency_ = terms.pair_.domestic_;
    spec.context_.discountRoute_ = "USD.OIS";
    spec.context_.fixings_.reset(new MarketFixingSnapshot_());
    spec.domesticCurveBlock_.reset(new CurveBlock_("usd", "USD", {{OIS, usd}}, {{three, Flat("USD", .045)}}, DayBasis::Act365F(), true));
    spec.foreignCurveBlock_.reset(new CurveBlock_("eur", "EUR", {{OIS, Flat("EUR", .02)}}, {{six, Flat("EUR", .023)}}, DayBasis::Act365F(), true));
    spec.fxSpot_ = 1.10;
    spec.knotDates_ = {END};
    const auto native = [&](double basis) {
        CrossCurrencyMarket_ market(spec.domesticCurveBlock_, spec.foreignCurveBlock_, spec.fxSpot_, spec.context_.valuationTime_,
                                    spec.context_.collateralCurrency_, spec.context_.fixings_);
        market.SetBasisCurve(Flat("USD", basis));
        return (*swap.Precompute())(market);
    };
    const double basis = .003, h = 1e-6;
    const auto quote = NewCalibrationMarketQuote("basis", native(basis), CalibrationValueUnit_::Parse("BasisSpread"));
    const auto source = NewXccyScriptInstrument(swap, {"swap", spec.context_.discountRoute_});
    const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
    spec.observations_ = {NewCalibrationObservation("row", restored, "BasisSpread", quote, 1e-10)};
    CurveInstrumentCalibrationOptions_ options;
    options.jacobianMode_ = CalibrationDerivative_::Value_::AAD;
    const PreparedXccyInstruments_ prepared(spec, options);
    const auto [script, scriptMs] = Examples::TimedMedian([&] { return prepared.Evaluate({basis}); }, 1, 5);
    const auto [bump, bumpMs] = Examples::TimedMedian([&] { return (native(basis + h) - native(basis - h)) / (2. * h); }, 1, 5);
    REQUIRE(std::abs(quote->Value() - script.modelMeasures_[0]) < 1e-12, "Native and script spreads differ");
    REQUIRE(std::abs(bump - script.quoteJacobian_(0, 0)) < 1e-8, "Basis derivative differs from native central bumps");
    Examples::Table_ table("Strict curve routing (USD 3M / EUR 6M cross-currency swap)",
                           {Examples::LeftCol("Metric", 26), Examples::RightCol("Native + bumps", 16), Examples::RightCol("Script + AAD", 16)});
    table.AddRow({"Par spread (bp)", ExampleFloat(1e4 * quote->Value(), 6), ExampleFloat(1e4 * script.modelMeasures_[0], 6)});
    table.AddRow({"dSpread/dBasis (bp/bp)", ExampleFloat(bump, 8), ExampleFloat(script.quoteJacobian_(0, 0), 8)});
    table.Print();
    Examples::PrintPerformanceTable({{"Script XCCY AAD evaluate", AAD::CurrentEngine().c_str(), "1 swap, 1 basis node", scriptMs, "median of 5"},
                                     {"Native XCCY central bump", "FiniteDiff", "2 solves", bumpMs, "median of 5"}});
}
