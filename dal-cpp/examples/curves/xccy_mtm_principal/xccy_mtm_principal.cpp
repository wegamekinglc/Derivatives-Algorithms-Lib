#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/xccyscript.hpp>
#include <dal/platform/initall.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 10, 21), START(2027, 5, 4), END(2027, 11, 4);

    CrossCurrencySwapConfig_ Terms() {
        CrossCurrencySwapConfig_ terms;
        terms.pair_ = CurrencyPair_(Ccy_("USD"), Ccy_("EUR"));
        terms.domesticNotional_ = 110.;
        terms.foreignNotional_ = 100.;
        terms.notionalMode_ = XccyNotionalMode_::Value_::MARK_TO_MARKET;
        auto& c = terms.convention_;
        c.initialNotionalExchange_ = c.finalNotionalExchange_ = c.spreadOnForeignLeg_ = true;
        const auto leg = [](const Ccy_& currency, const PeriodLength_& tenor, RateLegConvention_* schedule, RateIndexConvention_* index) {
            schedule->paymentFrequency_ = index->forecastTenor_ = tenor;
            schedule->businessDayConvention_ = schedule->paymentConvention_ = BizDayConvention_("Unadjusted");
            schedule->dayBasis_ = index->dayBasis_ = DayBasis_("ACT_360");
            index->fixingHolidays_ = Ccy::Conventions::LiborFixHolidays()(currency);
            index->fixingLag_ = 2;
            index->useProjectionCurve_ = true;
        };
        leg(terms.pair_.domestic_, PeriodLength_("3M"), &c.domesticLeg_, &c.domesticIndex_);
        leg(terms.pair_.foreign_, PeriodLength_("6M"), &c.foreignLeg_, &c.foreignIndex_);
        terms.domesticRateFixing_ = {"IR:USD,LIBOR_3M_LCH", 0, 0};
        terms.foreignRateFixing_ = {"IR:EUR,LIBOR_6M_LCH", 0, 0};
        terms.fxReset_.fixingLag_ = terms.fxReset_.fixingHour_ = terms.fxReset_.fixingMinute_ = 0;
        return terms;
    }

    Handle_<DiscountCurve_> Flat(const String_& currency, double rate) {
        const auto definition = MakeCurveDefinition(currency, currency, CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD,
                                                    LogDfScheme_::Value_::LOG_LINEAR, {END}, TODAY, DayBasis::Act365F());
        return Handle_<DiscountCurve_>(BuildDiscountCurveT<double>(definition, {rate}));
    }

    Tape::JointCurveBlock_<double> Block(const DiscountCurve_& curve, const PeriodLength_& tenor) {
        Tape::JointCurveBlock_<double> block;
        block.discountCurves[CollateralType_("OIS")] = &curve;
        block.forwardCurves[tenor] = &curve;
        return block;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto terms = Terms();
    const auto plan = BuildXccyCashflowPlan(START, END, terms);
    const CrossCurrencySwap_ swap(TODAY, START, END, 0., terms);
    const auto source = NewXccyScriptInstrument(swap, {"mtm", "USD.OIS"});
    const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
    const auto usd = terms.pair_.domestic_;
    auto context = std::make_shared<XccyScriptContext_>();
    context->valuationTime_ = DateTime_(TODAY);
    context->pair_ = terms.pair_;
    context->collateralCurrency_ = usd;
    context->discountRoute_ = "USD.OIS";
    context->fixings_.reset(new MarketFixingSnapshot_());
    CalibrationPreparationContext_ preparation;
    preparation.xccy_ = context;
    const auto price = PrepareCalibrationInstrument(restored, "Price", preparation);

    std::cout << "MTM principal on " << Date::ToString(plan.resets_[0].effectiveDate_) << " (USD, receive domestic coupons)\n"
              << std::string(78, '=') << '\n'
              << std::setw(10) << "USD %" << std::setw(13) << "Repaid" << std::setw(13) << "Advanced" << std::setw(13) << "Net" << std::setw(14)
              << "Native PV" << std::setw(14) << "Script PV" << '\n'
              << std::string(78, '-') << '\n'
              << std::fixed << std::setprecision(6);
    const auto eurCurve = Flat("EUR", 0.);
    const auto foreign = Block(*eurCurve, PeriodLength_("6M"));
    for (const double rate : {-.02, 0., .04}) {
        const auto usdCurve = Flat("USD", rate);
        const auto domestic = Block(*usdCurve, PeriodLength_("3M"));
        const XccyMarketView_<double> market{context->valuationTime_, terms.pair_, usd, 1.10, &domestic, &foreign, nullptr};
        const auto amounts = ResolveXccyNotionals(plan, market, *context->fixings_);
        const auto& principal = amounts.domesticNotionals_;
        const auto native = PriceXccyContract(plan, market, *context->fixings_, 0., true, true);
        const auto script = EvaluateXccyScript(price, market);
        REQUIRE(std::abs(native) < 1e-10 && std::abs(script - native) < 1e-10, "Matched floating loans must both price at par");
        const auto display = [](double value) { return std::abs(value) < 1e-12 ? 0. : value; };
        std::cout << std::setw(10) << rate * 100. << std::setw(13) << principal[0] << std::setw(13) << principal[1] << std::setw(13)
                  << display(principal[0] - principal[1]) << std::setw(14) << display(native) << std::setw(14) << display(script) << '\n';
    }
}
