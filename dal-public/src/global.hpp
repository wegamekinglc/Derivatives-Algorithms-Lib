//
// Created by wegam on 2022/11/20.
//

#pragma once

#include <cstddef>
#include <map>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal {
    struct JitKernelCacheStats_ {
        size_t entries_ = 0;
        size_t codeBytes_ = 0;
        size_t maxEntries_ = 0;
        size_t maxCodeBytes_ = 0;
        size_t hits_ = 0;
        size_t misses_ = 0;
        size_t evictions_ = 0;
    };

    struct JitExecutionStats_ {
        size_t hits_ = 0;
        size_t fallbacks_ = 0;
        size_t compilations_ = 0;
        double totalCompileSeconds_ = 0.0;
        std::map<String_, size_t> fallbacksByReason_;
    };

    void InitGlobalData(int nThreads = 0);
    void SetEvaluationDate(const Date_& d);
    Date_ GetEvaluationDate();
    bool IsEvaluationDateMutationAvailable();

    [[nodiscard]] bool JitAvailable();
    [[nodiscard]] bool JitAvx512Available();
    [[nodiscard]] JitKernelCacheStats_ JitKernelCacheStats();
    void ConfigureJitKernelCache(size_t maxEntries, size_t maxCodeBytes);
    void ClearJitKernelCache(bool resetStats = true);
    [[nodiscard]] JitExecutionStats_ JitExecutionStats();
    void ResetJitExecutionStats();
} // namespace Dal
