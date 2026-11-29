#include "secondordergreeksperf.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <functional>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <dal/benchmarks/bench.hpp>
#include <dal/math/aad/secondorder.hpp>
#include <dal/math/aad/sharedsecondorder.hpp>
#include <dal/math/analytics/detail/spotcallrisk.hpp>

#include "secondorderbasketreference.hpp"

#if defined(DAL_TAPE_PERF_WITH_XAD)
#include "secondordergreeksxad.hpp"
#endif

namespace {
    using namespace Dal;
    using namespace TapePerfGreeks;

    constexpr double BS_TIME = 1.25;
    constexpr double BS_STRIKE = 100.0;
    constexpr double BS_RATE = 0.03;
    constexpr double BS_DIVIDEND = 0.01;
    constexpr double BASKET_RATE = 0.05;
    constexpr double BASKET_STRIKE = 110.0;
    constexpr double INV_ROOT_TWO = 0.7071067811865475244;

    struct Case_ {
        const char* name_;
        Vector_<> point_;
        Matrix_<> directions_;
    };

    Case_ Case(const char* name, Vector_<> point, const Vector_<>& mixed) {
        const int width = static_cast<int>(point.size());
        Matrix_<> directions(width + 1, width, 0.0);
        for (int i = 0; i < width; ++i) {
            directions(i, i) = 1.0;
            directions(width, i) = mixed[i];
        }
        return {name, std::move(point), std::move(directions)};
    }

    struct Reference_ {
        double value_;
        Vector_<> gradient_;
        Matrix_<> hessian_;
    };

    template <class T_> T_ Cdf(const T_& argument) {
        using std::erfc;
        return 0.5 * erfc(-INV_ROOT_TWO * argument);
    }

    struct BlackScholes_ {
        template <class T_> T_ operator()(const Vector_<T_>& x) const {
            using std::log;
            const T_ deviation = x[1] * std::sqrt(BS_TIME);
            const T_ d1 = (log(x[0] / BS_STRIKE) + (BS_RATE - BS_DIVIDEND + 0.5 * x[1] * x[1]) * BS_TIME) / deviation;
            const T_ d2 = d1 - deviation;
            return x[0] * std::exp(-BS_DIVIDEND * BS_TIME) * Cdf(d1) - BS_STRIKE * std::exp(-BS_RATE * BS_TIME) * Cdf(d2);
        }
    };

