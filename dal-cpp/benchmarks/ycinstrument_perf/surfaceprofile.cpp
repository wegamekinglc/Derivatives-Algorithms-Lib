#include <cmath>
#include <string>

#include <dal/benchmarks/bench.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/math/interp/interp2d.hpp>
#include <dal/platform/platform.hpp>

using namespace Dal;

namespace {
    constexpr int kNumQueries = 10000;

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
} // namespace

void RunCurveSurfaceProfile() {
    Bench::PrintHeader();
    for (int count : {8, 64, 256})
        RunSurfaceProfile(count);
}
