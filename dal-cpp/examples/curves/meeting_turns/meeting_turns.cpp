#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>

#include "../../floatformat.hpp"
#include "../meetingmarket.hpp"

using namespace Dal;
using namespace Dal::MeetingExample;

namespace {
    const Vector_<> OVERNIGHT{.041, .0385, .0125}, SPREADS{.0012, .0018};

    void PrintFactors(const TermCurveBook_& book) {
        const auto& knots = DISCOUNT.KnotDates();
        const auto forwards = DISCOUNT.Forwards(OVERNIGHT);
        std::cout << "USD overnight intervals, continuous ACT/365F\n"
                     "Start        End          Rate (bp)     Discount factor\n"
                     "-------------------------------------------------------\n";
        for (size_t i = 1; i < knots.size(); ++i) {
            const double df = book.Discount(CSA, knots[i - 1], knots[i]);
            std::cout << Date::ToString(knots[i - 1]) << "   " << Date::ToString(knots[i]) << std::setw(11) << ExampleFloat(1.e4 * forwards[i - 1])
                      << std::setw(20) << ExampleFloat(df, 12) << '\n';
        }
    }

    void PrintRisk(const PreparedTermScript_& script, const PreparedEventCurve_& plan, const Vector_<>& rates, double pv) {
        AAD::RecordingScope_ recording;
        Vector_<AAD::Number_> inputs(rates.size());
        for (size_t i = 0; i < rates.size(); ++i)
            recording.RegisterInput(inputs[i], rates[i]);
        recording.StartRecording();
        auto price = script.Price(plan.Forwards(inputs), true);
        recording.FinishRecording();
        REQUIRE(std::abs(AAD::Value(price) - pv) < 1.e-6, "AADET price mismatch");
        AAD::Adjoint(price) = 1.;
        recording.Reverse();
        for (size_t i = 0; i < rates.size(); ++i) {
            auto up = rates, down = rates;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = (script.Price(plan.Forwards(up), true) - script.Price(plan.Forwards(down), true)) * 50.;
            const double risk = 1.e-4 * AAD::Adjoint(inputs[i]);
            REQUIRE(std::abs(risk - fd) < 1.e-6, "Parameter sensitivity mismatch");
            std::cout << std::left << std::setw(12) << plan.ParameterIds()[i].c_str() << std::right << std::setw(16)
                      << ExampleFloat(AAD::Value(price), 6) << std::setw(16) << ExampleFloat(risk, 6) << std::setw(16) << ExampleFloat(fd, 6) << '\n';
        }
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
    std::cout << "\nReceive 1M and pay 4.30%, USD 10 million\n"
                 "Method                    PV (USD)\n"
                 "----------------------------------\n";
    const auto show = [pv](const char* method, double value) {
        REQUIRE(std::abs(value - pv) < 1.e-6, "Script price mismatch");
        std::cout << std::left << std::setw(18) << method << std::right << std::setw(16) << ExampleFloat(value, 6) << '\n';
    };
    const auto forwards = DISCOUNT.Forwards(OVERNIGHT);
    show("Native", pv);
    show("Interpreter", discount.Price(forwards, false));
    show("Bytecode", discount.Price(forwards, true));
    std::cout << "Year-end change     " << std::setw(14) << ExampleFloat(change, 6)
              << " USD\n"
                 "\nParameter risk in USD/bp with other inputs fixed\n"
                 "Input         AADET PV (USD)           AADET      Central FD\n"
                 "------------------------------------------------------------\n";
    PrintRisk(discount, DISCOUNT, OVERNIGHT, pv);
    PrintRisk(spread, SPREAD, SPREADS, pv);
}
