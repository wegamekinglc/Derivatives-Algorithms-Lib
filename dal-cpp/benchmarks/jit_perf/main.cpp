#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>

#include <dal/currency/init.hpp>
#include <dal/curve/detail/swapgraph.hpp>
#include <dal/indice/parser/init.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/simulation.hpp>
#include <dal/time/calendars/init.hpp>

#include "jitcases.hpp"
#include "tasks.hpp"

namespace {
    using namespace Dal;
    using Clock_ = std::chrono::steady_clock;

    size_t PeakKiB() {
        std::ifstream file("/proc/self/status");
        std::string key;
        size_t peak;
        while (file >> key) {
            if (key == "VmHWM:" && file >> peak)
                return peak;
            std::getline(file, key);
        }
        return 0;
    }

    struct Measurement_ {
        Script::SimResults_ result_;
        double cold_, warm_;
        size_t rss_;
    };

    void Compare(const Script::SimResults_& left, const Script::SimResults_& right, size_t paths) {
        REQUIRE(left.names_ == right.names_ && left.risks_.size() == right.risks_.size(), "Mismatched risk axis");
        REQUIRE(std::abs(left.aggregated_ - right.aggregated_) <= 1e-9 * paths, "JIT price mismatch");
        for (size_t i = 0; i < left.risks_.size(); ++i)
            REQUIRE(std::abs(left.risks_[i] - right.risks_[i]) <= 1e-8, "JIT risk mismatch for " + left.names_[i]);
    }

    void CheckSweeps(const String_& engine, const AAD::SweepStatistics_& statistics, size_t repeats) {
        const auto after = AAD::SweepStatistics();
        const auto jit = after.jit_ - statistics.jit_;
        const auto aadet = after.aadet_ - statistics.aadet_;
        REQUIRE(engine == "JIT" ? jit > repeats && !aadet : aadet > repeats && !jit, "Wrong or missing reverse kernel");
    }

    void CheckGraph(const String_& engine, const Tape::SwapGraphStatistics_& graph, size_t repeats) {
        const auto counts = Tape::SwapGraphStatistics();
        const auto builds = counts.builds_ - graph.builds_;
        REQUIRE(engine == "JIT" ? builds == repeats + 1 && counts.evaluations_ - graph.evaluations_ > builds : builds == 0,
                "Unexpected swap graph reuse");
    }

    size_t RepeatCount(bool curve, size_t size) { return curve ? 5 : std::clamp<size_t>(262144 / size, 3, 128); }

    Measurement_ RunTask(std::string_view name, const String_& engine, size_t size) {
        const bool curve = name == "curve";
        const auto spec = curve ? JitCases::SwapCurve() : CurveCalibrationSpec_{};
        size_t retainedBytes = 0;
        const auto run = [&] { return curve ? JitCases::Calibrate(spec) : JitCases::Derivatives(name, size, &retainedBytes); };
        const auto statistics = AAD::SweepStatistics();
        const auto graph = Tape::SwapGraphStatistics();
        const auto start = Clock_::now();
        auto output = run();
        const auto ready = Clock_::now();
        const auto compiled = AAD::SweepStatistics();
        const size_t repeats = RepeatCount(curve, size);
        double warm = 0;
        for (size_t i = 0; i < repeats; ++i) {
            const auto before = Clock_::now();
            const auto next = run();
            warm += std::chrono::duration<double>(Clock_::now() - before).count();
            REQUIRE(next == output, "Unstable derivative output");
        }
        CheckSweeps(engine, statistics, repeats);
        if (curve)
            CheckGraph(engine, graph, repeats);
        Script::SimResults_ result({});
        result.risks_ = std::move(output);
        result.aad_.engine_ = engine;
        result.aad_.codeBytes_ = compiled.codeBytes_ - statistics.codeBytes_;
        result.aad_.compileSeconds_ = compiled.compileSeconds_ - statistics.compileSeconds_;
        const auto width = JitCases::GradientWidth(name);
        if (width)
            JitCases::CheckGradient(result.risks_, size, width);
        if (curve || width)
            retainedBytes = AAD::MeasureTape(*AAD::Tape()).capacityBytes_;
        result.aad_.workspaceBytesPerWorker_ = retainedBytes;
        return {std::move(result), std::chrono::duration<double>(ready - start).count(), warm / repeats, PeakKiB()};
    }