    Reference_ BlackScholesReference(const Vector_<>& point) {
        const double spot = point[0], vol = point[1], discount = std::exp(-BS_DIVIDEND * BS_TIME), rootTime = std::sqrt(BS_TIME);
        const double deviation = vol * rootTime;
        const double logMoneyness = std::log(spot / BS_STRIKE) + (BS_RATE - BS_DIVIDEND) * BS_TIME;
        const double d1 = logMoneyness / deviation + 0.5 * deviation, d2 = d1 - deviation;
        const double density = std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * std::acos(-1.0));
        const double vega = spot * discount * density * rootTime;
        Matrix_<> hessian(2, 2);
        hessian(0, 0) = discount * density / (spot * deviation);
        hessian(0, 1) = hessian(1, 0) = -discount * density * d2 / vol;
        hessian(1, 1) = vega * d1 * d2 / vol;
        return {discount * (spot * Cdf(d1) - BS_STRIKE * std::exp((BS_DIVIDEND - BS_RATE) * BS_TIME) * Cdf(d2)),
                {discount * Cdf(d1), vega},
                std::move(hessian)};
    }

    class ConditionalBasket_ {
        std::array<bool, BASKET_NODES.size()> linear_{};

    public:
        explicit ConditionalBasket_(const Vector_<>& point) {
            for (size_t i = 0; i < BASKET_NODES.size(); ++i) {
                const double strike =
                    2.0 * BASKET_STRIKE - point[0] * std::exp(BASKET_RATE - 0.5 * point[2] * point[2] + point[2] * BASKET_NODES[i][0]);
                REQUIRE(std::abs(strike) > 1.0, "conditional strike too close to a branch boundary");
                linear_[i] = strike < 0.0;
            }
        }

        template <class T_> T_ operator()(const Vector_<T_>& x) const {
            using std::exp;
            using std::log;
            using std::sqrt;
            const T_ driftA = BASKET_RATE - 0.5 * x[2] * x[2], projection = x[3] * x[4];
            const T_ driftB = BASKET_RATE - 0.5 * projection * projection, deviation = x[3] * sqrt(1.0 - x[4] * x[4]);
            T_ total(0.0);
            for (size_t i = 0; i < BASKET_NODES.size(); ++i) {
                const auto& node = BASKET_NODES[i];
                const T_ strike = 2.0 * BASKET_STRIKE - x[0] * exp(driftA + x[2] * node[0]);
                const T_ forward = x[1] * exp(driftB + projection * node[0]);
                if (linear_[i]) {
                    total += node[1] * (forward - strike);
                } else {
                    const T_ d1 = log(forward / strike) / deviation + 0.5 * deviation;
                    const T_ d2 = d1 - deviation;
                    total += node[1] * (forward * Cdf(d1) - strike * Cdf(d2));
                }
            }
            return 0.5 * std::exp(-BASKET_RATE) * total;
        }
    };

    Reference_ BasketReference() {
        constexpr int width = static_cast<int>(BASKET_GRADIENT.size());
        Matrix_<> hessian(width, width);
        for (int row = 0; row < width; ++row)
            for (int column = 0; column < width; ++column)
                hessian(row, column) = BASKET_HESSIAN[row][column];
        return {BASKET_PRICE, Vector_<>(BASKET_GRADIENT.begin(), BASKET_GRADIENT.end()), std::move(hessian)};
    }

    void Check(double actual, double expected, double* maxError) {
        constexpr double tolerance = 5e-10;
        const double error = std::abs(actual - expected);
        REQUIRE(error <= tolerance * (1.0 + std::abs(expected)),
                "second-order reference mismatch: " + std::to_string(actual) + " vs " + std::to_string(expected));
        *maxError = std::max(*maxError, error);
    }

    template <class R_> void Verify(const R_& result, const Case_& workload, const Reference_& reference, const char* arm) {
        const auto& directions = workload.directions_;
        const auto& owned = result.Directions();
        REQUIRE(result.Point() == workload.point_ && owned.Rows() == directions.Rows() && owned.Cols() == directions.Cols() &&
                    std::equal(owned.begin(), owned.end(), directions.begin()),
                "second-order owned axes changed");
        double pvError = 0.0, gradientError = 0.0, directionalError = 0.0, hvpError = 0.0;
        Check(result.Value(), reference.value_, &pvError);
        for (int col = 0; col < directions.Cols(); ++col)
            Check(result.Gradient()[col], reference.gradient_[col], &gradientError);
        for (int row = 0; row < directions.Rows(); ++row) {
            double directional = 0.0;
            for (int col = 0; col < directions.Cols(); ++col) {
                directional += directions(row, col) * reference.gradient_[col];
                double product = 0.0;
                for (int j = 0; j < directions.Cols(); ++j)
                    product += directions(row, j) * reference.hessian_(col, j);
                Check(result.HessianProducts()(row, col), product, &hvpError);
            }
            Check(result.DirectionalDerivatives()[row], directional, &directionalError);
        }
        std::cout << "verify," << workload.name_ << ',' << arm << ',' << result.Value() << ',' << pvError << ',' << gradientError << ','
                  << directionalError << ',' << hvpError << '\n';
    }

    void PrintWork(const Case_& workload, const char* method, size_t calls, size_t recordings, size_t tangents, size_t reverses) {
        std::cout << "work," << workload.name_ << ',' << method << ',' << calls << ',' << recordings << ',' << tangents << ',' << reverses << '\n';
    }

    void VerifyWork(const Case_& workload, const AAD::SecondOrderExecution_& work) {
        const auto rows = static_cast<size_t>(workload.directions_.Rows());
        REQUIRE(work.callbackEvaluations_ == rows && work.recordings_ == rows && work.reverseSweeps_ == rows, "unexpected pointwise tape work");
        REQUIRE(work.safePathActivations_ == 0, "unexpected pointwise precision replay");
        PrintWork(workload, work.method_.c_str(), work.callbackEvaluations_, work.recordings_, 0, work.reverseSweeps_);
    }

    void VerifyWork(const Case_& workload, const AAD::SharedSecondOrderExecution_& work) {
        const auto rows = static_cast<size_t>(workload.directions_.Rows());
        const auto blocks = rows / 3 + rows % 3;
        REQUIRE(work.callbackEvaluations_ == 1 && work.sharedRecordings_ == 1, "expected one shared recording");
        REQUIRE(work.sharedTangentSweeps_ == blocks && work.sharedReverseSweeps_ == blocks, "unexpected shared sweep count");
        REQUIRE(work.replayDirections_ == 0 && work.pointwiseRecordings_ == 0 && work.pointwiseReverseSweeps_ == 0 &&
                    work.pointwiseSafePathActivations_ == 0,
                "unexpected shared precision replay");
        PrintWork(workload, work.method_.c_str(), work.callbackEvaluations_, work.sharedRecordings_, work.sharedTangentSweeps_,
                  work.sharedReverseSweeps_);
    }

    template <class R_> std::string VerifyDal(const R_& result, const Case_& workload, const Reference_& reference, const char* expectedMethod) {
        const auto& work = result.Execution();
        REQUIRE(work.method_ == expectedMethod, "unexpected second-order DAL method: " + work.method_);
        Verify(result, workload, reference, work.method_.c_str());
        VerifyWork(workload, work);
        return work.method_.c_str();
    }

