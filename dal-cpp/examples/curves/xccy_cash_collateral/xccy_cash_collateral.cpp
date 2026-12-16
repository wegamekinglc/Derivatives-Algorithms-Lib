#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/xccycash.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/xccyobservations.hpp>

#include "../../floatformat.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 11, 4), START(2027, 5, 4), END(2027, 11, 4);

    CrossCurrencySwapConfig_ Terms(const XccyCashCollateral_& csa) {
        CrossCurrencySwapConfig_ terms;
        terms.cashCollateral_ = csa;
        terms.domesticNotional_ = 1100000.;
        terms.foreignNotional_ = 1000000.;
        auto& c = terms.convention_;
        c.initialNotionalExchange_ = c.spreadOnForeignLeg_ = false;
        c.finalNotionalExchange_ = true;
        const auto leg = [](const Ccy_& ccy, const PeriodLength_& tenor, RateLegConvention_* schedule, RateIndexConvention_* index) {
            schedule->paymentFrequency_ = index->forecastTenor_ = tenor;
            schedule->businessDayConvention_ = schedule->paymentConvention_ = BizDayConvention_("Unadjusted");
            schedule->dayBasis_ = index->dayBasis_ = DayBasis_("ACT_360");
            index->fixingHolidays_ = Ccy::Conventions::LiborFixHolidays()(ccy);
            index->fixingLag_ = 2;
            index->useProjectionCurve_ = true;
        };
        leg(terms.pair_.domestic_, PeriodLength_("3M"), &c.domesticLeg_, &c.domesticIndex_);
        leg(terms.pair_.foreign_, PeriodLength_("6M"), &c.foreignLeg_, &c.foreignIndex_);
        terms.domesticRateFixing_ = {"IR:USD,LIBOR_3M_LCH", 0, 0};
        terms.foreignRateFixing_ = {"IR:EUR,LIBOR_6M_LCH", 0, 0};
        return terms;
    }

    using Number_ = AAD::Number_;
    Handle_<Tape::DiscountCurve_<Number_>> Flat(const String_& ccy, const Number_& rate) {
        return Handle_<Tape::DiscountCurve_<Number_>>(new Tape::DiscountPWC_<Number_>(ccy, ccy, {TODAY}, {rate}));
    }

    void Show(const XccyCashCollateral_& csa, double usdRate, double eurRate) {
        const auto terms = Terms(csa);
        const CrossCurrencySwap_ swap(TODAY, START, END, 0., terms);
        const auto plan = BuildXccyCashflowPlan(START, END, terms);
        const auto source = NewXccyScriptInstrument(swap, {"exchange", csa.Agreement()});
        const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
        const auto context = XccyCashScriptContext(csa, terms.pair_, DateTime_(TODAY));
        const Script::PreparedXccyCashScript_ script(restored, context);
        AAD::RecordingScope_ recording;
        Number_ usd, eur, spot;
        recording.RegisterInput(usd, usdRate);
        recording.RegisterInput(eur, eurRate);
        recording.RegisterInput(spot, 1.1);
        recording.StartRecording();
        XccyCashCurveBook_<Number_> book;
        book.AddDiscount(csa, Flat("USD", usd));
        book.AddDiscount(csa, Flat("EUR", eur));
        // Zero projected coupons isolate the final principal exchange.
        book.AddProjection(csa, PeriodLength_("3M"), Flat("USD", Number_(0.)));
        book.AddProjection(csa, PeriodLength_("6M"), Flat("EUR", Number_(0.)));
        const auto market = book.Bind(csa, terms.pair_, DateTime_(TODAY), spot);
        const auto forward = XccyFxForward(market, END);
        const auto native = PriceXccyContract(plan, market, MarketFixingSnapshot_(), 0., false, true);
        const auto price = [&](bool compiled) {
            Number_ pv(0.);
            for (const auto& payment : script.EvaluatePayments(market, compiled))
                pv += payment.discountedAmount_;
            return pv;
        };
        const auto interpreted = price(false);
        auto pv = price(true);
        recording.FinishRecording();
        AAD::Adjoint(pv) = 1.;
        recording.Reverse();
        const double us = std::exp(-usdRate), eu = std::exp(-eurRate);
        for (double value : {AAD::Value(native), AAD::Value(interpreted), AAD::Value(pv)})
            REQUIRE(std::abs(value - 1.1e6 * (eu - us)) < 1.e-6, "Cash collateral PV differs from the two principal amounts");
        const double du = AAD::AdjointValue(usd) * 1.e-4, de = AAD::AdjointValue(eur) * 1.e-4, delta = AAD::AdjointValue(spot);
        REQUIRE(std::abs(du - 110. * us) < 1.e-6 && std::abs(de + 110. * eu) < 1.e-6 && std::abs(delta - 1.e6 * eu) < 1.e-3,
                "Cash collateral sensitivities differ from analytic values");
        std::cout << csa.Currency().String() << std::setw(16) << ExampleFloat(AAD::Value(forward), 10) << std::setw(16)
                  << ExampleFloat(AAD::Value(pv), 6) << std::setw(16) << ExampleFloat(du, 6) << std::setw(16) << ExampleFloat(de, 6) << std::setw(16)
                  << ExampleFloat(delta, 6) << '\n';
    }
} // namespace

int main() {
    RegisterAll_::Init();
    std::cout << "CSA    Fwd USD/EUR          PV USD      USD USD/bp      EUR USD/bp      Spot delta\n";
    Show(XccyCashCollateral_(Ccy_("GBP"), "CSA1"), .04, .025);
    Show(XccyCashCollateral_(Ccy_("USD"), "CSA1"), .042, .03);
}