    Measurement_ Run(std::string_view name, const String_& engine, size_t paths) {
        const AAD::EngineScope_ selected(engine);
        if (std::find(JitCases::TASKS.begin(), JitCases::TASKS.end(), name) != JitCases::TASKS.end())
            return RunTask(name, engine, paths);
        const auto settings = JitCases::Settings(engine, name);
        const auto model = JitCases::Model(name);
        const auto product = JitCases::Product(name);
        const auto valuation = JitCases::Valuation();
        const auto run = [&] { return Script::MCSimulation<AAD::Number_>(product, model, paths, valuation, settings); };
        const auto start = Clock_::now();
        auto first = run();
        const auto ready = Clock_::now();
        REQUIRE(first.aad_.engine_ == engine && first.aad_.fallback_.empty(),
                "Unexpected AAD engine for " + String_(std::string(name)) + " " + first.aad_.fallback_);
        REQUIRE((first.aad_.codeBytes_ != 0) == (engine == "JIT"), "Expected compiled path for JIT");
        const size_t repeats = std::max<size_t>(2, 8192 / paths);
        double warm = 0.0;
        for (size_t i = 0; i < repeats; ++i) {
            const auto before = Clock_::now();
            const auto next = run();
            warm += std::chrono::duration<double>(Clock_::now() - before).count();
            REQUIRE(next.aad_.engine_ == engine && (engine != "JIT" || next.aad_.cacheHit_), "Expected reuse by selected engine");
            Compare(first, next, paths);
        }
        return {std::move(first), std::chrono::duration<double>(ready - start).count(), warm / repeats, PeakKiB()};
    }

    void Print(std::string_view name, size_t paths, const Measurement_& measurement) {
        const auto& value = measurement.result_;
        const auto& info = value.aad_;
        std::cout << std::setprecision(17) << "{\"case\":\"" << name << "\",\"engine\":\"" << info.engine_.c_str() << "\",\"paths\":" << paths
                  << ",\"threads\":" << ThreadPool_::GetInstance()->NumThreads() << ",\"cold_ms\":" << measurement.cold_ * 1e3
                  << ",\"warm_ms\":" << measurement.warm_ * 1e3 << ",\"compile_us\":" << info.compileSeconds_ * 1e6
                  << ",\"code_bytes\":" << info.codeBytes_ << ",\"worker_bytes\":" << info.workspaceBytesPerWorker_
                  << ",\"peak_kib\":" << measurement.rss_ << ",\"result\":[" << value.aggregated_ / paths;
        for (double risk : value.risks_)
            std::cout << "," << risk;
        std::cout << "]}\n";
    }

    int RunSingle(char** argv) {
        const std::string_view text(argv[3]);
        size_t paths = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), paths);
        REQUIRE(parsed.ec == std::errc() && parsed.ptr == text.data() + text.size() && paths > 0 && paths <= 1048576, "Expected 1 to 1048576 paths");
        const String_ engine(argv[2]);
        Script::ValidateAadEngine(engine);
        if (engine == "JIT" && !Script::JitAvailable())
            return 77;
        Print(argv[1], paths, Run(argv[1], engine, paths));
        return 0;
    }
} // namespace

int main(int argc, char** argv) try {
    using namespace Dal;
    std::vector<std::string_view> cases(JitCases::NAMES.begin(), JitCases::NAMES.end());
    cases.insert(cases.end(), JitCases::RATE_NAMES.begin(), JitCases::RATE_NAMES.end());
    cases.insert(cases.end(), JitCases::TASKS.begin(), JitCases::TASKS.end());
    if (argc == 2 && std::string_view(argv[1]) == "--list") {
        for (auto name : cases)
            std::cout << name << '\n';
        return 0;
    }
    Calendars_::Init();
    CcyFacts_::Init();
    IndexParsers_::Init();
    if (argc == 4) {
        return RunSingle(argv);
    }
    REQUIRE(argc == 1, "Expected [product JIT|AADET paths] or --list");
    if (!Script::JitAvailable()) {
        std::cout << "Skipping JIT comparison on this host\n";
        return 0;
    }
    constexpr size_t PATHS = 16384;
    for (const auto name : cases) {
        const auto native = Run(name, "AADET", PATHS);
        const auto jit = Run(name, "JIT", PATHS);
        Compare(native.result_, jit.result_, PATHS);
        std::cout << name << "  AADET " << native.warm_ * 1e3 << " ms  JIT " << jit.warm_ * 1e3 << " ms  speedup " << native.warm_ / jit.warm_
                  << "x\n";
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
