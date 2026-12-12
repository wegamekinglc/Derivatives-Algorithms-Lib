// Interpolation micro-benchmark.
// Builds a cubic interpolator on 50 knots and measures the full sweep over
// 10K monotonically-increasing query points, the dominant inner loop in
// PDE/spline evaluation paths. Also exercises the inlined InterpLinearImplX
// template with an LV-style load (1e5 paths x 200 steps over a 200-knot grid).
// This load label does not establish a direct model caller.

#include <memory>
#include <string_view>

#include <dal/benchmarks/bench.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/math/interp/interp.hpp>
#include <dal/math/interp/interp2d.hpp>
#include <dal/math/interp/interpcubic.hpp>
#include <dal/math/interp/interplinear.hpp>
#include <dal/math/vectors.hpp>
#include <dal/platform/platform.hpp>

#include "activeprofile.hpp"

using namespace Dal;

namespace {
    constexpr int kNumKnots = 50;
    constexpr int kNumQueries = 10000;

    // LV-style inline-linear case: 200-knot spot grid, 1e5 paths x 200 steps each.
    constexpr int kLvNumKnots = 200;
    constexpr int kLvNumPaths = 100000;
    constexpr int kLvNumSteps = 200;

    template <class F_> void MeasureQueries(const std::string& name, const F_& query) {
        double sum = 0.0;
        const auto result = Bench::Run(name, [&]() {
            for (int i = 0; i < kNumQueries; ++i)
                sum += query(i);
        });
        REQUIRE(std::isfinite(sum), "Non-finite interpolation profile result");
        Bench::DoNotOptimize(&sum);
        Bench::Print(result);
    }

    void RunSurfaceProfile(int count) {
        const Date_ anchor(2025, 1, 15);
        const DayBasis_ basis("ACT_365F");
        Vector_<Date_> nodes;
        Vector_<> times(count), values(count);
        Matrix_<> surface(2, count);
        for (int i = 0; i < count; ++i) {
            nodes.push_back(anchor.AddDays(2 * i));
            times[i] = basis(anchor, nodes.back(), nullptr);
            values[i] = -0.03 * times[i];
            surface(0, i) = times[i];
            surface(1, i) = 2.0 + times[i];
        }
        const auto bilinear = Interp::NewLinear2("plane", {0., 1.}, times, surface);
        const LogDfScheme_ scheme(LogDfScheme_::Value_::LOG_CUBIC_NATURAL);
        const LogDfInterpolation_ geometry(times, scheme);
        const DiscountLogDF_ curve("discounts", "USD", nodes, values, basis, scheme);
        Vector_<Date_> dates;
        Vector_<> queries(kNumQueries);
        for (int i = 0; i < kNumQueries; ++i) {
            dates.push_back(anchor.AddDays(2 * (i % (count - 1)) + 1));
            const double t = basis(anchor, dates.back(), nullptr);
            queries[i] = t;
            REQUIRE(std::abs((*bilinear)(0.5, t) - (1.0 + t)) < 1.e-12, "Bilinear profile value mismatch");
            REQUIRE(std::abs(geometry.Evaluate(values, t) + 0.03 * t) < 1.e-12, "Cubic profile value mismatch");
            REQUIRE(std::abs(curve(anchor, dates.back()) - std::exp(-0.03 * t)) < 1.e-12, "Discount profile value mismatch");
        }
        const std::string shape = " (" + std::to_string(count) + " knots, 10K interior queries)";
        MeasureQueries("Bilinear" + shape, [&](int i) { return (*bilinear)(0.5, queries[i]); });
        MeasureQueries("Natural cubic geometry" + shape, [&](int i) { return geometry.Evaluate(values, queries[i]); });
        MeasureQueries("Natural cubic log-DF curve" + shape, [&](int i) { return curve(anchor, dates[i]); });
    }

    void RunInlineLinearCase() {
        Vector_<> lvX(kLvNumKnots);
        Vector_<> lvY(kLvNumKnots);
        for (int i = 0; i < kLvNumKnots; ++i) {
            lvX[i] = 50.0 + static_cast<double>(i);
            lvY[i] = 0.10 + 0.001 * static_cast<double>(i) + 0.05 * std::sin(0.05 * static_cast<double>(i));
        }
        Vector_<> spotQueries(kLvNumPaths);
        for (int i = 0; i < kLvNumPaths; ++i)
            spotQueries[i] = 60.0 + 130.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(kLvNumPaths);

        double sink = 0.0;
        auto r = Bench::Run("Inlined linear LV-style (1e5 paths x 200 steps, 200 knots)", [&]() {
            for (int step = 0; step < kLvNumSteps; ++step)
                for (int i = 0; i < kLvNumPaths; ++i)
                    sink += InterpLinearImplX(lvX, lvY, spotQueries[i]);
        }, 1, 3);
        Bench::Print(r);
        Bench::DoNotOptimize(&sink);
    }
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--surface-profile") {
        RegisterAll_::Init();
        Bench::PrintHeader();
        for (int count : {8, 64, 256})
            RunSurfaceProfile(count);
        return 0;
    }
    if (argc > 1)
        return RunActiveInterpolationProfile(argc, argv);
    constexpr int kRepeats = 10;
    Bench::PrintHeader();

    Vector_<> xKnots(kNumKnots);
    Vector_<> fKnots(kNumKnots);
    for (int i = 0; i < kNumKnots; ++i) {
        const double xv = static_cast<double>(i);
        xKnots[i] = xv;
        fKnots[i] = std::sin(xv * 0.3) + 0.01 * xv;
    }

    // Monotonic query points densely covering the knot range.
    Vector_<> queries(kNumQueries);
    const double step = (xKnots.back() - xKnots.front()) / static_cast<double>(kNumQueries - 1);
    for (int i = 0; i < kNumQueries; ++i)
        queries[i] = xKnots.front() + step * static_cast<double>(i);

    {
        double sink = 0.0;
        auto r = Bench::Run("Cubic interp (50 knots, 10K queries)", [&]() {
            Interp::Boundary_ lhs(2, 0.0);
            Interp::Boundary_ rhs(2, 0.0);
            std::unique_ptr<Interp1_> interp(Interp::NewCubic("cubic", xKnots, fKnots, lhs, rhs));
            for (int i = 0; i < kNumQueries; ++i)
                sink += (*interp)(queries[i]);
        }, 3, kRepeats);
        Bench::Print(r);
        Bench::DoNotOptimize(&sink);
    }

    {
        double sink = 0.0;
        auto r = Bench::Run("Linear interp (50 knots, 10K queries)", [&]() {
            std::unique_ptr<Interp1_> interp(Interp::NewLinear("linear", xKnots, fKnots));
            for (int i = 0; i < kNumQueries; ++i)
                sink += (*interp)(queries[i]);
        }, 3, kRepeats);
        Bench::Print(r);
        Bench::DoNotOptimize(&sink);
    }

    RunInlineLinearCase();
    return 0;
}
