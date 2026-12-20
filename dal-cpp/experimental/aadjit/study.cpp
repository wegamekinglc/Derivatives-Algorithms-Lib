#include <array>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <omp.h>
#include <sched.h>
#include <string_view>

#if defined(STUDY_AADET)
#include "aadet.hpp"
using Engine_ = Dal::JitStudy::Aadet_;
#elif defined(STUDY_JIT)
#include "jit.hpp"
using Engine_ = Dal::JitStudy::Jit_;
#else
#include "baseline.hpp"
using Engine_ = Dal::JitStudy::Adept_;
#endif

namespace {
    struct alignas(64) Worker_ {
        Dal::JitStudy::Result_ result_{};
        Dal::JitStudy::Memory_ memory_{};
        int cpu_ = -1;
    };

    using Clock_ = std::chrono::steady_clock;
    double Nanoseconds(Clock_::time_point start, Clock_::time_point end) { return std::chrono::duration<double, std::nano>(end - start).count(); }

    size_t Parse(std::string_view text, size_t maximum) {
        size_t value = 0;
        const auto end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value);
        if (result.ec != std::errc{} || result.ptr != end || value == 0 || value > maximum)
            throw std::invalid_argument("Invalid workload size");
        return value;
    }

    size_t PeakRssKiB() {
        std::ifstream status("/proc/self/status");
        std::string field;
        size_t value;
        while (status >> field) {
            if (field == "VmHWM:" && status >> value)
                return value;
            std::getline(status, field);
        }
        throw std::runtime_error("VmHWM missing from /proc/self/status");
    }

    Dal::JitStudy::Result_ Combine(const std::vector<Worker_>& state) {
        Dal::JitStudy::Result_ sum{};
        for (const auto& entry : state)
            for (size_t j = 0; j < sum.size(); ++j)
                sum[j] += entry.result_[j];
        return Dal::JitStudy::Mean(sum, state.size());
    }

#ifndef STUDY_JIT
    void SumMemory(const std::vector<Worker_>& state, Dal::JitStudy::Memory_* memory) {
        for (const auto& entry : state) {
            memory->used_ += entry.memory_.used_;
            memory->reserved_ += entry.memory_.reserved_;
        }
    }
#endif

    void PrintCpus(const std::vector<Worker_>& state) {
        for (size_t i = 0; i < state.size(); ++i)
            std::cout << (i ? "," : "") << state[i].cpu_;
    }

    void PrintValues(const Dal::JitStudy::Result_& first, const Dal::JitStudy::Result_& sums, size_t repeats) {
        for (size_t i = 0; i < first.size(); ++i) {
            const double mean = sums[i] / repeats;
            if (!std::isfinite(first[i]) || !std::isfinite(mean) || std::abs(mean - first[i]) > 1e-10 * std::max(1.0, std::abs(first[i])))
                throw std::runtime_error("Warm and first executions differ");
            std::cout << (i ? "," : "") << first[i];
        }
        std::cout << "]}\n";
    }

    std::array<size_t, 3> Arguments(int argc, char** argv) {
        if (argc != 3 && argc != 4)
            throw std::invalid_argument("Expected steps, paths and an optional worker count");
        const size_t steps = Parse(argv[1], 252);
        const size_t paths = Parse(argv[2], 8388608 / steps);
        const size_t workers = argc == 4 ? Parse(argv[3], 256) : 1;
        return {steps, paths, workers};
    }
} // namespace

int main(int argc, char** argv) try {
    using namespace Dal::JitStudy;
    const auto args = Arguments(argc, argv);
    const size_t steps = args[0], paths = args[1], workers = args[2];
    const auto shocks = NormalBatches(paths, steps, workers);
    const size_t repeats = std::max<size_t>(1, 1048576 / (paths * steps));
    std::vector<Worker_> state(workers);
    size_t actualWorkers = 0;
    Result_ first{}, sums{};
    Clock_::time_point ready, end, finish;
    Memory_ memory{};
    double emitNs = 0.0;
    size_t objectBytes = sizeof(Engine_);
    const auto start = Clock_::now();
#ifdef STUDY_JIT
    Engine_ engine(steps, workers);
    emitNs = engine.EmitNs();
#endif
#pragma omp parallel num_threads(workers) if (workers > 1)
    {
        const size_t worker = omp_get_thread_num();
        auto& local = state[worker];
        local.cpu_ = sched_getcpu();
#ifdef STUDY_JIT
        const auto evaluate = [&] { return engine.Evaluate(MARKET, shocks[worker], worker); };
#else
        Engine_ engine(steps);
        const auto evaluate = [&] { return engine.Evaluate(MARKET, shocks[worker]); };
#endif
#pragma omp barrier
#pragma omp master
        {
            actualWorkers = omp_get_num_threads();
            ready = Clock_::now();
        }
        for (size_t r = 0; r <= repeats; ++r) {
#pragma omp barrier
            local.result_ = evaluate();
#pragma omp barrier
#pragma omp master
            {
                const auto mean = Combine(state);
                if (r == 0) {
                    first = mean;
                    end = Clock_::now();
                } else {
                    for (size_t j = 0; j < sums.size(); ++j)
                        sums[j] += mean[j];
                }
            }
        }
#pragma omp master
        finish = Clock_::now();
#pragma omp barrier
#ifndef STUDY_JIT
        local.memory_ = engine.Memory();
#endif
    }
    if (actualWorkers != workers)
        throw std::runtime_error("OpenMP did not supply the requested workers");
#ifdef STUDY_JIT
    memory = engine.Memory();
#else
    objectBytes *= workers;
    SumMemory(state, &memory);
#endif
    const double warmNs = Nanoseconds(end, finish) / repeats;
    std::cout << "{\"threads\":" << workers << ",\"cpus\":[";
    PrintCpus(state);
    std::cout << std::setprecision(17) << "],\"steps\":" << steps << ",\"paths\":" << paths << ",\"repeats\":" << repeats
              << ",\"setup_ns\":" << Nanoseconds(start, ready) << ",\"emit_ns\":" << emitNs << ",\"cold_ns\":" << Nanoseconds(start, end)
              << ",\"warm_ns\":" << warmNs << ",\"peak_rss_kib\":" << PeakRssKiB() << ",\"used_bytes\":" << memory.used_
              << ",\"reserved_bytes\":" << memory.reserved_ << ",\"code_bytes\":" << memory.code_ << ",\"object_bytes\":" << objectBytes
              << ",\"result\":[";
    PrintValues(first, sums, repeats);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
