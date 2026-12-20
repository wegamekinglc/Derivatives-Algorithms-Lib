#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/ccpbasis.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/storage/json.hpp>

#include "../../floatformat.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2027, 1, 4);
    const Ccy_ USD("USD");
    constexpr double NOTIONAL = 1.e7;
    const Vector_<> RATES{.03525, .035, .006, .004, .029, .031, .032, .0323};

    CcpBasisSwap_ Swap(int years) {
        CcpBasisSwap_ swap{USD, "SOFR", NOTIONAL, DayBasis::Act365F(), DayBasis::Act365F(), {}};
        Date_ start = TODAY;
        for (int i = 0; i < years; ++i) {
            const auto end = start.AddDays(365);
            swap.periods_.push_back({start, end, end});
            start = end;
        }
        return swap;
    }

    template <class T_> Handle_<Tape::DiscountCurve_<T_>> Curve(const T_& rate) {
        return Handle_<Tape::DiscountCurve_<T_>>(new Tape::DiscountPWC_<T_>("flat", "USD", {TODAY}, {rate}));
    }

    template <class T_> CcpBasisMarket_<T_> Market(int years, const Vector_<T_>& x) {
        Vector_<T_> margin;
        for (int i = 0; i < years; ++i)
            margin.emplace_back(NOTIONAL * .005 * (years - i - .5));
        return {TODAY, {"A", "SOFR", x[0], x[2], margin, Curve(x[4]), Curve(x[6])}, {"B", "SOFR", x[1], x[3], margin, Curve(x[5]), Curve(x[7])}};
    }

    void LinearMargin() {
        std::cout << "Equal projections and 50 bp funding at both CCPs, no discounting\n"
                     "Years    Quote (bp)   Funding (USD)    Break-even (bp)        Net (USD)\n"
                     "----------------------------------------------------------------------\n";
        for (int years : {5, 10, 30}) {
            const auto market = Market<double>(years, {.03525, .035, .005, .005, 0., 0., .035, .035});
            const auto p = ValueCcpBasis(Swap(years), market);
            const double cost = p.receiveFundingPv_ + p.payFundingPv_;
            REQUIRE(std::abs(cost - NOTIONAL * years * years * .005 * .005) < 1.e-6, "Unexpected margin cost");
            REQUIRE(std::abs(1.e4 * p.breakEvenBasis_ - .25 * years) < 1.e-8, "Unexpected break-even basis");
            std::cout << std::setw(5) << years << std::setw(14) << ExampleFloat(p.quotedBasis_ * 1.e4) << std::setw(16) << ExampleFloat(cost)
                      << std::setw(19) << ExampleFloat(p.breakEvenBasis_ * 1.e4) << std::setw(17)
                      << ExampleFloat(std::abs(p.netPv_) < 1.e-7 ? 0. : p.netPv_) << '\n';
        }
    }

    void ShowRisk(const CcpBasisSwap_& swap, const PreparedCcpBasisScript_& script, double expected) {
        const Vector_<String_> labels{"A fixed", "B fixed", "A funding", "B funding", "A discount", "B discount", "A projection", "B projection"};
        AAD::RecordingScope_ recording;
        Vector_<AAD::Number_> x(RATES.size());
        for (size_t i = 0; i < x.size(); ++i)
            recording.RegisterInput(x[i], RATES[i]);
        recording.StartRecording();
        auto pv = script.Value(Market(10, x), true).netPv_;
        recording.FinishRecording();
        REQUIRE(std::abs(AAD::Value(pv) - expected) < 1.e-6, "Active script PV mismatch");
        AAD::Adjoint(pv) = 1.;
        recording.Reverse();
        std::cout << "\nNet sensitivity         AAD (USD/bp)    Bump (USD/bp)\n"
                     "-----------------------------------------------------\n";
        for (size_t i = 0; i < x.size(); ++i) {
            auto up = RATES, down = RATES;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = 50. * (ValueCcpBasis(swap, Market(10, up)).netPv_ - ValueCcpBasis(swap, Market(10, down)).netPv_);
            const double risk = AAD::Adjoint(x[i]) * 1.e-4;
            REQUIRE(std::abs(fd - risk) < 1.e-5, "Risk mismatch for " + labels[i]);
            std::cout << std::left << std::setw(17) << labels[i].c_str() << std::right << std::setw(19) << ExampleFloat(risk, 5) << std::setw(17)
                      << ExampleFloat(fd, 5) << '\n';
        }
    }

    void DifferentMarkets() {
        const auto swap = Swap(10);
        const auto market = Market(10, RATES);
        const auto archive = JSON::WriteString(*NewCcpBasisScript(swap));
        const auto source = handle_cast<Script::ScriptProductData_>(JSON::ReadString(archive, false));
        const PreparedCcpBasisScript_ script(swap, *source);
        const auto p = ValueCcpBasis(swap, market);
        REQUIRE(std::abs(p.netPv_ - script.Value(market, false).netPv_) < 1.e-6, "Interpreted script PV mismatch");
        const auto line = [](const char* name, double value) {
            std::cout << std::left << std::setw(26) << name << std::right << std::setw(16) << ExampleFloat(value, 6) << '\n';
        };
        std::cout << "\n10 years, receive fixed at A and pay fixed at B\n";
        line("Quoted basis (bp)", p.quotedBasis_ * 1.e4);
        line("Funding equivalent (bp)", p.fundingBasis_ * 1.e4);
        line("Break-even basis (bp)", p.breakEvenBasis_ * 1.e4);
        line("Quote PV (USD)", p.quotePv_);
        line("Discount effect (USD)", p.discountPv_);
        line("Projection effect (USD)", p.projectionPv_);
        line("A funding cost (USD)", p.receiveFundingPv_);
        line("B funding cost (USD)", p.payFundingPv_);
        line("Net PV (USD)", p.netPv_);
        REQUIRE(std::abs(p.netPv_ - p.receiveAnnuity_ * (p.quotedBasis_ - p.breakEvenBasis_)) < 1.e-6, "Break-even check failed");
        ShowRisk(swap, script, p.netPv_);
    }
} // namespace

int main() {
    RegisterAll_::Init();
    LinearMargin();
    DifferentMarkets();
}
