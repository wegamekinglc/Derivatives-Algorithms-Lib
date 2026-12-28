#pragma once

#include <cstddef>
#include <vector>

#include <dal/string/strings.hpp>
#include <dal/utilities/detail/scopedthreadobserver.hpp>

namespace Dal::Script {
    struct AadExecution_ {
        String_ engine_;
        String_ fallback_;
        size_t codeBytes_ = 0;
        size_t workspaceBytesPerWorker_ = 0;
        double compileSeconds_ = 0.0;
        bool cacheHit_ = false;
        String_ isa_;
        size_t lanes_ = 0;
        size_t forwardSpills_ = 0;
        size_t reverseSpills_ = 0;
        bool planReused_ = false;

        [[nodiscard]] bool WholePath() const { return codeBytes_ != 0 && fallback_.empty(); }
        [[nodiscard]] String_ Backend() const {
            if (WholePath())
                return "JIT";
            if (engine_ == "JIT")
                return "JIT_SWEEP";
            return engine_.empty() ? String_("DOUBLE") : engine_;
        }
    };

    struct JitDiagnostic_ {
        String_ phase_;
        AadExecution_ execution_;
    };

    using JitDiagnostics_ = std::vector<JitDiagnostic_>;

    namespace Detail {
        JitDiagnostics_*& JitDiagnosticSink();
        [[nodiscard]] String_ SweepEngine(size_t width = 1);
        void ReportJit(const char* phase, const AadExecution_& execution);
    } // namespace Detail

    // Collect dispatch decisions on this thread, including training and policy revaluation.
    using ScopedJitDiagnostics_ = Dal::Detail::ScopedThreadObserver_<JitDiagnostics_, &Detail::JitDiagnosticSink>;
} // namespace Dal::Script
