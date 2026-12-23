#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/model/dupirequotesecondorder.hpp>
#include <dal/model/ivs.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"

namespace {
    class FlatBase_ final : public Dal::AAD::IVS_ {
    public:
        FlatBase_() : IVS_(100.0, 0.05, 0.02) {}
        double ImpliedVol(double, double) const override { return 0.20; }
    };
} // namespace

int main() {
    using namespace Dal;
    RegisterAll_::Init();

    Matrix_<> spreads(3, 2, 0.0);
    spreads(0, 0) = 0.008;
    spreads(0, 1) = 0.012;
    spreads(1, 1) = 0.004;
    spreads(2, 0) = 0.006;
    spreads(2, 1) = 0.009;
    const Vector_<> calibrationSpots{60.0, 70.0, 80.0, 90.0, 100.0, 110.0, 120.0, 130.0, 140.0};
    const DupireRiskInputs_ inputs{{75.0, 105.0, 135.0}, {0.4, 1.2}, spreads, calibrationSpots, 10.0, {0.5, 1.0}, 0.5};

    const auto [calibration, calibMs] = Examples::TimedOnce([&] { return CalibrateDupireWithRisk(FlatBase_(), inputs); });
    const auto [plan, planMs] =
        Examples::TimedOnce([&] { return PrepareDupireEuropeanCallQuoteRisk(calibration, {105.0, 1.0, "EQ", Ccy_("USD")}, {0.8, 81, 64}); });
    const auto& axis = plan.InputAxis();
    REQUIRE(axis.size() == 6, "Expected six registered Dupire quote coordinates");

    Matrix_<> singleDirection(1, axis.size(), 0.0);
    singleDirection(0, 3) = 1.0;
    const auto [single, singleMs] = Examples::TimedMedian([&] { return EvaluateDupireQuoteSecondOrder(plan, axis, singleDirection); }, 1, 5);

    Matrix_<> directions(3, axis.size(), 0.0);
    directions(0, 3) = 1.0;
    directions(1, 2) = 1.0;
    constexpr std::array<double, 6> MIXED{0.5, -0.25, -0.5, 1.0, 0.25, -0.5};
    std::copy(MIXED.begin(), MIXED.end(), directions.Row(2).begin());

    double sharedAadetMs = 0.0;
    {
        const AAD::EngineScope_ scope("AADET");
        sharedAadetMs = Examples::TimedMedian([&] { return EvaluateDupireQuoteSecondOrder(plan, axis, directions); }, 1, 5).second;
    }
    const auto [result, sharedMs] = Examples::TimedMedian([&] { return EvaluateDupireQuoteSecondOrder(plan, axis, directions); }, 1, 5);
    const auto& risk = result.Risk();
    const auto& hvp = risk.HessianProducts();
    const auto* pointwise = single.Risk().Pointwise();
    const auto* shared = risk.Shared();
    REQUIRE(pointwise && shared, "Expected pointwise AAD for one direction and shared AAD for three");

    REQUIRE(std::abs(risk.Value() - 7.2746480967500065) < 2e-7, "Dupire PV differs from the fixed-grid reference");
    REQUIRE(std::abs(hvp(0, 3) + 153.37815956069173) < 1e-5, "Dupire Volga differs from the fixed-grid reference");
    REQUIRE(std::abs(hvp(0, 2) - 49.77890609287156) < 1e-5, "Dupire cross-tenor risk differs from the fixed-grid reference");
    REQUIRE(std::abs(hvp(0, 1) - 4.798956487024745) < 1e-5, "Dupire cross-strike risk differs from the fixed-grid reference");
    REQUIRE(std::abs(pointwise->Value() - risk.Value()) < 2e-7, "Pointwise and shared Dupire PV differ");

    std::cout << "\nPV (USD): " << ExampleFloat(risk.Value(), 8) << "   Quote unit: " << result.QuoteUnit() << '\n'
              << "One direction: " << pointwise->Execution().method_ << "   Three directions: " << shared->Execution().method_ << '\n';

    Examples::Table_ table("Fixed-plan Dupire quote Greeks",
                           {Examples::LeftCol("Quote", 10), Examples::RightCol("Strike", 8), Examples::RightCol("Years", 7),
                            Examples::RightCol("Spread", 9), Examples::RightCol("Vega", 14), Examples::RightCol("H e3", 15),
                            Examples::RightCol("H e2", 15), Examples::RightCol("H mixed", 15)});
    for (int col = 0; col < directions.Cols(); ++col) {
        const auto& quote = result.InputAxis()[col];
        REQUIRE(std::abs(pointwise->Gradient()[col] - risk.Gradient()[col]) < 2e-6, "Pointwise and shared Dupire Vega differ");
        REQUIRE(std::abs(pointwise->HessianProducts()(0, col) - hvp(0, col)) < 1e-5, "Pointwise and shared Dupire HVP differ");
        table.AddRow({quote.id_.c_str(), ExampleFloat(quote.strike_, 0), ExampleFloat(quote.maturity_, 1), ExampleFloat(risk.Point()[col], 3),
                      ExampleFloat(risk.Gradient()[col], 8), ExampleFloat(hvp(0, col), 8), ExampleFloat(hvp(1, col), 8),
                      ExampleFloat(hvp(2, col), 8)});
    }
    table.Print(std::cout, true);

    for (int row = 0; row < directions.Rows(); ++row) {
        const auto seeds = directions.Row(row);
        const double expected = std::inner_product(seeds.begin(), seeds.end(), risk.Gradient().begin(), 0.0);
        REQUIRE(std::abs(risk.DirectionalDerivatives()[row] - expected) < 2e-6, "Dupire directional derivative differs from g^T v");
    }

    Examples::Table_ highlights("Selected quote curvature summary",
                                {Examples::LeftCol("Measure", 34), Examples::RightCol("Value", 18)});
    highlights.AddRow({"Volga (quote:3)", ExampleFloat(hvp(0, 3), 8)});
    highlights.AddRow({"Cross-tenor (quote:3, quote:2)", ExampleFloat(hvp(0, 2), 8)});
    highlights.AddRow({"Cross-strike (quote:3, quote:1)", ExampleFloat(hvp(0, 1), 8)});
    highlights.Print();

    const bool isJit = AAD::CurrentEngine() == "JIT" && AAD::JitAvailable();
    std::vector<Examples::PerfRow_> perf{
        {"Dupire surface calibration", "scalar", "6 quotes", calibMs, ""},
        {"Fixed-grid PDE plan prep", "scalar", "81x64 grid", planMs, ""},
        {"1-dir pointwise 2nd-order", AAD::CurrentEngine().c_str(), "6 quotes", singleMs, "median of 5"},
        {"3-dir shared 2nd-order (AADET)", "AADET", "3x6 HVPs", sharedAadetMs, "median of 5"},
    };
    if (isJit) {
        perf.push_back({"3-dir shared 2nd-order (JIT)", "JIT", "3x6 HVPs", sharedMs,
                        "median of 5; " + Examples::FmtSpeedup(sharedAadetMs / sharedMs) + " vs AADET"});
    }
    Examples::PrintPerformanceTable(perf);
    return 0;
}
