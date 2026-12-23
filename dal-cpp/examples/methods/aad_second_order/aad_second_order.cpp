#include <cmath>
#include <iostream>
#include <string>
#include <type_traits>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/secondorder.hpp>
#include <dal/math/aad/sharedsecondorder.hpp>
#include <dal/math/specialfunctions.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"

namespace {
    using namespace Dal;

    constexpr double STRIKE = 100.0;
    constexpr double MATURITY = 1.7;
    constexpr double RATE = 0.03;
    constexpr double DIVIDEND = 0.01;

    struct Greeks_ {
        double price_, delta_, vega_, gamma_, vanna_, volga_;
    };

    Greeks_ AnalyticGreeks(double spot, double vol) {
        const double rootTime = std::sqrt(MATURITY);
        const double discountedSpot = spot * std::exp(-DIVIDEND * MATURITY);
        const double d1 = (std::log(spot / STRIKE) + (RATE - DIVIDEND + 0.5 * vol * vol) * MATURITY) / (vol * rootTime);
        const double d2 = d1 - vol * rootTime;
        const double delta = std::exp(-DIVIDEND * MATURITY) * Dal::NCDF(d1);
        const double vega = discountedSpot * Dal::NPDF(d1) * rootTime;
        return {discountedSpot * Dal::NCDF(d1) - STRIKE * std::exp(-RATE * MATURITY) * Dal::NCDF(d2),
                delta,
                vega,
                vega / (spot * spot * vol * MATURITY),
                -vega * d2 / (spot * vol * rootTime),
                vega * d1 * d2 / vol};
    }

    void AddComparison(Examples::Table_* table, const char* label, double aad, double analytic) {
        const double err = std::abs(aad - analytic);
        REQUIRE(err < 1e-9, std::string("Second-order Black-Scholes result differs for ") + label);
        table->AddRow({label, ExampleFloat(aad, 8), ExampleFloat(analytic, 8), Examples::FmtSci(err, 2)});
    }
} // namespace

