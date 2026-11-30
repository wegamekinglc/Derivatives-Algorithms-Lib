#include <dal/platform/platform.hpp>

#include <dal/benchmarks/bench.hpp>
#include <dal/math/pde/marketivearlyexercisepde.hpp>

#include <marketivpdefixture.hpp>

namespace {
    using namespace Dal;
    using namespace Dal::PDE;

    void RunMarketIvCase(const char* name, bool smile) {
        const Date_ today(2026, 11, 16), maturity = today.AddDays(365);
        const auto style = EarlyExerciseStyle_(smile ? "AMERICAN" : "BERMUDAN");
        const auto dates = smile ? Vector_<Date_>{} : Vector_<Date_>{today.AddDays(182), maturity};
        const MarketIvEarlyExercisePdeRequest_ request{
            {today, maturity, 100., OptionType_("PUT"), style, dates}, MarketIvPdeFixture::Grid(today, maturity, smile), {}};
        const auto baseline = EvaluateMarketIvEarlyExercisePde(request);
        REQUIRE(baseline.IsSuccess(), "Market IV early exercise fixture failed");
        const auto& e = baseline.Execution();
        REQUIRE(e.workUnits_ == e.totalSolves_ * (request.settings_.gridPoints_ - 2), "Unexpected solve work count");
        REQUIRE(baseline.CoefficientEvaluations() == baseline.PlannedCoefficientEvaluations(), "Unexpected coefficient work count");
        REQUIRE(e.peakWorkspaceBytes_ <= e.plannedWorkspaceBytes_, "Unexpected rollback workspace");
        double sink = 0.0;
        const auto timing = Bench::Run(
            name,
            [&] {
                const auto result = EvaluateMarketIvEarlyExercisePde(request);
                REQUIRE(result.IsSuccess() && result.Price() == baseline.Price(), "Market IV early exercise timing result drifted");
                sink += result.Price();
            },
            2, 10);
        Bench::Print(timing);
        Bench::DoNotOptimize(&sink);
        std::cout << name << " price=" << baseline.Price() << " steps=" << e.actualSteps_ << " solves=" << e.totalSolves_
                  << " coefficients=" << baseline.CoefficientEvaluations() << " payload=" << e.numericPayloadBytes_
                  << " workspace=" << e.peakWorkspaceBytes_ << '\n';
    }
} // namespace

int RunMarketIvEarlyExercisePdeBenchmarks() {
    RunMarketIvCase("Market IV flat Bermudan", false);
    RunMarketIvCase("Market IV smile American", true);
    return 0;
}
