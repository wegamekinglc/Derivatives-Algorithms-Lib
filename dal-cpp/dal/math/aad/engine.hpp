#pragma once

#include <cstddef>
#include <dal/string/strings.hpp>

namespace Dal::AAD {
    [[nodiscard]] String_ CurrentEngine();
    void SetDefaultEngine(const String_& engine);
    [[nodiscard]] bool JitAvailable();

    struct EngineSelection_ {
        bool jit_;
    };
    [[nodiscard]] EngineSelection_ CaptureEngine();

    class EngineScope_ {
        int previous_;

    public:
        explicit EngineScope_(const String_& engine);
        explicit EngineScope_(EngineSelection_ selection) noexcept;
        ~EngineScope_();
        EngineScope_(const EngineScope_&) = delete;
        EngineScope_& operator=(const EngineScope_&) = delete;
    };

    // Per calling thread. Counts nonempty reverse windows, including those separated by callbacks.
    struct SweepStatistics_ {
        size_t jit_ = 0;
        size_t aadet_ = 0;
        size_t codeBytes_ = 0;
        double compileSeconds_ = 0;
    };
    [[nodiscard]] SweepStatistics_ SweepStatistics();
} // namespace Dal::AAD
