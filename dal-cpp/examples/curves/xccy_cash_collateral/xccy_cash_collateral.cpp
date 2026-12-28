#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/xccycash.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/xccyobservations.hpp>

#include "../../exampletable.hpp"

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

    void Show(const XccyCashCollateral_& csa, double usdRate, double eurRate, Examples::Table_* table, std::vector<Examples::PerfRow_>* perf) {
        const auto terms = Terms(csa);
        const CrossCurrencySwap_ swap(TODAY, START, END, 0., terms);
        const auto plan = BuildXccyCashflowPlan(START, END, terms);
        const auto source = NewXccyScriptInstrument(swap, {"exchange", csa.Agreement()});
        const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
        const auto context = XccyCashScriptContext(csa, terms.pair_, DateTime_(TODAY));
        const Script::PreparedXccyCashScript_ script(restored, context);
        double fwdVal = 0., pvVal = 0., du = 0., de = 0., delta = 0.;
        const auto runEval = [&](bool verifyAll) {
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
            const auto price = [&](bool compiled) {
                Number_ pv(0.);
                for (const auto& payment : script.EvaluatePayments(market, compiled))
                    pv += payment.discountedAmount_;
                return pv;
            };
            Number_ native(0.), interpreted(0.);
            if (verifyAll) {
                native = PriceXccyContract(plan, market, MarketFixingSnapshot_(), 0., false, true);
                interpreted = price(false);
            }
            auto pv = price(true);
            recording.FinishRecording();
            AAD::Adjoint(pv) = 1.;
            recording.Reverse();
            if (verifyAll) {
                const double us = std::exp(-usdRate), eu = std::exp(-eurRate);
                for (double value : {AAD::Value(native), AAD::Value(interpreted), AAD::Value(pv)})
                    REQUIRE(std::abs(value - 1.1e6 * (eu - us)) < 1.e-6, "Cash collateral PV differs from the two principal amounts");
                fwdVal = AAD::Value(forward);
                pvVal = AAD::Value(pv);
                du = AAD::AdjointValue(usd) * 1.e-4;
                de = AAD::AdjointValue(eur) * 1.e-4;
                delta = AAD::AdjointValue(spot);
                REQUIRE(std::abs(du - 110. * us) < 1.e-6 && std::abs(de + 110. * eu) < 1.e-6 && std::abs(delta - 1.e6 * eu) < 1.e-3,
                        "Cash collateral sensitivities differ from analytic values");
            }
        };
        runEval(true);
        const double evalMs = Examples::MeasureMedianMs([&] { runEval(false); }, 1, 5);
        table->AddRow({csa.Currency().String(), ExampleFloat(fwdVal, 10), ExampleFloat(pvVal, 6), ExampleFloat(du, 6), ExampleFloat(de, 6),
                       ExampleFloat(delta, 6)});
        perf->push_back({std::string(csa.Currency().String()) + " CSA script AAD", AAD::CurrentEngine().c_str(), "3 inputs", evalMs, "median of 5"});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    Examples::Table_ table("Cross-currency cash-collateral PV and AAD risk",
                           {Examples::LeftCol("CSA", 5), Examples::RightCol("Fwd USD/EUR", 14), Examples::RightCol("PV USD", 14),
                            Examples::RightCol("USD USD/bp", 12), Examples::RightCol("EUR USD/bp", 12), Examples::RightCol("Spot delta", 14)});
    std::vector<Examples::PerfRow_> perf;
    Show(XccyCashCollateral_(Ccy_("GBP"), "CSA1"), .04, .025, &table, &perf);
    Show(XccyCashCollateral_(Ccy_("USD"), "CSA1"), .042, .03, &table, &perf);
    table.Print();
    Examples::PrintPerformanceTable(perf);
}
