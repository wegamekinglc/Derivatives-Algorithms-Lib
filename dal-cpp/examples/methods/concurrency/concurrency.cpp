//
// Created by wegamekinglc on 22-10-27.
//

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/operators.hpp>
#include <dal/math/specialfunctions.hpp>
#include <dal/platform/initall.hpp>
#include <dal/platform/platform.hpp>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    double LongRunningTask(size_t n1, size_t n2) {
        double acc = 0.0;
        for (size_t i = n1; i < n2; ++i) {
            const double x = static_cast<double>(i + 1);
            acc += NCDF(1.0 / (std::log(x) + 1.0001), true);
        }
        return acc;
    }
} // namespace

int main() {
    Dal::RegisterAll_::Init();

    constexpr size_t n = 200000000;
    constexpr size_t nPacks = 100;
    const size_t subN = n / nPacks;

    Examples::ScopedClock_ clock;
    const double serialSum = LongRunningTask(0, n);
    const double serialMs = clock.ElapsedMs();

    ThreadPool_* pool = ThreadPool_::GetInstance();
    const size_t nThreads = pool->NumThreads();
    std::vector<double> partials(nPacks, 0.0);

    clock.Reset();
    std::vector<TaskHandle_> futures;
    futures.reserve(nPacks);
    for (size_t k = 0; k < nPacks; ++k) {
        const size_t n1 = k * subN;
        const size_t n2 = (k + 1) * subN;
        futures.push_back(pool->SpawnTask([n1, n2, k, &partials]() {
            partials[k] = LongRunningTask(n1, n2);
            return true;
        }));
    }
    for (auto& future : futures)
        pool->ActiveWait(future);
    const double parallelMs = clock.ElapsedMs();

    double parallelSum = 0.0;
    for (double p : partials)
        parallelSum += p;
    REQUIRE(std::abs(serialSum - parallelSum) <= 1e-6 * std::abs(serialSum), "Serial and parallel sums differ");

    Examples::Table_ table("ThreadPool concurrency benchmark (" + std::to_string(n) + " NCDF evaluations)",
                           {Examples::LeftCol("Mode", 20), Examples::RightCol("Threads", 8), Examples::RightCol("Checksum", 18),
                            Examples::RightCol("Elapsed (ms)", 14), Examples::RightCol("Speedup", 10)});
    table.AddRow({"Single-threaded", "1", Examples::FmtFixed(serialSum, 4), Examples::FmtMs(serialMs), "1.00x"});
    table.AddRow({"Multi-threaded", std::to_string(nThreads), Examples::FmtFixed(parallelSum, 4), Examples::FmtMs(parallelMs),
                  Examples::FmtSpeedup(serialMs / parallelMs)});
    table.Print(std::cout, true);
    return 0;
}
