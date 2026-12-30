//
// Created by wegam on 2023/6/25.
//

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/math/aad/detail/jit.hpp>
#include <dal/platform/initall.hpp>
#include <dal/storage/globals.hpp>
#include <dal-public/src/global.hpp>

namespace Dal {
    void InitGlobalData(int nThreads) {
        RegisterAll_::Init(nThreads);
    }

    void SetEvaluationDate(const Date_& d) {
        Global::Dates_::SetEvaluationDate(d);
    }

    Date_ GetEvaluationDate() {
        return Global::Dates_::EvaluationDate();
    }

    bool IsEvaluationDateMutationAvailable() {
        XGLOBAL::ValuationMutationGuard_ probe(std::try_to_lock);
        return probe.OwnsLock();
    }

    bool JitAvailable() { return AAD::Jit::Available(); }

    bool JitAvx512Available() { return AAD::Jit::Avx512Available(); }

    JitKernelCacheStats_ JitKernelCacheStats() {
        const auto stats = AAD::Jit::KernelCacheStats();
        return {stats.entries_, stats.codeBytes_, stats.maxEntries_, stats.maxCodeBytes_, stats.hits_, stats.misses_, stats.evictions_};
    }

    void ConfigureJitKernelCache(size_t maxEntries, size_t maxCodeBytes) { AAD::Jit::ConfigureKernelCache(maxEntries, maxCodeBytes); }

    void ClearJitKernelCache(bool resetStats) { AAD::Jit::ClearKernelCache(resetStats); }

    JitExecutionStats_ JitExecutionStats() {
        const auto stats = AAD::Jit::KernelExecutionStats();
        JitExecutionStats_ out{stats.hits_, stats.fallbacks_, stats.compilations_, stats.totalCompileSeconds_, {}};
        for (const auto& [reason, count] : stats.fallbacksByReason_)
            out.fallbacksByReason_[String_(reason)] = count;
        return out;
    }

    void ResetJitExecutionStats() { AAD::Jit::ResetKernelExecutionStats(); }
} // namespace Dal
