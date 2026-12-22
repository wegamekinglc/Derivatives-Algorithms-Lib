#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/curve/ccpbasis.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/storage/json.hpp>

#include "../../exampletable.hpp"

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

    void LinearMargin(std::vector<Examples::PerfRow_>* perf) {
        Examples::Table_ table("Equal projections and 50 bp funding at both CCPs, no discounting",
                               {Examples::RightCol("Years", 6), Examples::RightCol("Quote (bp)", 12), Examples::RightCol("Funding (USD)", 16),
                                Examples::RightCol("Break-even (bp)", 16), Examples::RightCol("Net (USD)", 14)});
        Examples::ScopedClock_ clock;
        for (int years : {5, 10, 30}) {
            const auto market = Market<double>(years, {.03525, .035, .005, .005, 0., 0., .035, .035});
            const auto p = ValueCcpBasis(Swap(years), market);
            const double cost = p.receiveFundingPv_ + p.payFundingPv_;
            REQUIRE(std::abs(cost - NOTIONAL * years * years * .005 * .005) < 1.e-6, "Unexpected margin cost");
            REQUIRE(std::abs(1.e4 * p.breakEvenBasis_ - .25 * years) < 1.e-8, "Unexpected break-even basis");
            table.AddRow({std::to_string(years), ExampleFloat(p.quotedBasis_ * 1.e4, 4), ExampleFloat(cost, 4),
                          ExampleFloat(p.breakEvenBasis_ * 1.e4, 4), ExampleFloat(std::abs(p.netPv_) < 1.e-7 ? 0. : p.netPv_, 4)});
        }
        const double ms = clock.ElapsedMs();
        table.Print(std::cout, true);
        perf->push_back({"Linear margin check", "scalar", "3 tenors", ms, ""});
    }

    void ShowRisk(const CcpBasisSwap_& swap, const PreparedCcpBasisScript_& script, double expected, std::vector<Examples::PerfRow_>* perf) {
        const Vector_<String_> labels{"A fixed", "B fixed", "A funding", "B funding", "A discount", "B discount", "A projection", "B projection"};
        Vector_<> aadRisks(RATES.size(), 0.0);
        const double aadMs = Examples::MeasureMedianMs(
            [&] {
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
                for (size_t i = 0; i < x.size(); ++i)
                    aadRisks[i] = AAD::Adjoint(x[i]) * 1.e-4;
            },
            1, 5);

        Examples::Table_ table("Net sensitivity (10Y CCP basis swap)",
                               {Examples::LeftCol("Input", 16), Examples::RightCol("AAD (USD/bp)", 16), Examples::RightCol("Bump (USD/bp)", 16),
                                Examples::RightCol("Abs diff", 12)});
        Examples::ScopedClock_ fdClock;
        for (size_t i = 0; i < RATES.size(); ++i) {
            auto up = RATES, down = RATES;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = 50. * (ValueCcpBasis(swap, Market(10, up)).netPv_ - ValueCcpBasis(swap, Market(10, down)).netPv_);
            REQUIRE(std::abs(fd - aadRisks[i]) < 1.e-5, "Risk mismatch for " + labels[i]);
            table.AddRow({labels[i].c_str(), ExampleFloat(aadRisks[i], 5), ExampleFloat(fd, 5), Examples::FmtSci(std::abs(fd - aadRisks[i]), 2)});
        }
        const double fdMs = fdClock.ElapsedMs();
        table.Print();
        perf->push_back({"Script AAD (8 sensitivities)", AAD::CurrentEngine().c_str(), "10Y swap", aadMs, "median of 5"});
        perf->push_back({"Central FD (16 revaluations)", "scalar", "10Y swap", fdMs, Examples::FmtSpeedup(fdMs / aadMs) + " AAD speedup"});
    }

    void DifferentMarkets(std::vector<Examples::PerfRow_>* perf) {
        const auto swap = Swap(10);
        const auto market = Market(10, RATES);
        const auto archive = JSON::WriteString(*NewCcpBasisScript(swap));
        const auto source = handle_cast<Script::ScriptProductData_>(JSON::ReadString(archive, false));
        const PreparedCcpBasisScript_ script(swap, *source);
        const auto p = ValueCcpBasis(swap, market);
        REQUIRE(std::abs(p.netPv_ - script.Value(market, false).netPv_) < 1.e-6, "Interpreted script PV mismatch");
        REQUIRE(std::abs(p.netPv_ - p.receiveAnnuity_ * (p.quotedBasis_ - p.breakEvenBasis_)) < 1.e-6, "Break-even check failed");

        Examples::Table_ table("10 years, receive fixed at A and pay fixed at B",
                               {Examples::LeftCol("Component", 26), Examples::RightCol("Value", 18)});
        table.AddRow({"Quoted basis (bp)", ExampleFloat(p.quotedBasis_ * 1.e4, 6)});
        table.AddRow({"Funding equivalent (bp)", ExampleFloat(p.fundingBasis_ * 1.e4, 6)});
        table.AddRow({"Break-even basis (bp)", ExampleFloat(p.breakEvenBasis_ * 1.e4, 6)});
        table.AddRow({"Quote PV (USD)", ExampleFloat(p.quotePv_, 6)});
        table.AddRow({"Discount effect (USD)", ExampleFloat(p.discountPv_, 6)});
        table.AddRow({"Projection effect (USD)", ExampleFloat(p.projectionPv_, 6)});
        table.AddRow({"A funding cost (USD)", ExampleFloat(p.receiveFundingPv_, 6)});
        table.AddRow({"B funding cost (USD)", ExampleFloat(p.payFundingPv_, 6)});
        table.AddRow({"Net PV (USD)", ExampleFloat(p.netPv_, 6)});
        table.Print();
        ShowRisk(swap, script, p.netPv_, perf);
    }
} // namespace

int main() {
    RegisterAll_::Init();
    std::vector<Examples::PerfRow_> perf;
    LinearMargin(&perf);
    DifferentMarkets(&perf);
    Examples::PrintPerformanceTable(perf);
    return 0;
}
