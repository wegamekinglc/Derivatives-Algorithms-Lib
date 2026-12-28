#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/xccycash.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/xccyobservations.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    using Number_ = AAD::Number_;
    const Date_ START(2027, 8, 4), END(2027, 11, 4);

    CrossCurrencySwapConfig_ Terms(const XccyCashSchedule_& schedule) {
        CrossCurrencySwapConfig_ terms;
        terms.cashCollateral_ = schedule.Collateral();
        terms.domesticNotional_ = 1.1e6;
        terms.foreignNotional_ = 1.e6;
        auto& c = terms.convention_;
        c.initialNotionalExchange_ = c.spreadOnForeignLeg_ = false;
        c.finalNotionalExchange_ = true;
        const auto leg = [](const Ccy_& ccy, RateLegConvention_* payments, RateIndexConvention_* index) {
            payments->paymentFrequency_ = index->forecastTenor_ = PeriodLength_("3M");
            payments->businessDayConvention_ = payments->paymentConvention_ = BizDayConvention_("Unadjusted");
            payments->dayBasis_ = index->dayBasis_ = DayBasis_("ACT_360");
            index->fixingHolidays_ = Ccy::Conventions::LiborFixHolidays()(ccy);
            index->fixingLag_ = 2;
            index->useProjectionCurve_ = true;
        };
        leg(terms.pair_.domestic_, &c.domesticLeg_, &c.domesticIndex_);
        leg(terms.pair_.foreign_, &c.foreignLeg_, &c.foreignIndex_);
        terms.domesticRateFixing_ = {"IR:USD,LIBOR_3M_LCH", 0, 0};
        terms.foreignRateFixing_ = {"IR:EUR,LIBOR_3M_LCH", 0, 0};
        return terms;
    }

    void Show(int days, Examples::Table_* table, std::vector<Examples::PerfRow_>* perf) {
        const auto today = END.AddDays(-days), boundary = today.AddDays(180);
        const XccyCashCollateral_ usd(Ccy_("USD"), "OLD"), gbp(Ccy_("GBP"), "NEW");
        const XccyCashSchedule_ schedule({{today, boundary, usd}, {boundary, END.AddDays(30), gbp}});
        const auto& route = schedule.Collateral();
        const auto terms = Terms(schedule);
        const auto plan = BuildXccyCashflowPlan(START, END, terms);
        const CrossCurrencySwap_ swap(today, START, END, 0., terms);
        const auto source = NewXccyScriptInstrument(swap, {"exchange", route.Agreement()});
        const auto restored = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source));
        const auto context = XccyCashScriptContext(route, terms.pair_, DateTime_(today));
        const Script::PreparedXccyCashScript_ script(restored, context);

        double fwdVal = 0., pvVal = 0.;
        std::vector<double> dv01(4, 0.);
        const auto runEval = [&](bool verifyAll) {
            AAD::RecordingScope_ recording;
            const Vector_<> values{.042, .03, .04, .025};
            Vector_<Number_> rates(values.size());
            for (size_t i = 0; i < rates.size(); ++i)
                recording.RegisterInput(rates[i], values[i]);
            recording.StartRecording();
            const auto flat = [&](const String_& ccy, const Number_& rate) {
                return Handle_<Tape::DiscountCurve_<Number_>>(new Tape::DiscountPWC_<Number_>(ccy, ccy, {today}, {rate}));
            };
            XccyCashCurveBook_<Number_> inputs;
            inputs.AddDiscount(usd, flat("USD", rates[0]));
            inputs.AddDiscount(usd, flat("EUR", rates[1]));
            inputs.AddDiscount(gbp, flat("USD", rates[2]));
            inputs.AddDiscount(gbp, flat("EUR", rates[3]));
            auto book = inputs.Scheduled(schedule, terms.pair_, today);
            // Zero projected coupons isolate the exchange of principal.
            book.AddProjection(route, PeriodLength_("3M"), flat("USD", Number_(0.)));
            book.AddProjection(route, PeriodLength_("3M"), flat("EUR", Number_(0.)));
            const auto market = book.Bind(route, terms.pair_, DateTime_(today), Number_(1.1));
            const auto forward = XccyFxForward(market, END);
            const auto price = [&](bool compiled) {
                Number_ pv(0.);
                for (const auto& payment : script.EvaluatePayments(market, compiled))
                    pv += payment.discountedAmount_;
                return pv;
            };
            Number_ native(0.), tree(0.);
            if (verifyAll) {
                native = PriceXccyContract(plan, market, MarketFixingSnapshot_(), 0., false, true);
                tree = price(false);
            }
            auto pv = price(true);
            recording.FinishRecording();
            AAD::Adjoint(pv) = 1.;
            recording.Reverse();
            if (verifyAll) {
                const double first = std::min(days, 180) / 365., second = std::max(days - 180, 0) / 365.;
                const double paid = 1.1e6 * std::exp(-.042 * first - .04 * second);
                const double received = 1.1e6 * std::exp(-.03 * first - .025 * second);
                const Vector_<> risk{first * paid, -first * received, second * paid, -second * received};
                for (double result : {AAD::Value(native), AAD::Value(tree), AAD::Value(pv)})
                    REQUIRE(std::abs(result - (received - paid)) < 1.e-6, "Unexpected USD value under scheduled collateral");
                fwdVal = AAD::Value(forward);
                pvVal = AAD::Value(pv);
                for (size_t i = 0; i < rates.size(); ++i) {
                    const double sensitivity = AAD::AdjointValue(rates[i]);
                    REQUIRE(std::abs(sensitivity - risk[i]) < 1.e-6, "Unexpected curve risk under scheduled collateral");
                    dv01[i] = sensitivity * 1.e-4;
                }
            }
        };
        runEval(true);
        const double evalMs = Examples::MeasureMedianMs([&] { runEval(false); }, 1, 5);
        table->AddRow({std::to_string(days), ExampleFloat(fwdVal, 10), ExampleFloat(pvVal, 6), ExampleFloat(dv01[0], 6), ExampleFloat(dv01[1], 6),
                       ExampleFloat(dv01[2], 6), ExampleFloat(dv01[3], 6)});
        perf->push_back({std::to_string(days) + "d collateral switch AAD", AAD::CurrentEngine().c_str(), "4 curves", evalMs, "median of 5"});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    Examples::Table_ table("Scheduled collateral switch: PV and DV01 (USD/bp)",
                           {Examples::RightCol("Days", 5), Examples::RightCol("Fwd USD/EUR", 14), Examples::RightCol("PV USD", 14),
                            Examples::RightCol("Old USD", 12), Examples::RightCol("Old EUR", 12), Examples::RightCol("New USD", 12),
                            Examples::RightCol("New EUR", 12)});
    std::vector<Examples::PerfRow_> perf;
    for (int days : {179, 180, 181, 365})
        Show(days, &table, &perf);
    table.Print();
    Examples::PrintPerformanceTable(perf);
}
