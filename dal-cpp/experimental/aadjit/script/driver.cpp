#include <charconv>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>

#include <dal/concurrency/threadpool.hpp>
#include <dal/storage/globals.hpp>

#ifdef EXTENDED_MC
#include "../extended/contract.hpp"
#else
#include "contract.hpp"
#endif

namespace {
    using Clock_ = std::chrono::steady_clock;

    double Ns(Clock_::time_point a, Clock_::time_point b) { return std::chrono::duration<double, std::nano>(b - a).count(); }

    size_t PeakKiB() {
        std::ifstream status("/proc/self/status");
        std::string key;
        size_t peak;
        while (status >> key) {
            if (key == "VmHWM:" && status >> peak)
                return peak;
            std::getline(status, key);
        }
        THROW("Expected Linux process high-water mark");
    }

    size_t ParsePaths(std::string_view text) {
        size_t paths = 0;
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, paths);
        REQUIRE(parsed.ec == std::errc{} && parsed.ptr == end && paths > 0 && paths <= 1048576, "Invalid path count");
        return paths;
    }

    void CheckMean(const Dal::JitStudy::Result_& mean, const Dal::JitStudy::Result_& cold) {
        for (size_t k = 0; k < mean.size(); ++k)
            REQUIRE(std::isfinite(mean[k]) && std::isfinite(cold[k]) && std::abs(mean[k] - cold[k]) <= 1e-10 * std::max(1.0, std::abs(cold[k])),
                    "Inconsistent first and warm valuations");
    }
    void PrintValues(const Dal::JitStudy::Result_& cold) {
        for (size_t i = 0; i < cold.size(); ++i)
            std::cout << (i ? "," : "") << cold[i];
        std::cout << "]}\n";
    }
} // namespace

int main(int argc, char** argv) try {
    using namespace Dal;
    using namespace Dal::JitStudy;
#ifdef EXTENDED_MC
    using namespace Dal::JitStudy::Extended;
#else
    using namespace Dal::JitStudy::Mc;
#endif
    if (argc == 2 && std::string_view(argv[1]) == "--list") {
        for (const auto name : PRODUCTS)
            std::cout << name << '\n';
        return 0;
    }
    REQUIRE(argc == 3, "Expected product and total paths");
    const std::string_view name(argv[1]);
    const auto paths = ParsePaths(argv[2]);
    const auto date = XGLOBAL::SetEvaluationDateInScope(Date_(2024, 1, 2));
    auto* pool = ThreadPool_::GetInstance();
    const size_t workers = pool->NumThreads();
    const auto start = Clock_::now();
    const Contract_ contract(name);
    const auto compiled = Clock_::now();
#ifdef EXTENDED_MC
    const auto engine = MC_FACTORY(contract, contract.inputs_, workers);
    const double training = contract.trainNs_;
#else
    const auto engine = MC_FACTORY(contract, MARKET, workers);
    const double training = 0.0;
#endif
    const auto ready = Clock_::now();
    const auto cold = Request(engine, paths);
    const auto first = Clock_::now();
    const size_t repeats = std::max<size_t>(1, 32768 / (paths * contract.steps_));
    Result_ sum{};
    for (size_t i = 0; i < repeats; ++i) {
        const auto result = Request(engine, paths);
        for (size_t k = 0; k < sum.size(); ++k)
            sum[k] += result[k];
    }
    const auto finish = Clock_::now();
    const auto mean = Mean(sum, repeats);
    CheckMean(mean, cold);
    std::cout << std::setprecision(17) << "{\"product\":\"" << name << "\",\"threads\":" << workers << ",\"paths\":" << paths
              << ",\"steps\":" << contract.steps_ << ",\"repeats\":" << repeats << ",\"script_ns\":" << Ns(start, compiled)
              << ",\"training_ns\":" << training << ",\"prepare_ns\":" << Ns(compiled, ready) << ",\"emit_ns\":" << engine.emitNs_
              << ",\"cold_ns\":" << Ns(start, first) << ",\"warm_ns\":" << Ns(first, finish) / repeats << ",\"peak_rss_kib\":" << PeakKiB()
              << ",\"code_bytes\":" << engine.jitMemory_.code_ << ",\"used_bytes\":" << engine.jitMemory_.used_ << ",\"result\":[";
    PrintValues(cold);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
