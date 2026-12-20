#include <atomic>
#include <cstdlib>
#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::AAD {
    namespace {
        thread_local int overrideEngine = -1;

        bool ParseEngine(const String_& name) {
            REQUIRE(name == "JIT" || name == "AADET", "Unknown AAD engine, expected JIT or AADET");
            return name == "JIT";
        }

        std::atomic<bool>& DefaultJit() {
            static std::atomic<bool> jit([] {
                const auto* name = std::getenv("DAL_AAD_ENGINE");
                return !name || !*name || ParseEngine(name);
            }());
            return jit;
        }
    } // namespace

    EngineSelection_ CaptureEngine() { return {overrideEngine < 0 ? DefaultJit().load(std::memory_order_relaxed) : overrideEngine != 0}; }

    String_ CurrentEngine() { return CaptureEngine().jit_ ? "JIT" : "AADET"; }
    void SetDefaultEngine(const String_& engine) { DefaultJit().store(ParseEngine(engine), std::memory_order_relaxed); }
    bool JitAvailable() { return Jit::Available(); }

    EngineScope_::EngineScope_(const String_& engine) : EngineScope_(EngineSelection_{ParseEngine(engine)}) {}
    EngineScope_::EngineScope_(EngineSelection_ selection) noexcept : previous_(overrideEngine) { overrideEngine = selection.jit_; }
    EngineScope_::~EngineScope_() { overrideEngine = previous_; }
} // namespace Dal::AAD
