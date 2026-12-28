#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"
#include "../meetingmarket.hpp"

using namespace Dal;
using namespace Dal::MeetingExample;

namespace {
    const Vector_<> OVERNIGHT{.041, .0385, .0125}, SPREADS{.0012, .0018};

    void PrintFactors(const TermCurveBook_& book) {
        const auto& knots = DISCOUNT.KnotDates();
        const auto forwards = DISCOUNT.Forwards(OVERNIGHT);
        Examples::Table_ table("USD overnight intervals, continuous ACT/365F",
                               {Examples::LeftCol("Start", 12), Examples::LeftCol("End", 12), Examples::RightCol("Rate (bp)", 12),
                                Examples::RightCol("Discount factor", 16)});
        for (size_t i = 1; i < knots.size(); ++i) {
            const double df = book.Discount(CSA, knots[i - 1], knots[i]);
            table.AddRow({Date::ToString(knots[i - 1]).c_str(), Date::ToString(knots[i]).c_str(), ExampleFloat(1.e4 * forwards[i - 1], 4),
                          ExampleFloat(df, 12)});
        }
        table.Print(std::cout, true);
    }

    double AppendRisk(const PreparedTermScript_& script,
                      const PreparedEventCurve_& plan,
                      const Vector_<>& rates,
                      double pv,
                      Examples::Table_* table) {
        double aadPv = 0.0;
        Vector_<> risks(rates.size(), 0.0);
        const double aadMs = Examples::MeasureMedianMs(
            [&] {
                AAD::RecordingScope_ recording;
                Vector_<AAD::Number_> inputs(rates.size());
                for (size_t i = 0; i < rates.size(); ++i)
                    recording.RegisterInput(inputs[i], rates[i]);
                recording.StartRecording();
                auto price = script.Price(plan.Forwards(inputs), true);
                recording.FinishRecording();
                REQUIRE(std::abs(AAD::Value(price) - pv) < 1.e-6, "AAD price mismatch");
                aadPv = AAD::Value(price);
                AAD::Adjoint(price) = 1.;
                recording.Reverse();
                for (size_t i = 0; i < rates.size(); ++i)
                    risks[i] = 1.e-4 * AAD::Adjoint(inputs[i]);
            },
            1, 5);
        for (size_t i = 0; i < rates.size(); ++i) {
            auto up = rates, down = rates;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = (script.Price(plan.Forwards(up), true) - script.Price(plan.Forwards(down), true)) * 50.;
            REQUIRE(std::abs(risks[i] - fd) < 1.e-6, "Parameter sensitivity mismatch");
            table->AddRow({plan.ParameterIds()[i].c_str(), ExampleFloat(aadPv, 6), ExampleFloat(risks[i], 6), ExampleFloat(fd, 6),
                           Examples::FmtSci(std::abs(risks[i] - fd), 2)});
        }
        return aadMs;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto book = Market(OVERNIGHT, SPREADS);
    PrintFactors(book);
    const auto contract = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(NewTermCouponScriptInstrument("1M", COUPON)));
    const auto spec = book.Bind(CSA, {}, Geometry(DISCOUNT));
    const PreparedTermScript_ discount(contract, spec), spread(contract, book.Bind(CSA, TERM, Geometry(SPREAD)));
    const double pv = book.Price(COUPON, spec.valuation_);
    const double change = pv - Market({OVERNIGHT[0], OVERNIGHT[1], 0.}, SPREADS).Price(COUPON, spec.valuation_);
    REQUIRE(std::abs(pv + 1983.807750901) < 1.e-6 && std::abs(change - 684.348869417) < 1.e-6, "Unexpected coupon value");

    const auto forwards = DISCOUNT.Forwards(OVERNIGHT);
    const double interpPv = discount.Price(forwards, false);
    const double bytePv = discount.Price(forwards, true);
    REQUIRE(std::abs(interpPv - pv) < 1.e-6 && std::abs(bytePv - pv) < 1.e-6, "Script price mismatch");

    Examples::Table_ pvTable("Receive 1M and pay 4.30%, USD 10 million",
                             {Examples::LeftCol("Method", 20), Examples::RightCol("PV (USD)", 16)});
    pvTable.AddRow({"Native", ExampleFloat(pv, 6)});
    pvTable.AddRow({"Interpreter", ExampleFloat(interpPv, 6)});
    pvTable.AddRow({"Bytecode", ExampleFloat(bytePv, 6)});
    pvTable.AddDivider();
    pvTable.AddRow({"Year-end change", ExampleFloat(change, 6)});
    pvTable.Print();

    Examples::Table_ riskTable("Parameter risk in USD/bp with other inputs fixed",
                               {Examples::LeftCol("Input", 14), Examples::RightCol("AAD PV (USD)", 15), Examples::RightCol("AAD", 14),
                                Examples::RightCol("Central FD", 14), Examples::RightCol("Abs diff", 12)});
    const double discMs = AppendRisk(discount, DISCOUNT, OVERNIGHT, pv, &riskTable);
    const double sprdMs = AppendRisk(spread, SPREAD, SPREADS, pv, &riskTable);
    riskTable.Print();

    Examples::PrintPerformanceTable({{"Discount curve AAD (3 params)", AAD::CurrentEngine().c_str(), "1M coupon", discMs, "median of 5"},
                                     {"Spread curve AAD (2 params)", AAD::CurrentEngine().c_str(), "1M coupon", sprdMs, "median of 5"}});
    return 0;
}