int main() {
    using namespace Dal;
    RegisterAll_::Init();

    const Vector_<> point{103.0, 0.24};
    const auto price = [](const auto& x) {
        using Number_ = std::decay_t<decltype(x[0])>;
        const auto& spot = x[0];
        const auto& vol = x[1];
        const Number_ totalVol = vol * std::sqrt(MATURITY);
        const Number_ d1 = (log(spot / STRIKE) + (RATE - DIVIDEND + 0.5 * vol * vol) * MATURITY) / totalVol;
        const Number_ d2 = d1 - totalVol;
        return Number_(spot * std::exp(-DIVIDEND * MATURITY) * NCDF(d1) - STRIKE * std::exp(-RATE * MATURITY) * NCDF(d2));
    };
    const auto analytic = AnalyticGreeks(point[0], point[1]);

    Matrix_<> volDirection(1, 2, 0.0);
    volDirection(0, 1) = 1.0;
    const auto pointwise = AAD::EvaluateSecondOrder(price, point, volDirection);
    const double volga = pointwise.HessianProducts()(0, 1);

    Examples::Table_ pwTable("Pointwise Black-Scholes call, v = (0, 1)  [" + std::string(pointwise.Execution().method_.c_str()) + "]",
                             {Examples::LeftCol("Quantity", 24), Examples::RightCol("AAD", 16), Examples::RightCol("Analytic", 16),
                              Examples::RightCol("Abs error", 12)});
    AddComparison(&pwTable, "PV", pointwise.Value(), analytic.price_);
    AddComparison(&pwTable, "Vega = g^T v", pointwise.DirectionalDerivatives()[0], analytic.vega_);
    AddComparison(&pwTable, "Vanna = (Hv)[spot]", pointwise.HessianProducts()(0, 0), analytic.vanna_);
    AddComparison(&pwTable, "Volga = (Hv)[vol]", volga, analytic.volga_);
    pwTable.Print(std::cout, true);

    Matrix_<> directions(3, 2, 0.0);
    directions(0, 0) = 1.0;
    directions(1, 1) = 1.0;
    directions(2, 0) = -2.0;
    directions(2, 1) = 0.5;

    const auto risk = AAD::EvaluateSharedSecondOrder(price, point, directions);
    const auto& hvp = risk.HessianProducts();
    const auto& slope = risk.DirectionalDerivatives();
    const auto& work = risk.Execution();
    REQUIRE(work.sharedRecordings_ == 1 && work.sharedReverseSweeps_ == 1 && work.replayDirections_ == 0, "Expected one shared recording and sweep");

    Examples::Table_ sharedTable("Shared Black-Scholes call, 3 directions  [" + std::string(work.method_.c_str()) + "]",
                                 {Examples::LeftCol("Quantity", 24), Examples::RightCol("AAD", 16), Examples::RightCol("Analytic", 16),
                                  Examples::RightCol("Abs error", 12)});
    AddComparison(&sharedTable, "PV", risk.Value(), analytic.price_);
    AddComparison(&sharedTable, "Delta", risk.Gradient()[0], analytic.delta_);
    AddComparison(&sharedTable, "Vega", risk.Gradient()[1], analytic.vega_);
    AddComparison(&sharedTable, "Gamma", hvp(0, 0), analytic.gamma_);
    AddComparison(&sharedTable, "Vanna", hvp(0, 1), analytic.vanna_);
    AddComparison(&sharedTable, "Vanna (vol basis)", hvp(1, 0), analytic.vanna_);
    AddComparison(&sharedTable, "Volga", hvp(1, 1), analytic.volga_);
    AddComparison(&sharedTable, "g^T (-2, 0.5)", slope[2], -2.0 * analytic.delta_ + 0.5 * analytic.vega_);
    AddComparison(&sharedTable, "H (-2, 0.5), spot", hvp(2, 0), -2.0 * analytic.gamma_ + 0.5 * analytic.vanna_);
    AddComparison(&sharedTable, "H (-2, 0.5), vol", hvp(2, 1), -2.0 * analytic.vanna_ + 0.5 * analytic.volga_);
    sharedTable.Print();

    constexpr int REPS = 200;
    double checksum = 0.0;
    const double pwMs = Examples::MeasureMedianMs(
        [&] {
            for (int r = 0; r < REPS; ++r)
                checksum += AAD::EvaluateSecondOrder(price, point, volDirection).Value();
        },
        1, 3);
    double sharedAadetMs = 0.0;
    double sharedJitMs = 0.0;
    {
        const AAD::EngineScope_ scope("AADET");
        sharedAadetMs = Examples::MeasureMedianMs(
            [&] {
                for (int r = 0; r < REPS; ++r)
                    checksum += AAD::EvaluateSharedSecondOrder(price, point, directions).Value();
            },
            1, 3);
    }
    std::vector<Examples::PerfRow_> perf{
        {"Pointwise 2nd-order (1 dir)", AAD::CurrentEngine().c_str(), std::to_string(REPS) + " evals", pwMs, "1 recording/eval"},
        {"Shared 2nd-order (3 dirs, AADET)", "AADET", std::to_string(REPS) + " evals", sharedAadetMs, "1 recording, 1 sweep"},
    };
    if (AAD::CurrentEngine() == "JIT" && AAD::JitAvailable()) {
        const AAD::EngineScope_ scope("JIT");
        sharedJitMs = Examples::MeasureMedianMs(
            [&] {
                for (int r = 0; r < REPS; ++r)
                    checksum += AAD::EvaluateSharedSecondOrder(price, point, directions).Value();
            },
            1, 3);
        perf.push_back({"Shared 2nd-order (3 dirs, JIT)", "JIT", std::to_string(REPS) + " evals", sharedJitMs,
                        Examples::FmtSpeedup(sharedAadetMs / sharedJitMs) + " vs AADET"});
    }
    REQUIRE(std::isfinite(checksum), "Benchmark checksum must be finite");
    Examples::PrintPerformanceTable(perf);
    return 0;
}