#if defined(DAL_TAPE_PERF_WITH_XAD)
    constexpr char XAD_METHOD[] = "XADv1.8ForwardOverReverse";

    template <class K_> void VerifyXad(const K_& kernel, XadWorkspace_& workspace, const Case_& workload, const Reference_& reference) {
        size_t calls = 0;
        const XadFunction_ counted = [&](const auto& x) {
            ++calls;
            return kernel(x);
        };
        Verify(workspace.Evaluate(counted, workload.point_, workload.directions_), workload, reference, XAD_METHOD);
        // The adapter records and computes adjoints once per callback.
        REQUIRE(calls == static_cast<size_t>(workload.directions_.Rows()), "unexpected XAD recording count");
        PrintWork(workload, XAD_METHOD, calls, calls, 0, calls);
    }
#endif

    template <class F_> double Time(const F_& evaluate) {
        using Clock_ = std::chrono::steady_clock;
        const auto start = Clock_::now();
        {
            const auto result = evaluate();
            Bench::DoNotOptimize(&result);
        }
        return std::chrono::duration<double, std::nano>(Clock_::now() - start).count();
    }

    double Percentile(const Vector_<>& samples, double fraction) {
        auto sorted = samples;
        std::sort(sorted.begin(), sorted.end());
        return sorted[static_cast<size_t>(std::ceil(fraction * sorted.size())) - 1];
    }

    struct Arm_ {
        std::string method_;
        std::function<double()> time_;
    };

    template <class F_> Arm_ Arm(std::string method, const F_& evaluate) {
        return {std::move(method), [&evaluate] { return Time(evaluate); }};
    }

    template <size_t N_> const std::array<size_t, N_>& Order(size_t sample) {
        if constexpr (N_ == 3) {
            static constexpr std::array<std::array<size_t, 3>, 6> orders{{
                {0, 1, 2},
                {0, 2, 1},
                {1, 0, 2},
                {1, 2, 0},
                {2, 0, 1},
                {2, 1, 0},
            }};
            return orders[sample % orders.size()];
        } else {
            static_assert(N_ == 2);
            static constexpr std::array<std::array<size_t, 2>, 2> orders{{{0, 1}, {1, 0}}};
            return orders[sample % orders.size()];
        }
    }

    void PrintRatio(const char* name, const Arm_& numerator, const Arm_& denominator, const Vector_<>& top, const Vector_<>& bottom) {
        Vector_<> ratios(top.size());
        for (size_t i = 0; i < ratios.size(); ++i)
            ratios[i] = top[i] / bottom[i];
        std::cout << "ratio," << name << ',' << numerator.method_ << ',' << denominator.method_ << ',' << Percentile(ratios, 0.50) << ','
                  << Percentile(ratios, 0.95) << '\n';
    }

    template <size_t N_> void PrintTimings(const char* name, const std::array<Arm_, N_>& arms, const std::array<Vector_<>, N_>& times) {
        for (size_t i = 0; i < times[0].size(); ++i) {
            size_t position = 0;
            for (size_t arm : Order<N_>(i))
                std::cout << "sample," << name << ',' << i + 1 << ',' << ++position << ',' << arms[arm].method_ << ',' << times[arm][i] << '\n';
        }
        for (size_t arm = 0; arm < N_; ++arm)
            std::cout << "summary," << name << ',' << arms[arm].method_ << ',' << Percentile(times[arm], 0.50) << ',' << Percentile(times[arm], 0.95)
                      << '\n';
        if constexpr (N_ == 3) {
            PrintRatio(name, arms[0], arms[2], times[0], times[2]);
            PrintRatio(name, arms[1], arms[2], times[1], times[2]);
        }
        PrintRatio(name, arms[1], arms[0], times[1], times[0]);
    }

    template <size_t N_> void Measure(const char* name, int samples, const std::array<Arm_, N_>& arms) {
        for (int warmup = 0; warmup < 10; ++warmup)
            for (const auto& arm : arms)
                arm.time_();

        std::array<Vector_<>, N_> times;
        for (auto& armTimes : times)
            armTimes.Resize(samples);
        for (int i = 0; i < samples; ++i)
            for (size_t arm : Order<N_>(i))
                times[arm][i] = arms[arm].time_();
        PrintTimings(name, arms, times);
    }

    template <class K_, class O_>
    void Run(const Case_& workload, const K_& kernel, const Reference_& reference, int samples, const O_& optimized, const char* expectedMethod) {
        const AAD::SecondOrderFunction_ dalFunction(kernel);
        const auto pointwise = [&] { return AAD::EvaluateSecondOrder(dalFunction, workload.point_, workload.directions_); };
        const auto optimizedMethod = VerifyDal(optimized(), workload, reference, expectedMethod);
        const auto pointwiseMethod = VerifyDal(pointwise(), workload, reference, "NativePointwiseSecondOrderAAD");
#if defined(DAL_TAPE_PERF_WITH_XAD)
        const XadFunction_ xadFunction(kernel);
        XadWorkspace_ workspace;
        const auto xad = [&] { return workspace.Evaluate(xadFunction, workload.point_, workload.directions_); };
        VerifyXad(kernel, workspace, workload, reference);
        if (samples != 0)
            Measure(workload.name_, samples, std::array{Arm(optimizedMethod, optimized), Arm(pointwiseMethod, pointwise), Arm(XAD_METHOD, xad)});
#else
        if (samples != 0)
            Measure(workload.name_, samples, std::array{Arm(optimizedMethod, optimized), Arm(pointwiseMethod, pointwise)});
#endif
    }

    void RunBlackScholes(int samples) {
        const auto workload = Case("black_scholes", {103.0, 0.24}, {-2.0, 0.5});
        const SpotCallDetail::FixedSpotCall_ call(BS_STRIKE, BS_TIME, BS_RATE, BS_DIVIDEND);
        const auto optimized = [&] { return call.Evaluate(workload.point_, workload.directions_); };
        Run(workload, BlackScholes_{}, BlackScholesReference(workload.point_), samples, optimized, "NativeSpotCallDoubleWeights");
    }

    void RunBasket(int samples) {
        const auto workload = Case("conditional_basket", {100.0, 120.0, 0.20, 0.30, 0.40}, {-2.0, 0.75, 0.20, -0.15, 0.35});
        const ConditionalBasket_ kernel(workload.point_);
        const auto optimized = [&] { return AAD::EvaluateSharedSecondOrder(kernel, workload.point_, workload.directions_); };
        Run(workload, kernel, BasketReference(), samples, optimized, "NativeSharedPrimalSecondOrderAAD");
    }

    int ParseSampleCount(std::string_view count) {
        int samples = 0;
        const auto end = count.data() + count.size();
        const auto converted = std::from_chars(count.data(), end, samples);
        return converted.ec == std::errc{} && converted.ptr == end && samples > 0 ? samples : -1;
    }

    int ParseSamples(int argc, char** argv) {
        if (argc == 1)
            return 200;
        if (argc == 2 && std::string_view(argv[1]) == "--verify-only")
            return 0;
        if (argc != 3 || std::string_view(argv[1]) != "--samples")
            return -1;
        return ParseSampleCount(argv[2]);
    }
} // namespace

int RunSecondOrderGreeksBenchmarks(int argc, char** argv) {
    const int samples = ParseSamples(argc, argv);
    if (samples < 0)
        return 2;

    std::cout << std::setprecision(17) << "# verify,case,method,pv,pv_abs_error,gradient_max_abs_error,directional_max_abs_error,hvp_max_abs_error\n"
              << "# work,case,method,callbacks,recordings,tangent_sweeps,reverse_sweeps\n"
              << "# sample,case,pair,position,method,ns\n"
              << "# summary,case,method,p50_ns,p95_ns\n"
              << "# ratio,case,numerator,denominator,p50,p95\n";
    RunBlackScholes(samples);
    RunBasket(samples);
    return 0;
}
