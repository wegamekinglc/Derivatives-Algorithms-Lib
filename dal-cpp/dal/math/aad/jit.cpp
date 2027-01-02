#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>

#ifdef DAL_AAD_JIT_X64
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <xbyak/xbyak.h>
#endif

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/specialfunctions.hpp>
#include <dal/platform/consts.hpp>

#if defined(_MSC_VER) && !defined(__clang__)
#define DAL_JIT_TARGET_AVX2
#else
#define DAL_JIT_TARGET_AVX2 __attribute__((target("avx2")))
#endif

namespace Dal::AAD::Jit {
    namespace {
        class ExecutionTelemetry_ {
            std::mutex mutex_;
            ExecutionStats_ stats_;

        public:
            static ExecutionTelemetry_& Instance() {
                static ExecutionTelemetry_ telemetry;
                return telemetry;
            }

            void RecordHit() {
                std::lock_guard<std::mutex> lock(mutex_);
                ++stats_.hits_;
            }

            void RecordFallback(const char* reason) {
                std::lock_guard<std::mutex> lock(mutex_);
                ++stats_.fallbacks_;
                const std::string key = (reason && reason[0] != '\0') ? std::string(reason) : std::string("unknown");
                ++stats_.fallbacksByReason_[key];
            }

            void RecordCompile(double seconds) {
                std::lock_guard<std::mutex> lock(mutex_);
                ++stats_.compilations_;
                stats_.totalCompileSeconds_ += seconds;
            }

            [[nodiscard]] ExecutionStats_ Stats() {
                std::lock_guard<std::mutex> lock(mutex_);
                return stats_;
            }

            void Reset() {
                std::lock_guard<std::mutex> lock(mutex_);
                stats_ = {};
            }
        };
    } // namespace

    void RecordExecutionHit() { ExecutionTelemetry_::Instance().RecordHit(); }
    void RecordExecutionFallback(const char* reason) { ExecutionTelemetry_::Instance().RecordFallback(reason); }
    ExecutionStats_ KernelExecutionStats() { return ExecutionTelemetry_::Instance().Stats(); }
    void ResetKernelExecutionStats() { ExecutionTelemetry_::Instance().Reset(); }

#ifdef DAL_AAD_JIT_X64
    namespace {
        enum class Arity_ : std::uint8_t { ZERO, UNARY, BINARY, TERNARY };

        constexpr double NEG_TWO_OVER_SQRT_PI = -1.12837916709551257390;

        bool IsCmpOp(Op_ op) { return op >= Op_::CMP_LT && op <= Op_::CMP_NE; }
        bool IsMaskOp(Op_ op) { return IsCmpOp(op) || op == Op_::MASK_AND || op == Op_::MASK_OR || op == Op_::MASK_NOT; }
        bool IsStubUnaryOp(Op_ op) { return op == Op_::EXP || op == Op_::LOG || op == Op_::NCDF || op == Op_::NPDF || op == Op_::ERFC; }
        bool IsStubBinaryOp(Op_ op) { return op == Op_::POW; }
        bool IsInlineUnaryOp(Op_ op) { return op == Op_::NEG || op == Op_::SQRT || op == Op_::ABS || op == Op_::MASK_NOT; }
        bool IsExtremumOp(Op_ op) { return op == Op_::MAX || op == Op_::MIN; }
        bool IsCommutativeOp(Op_ op) { return op == Op_::ADD || op == Op_::MUL || op == Op_::MASK_AND || op == Op_::MASK_OR; }

        Arity_ OpArity(Op_ op) {
            if (op == Op_::CONSTANT || op == Op_::PARAM)
                return Arity_::ZERO;
            if (op == Op_::SELECT)
                return Arity_::TERNARY;
            if (IsStubUnaryOp(op) || IsInlineUnaryOp(op))
                return Arity_::UNARY;
            return Arity_::BINARY;
        }

        int CmpPredicate(Op_ op) {
            switch (op) {
            case Op_::CMP_LT:
                return _CMP_LT_OQ;
            case Op_::CMP_LE:
                return _CMP_LE_OQ;
            case Op_::CMP_GT:
                return _CMP_GT_OQ;
            case Op_::CMP_GE:
                return _CMP_GE_OQ;
            case Op_::CMP_EQ:
                return _CMP_EQ_OQ;
            case Op_::CMP_NE:
                return _CMP_NEQ_UQ;
            default:
                throw Unsupported_{"Invalid JIT comparison"};
            }
        }

#ifdef _MSC_VER
        struct CpuFeatures_ {
            bool avx2_ = false;
            bool fma_ = false;
            bool avx512_ = false;
        };

        CpuFeatures_ DetectCpuFeatures() {
            int info[4];
            __cpuid(info, 1);
            if ((info[2] & 0x18000000) != 0x18000000)
                return {};
            const std::uint64_t xcr0 = _xgetbv(0);
            if ((xcr0 & 0x6) != 0x6)
                return {};
            const bool fma = (info[2] & 0x1000) != 0;
            __cpuidex(info, 7, 0);
            const bool avx2 = (info[1] & 0x20) != 0;
            const bool osZmm = (xcr0 & 0xE6) == 0xE6;
            const bool avx512Bits = (static_cast<std::uint32_t>(info[1]) & 0x80030000U) == 0x80030000U;
            return {avx2, fma, avx2 && fma && osZmm && avx512Bits};
        }

        const CpuFeatures_& Features() {
            static const CpuFeatures_ features = DetectCpuFeatures();
            return features;
        }

        bool HasAvx2() { return Features().avx2_; }
        bool HasFma() { return Features().fma_; }
        bool HasAvx512() { return Features().avx512_; }
#else
        bool HasAvx2() {
            static const bool supported = __builtin_cpu_supports("avx2");
            return supported;
        }

        bool HasFma() {
            static const bool supported = __builtin_cpu_supports("fma");
            return supported;
        }

        bool HasAvx512() {
            static const bool supported = __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512dq") &&
                                          __builtin_cpu_supports("avx512vl") && __builtin_cpu_supports("fma");
            return supported;
        }
#endif

        Isa_ ResolveConfiguredIsa() {
            const char* env = std::getenv("DAL_JIT_ISA");
            if (env && *env) {
                const std::string_view mode(env);
                if (mode == "AVX2" || mode == "avx2")
                    return Isa_::AVX2;
            }
            return HasAvx512() ? Isa_::AVX512 : Isa_::AVX2;
        }

        DAL_JIT_TARGET_AVX2 __m256d NonFinite(__m256d value) {
            const auto magnitude = _mm256_andnot_pd(_mm256_set1_pd(-0.0), value);
            return _mm256_cmp_pd(magnitude, _mm256_set1_pd(std::numeric_limits<double>::infinity()), _CMP_NLT_UQ);
        }

        struct Lookup2DRuntime_ {
            size_t baseSlot_ = 0;
            size_t scalarBasePack_ = 0;
            size_t adjBaseSlot_ = 0;
            size_t rows_ = 0;
            size_t cols_ = 0;
            std::vector<double> xs_;
            std::vector<double> invDx_;
            std::vector<double> ts_;
            std::vector<double> invDt_;
            bool uniformX_ = false;
            bool exactUniformX_ = false;
            bool uniformT_ = false;
            double x0_ = 0.0;
            double invUniformDx_ = 0.0;
            double t0_ = 0.0;
            double invUniformDt_ = 0.0;

            static void DetectUniform(const std::vector<double>& grid, bool* uniform, double* g0, double* invStep, bool* exact = nullptr) {
                if (grid.size() < 2)
                    return;
                const double step = (grid.back() - grid.front()) / static_cast<double>(grid.size() - 1);
                bool ok = step > 0.0;
                bool strict = ok;
                const double tol = 1e-11 * std::max(1.0, std::abs(step));
                const double strictTol = 1e-13 * std::max(1.0, std::abs(step));
                for (size_t i = 1; ok && i < grid.size(); ++i) {
                    ok = std::abs((grid[i] - grid[i - 1]) - step) <= tol;
                    if (strict)
                        strict = std::abs((grid[i] - grid.front()) - static_cast<double>(i) * step) <= strictTol;
                }
                if (ok) {
                    *uniform = true;
                    *g0 = grid.front();
                    *invStep = 1.0 / step;
                    if (exact)
                        *exact = strict;
                }
            }

            static Lookup2DRuntime_ Build(const Table2D_& t) {
                Lookup2DRuntime_ rt;
                rt.baseSlot_ = t.baseSlot_;
                rt.rows_ = t.rows_;
                rt.cols_ = t.cols_;
                rt.xs_ = t.xs_;
                rt.xs_.resize(t.rows_ + 8, std::numeric_limits<double>::infinity());
                rt.ts_ = t.ts_;
                rt.invDx_.resize(t.rows_ > 1 ? t.rows_ - 1 : 0);
                for (size_t i = 0; i + 1 < t.rows_; ++i)
                    rt.invDx_[i] = 1.0 / (t.xs_[i + 1] - t.xs_[i]);
                rt.invDt_.resize(t.cols_ > 1 ? t.cols_ - 1 : 0);
                for (size_t j = 0; j + 1 < t.cols_; ++j)
                    rt.invDt_[j] = 1.0 / (t.ts_[j + 1] - t.ts_[j]);
                DetectUniform(t.xs_, &rt.uniformX_, &rt.x0_, &rt.invUniformDx_, &rt.exactUniformX_);
                DetectUniform(t.ts_, &rt.uniformT_, &rt.t0_, &rt.invUniformDt_);
                return rt;
            }
        };

        size_t FindLowerUniform(const double* grid, size_t n, double value, double g0, double invStep) noexcept {
            const double pos = (value - g0) * invStep;
            size_t lo = pos <= 0.0 ? 0 : static_cast<size_t>(pos);
            if (lo + 1 >= n)
                lo = n - 2;
            while (lo + 2 < n && grid[lo + 1] <= value)
                ++lo;
            while (lo > 0 && grid[lo] > value)
                --lo;
            return lo;
        }

        size_t FindLowerBinary(const double* grid, size_t n, double value) noexcept {
            size_t lo = 0, hi = n - 1;
            while (lo + 1 < hi) {
                const size_t mid = (lo + hi) >> 1;
                const bool goRight = grid[mid] <= value;
                lo = goRight ? mid : lo;
                hi = goRight ? hi : mid;
            }
            return lo;
        }

        size_t FindLower(const double* grid, size_t n, double value, bool uniform, double g0, double invStep) noexcept {
            return uniform ? FindLowerUniform(grid, n, value, g0, invStep) : FindLowerBinary(grid, n, value);
        }

        void ResolveTimeBracket(const Lookup2DRuntime_& rt, double t, size_t* loCol, size_t* hiCol, double* wt) noexcept {
            const size_t cols = rt.cols_;
            const double* ts = rt.ts_.data();
            if (cols == 1 || t <= ts[0]) {
                *loCol = 0;
                *hiCol = 0;
                *wt = 0.0;
                return;
            }
            if (t >= ts[cols - 1]) {
                *loCol = cols - 1;
                *hiCol = cols - 1;
                *wt = 0.0;
                return;
            }
            const size_t lo = FindLower(ts, cols, t, rt.uniformT_, rt.t0_, rt.invUniformDt_);
            *loCol = lo;
            *hiCol = lo + 1;
            *wt = (t - ts[lo]) * rt.invDt_[lo];
        }

        // Fast-path SIMD+FMA math stubs clobber only reg 0..5 (and k1/k2 on AVX-512) and RAX; reg 6..N-1 stay live.
        template <bool AVX512_> class VectorMathStubs_ final : private Xbyak::CodeGenerator {
            using VReg = std::conditional_t<AVX512_, Xbyak::Zmm, Xbyak::Ymm>;
            static constexpr size_t LANES = AVX512_ ? 8 : 4;
            static constexpr size_t PACK_BYTES = LANES * sizeof(double);
            static constexpr int NUM_VREGS = AVX512_ ? 32 : 16;
            static constexpr int FULL_MASK = AVX512_ ? 255 : 15;
            static VReg V(int r) { return VReg(r); }
            size_t expOffset_ = 0;
            size_t logOffset_ = 0;
            size_t exp2Offset_ = 0;
            size_t log2Offset_ = 0;
            size_t ncdfOffset_ = 0;
            size_t npdfOffset_ = 0;
            size_t erfcOffset_ = 0;
            size_t powOffset_ = 0;
            size_t libmExpOffset_ = 0;
            size_t libmLogOffset_ = 0;
            size_t libmPowOffset_ = 0;
            Xbyak::Label ncdfLabel_;

            [[nodiscard]] std::uintptr_t Base() const { return reinterpret_cast<std::uintptr_t>(getCode<const std::uint8_t*>()); }

            static std::uintptr_t ElementaryAddress(Op_ op, bool compared) {
                static const VectorMathStubs_ stubs{&VectorMathStubs_::EmitExp, &VectorMathStubs_::EmitLog};
                if (op == Op_::EXP)
                    return stubs.Base() + (compared ? stubs.libmExpOffset_ : stubs.expOffset_);
                return stubs.Base() + (compared ? stubs.libmLogOffset_ : stubs.logOffset_);
            }

            void CallElementary(Op_ op) {
                mov(rax, ElementaryAddress(op, false));
                call(rax);
            }

            static constexpr std::uint8_t FPCLASS_NONFINITE = 0x99U;      // QNaN | +Inf | -Inf | SNaN
            static constexpr std::uint8_t FPCLASS_NOT_POS_NORMAL = 0xFFU; // anything outside finite positive normal [DBL_MIN, DBL_MAX]
            static constexpr std::uint8_t FPCLASS_NAN = 0x81U;            // QNaN | SNaN
            static constexpr std::uint8_t FPCLASS_NEG_FINITE = 0x40U;     // finite negative (< 0, excludes -0.0)

            Xbyak::Address ConstOp(const Xbyak::Label& label) const {
                if constexpr (AVX512_)
                    return ptr_b[rip + label];
                else
                    return ptr[rip + label];
            }

            void LoadConst(const VReg& dst, const Xbyak::Label& label) {
                if constexpr (AVX512_)
                    vbroadcastsd(dst, ptr[rip + label]);
                else
                    vmovapd(dst, ptr[rip + label]);
            }

            void EmitVec(Xbyak::Label* label, std::uint64_t bits) {
                if constexpr (AVX512_) {
                    align(8);
                    L(*label);
                    dq(bits);
                    return;
                }
                align(static_cast<int>(PACK_BYTES));
                L(*label);
                for (size_t i = 0; i < LANES; ++i)
                    dq(bits);
            }

            void EmitVecDouble(Xbyak::Label* label, double value) {
                std::uint64_t bits;
                std::memcpy(&bits, &value, sizeof(bits));
                EmitVec(label, bits);
            }

            void EmitSlowFallbackAvx512(Op_ op) {
                // On entry rsp % 16 == 8; 1768B = 32B shadow + 64B lane buf + 26*64B (zmm6..31) + 8B align.
                sub(rsp, 1768);
                vmovupd(ptr[rsp + 32], V(0));
                for (int r = 6; r < NUM_VREGS; ++r)
                    vmovupd(ptr[rsp + 96 + (r - 6) * 64], V(r));
#ifdef _WIN32
                lea(rcx, ptr[rsp + 32]);
#else
                lea(rdi, ptr[rsp + 32]);
#endif
                mov(rax, UnaryAddress8(op));
                vzeroupper();
                call(rax);
                vmovupd(V(0), ptr[rsp + 32]);
                for (int r = 6; r < NUM_VREGS; ++r)
                    vmovupd(V(r), ptr[rsp + 96 + (r - 6) * 64]);
                add(rsp, 1768);
                ret();
            }

            void EmitSlowFallback(Op_ op) {
                if constexpr (AVX512_) {
                    EmitSlowFallbackAvx512(op);
                    return;
                }
#ifdef _WIN32
                // On entry rsp % 16 == 8; 392B gives 16B alignment, 32B shadow space, 32B lane buffer, and 320B for ymm6..15.
                sub(rsp, 392);
                vmovupd(ptr[rsp + 32], ymm0);
                for (int r = 6; r < 16; ++r)
                    vmovupd(ptr[rsp + 64 + (r - 6) * 32], Xbyak::Ymm(r));
                lea(rcx, ptr[rsp + 32]);
                mov(rax, UnaryAddress(op));
                vzeroupper();
                call(rax);
                vmovupd(ymm0, ptr[rsp + 32]);
                for (int r = 6; r < 16; ++r)
                    vmovupd(Xbyak::Ymm(r), ptr[rsp + 64 + (r - 6) * 32]);
                add(rsp, 392);
#else
                // On entry rsp % 16 == 8; reserve 328 bytes so rsp is 16-byte aligned and ymm6..15 fit in 320 bytes.
                sub(rsp, 328);
                for (int r = 6; r < 16; ++r)
                    vmovupd(ptr[rsp + (r - 6) * 32], Xbyak::Ymm(r));
                mov(rax, UnaryAddress(op));
                call(rax);
                for (int r = 6; r < 16; ++r)
                    vmovupd(Xbyak::Ymm(r), ptr[rsp + (r - 6) * 32]);
                add(rsp, 328);
#endif
                ret();
            }

            void EmitSlowBinaryFallbackAvx512(Op_ op) {
                // On entry rsp % 16 == 8; 1832B = 32B shadow + 128B lane bufs + 26*64B (zmm6..31) + 8B align.
                sub(rsp, 1832);
                vmovupd(ptr[rsp + 32], V(0));
                vmovupd(ptr[rsp + 96], V(1));
                for (int r = 6; r < NUM_VREGS; ++r)
                    vmovupd(ptr[rsp + 160 + (r - 6) * 64], V(r));
#ifdef _WIN32
                lea(rcx, ptr[rsp + 32]);
                lea(rdx, ptr[rsp + 96]);
#else
                lea(rdi, ptr[rsp + 32]);
                lea(rsi, ptr[rsp + 96]);
#endif
                mov(rax, BinaryAddress8(op));
                vzeroupper();
                call(rax);
                vmovupd(V(0), ptr[rsp + 32]);
                for (int r = 6; r < NUM_VREGS; ++r)
                    vmovupd(V(r), ptr[rsp + 160 + (r - 6) * 64]);
                add(rsp, 1832);
                ret();
            }

            void EmitSlowBinaryFallback(Op_ op) {
                if constexpr (AVX512_) {
                    EmitSlowBinaryFallbackAvx512(op);
                    return;
                }
#ifdef _WIN32
                // On entry rsp % 16 == 8; 424B gives 16B alignment, 32B shadow, 64B lane buffers, and 320B for ymm6..15.
                sub(rsp, 424);
                vmovupd(ptr[rsp + 32], ymm0);
                vmovupd(ptr[rsp + 64], ymm1);
                for (int r = 6; r < 16; ++r)
                    vmovupd(ptr[rsp + 96 + (r - 6) * 32], Xbyak::Ymm(r));
                lea(rcx, ptr[rsp + 32]);
                lea(rdx, ptr[rsp + 64]);
                mov(rax, BinaryAddress(op));
                vzeroupper();
                call(rax);
                vmovupd(ymm0, ptr[rsp + 32]);
                for (int r = 6; r < 16; ++r)
                    vmovupd(Xbyak::Ymm(r), ptr[rsp + 96 + (r - 6) * 32]);
                add(rsp, 424);
#else
                sub(rsp, 328);
                for (int r = 6; r < 16; ++r)
                    vmovupd(ptr[rsp + (r - 6) * 32], Xbyak::Ymm(r));
                mov(rax, BinaryAddress(op));
                call(rax);
                for (int r = 6; r < 16; ++r)
                    vmovupd(Xbyak::Ymm(r), ptr[rsp + (r - 6) * 32]);
                add(rsp, 328);
#endif
                ret();
            }

            template <class Op2_> void EmitJumpIfNotAllCmp(const VReg& a, const Op2_& b, int pred, const VReg& tmp, const Xbyak::Label& slow) {
                if constexpr (AVX512_) {
                    vcmppd(k1, a, b, pred);
                    kortestb(k1, k1);
                    jnc(slow, T_NEAR);
                } else {
                    vcmppd(tmp, a, b, pred);
                    vmovmskpd(eax, tmp);
                    cmp(eax, FULL_MASK);
                    jne(slow, T_NEAR);
                }
            }

            // A one-ulp approximation error can flip a hard comparison. Let it call the scalar path directly.
            size_t EmitLibmEntry() {
                const size_t offset = getSize();
                endbr64();
                return offset;
            }

            void EmitExp(bool fma) {
                align(32);
                expOffset_ = getSize();
                endbr64();
                if (!fma) {
                    libmExpOffset_ = expOffset_;
                    EmitSlowFallback(Op_::EXP);
                    return;
                }
                Xbyak::Label slow;
                Xbyak::Label cAbsMask, cMax, cInvLn2, cShift, cLn2Hi, cLn2Lo, cOne;
                Xbyak::Label c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13;

                vandpd(V(1), V(0), ConstOp(cAbsMask));
                EmitJumpIfNotAllCmp(V(1), ConstOp(cMax), _CMP_LE_OQ, V(1), slow);

                LoadConst(V(1), cShift);
                vfmadd231pd(V(1), V(0), ConstOp(cInvLn2));
                vpsllq(V(5), V(1), 52);
                vsubpd(V(1), V(1), ConstOp(cShift));
                vfnmadd231pd(V(0), V(1), ConstOp(cLn2Hi));
                vfnmadd231pd(V(0), V(1), ConstOp(cLn2Lo));

                vmulpd(V(1), V(0), V(0));
                LoadConst(V(2), c12);
                LoadConst(V(3), c13);
                vfmadd213pd(V(2), V(1), ConstOp(c10));
                vfmadd213pd(V(3), V(1), ConstOp(c11));
                vfmadd213pd(V(2), V(1), ConstOp(c8));
                vfmadd213pd(V(3), V(1), ConstOp(c9));
                vfmadd213pd(V(2), V(1), ConstOp(c6));
                vfmadd213pd(V(3), V(1), ConstOp(c7));
                vfmadd213pd(V(2), V(1), ConstOp(c4));
                vfmadd213pd(V(3), V(1), ConstOp(c5));
                vfmadd213pd(V(2), V(1), ConstOp(c2));
                vfmadd213pd(V(3), V(1), ConstOp(c3));
                vfmadd231pd(V(2), V(3), V(0));
                vfmadd213pd(V(2), V(1), V(0));
                vaddpd(V(0), V(2), ConstOp(cOne));
                vmulpd(V(0), V(0), V(5));
                ret();

                L(slow);
                libmExpOffset_ = EmitLibmEntry();
                EmitSlowFallback(Op_::EXP);

                EmitVec(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVecDouble(&cMax, 700.0);
                EmitVecDouble(&cInvLn2, 1.44269504088896340736);
                EmitVecDouble(&cShift, 6755399441056767.0);
                EmitVecDouble(&cLn2Hi, 0x1.62e42fefa39efp-1);
                EmitVecDouble(&cLn2Lo, 0x1.abc9e3b39803fp-56);
                EmitVecDouble(&cOne, 1.0);
                EmitVecDouble(&c2, 1.0 / 2.0);
                EmitVecDouble(&c3, 1.0 / 6.0);
                EmitVecDouble(&c4, 1.0 / 24.0);
                EmitVecDouble(&c5, 1.0 / 120.0);
                EmitVecDouble(&c6, 1.0 / 720.0);
                EmitVecDouble(&c7, 1.0 / 5040.0);
                EmitVecDouble(&c8, 1.0 / 40320.0);
                EmitVecDouble(&c9, 1.0 / 362880.0);
                EmitVecDouble(&c10, 1.0 / 3628800.0);
                EmitVecDouble(&c11, 1.0 / 39916800.0);
                EmitVecDouble(&c12, 1.0 / 479001600.0);
                EmitVecDouble(&c13, 1.0 / 6227020800.0);
            }

            void EmitLog(bool fma) {
                align(32);
                logOffset_ = getSize();
                endbr64();
                if (!fma) {
                    libmLogOffset_ = logOffset_;
                    EmitSlowFallback(Op_::LOG);
                    return;
                }
                Xbyak::Label slow;
                Xbyak::Label cDblMin, cDblMax, cAdd, cTwo52, cBiasF, cMantMask, cOffset, cOne, cLn2Hi, cLn2Lo;
                Xbyak::Label c3, c5, c7, c9, c11, c13, c15, c17, c19;

                if constexpr (AVX512_) {
                    vfpclasspd(k1, V(0), FPCLASS_NOT_POS_NORMAL);
                    kortestb(k1, k1);
                    jnz(slow, T_NEAR);
                } else {
                    vcmppd(V(1), V(0), ptr[rip + cDblMin], _CMP_GE_OQ);
                    vcmppd(V(2), V(0), ptr[rip + cDblMax], _CMP_LE_OQ);
                    vandpd(V(1), V(1), V(2));
                    vmovmskpd(eax, V(1));
                    cmp(eax, FULL_MASK);
                    jne(slow, T_NEAR);
                }

                vpaddq(V(1), V(0), ConstOp(cAdd));
                vpsrlq(V(5), V(1), 52);
                if constexpr (AVX512_)
                    vporq(V(5), V(5), ConstOp(cTwo52));
                else
                    vpor(V(5), V(5), ptr[rip + cTwo52]);
                vsubpd(V(5), V(5), ConstOp(cBiasF));
                if constexpr (AVX512_)
                    vpandq(V(1), V(1), ConstOp(cMantMask));
                else
                    vpand(V(1), V(1), ptr[rip + cMantMask]);
                vpaddq(V(1), V(1), ConstOp(cOffset));
                vsubpd(V(2), V(1), ConstOp(cOne));
                vaddpd(V(1), V(1), ConstOp(cOne));
                vdivpd(V(0), V(2), V(1));
                vmulpd(V(1), V(0), V(0));
                vmulpd(V(4), V(1), V(1));

                LoadConst(V(2), c19);
                LoadConst(V(3), c17);
                vfmadd213pd(V(2), V(4), ConstOp(c15));
                vfmadd213pd(V(3), V(4), ConstOp(c13));
                vfmadd213pd(V(2), V(4), ConstOp(c11));
                vfmadd213pd(V(3), V(4), ConstOp(c9));
                vfmadd213pd(V(2), V(4), ConstOp(c7));
                vfmadd213pd(V(3), V(4), ConstOp(c5));
                vfmadd213pd(V(2), V(4), ConstOp(c3));
                vfmadd231pd(V(2), V(3), V(1));

                vmulpd(V(1), V(0), V(1));
                vmulpd(V(2), V(1), V(2));
                vfmadd231pd(V(2), V(5), ConstOp(cLn2Lo));
                vaddpd(V(0), V(0), V(0));
                vaddpd(V(0), V(0), V(2));
                vfmadd231pd(V(0), V(5), ConstOp(cLn2Hi));
                ret();

                L(slow);
                libmLogOffset_ = EmitLibmEntry();
                EmitSlowFallback(Op_::LOG);

                if constexpr (!AVX512_) {
                    EmitVecDouble(&cDblMin, std::numeric_limits<double>::min());
                    EmitVecDouble(&cDblMax, std::numeric_limits<double>::max());
                }
                EmitVec(&cAdd, 0x00095f619980c433ULL);
                EmitVec(&cTwo52, 0x4330000000000000ULL);
                EmitVecDouble(&cBiasF, 4503599627371519.0);
                EmitVec(&cMantMask, 0x000fffffffffffffULL);
                EmitVec(&cOffset, 0x3fe6a09e667f3bcdULL);
                EmitVecDouble(&cOne, 1.0);
                EmitVecDouble(&cLn2Hi, 0x1.62e42fefa39efp-1);
                EmitVecDouble(&cLn2Lo, 0x1.abc9e3b39803fp-56);
                EmitVecDouble(&c3, 2.0 / 3.0);
                EmitVecDouble(&c5, 2.0 / 5.0);
                EmitVecDouble(&c7, 2.0 / 7.0);
                EmitVecDouble(&c9, 2.0 / 9.0);
                EmitVecDouble(&c11, 2.0 / 11.0);
                EmitVecDouble(&c13, 2.0 / 13.0);
                EmitVecDouble(&c15, 2.0 / 15.0);
                EmitVecDouble(&c17, 2.0 / 17.0);
                EmitVecDouble(&c19, 2.0 / 19.0);
            }

            void EmitNcdf(bool fma) {
                align(32);
                ncdfOffset_ = getSize();
                L(ncdfLabel_);
                endbr64();
                if (!fma) {
                    EmitSlowFallback(Op_::NCDF);
                    return;
                }
                Xbyak::Label slow, cAbsMask, cMax, cNegHalf, cOne;
                Xbyak::Label p0, p1, p2, p3, p4, p5, p6;
                Xbyak::Label q0, q1, q2, q3, q4, q5, q6, q7;

                vandpd(V(1), V(0), ConstOp(cAbsMask));
                EmitJumpIfNotAllCmp(V(1), ConstOp(cMax), _CMP_LE_OQ, V(2), slow);

                // Save x and z in a 16-byte aligned frame across the exponential call.
                constexpr int frameBytes = static_cast<int>(2 * PACK_BYTES + 8);
                sub(rsp, frameBytes);
                vmovupd(ptr[rsp], V(0));
                vmovupd(ptr[rsp + static_cast<int>(PACK_BYTES)], V(1));
                vmulpd(V(0), V(1), V(1));
                vmulpd(V(0), V(0), ConstOp(cNegHalf));
                CallElementary(Op_::EXP);

                vmovupd(V(4), ptr[rsp + static_cast<int>(PACK_BYTES)]);
                LoadConst(V(1), p6);
                LoadConst(V(2), q7);
                vfmadd213pd(V(1), V(4), ConstOp(p5));
                vfmadd213pd(V(2), V(4), ConstOp(q6));
                vfmadd213pd(V(1), V(4), ConstOp(p4));
                vfmadd213pd(V(2), V(4), ConstOp(q5));
                vfmadd213pd(V(1), V(4), ConstOp(p3));
                vfmadd213pd(V(2), V(4), ConstOp(q4));
                vfmadd213pd(V(1), V(4), ConstOp(p2));
                vfmadd213pd(V(2), V(4), ConstOp(q3));
                vfmadd213pd(V(1), V(4), ConstOp(p1));
                vfmadd213pd(V(2), V(4), ConstOp(q2));
                vfmadd213pd(V(1), V(4), ConstOp(p0));
                vfmadd213pd(V(2), V(4), ConstOp(q1));
                vfmadd213pd(V(2), V(4), ConstOp(q0));

                vdivpd(V(1), V(1), V(2));
                vmulpd(V(1), V(1), V(0));
                LoadConst(V(2), cOne);
                vsubpd(V(2), V(2), V(1));
                vmovupd(V(3), ptr[rsp]);
                if constexpr (AVX512_) {
                    vfpclasspd(k1, V(3), FPCLASS_NEG_FINITE);
                    vblendmpd(V(0) | k1, V(2), V(1));
                } else {
                    vxorpd(V(4), V(4), V(4));
                    vcmppd(V(3), V(3), V(4), _CMP_GE_OQ);
                    vblendvpd(V(0), V(1), V(2), V(3));
                }
                add(rsp, frameBytes);
                ret();

                L(slow);
                EmitSlowFallback(Op_::NCDF);

                EmitVec(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVecDouble(&cMax, 7.0710678118654755);
                EmitVecDouble(&cNegHalf, -0.5);
                EmitVecDouble(&cOne, 1.0);
                // Hart (1968) 5666 rational approximation for NCDF(-|x|).
                EmitVecDouble(&p0, 220.2068679123761);
                EmitVecDouble(&p1, 221.2135961699311);
                EmitVecDouble(&p2, 112.0792914978709);
                EmitVecDouble(&p3, 33.91286607838300);
                EmitVecDouble(&p4, 6.373962203531650);
                EmitVecDouble(&p5, 0.7003830644436881);
                EmitVecDouble(&p6, 0.03526249659989109);
                EmitVecDouble(&q0, 440.4137358247522);
                EmitVecDouble(&q1, 793.8265125199484);
                EmitVecDouble(&q2, 637.3336333788311);
                EmitVecDouble(&q3, 296.5642487796737);
                EmitVecDouble(&q4, 86.78073220294608);
                EmitVecDouble(&q5, 16.06417757920695);
                EmitVecDouble(&q6, 1.755667163182642);
                EmitVecDouble(&q7, 0.08838834764831844);
            }

            void EmitNpdf(bool fma) {
                align(32);
                npdfOffset_ = getSize();
                endbr64();
                if (!fma) {
                    EmitSlowFallback(Op_::NPDF);
                    return;
                }
                Xbyak::Label slow, cAbsMask, cTen, cNegHalf, cInvSqrt2Pi;
                // Match Dal::NPDF: 0 outside [-10, 10], NaN propagates via slow fallback.
                if constexpr (AVX512_) {
                    vfpclasspd(k1, V(0), FPCLASS_NAN);
                    kortestb(k1, k1);
                    jnz(slow, T_NEAR);
                    vandpd(V(1), V(0), ConstOp(cAbsMask));
                    vcmppd(k1, V(1), ConstOp(cTen), _CMP_LE_OQ);
                    vmovapd(V(0) | k1 | T_z, V(0));
                    kmovb(eax, k1);
                    sub(rsp, 8);
                    mov(dword[rsp], eax);
                    vmulpd(V(0), V(0), V(0));
                    vmulpd(V(0), V(0), ConstOp(cNegHalf));
                    CallElementary(Op_::EXP);
                    vmulpd(V(0), V(0), ConstOp(cInvSqrt2Pi));
                    mov(eax, dword[rsp]);
                    kmovb(k1, eax);
                    vmovapd(V(0) | k1 | T_z, V(0));
                    add(rsp, 8);
                    ret();
                } else {
                    EmitJumpIfNotAllCmp(V(0), V(0), _CMP_ORD_Q, V(3), slow);
                    vandpd(V(1), V(0), ptr[rip + cAbsMask]);
                    vcmppd(V(2), V(1), ptr[rip + cTen], _CMP_LE_OQ);
                    vandpd(V(0), V(0), V(2));
                    constexpr int frameBytes = static_cast<int>(PACK_BYTES + 8);
                    sub(rsp, frameBytes);
                    vmovupd(ptr[rsp], V(2));
                    vmulpd(V(0), V(0), V(0));
                    vmulpd(V(0), V(0), ptr[rip + cNegHalf]);
                    CallElementary(Op_::EXP);
                    vmulpd(V(0), V(0), ptr[rip + cInvSqrt2Pi]);
                    vmovupd(V(2), ptr[rsp]);
                    vandpd(V(0), V(0), V(2));
                    add(rsp, frameBytes);
                    ret();
                }

                L(slow);
                EmitSlowFallback(Op_::NPDF);

                EmitVec(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVecDouble(&cTen, 10.0);
                EmitVecDouble(&cNegHalf, -0.5);
                EmitVecDouble(&cInvSqrt2Pi, 1.0 / M_SQRT_2_PI);
            }

            void EmitErfc(bool fma) {
                align(32);
                erfcOffset_ = getSize();
                endbr64();
                if (!fma) {
                    EmitSlowFallback(Op_::ERFC);
                    return;
                }
                Xbyak::Label slow, cAbsMask, cMax, cNegSqrt2;
                vandpd(V(1), V(0), ConstOp(cAbsMask));
                EmitJumpIfNotAllCmp(V(1), ConstOp(cMax), _CMP_LE_OQ, V(1), slow);

                sub(rsp, 8);
                vmulpd(V(0), V(0), ConstOp(cNegSqrt2));
                call(ncdfLabel_);
                vaddpd(V(0), V(0), V(0));
                add(rsp, 8);
                ret();

                L(slow);
                EmitSlowFallback(Op_::ERFC);

                EmitVec(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVecDouble(&cMax, 5.0);
                EmitVecDouble(&cNegSqrt2, -M_SQRT_2);
            }

            void EmitPow(bool fma) {
                align(32);
                powOffset_ = getSize();
                endbr64();
                if (!fma) {
                    libmPowOffset_ = powOffset_;
                    EmitSlowBinaryFallback(Op_::POW);
                    return;
                }
                Xbyak::Label slow, cAbsMask, cDblMin, cDblMax;
                if constexpr (AVX512_) {
                    vfpclasspd(k1, V(0), FPCLASS_NOT_POS_NORMAL);
                    vfpclasspd(k2, V(1), FPCLASS_NONFINITE);
                    kortestb(k1, k2);
                    jnz(slow, T_NEAR);
                } else {
                    vcmppd(V(2), V(0), ptr[rip + cDblMin], _CMP_GE_OQ);
                    vcmppd(V(3), V(0), ptr[rip + cDblMax], _CMP_LE_OQ);
                    vandpd(V(2), V(2), V(3));
                    vandpd(V(3), V(1), ptr[rip + cAbsMask]);
                    vcmppd(V(3), V(3), ptr[rip + cDblMax], _CMP_LE_OQ);
                    vandpd(V(2), V(2), V(3));
                    vmovmskpd(eax, V(2));
                    cmp(eax, FULL_MASK);
                    jne(slow, T_NEAR);
                }

                constexpr int frameBytes = static_cast<int>(PACK_BYTES + 8);
                sub(rsp, frameBytes);
                vmovupd(ptr[rsp], V(1));
                CallElementary(Op_::LOG);
                vmovupd(V(1), ptr[rsp]);
                vmulpd(V(0), V(0), V(1));
                CallElementary(Op_::EXP);
                add(rsp, frameBytes);
                ret();

                L(slow);
                libmPowOffset_ = EmitLibmEntry();
                EmitSlowBinaryFallback(Op_::POW);

                if constexpr (!AVX512_) {
                    EmitVec(&cAbsMask, 0x7fffffffffffffffULL);
                    EmitVecDouble(&cDblMin, std::numeric_limits<double>::min());
                    EmitVecDouble(&cDblMax, std::numeric_limits<double>::max());
                }
            }

            void EmitDualSlowFallback(Op_ op) {
                constexpr int frameBytes = static_cast<int>(PACK_BYTES + 8);
                sub(rsp, frameBytes);
                vmovupd(ptr[rsp], V(1));
                CallElementary(op);
                vmovupd(V(1), ptr[rsp]);
                vmovupd(ptr[rsp], V(0));
                vmovapd(V(0), V(1));
                CallElementary(op);
                vmovapd(V(1), V(0));
                vmovupd(V(0), ptr[rsp]);
                add(rsp, frameBytes);
                ret();
            }

            void EmitDualExpRangeCheck(const Xbyak::Label& cAbsMask, const Xbyak::Label& cMax, const Xbyak::Label& slow) {
                vandpd(V(2), V(0), ConstOp(cAbsMask));
                vandpd(V(3), V(1), ConstOp(cAbsMask));
                if constexpr (AVX512_) {
                    vcmppd(k1, V(2), ConstOp(cMax), _CMP_LE_OQ);
                    vcmppd(k1 | k1, V(3), ConstOp(cMax), _CMP_LE_OQ);
                    kortestb(k1, k1);
                    jnc(slow, T_NEAR);
                } else {
                    vcmppd(V(2), V(2), ptr[rip + cMax], _CMP_LE_OQ);
                    vcmppd(V(3), V(3), ptr[rip + cMax], _CMP_LE_OQ);
                    vandpd(V(2), V(2), V(3));
                    vmovmskpd(eax, V(2));
                    cmp(eax, FULL_MASK);
                    jne(slow, T_NEAR);
                }
            }

            void EmitExp2(bool fma) {
                // Dual-pack exp: inputs/outputs (V(0), V(1)), clobbers V(0..9) + RAX, preserves V(10..N-1).
                align(32);
                exp2Offset_ = getSize();
                endbr64();
                if (!fma) {
                    EmitDualSlowFallback(Op_::EXP);
                    return;
                }
                Xbyak::Label slow;
                Xbyak::Label cAbsMask, cMax, cInvLn2, cShift, cLn2Hi, cLn2Lo, cOne;
                Xbyak::Label c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13;
                EmitDualExpRangeCheck(cAbsMask, cMax, slow);

                LoadConst(V(2), cShift);
                vmovapd(V(3), V(2));
                vfmadd231pd(V(2), V(0), ConstOp(cInvLn2));
                vfmadd231pd(V(3), V(1), ConstOp(cInvLn2));
                vpsllq(V(8), V(2), 52);
                vpsllq(V(9), V(3), 52);
                vsubpd(V(2), V(2), ConstOp(cShift));
                vsubpd(V(3), V(3), ConstOp(cShift));
                vfnmadd231pd(V(0), V(2), ConstOp(cLn2Hi));
                vfnmadd231pd(V(1), V(3), ConstOp(cLn2Hi));
                vfnmadd231pd(V(0), V(2), ConstOp(cLn2Lo));
                vfnmadd231pd(V(1), V(3), ConstOp(cLn2Lo));

                vmulpd(V(2), V(0), V(0));
                vmulpd(V(3), V(1), V(1));
                LoadConst(V(4), c12);
                LoadConst(V(5), c13);
                vmovapd(V(6), V(4));
                vmovapd(V(7), V(5));
                const std::array<std::pair<const Xbyak::Label*, const Xbyak::Label*>, 5> coefs{{
                    {&c10, &c11},
                    {&c8, &c9},
                    {&c6, &c7},
                    {&c4, &c5},
                    {&c2, &c3},
                }};
                for (const auto& [ce, co] : coefs) {
                    vfmadd213pd(V(4), V(2), ConstOp(*ce));
                    vfmadd213pd(V(5), V(2), ConstOp(*co));
                    vfmadd213pd(V(6), V(3), ConstOp(*ce));
                    vfmadd213pd(V(7), V(3), ConstOp(*co));
                }
                vfmadd231pd(V(4), V(5), V(0));
                vfmadd231pd(V(6), V(7), V(1));
                vfmadd213pd(V(4), V(2), V(0));
                vfmadd213pd(V(6), V(3), V(1));
                vaddpd(V(0), V(4), ConstOp(cOne));
                vaddpd(V(1), V(6), ConstOp(cOne));
                vmulpd(V(0), V(0), V(8));
                vmulpd(V(1), V(1), V(9));
                ret();

                L(slow);
                EmitDualSlowFallback(Op_::EXP);

                EmitVec(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVecDouble(&cMax, 700.0);
                EmitVecDouble(&cInvLn2, 1.44269504088896340736);
                EmitVecDouble(&cShift, 6755399441056767.0);
                EmitVecDouble(&cLn2Hi, 0x1.62e42fefa39efp-1);
                EmitVecDouble(&cLn2Lo, 0x1.abc9e3b39803fp-56);
                EmitVecDouble(&cOne, 1.0);
                EmitVecDouble(&c2, 1.0 / 2.0);
                EmitVecDouble(&c3, 1.0 / 6.0);
                EmitVecDouble(&c4, 1.0 / 24.0);
                EmitVecDouble(&c5, 1.0 / 120.0);
                EmitVecDouble(&c6, 1.0 / 720.0);
                EmitVecDouble(&c7, 1.0 / 5040.0);
                EmitVecDouble(&c8, 1.0 / 40320.0);
                EmitVecDouble(&c9, 1.0 / 362880.0);
                EmitVecDouble(&c10, 1.0 / 3628800.0);
                EmitVecDouble(&c11, 1.0 / 39916800.0);
                EmitVecDouble(&c12, 1.0 / 479001600.0);
                EmitVecDouble(&c13, 1.0 / 6227020800.0);
            }

            void EmitDualLogRangeCheck(const Xbyak::Label& cDblMin, const Xbyak::Label& cDblMax, const Xbyak::Label& slow) {
                if constexpr (AVX512_) {
                    vfpclasspd(k1, V(0), FPCLASS_NOT_POS_NORMAL);
                    vfpclasspd(k2, V(1), FPCLASS_NOT_POS_NORMAL);
                    kortestb(k1, k2);
                    jnz(slow, T_NEAR);
                } else {
                    vcmppd(V(2), V(0), ptr[rip + cDblMin], _CMP_GE_OQ);
                    vcmppd(V(3), V(0), ptr[rip + cDblMax], _CMP_LE_OQ);
                    vandpd(V(2), V(2), V(3));
                    vcmppd(V(3), V(1), ptr[rip + cDblMin], _CMP_GE_OQ);
                    vandpd(V(2), V(2), V(3));
                    vcmppd(V(3), V(1), ptr[rip + cDblMax], _CMP_LE_OQ);
                    vandpd(V(2), V(2), V(3));
                    vmovmskpd(eax, V(2));
                    cmp(eax, FULL_MASK);
                    jne(slow, T_NEAR);
                }
            }

            void EmitDualBitwiseOrAnd(const VReg& dst, const VReg& src, const Xbyak::Label& mask, bool isOr) {
                if constexpr (AVX512_) {
                    if (isOr)
                        vporq(dst, src, ConstOp(mask));
                    else
                        vpandq(dst, src, ConstOp(mask));
                } else {
                    if (isOr)
                        vpor(dst, src, ptr[rip + mask]);
                    else
                        vpand(dst, src, ptr[rip + mask]);
                }
            }

            void EmitLog2(bool fma) {
                // Dual-pack log: inputs/outputs (V(0), V(1)), clobbers V(0..9) + RAX, preserves V(10..N-1).
                align(32);
                log2Offset_ = getSize();
                endbr64();
                if (!fma) {
                    EmitDualSlowFallback(Op_::LOG);
                    return;
                }
                Xbyak::Label slow;
                Xbyak::Label cDblMin, cDblMax, cAdd, cTwo52, cBiasF, cMantMask, cOffset, cOne, cLn2Hi, cLn2Lo;
                Xbyak::Label c3, c5, c7, c9, c11, c13, c15, c17, c19;
                EmitDualLogRangeCheck(cDblMin, cDblMax, slow);

                constexpr int pb = static_cast<int>(PACK_BYTES);
                constexpr int frameBytes = 2 * pb + 8;
                sub(rsp, frameBytes);

                vpaddq(V(2), V(0), ConstOp(cAdd));
                vpaddq(V(3), V(1), ConstOp(cAdd));
                vpsrlq(V(8), V(2), 52);
                vpsrlq(V(9), V(3), 52);
                EmitDualBitwiseOrAnd(V(8), V(8), cTwo52, true);
                EmitDualBitwiseOrAnd(V(9), V(9), cTwo52, true);
                vsubpd(V(8), V(8), ConstOp(cBiasF));
                vsubpd(V(9), V(9), ConstOp(cBiasF));
                vmovupd(ptr[rsp], V(8));
                vmovupd(ptr[rsp + pb], V(9));

                EmitDualBitwiseOrAnd(V(2), V(2), cMantMask, false);
                EmitDualBitwiseOrAnd(V(3), V(3), cMantMask, false);
                vpaddq(V(2), V(2), ConstOp(cOffset));
                vpaddq(V(3), V(3), ConstOp(cOffset));
                vsubpd(V(4), V(2), ConstOp(cOne));
                vsubpd(V(5), V(3), ConstOp(cOne));
                vaddpd(V(2), V(2), ConstOp(cOne));
                vaddpd(V(3), V(3), ConstOp(cOne));
                vdivpd(V(0), V(4), V(2));
                vdivpd(V(1), V(5), V(3));
                vmulpd(V(2), V(0), V(0));
                vmulpd(V(3), V(1), V(1));
                vmulpd(V(8), V(2), V(2));
                vmulpd(V(9), V(3), V(3));

                LoadConst(V(4), c19);
                LoadConst(V(5), c17);
                vmovapd(V(6), V(4));
                vmovapd(V(7), V(5));
                const std::array<std::pair<const Xbyak::Label*, const Xbyak::Label*>, 3> pairs{{
                    {&c15, &c13},
                    {&c11, &c9},
                    {&c7, &c5},
                }};
                for (const auto& [ce, co] : pairs) {
                    vfmadd213pd(V(4), V(8), ConstOp(*ce));
                    vfmadd213pd(V(5), V(8), ConstOp(*co));
                    vfmadd213pd(V(6), V(9), ConstOp(*ce));
                    vfmadd213pd(V(7), V(9), ConstOp(*co));
                }
                vfmadd213pd(V(4), V(8), ConstOp(c3));
                vfmadd213pd(V(6), V(9), ConstOp(c3));
                vfmadd231pd(V(4), V(5), V(2));
                vfmadd231pd(V(6), V(7), V(3));

                vmovupd(V(8), ptr[rsp]);
                vmovupd(V(9), ptr[rsp + pb]);
                vmulpd(V(2), V(0), V(2));
                vmulpd(V(3), V(1), V(3));
                vmulpd(V(4), V(2), V(4));
                vmulpd(V(6), V(3), V(6));
                vfmadd231pd(V(4), V(8), ConstOp(cLn2Lo));
                vfmadd231pd(V(6), V(9), ConstOp(cLn2Lo));
                vaddpd(V(0), V(0), V(0));
                vaddpd(V(1), V(1), V(1));
                vaddpd(V(0), V(0), V(4));
                vaddpd(V(1), V(1), V(6));
                vfmadd231pd(V(0), V(8), ConstOp(cLn2Hi));
                vfmadd231pd(V(1), V(9), ConstOp(cLn2Hi));
                add(rsp, frameBytes);
                ret();

                L(slow);
                EmitDualSlowFallback(Op_::LOG);

                if constexpr (!AVX512_) {
                    EmitVecDouble(&cDblMin, std::numeric_limits<double>::min());
                    EmitVecDouble(&cDblMax, std::numeric_limits<double>::max());
                }
                EmitVec(&cAdd, 0x00095f619980c433ULL);
                EmitVec(&cTwo52, 0x4330000000000000ULL);
                EmitVecDouble(&cBiasF, 4503599627371519.0);
                EmitVec(&cMantMask, 0x000fffffffffffffULL);
                EmitVec(&cOffset, 0x3fe6a09e667f3bcdULL);
                EmitVecDouble(&cOne, 1.0);
                EmitVecDouble(&cLn2Hi, 0x1.62e42fefa39efp-1);
                EmitVecDouble(&cLn2Lo, 0x1.abc9e3b39803fp-56);
                EmitVecDouble(&c3, 2.0 / 3.0);
                EmitVecDouble(&c5, 2.0 / 5.0);
                EmitVecDouble(&c7, 2.0 / 7.0);
                EmitVecDouble(&c9, 2.0 / 9.0);
                EmitVecDouble(&c11, 2.0 / 11.0);
                EmitVecDouble(&c13, 2.0 / 13.0);
                EmitVecDouble(&c15, 2.0 / 15.0);
                EmitVecDouble(&c17, 2.0 / 17.0);
                EmitVecDouble(&c19, 2.0 / 19.0);
            }

            using Emitter_ = void (VectorMathStubs_::*)(bool);

            explicit VectorMathStubs_(std::initializer_list<Emitter_> emitters) : CodeGenerator(4096, Xbyak::AutoGrow) {
                const bool fma = AVX512_ || HasFma();
                for (const auto emit : emitters)
                    (this->*emit)(fma);
                readyRE();
            }

            [[nodiscard]] std::uintptr_t SpecialAddress(Op_ op, bool compared) const {
                const auto base = Base();
                switch (op) {
                case Op_::NCDF:
                    return base + ncdfOffset_;
                case Op_::NPDF:
                    return base + npdfOffset_;
                case Op_::ERFC:
                    return base + erfcOffset_;
                case Op_::POW:
                    return base + (compared ? libmPowOffset_ : powOffset_);
                default:
                    throw Unsupported_{"Unsupported JIT math stub"};
                }
            }

        public:
            static std::uintptr_t Address(Op_ op, bool compared) {
                if (op == Op_::EXP || op == Op_::LOG)
                    return ElementaryAddress(op, compared);
                static const VectorMathStubs_ other{&VectorMathStubs_::EmitNcdf, &VectorMathStubs_::EmitNpdf, &VectorMathStubs_::EmitErfc,
                                                    &VectorMathStubs_::EmitPow};
                return other.SpecialAddress(op, compared);
            }

            static std::uintptr_t DualAddress(Op_ op) {
                static const VectorMathStubs_ dual{&VectorMathStubs_::EmitExp2, &VectorMathStubs_::EmitLog2};
                if (op == Op_::EXP)
                    return dual.Base() + dual.exp2Offset_;
                if (op == Op_::LOG)
                    return dual.Base() + dual.log2Offset_;
                throw Unsupported_{"Unsupported dual JIT math stub"};
            }
        };

        double FoldArithmetic(Op_ op, double lv, double rv) {
            switch (op) {
            case Op_::ADD:
                return lv + rv;
            case Op_::SUB:
                return lv - rv;
            case Op_::MUL:
                return lv * rv;
            case Op_::DIV:
                return rv != 0.0 ? lv / rv : std::numeric_limits<double>::quiet_NaN();
            case Op_::POW:
                return std::pow(lv, rv);
            default:
                return std::numeric_limits<double>::quiet_NaN();
            }
        }

        double FoldSpecialUnary(Op_ op, double lv) {
            switch (op) {
            case Op_::NCDF:
                return Dal::NCDF(lv);
            case Op_::NPDF:
                return Dal::NPDF(lv);
            case Op_::ERFC:
                return std::erfc(lv);
            default:
                return std::numeric_limits<double>::quiet_NaN();
            }
        }

        double FoldUnary(Op_ op, double lv) {
            switch (op) {
            case Op_::NEG:
                return -lv;
            case Op_::EXP:
                return std::exp(lv);
            case Op_::LOG:
                return lv > 0.0 ? std::log(lv) : std::numeric_limits<double>::quiet_NaN();
            case Op_::SQRT:
                return lv >= 0.0 ? std::sqrt(lv) : std::numeric_limits<double>::quiet_NaN();
            case Op_::ABS:
                return std::fabs(lv);
            default:
                return FoldSpecialUnary(op, lv);
            }
        }

        double FoldExtremum(Op_ op, double lv, double rv) { return op == Op_::MAX ? (rv > lv ? rv : lv) : (rv < lv ? rv : lv); }

        double FoldConstant(Op_ op, double lv, double rv) {
            if (OpArity(op) == Arity_::UNARY)
                return FoldUnary(op, lv);
            if (IsExtremumOp(op))
                return FoldExtremum(op, lv, rv);
            return FoldArithmetic(op, lv, rv);
        }

        struct ComparisonInputs_ {
            std::vector<bool> slots_;
            std::vector<ComparisonInputs_> bodies_;

            [[nodiscard]] bool Any() const { return std::any_of(slots_.begin(), slots_.end(), [](bool x) { return x; }); }
            [[nodiscard]] bool Contains(size_t slot) const { return slot < slots_.size() && slots_[slot]; }
            [[nodiscard]] const ComparisonInputs_& Body(size_t id) const { return slots_.empty() ? *this : bodies_[id]; }
        };

        template <class F_>
        void TraceLoopInput(const LoopBody_& body, const std::vector<const LoopCall_*>& calls, size_t slot, const F_& mark) {
            const size_t carryBase = body.invariants_ + body.stepInputs_;
            for (const auto* call : calls) {
                if (slot < body.invariants_) {
                    mark(NO_OPERAND, call->invariants_[slot]);
                } else if (slot < carryBase) {
                    for (size_t i = slot - body.invariants_; i < call->stepInputs_.size(); i += body.stepInputs_)
                        mark(NO_OPERAND, call->stepInputs_[i]);
                } else {
                    // A carry reads the caller's initial value, then the previous iteration's output.
                    const size_t k = slot - carryBase;
                    mark(NO_OPERAND, call->initCarries_[k]);
                    if (call->steps_ > 1)
                        mark(call->bodyId_, body.body_.outputs_[k]);
                }
            }
        }

        // One rounding decision per slot of a shared loop body, across all calls and iterations.
        ComparisonInputs_ ComparisonArithmetic(const Graph_& g, bool preserveOutputRounding) {
            ComparisonInputs_ compared;
            compared.bodies_.resize(g.loopBodies_.size());
            std::vector<std::vector<const LoopCall_*>> callers(g.loopBodies_.size());
            std::vector<std::pair<size_t, size_t>> pending;
            // NO_OPERAND denotes the outer graph. A carry can lead back to itself, so enqueue each slot once.
            const auto slotsFor = [&](size_t body) -> std::vector<bool>& {
                return body == NO_OPERAND ? compared.slots_ : compared.bodies_[body].slots_;
            };
            const auto mark = [&](size_t body, size_t slot) {
                auto& slots = slotsFor(body);
                Admit(slot < slots.size(), "Invalid JIT comparison input");
                if (!slots[slot]) {
                    slots[slot] = true;
                    pending.emplace_back(body, slot);
                }
            };
            const auto seed = [&](const Graph_& graph, size_t body) {
                Admit(graph.Slots() <= MAX_SLOTS, "Invalid JIT graph");
                slotsFor(body).resize(graph.Slots());
                for (size_t i = 0; i < graph.nodes_.size(); ++i) {
                    const auto& node = graph.nodes_[i];
                    if (IsCmpOp(node.op_))
                        mark(body, graph.Inputs() + i);
                    if (node.op_ != Op_::LOOP)
                        continue;
                    Admit(body == NO_OPERAND && node.left_ < g.loopBodies_.size() && node.right_ < g.loopCalls_.size(), "Invalid JIT loop call");
                    const auto& call = g.loopCalls_[node.right_];
                    const auto& lb = *g.loopBodies_[node.left_];
                    Admit(call.bodyId_ == node.left_ && call.steps_ > 0 && call.invariants_.size() == lb.invariants_ &&
                              call.initCarries_.size() == lb.carries_ && call.stepInputs_.size() == call.steps_ * lb.stepInputs_,
                          "Invalid JIT loop binding");
                    callers[node.left_].push_back(&call);
                }
            };
            seed(g, NO_OPERAND);
            if (preserveOutputRounding) {
                for (size_t i = 0; i < g.OutputCount(); ++i)
                    mark(NO_OPERAND, g.OutputAt(i));
            }
            for (size_t b = 0; b < g.loopBodies_.size(); ++b) {
                const auto& lb = *g.loopBodies_[b];
                Admit(lb.body_.loopCalls_.empty() && lb.body_.active_ == lb.invariants_ + lb.stepInputs_ + lb.carries_ &&
                          lb.body_.outputs_.size() == lb.carries_,
                      "Invalid JIT loop body");
                seed(lb.body_, b);
            }
            while (!pending.empty()) {
                const auto [body, slot] = pending.back();
                pending.pop_back();
                const auto& graph = body == NO_OPERAND ? g : g.loopBodies_[body]->body_;
                if (slot < graph.Inputs()) {
                    if (body != NO_OPERAND && slot < graph.active_)
                        TraceLoopInput(*g.loopBodies_[body], callers[body], slot, mark);
                    continue;
                }
                const auto& node = graph.nodes_[slot - graph.Inputs()];
                if (node.op_ == Op_::LOOP_OUT) {
                    Admit(body == NO_OPERAND && node.left_ >= g.Inputs() && node.left_ < slot, "Invalid JIT loop output");
                    const auto& loop = g.nodes_[node.left_ - g.Inputs()];
                    Admit(loop.op_ == Op_::LOOP && node.right_ < g.loopBodies_[loop.left_]->carries_, "Invalid JIT loop reference");
                    mark(loop.left_, g.loopBodies_[loop.left_]->body_.outputs_[node.right_]);
                    continue;
                }
                Admit(node.op_ != Op_::LOOP, "Invalid JIT loop operand");
                const auto arity = OpArity(node.op_);
                if (arity == Arity_::ZERO)
                    continue;
                mark(body, node.left_);
                if (arity != Arity_::UNARY)
                    mark(body, node.right_);
                if (arity == Arity_::TERNARY)
                    mark(body, node.third_);
            }
            return compared;
        }

        class Simplifier_;
        Graph_ Simplify(const Graph_& raw, const ComparisonInputs_& compared, size_t marketInputs, bool hoistMarketDiv, bool forwardOnly);

        class Simplifier_ {
            struct CseKey_ {
                Op_ op_;
                size_t l_, r_, t_;
                bool operator==(const CseKey_& other) const noexcept {
                    return op_ == other.op_ && l_ == other.l_ && r_ == other.r_ && t_ == other.t_;
                }
            };

            struct CseKeyHash_ {
                size_t operator()(const CseKey_& k) const noexcept {
                    size_t h = static_cast<size_t>(k.op_);
                    h = h * 1315423911ULL ^ (k.l_ + 0x9e3779b97f4a7c15ULL);
                    h = h * 1315423911ULL ^ (k.r_ + 0x9e3779b97f4a7c15ULL);
                    return h * 1315423911ULL ^ (k.t_ + 0x9e3779b97f4a7c15ULL);
                }
            };

            struct HoistedBody_ {
                size_t origInv_ = 0;
                std::vector<Node_> nodes_;
                std::vector<size_t> frontierLocal_;
            };

            const Graph_& raw_;
            const ComparisonInputs_& compared_;
            size_t marketInputs_;
            bool hoistMarketDiv_;
            bool forwardOnly_;
            Graph_ out_;
            std::vector<size_t> remap_;
            std::vector<size_t> bodyRemap_;
            std::vector<HoistedBody_> hoistedBodies_;
            std::vector<bool> isConst_;
            std::vector<double> constVal_;
            std::vector<bool> isActive_;
            std::vector<bool> isMarket_;
            std::vector<bool> isBoundedFinite_;
            std::vector<bool> degreeGuarded_;
            std::unordered_map<std::uint64_t, size_t> constMap_;
            std::unordered_map<size_t, size_t> paramMap_;
            std::unordered_map<CseKey_, size_t, CseKeyHash_> cse_;

            static CseKey_ MakeCseKey(Op_ op, size_t l, size_t r, size_t t) {
                if (IsCommutativeOp(op) && l > r)
                    std::swap(l, r);
                return {op, l, r, t};
            }

            void ValidateOutputs(size_t rawSlots) const {
                if (raw_.outputs_.empty()) {
                    Admit(raw_.root_ < rawSlots, "Invalid JIT graph");
                    return;
                }
                for (const size_t s : raw_.outputs_)
                    Admit(s < rawSlots, "Invalid JIT output");
                Admit(raw_.root_ == NO_OPERAND || raw_.root_ < rawSlots, "Invalid JIT graph");
            }

            void ValidateGuards(size_t rawSlots) {
                for (auto s : raw_.guards_.degrees_) {
                    Admit(s < rawSlots, "Invalid JIT output");
                    degreeGuarded_[s] = true;
                }
                for (auto s : raw_.guards_.spots_)
                    Admit(s < rawSlots, "Invalid JIT output");
                for (auto s : raw_.guards_.denominators_)
                    Admit(s < rawSlots, "Invalid JIT output");
            }

            void InitInputs(size_t first) {
                for (size_t i = 0; i < first; ++i) {
                    remap_[i] = i;
                    isActive_[i] = i < raw_.active_;
                    isMarket_[i] = i < marketInputs_;
                }
            }

            size_t PushConst(double v) {
                std::uint64_t bits;
                std::memcpy(&bits, &v, sizeof(bits));
                const auto it = constMap_.find(bits);
                if (it != constMap_.end())
                    return it->second;
                const size_t slot = out_.Push({Op_::CONSTANT, NO_OPERAND, NO_OPERAND, v}).slot_;
                isConst_.push_back(true);
                constVal_.push_back(v);
                isActive_.push_back(false);
                isMarket_.push_back(true);
                isBoundedFinite_.push_back(std::isfinite(v));
                constMap_.emplace(bits, slot);
                return slot;
            }

            [[nodiscard]] bool IsMarketOperands(size_t l, size_t r, size_t t) const {
                return isMarket_[l] && (r == NO_OPERAND || isMarket_[r]) && (t == NO_OPERAND || isMarket_[t]);
            }

            size_t AppendNode(Op_ op, size_t l, size_t r, size_t t, bool active, bool bounded) {
                const size_t slot = out_.Push({op, l, r, 0.0, t}).slot_;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(active);
                isMarket_.push_back(IsMarketOperands(l, r, t));
                isBoundedFinite_.push_back(bounded);
                return slot;
            }

            bool SeparatePullback(Op_ op, size_t l, size_t r, size_t t) const {
                // Keep the rounding order of market-only pullbacks except for common portfolio discounts.
                const bool sharedDiscount = raw_.portfolio_ && op == Op_::DIV && IsOne(l);
                return !forwardOnly_ && !sharedDiscount && IsMarketOperands(l, r, t);
            }

            size_t EmitNode(Op_ op, size_t l, size_t r, size_t t, bool active, bool bounded) {
                if (active && SeparatePullback(op, l, r, t))
                    return AppendNode(op, l, r, t, true, bounded);
                const CseKey_ key = MakeCseKey(op, l, r, t);
                const auto it = cse_.find(key);
                if (it != cse_.end()) {
                    if (bounded)
                        isBoundedFinite_[it->second] = true;
                    return it->second;
                }
                const size_t slot = AppendNode(op, l, r, t, active, bounded);
                cse_.emplace(key, slot);
                return slot;
            }

            [[nodiscard]] bool IsZero(size_t s) const { return isConst_[s] && constVal_[s] == 0.0 && !std::signbit(constVal_[s]); }
            [[nodiscard]] bool IsOne(size_t s) const { return isConst_[s] && constVal_[s] == 1.0; }
            [[nodiscard]] bool IsNegOne(size_t s) const { return isConst_[s] && constVal_[s] == -1.0; }
            [[nodiscard]] bool IsBoundedZeroPair(size_t a, size_t b) const { return IsZero(a) && isBoundedFinite_[b]; }

            [[nodiscard]] size_t NegOperand(size_t s) const {
                if (s < out_.Inputs())
                    return NO_OPERAND;
                const auto& node = out_.nodes_[s - out_.Inputs()];
                return node.op_ == Op_::NEG ? node.left_ : NO_OPERAND;
            }

            size_t EmitNeg(size_t s) { return EmitNode(Op_::NEG, s, NO_OPERAND, NO_OPERAND, isActive_[s], isBoundedFinite_[s]); }

            size_t TryFold(Op_ op, size_t l, size_t r, bool unary) {
                if (IsMaskOp(op) || !isConst_[l] || (!unary && !isConst_[r]))
                    return NO_OPERAND;
                const double folded = FoldConstant(op, constVal_[l], unary ? 0.0 : constVal_[r]);
                return std::isfinite(folded) ? PushConst(folded) : NO_OPERAND;
            }

            size_t TrySimplifyAddSubNeg(Op_ op, size_t l, size_t r) {
                if (const size_t nr = NegOperand(r); nr != NO_OPERAND) {
                    const Op_ flipped = op == Op_::ADD ? Op_::SUB : Op_::ADD;
                    return EmitNode(flipped, l, nr, NO_OPERAND, isActive_[l] || isActive_[nr], false);
                }
                if (op == Op_::ADD)
                    if (const size_t nl = NegOperand(l); nl != NO_OPERAND)
                        return EmitNode(Op_::SUB, r, nl, NO_OPERAND, isActive_[r] || isActive_[nl], false);
                return NO_OPERAND;
            }

            size_t TrySimplifyAddSub(Op_ op, size_t l, size_t r) {
                if (op == Op_::ADD && IsZero(l))
                    return r;
                if ((op == Op_::ADD || op == Op_::SUB) && IsZero(r))
                    return l;
                if (op == Op_::SUB && IsZero(l))
                    return EmitNeg(r);
                return TrySimplifyAddSubNeg(op, l, r);
            }

            bool ExtractMulConstFactor(size_t x, size_t* base, size_t* innerC) const {
                if (x < out_.Inputs())
                    return false;
                const auto& inner = out_.nodes_[x - out_.Inputs()];
                if (inner.op_ != Op_::MUL || isConst_[inner.left_] == isConst_[inner.right_])
                    return false;
                *base = isConst_[inner.left_] ? inner.right_ : inner.left_;
                *innerC = isConst_[inner.left_] ? inner.left_ : inner.right_;
                return true;
            }

            size_t TrySimplifyMulConstChain(size_t x, size_t cSlot) {
                size_t base = 0, innerC = 0;
                if (!isConst_[cSlot] || !ExtractMulConstFactor(x, &base, &innerC))
                    return NO_OPERAND;
                const double prod = constVal_[innerC] * constVal_[cSlot];
                if (!std::isfinite(prod) || std::abs(prod) < std::numeric_limits<double>::min())
                    return NO_OPERAND;
                return EmitNode(Op_::MUL, base, PushConst(prod), NO_OPERAND, isActive_[base], false);
            }

            size_t TryMulNegConst(size_t negArg, size_t cSlot) {
                if (negArg == NO_OPERAND || !isConst_[cSlot] || !std::isfinite(-constVal_[cSlot]))
                    return NO_OPERAND;
                return EmitNode(Op_::MUL, negArg, PushConst(-constVal_[cSlot]), NO_OPERAND, isActive_[negArg], false);
            }

            size_t TrySimplifyMulNeg(size_t l, size_t r) {
                const size_t nl = NegOperand(l);
                const size_t nr = NegOperand(r);
                if (nl != NO_OPERAND && nr != NO_OPERAND)
                    return EmitNode(Op_::MUL, nl, nr, NO_OPERAND, isActive_[nl] || isActive_[nr], false);
                if (const size_t res = TryMulNegConst(nl, r); res != NO_OPERAND)
                    return res;
                return TryMulNegConst(nr, l);
            }

            size_t TrySimplifyMulIdentity(size_t l, size_t r) {
                if (IsOne(l))
                    return r;
                if (IsOne(r))
                    return l;
                if (IsNegOne(l))
                    return EmitNeg(r);
                if (IsNegOne(r))
                    return EmitNeg(l);
                return (IsBoundedZeroPair(l, r) || IsBoundedZeroPair(r, l)) ? PushConst(0.0) : NO_OPERAND;
            }

            size_t TrySimplifyMul(size_t l, size_t r, bool allowReassoc) {
                if (const size_t id = TrySimplifyMulIdentity(l, r); id != NO_OPERAND)
                    return id;
                if (const size_t neg = TrySimplifyMulNeg(l, r); neg != NO_OPERAND)
                    return neg;
                if (!allowReassoc)
                    return NO_OPERAND;
                if (const size_t chain = TrySimplifyMulConstChain(l, r); chain != NO_OPERAND)
                    return chain;
                return TrySimplifyMulConstChain(r, l);
            }

            size_t TryConstReciprocal(size_t l, size_t r) {
                if (!isConst_[r] || !std::isfinite(constVal_[r]) || constVal_[r] == 0.0)
                    return NO_OPERAND;
                const double inv = 1.0 / constVal_[r];
                return std::isfinite(inv) ? EmitNode(Op_::MUL, l, PushConst(inv), NO_OPERAND, isActive_[l], false) : NO_OPERAND;
            }

            [[nodiscard]] bool CanHoistMarketDiv(size_t l, size_t r) const {
                return hoistMarketDiv_ && raw_.normals_ && isMarket_[r] && !isMarket_[l] && !isConst_[r];
            }

            size_t TrySimplifyDiv(size_t l, size_t r) {
                if (IsOne(r))
                    return l;
                const size_t nl = NegOperand(l);
                const size_t nr = NegOperand(r);
                if (nl != NO_OPERAND && nr != NO_OPERAND)
                    return EmitNode(Op_::DIV, nl, nr, NO_OPERAND, isActive_[nl] || isActive_[nr], false);
                const size_t scaled = TryConstReciprocal(l, r);
                if (scaled != NO_OPERAND)
                    return scaled;
                // Hoist market-only reciprocals into prepare_ so path_ multiplies instead of dividing.
                if (CanHoistMarketDiv(l, r)) {
                    const size_t inv = EmitNode(Op_::DIV, PushConst(1.0), r, NO_OPERAND, isActive_[r], false);
                    return EmitNode(Op_::MUL, l, inv, NO_OPERAND, isActive_[l] || isActive_[inv], false);
                }
                return NO_OPERAND;
            }

            size_t EmitReciprocal(size_t denom) {
                const size_t one = PushConst(1.0);
                if (const size_t simplified = TrySimplifyDiv(one, denom); simplified != NO_OPERAND)
                    return simplified;
                return EmitNode(Op_::DIV, one, denom, NO_OPERAND, isActive_[denom], false);
            }

            size_t TrySimplifyPowHigh(size_t l, double p, bool active) {
                if (p != 5.0 && p != 6.0 && p != 8.0)
                    return NO_OPERAND;
                const size_t sq = EmitNode(Op_::MUL, l, l, NO_OPERAND, active, false);
                const size_t q4 = EmitNode(Op_::MUL, sq, sq, NO_OPERAND, active, false);
                if (p == 5.0)
                    return EmitNode(Op_::MUL, q4, l, NO_OPERAND, active, false);
                return p == 6.0 ? EmitNode(Op_::MUL, q4, sq, NO_OPERAND, active, false)
                                : EmitNode(Op_::MUL, q4, q4, NO_OPERAND, active, false);
            }

            size_t TrySimplifyPowSquareChain(size_t l, double p) {
                const bool active = isActive_[l];
                if (p == 2.0)
                    return EmitNode(Op_::MUL, l, l, NO_OPERAND, active, false);
                if (p == 3.0)
                    return EmitNode(Op_::MUL, EmitNode(Op_::MUL, l, l, NO_OPERAND, active, false), l, NO_OPERAND, active, false);
                if (p == 4.0) {
                    const size_t sq = EmitNode(Op_::MUL, l, l, NO_OPERAND, active, false);
                    return EmitNode(Op_::MUL, sq, sq, NO_OPERAND, active, false);
                }
                return TrySimplifyPowHigh(l, p, active);
            }

            size_t TrySimplifyPowPos(size_t l, double p) {
                if (p == 0.0 && (forwardOnly_ || !isActive_[l] || isBoundedFinite_[l]))
                    return PushConst(1.0);
                if (p == 0.5)
                    return EmitNode(Op_::SQRT, l, NO_OPERAND, NO_OPERAND, isActive_[l], false);
                if (p == 1.5) {
                    const size_t rt = EmitNode(Op_::SQRT, l, NO_OPERAND, NO_OPERAND, isActive_[l], false);
                    return EmitNode(Op_::MUL, l, rt, NO_OPERAND, isActive_[l], false);
                }
                return TrySimplifyPowSquareChain(l, p);
            }

            size_t TrySimplifyPowNeg(size_t l, double p) {
                if (p == -1.0)
                    return EmitReciprocal(l);
                if (p == -0.5)
                    return EmitReciprocal(EmitNode(Op_::SQRT, l, NO_OPERAND, NO_OPERAND, isActive_[l], false));
                if (p == -2.0 || p == -3.0 || p == -4.0)
                    return TrySimplifyPowSquareChain(EmitReciprocal(l), -p);
                return NO_OPERAND;
            }

            size_t TrySimplifyPow(size_t l, size_t r) {
                if (IsOne(r))
                    return l;
                if (!isConst_[r])
                    return NO_OPERAND;
                const double p = constVal_[r];
                if (const size_t pos = TrySimplifyPowPos(l, p); pos != NO_OPERAND)
                    return pos;
                return TrySimplifyPowNeg(l, p);
            }

            size_t TrySimplifyUnary(Op_ op, size_t l) {
                if (l < out_.Inputs())
                    return NO_OPERAND;
                const auto& inner = out_.nodes_[l - out_.Inputs()];
                if (op == Op_::NEG && inner.op_ == Op_::NEG)
                    return inner.left_;
                // Each active ABS contributes its own -1 adjoint at zero.
                if (op == Op_::ABS && !forwardOnly_ && isActive_[l])
                    return NO_OPERAND;
                if (op == Op_::ABS && inner.op_ == Op_::ABS)
                    return l;
                if (op == Op_::ABS && inner.op_ == Op_::NEG)
                    return EmitNode(Op_::ABS, inner.left_, NO_OPERAND, NO_OPERAND, isActive_[inner.left_], isBoundedFinite_[inner.left_]);
                return NO_OPERAND;
            }

            size_t TrySimplifyDivOrPow(size_t i, Op_ op, size_t l, size_t r) {
                if (compared_.Contains(i))
                    return NO_OPERAND;
                // Multiplication by a rounded reciprocal or product chain can differ by an ulp at branch boundaries.
                if (op == Op_::DIV)
                    return TrySimplifyDiv(l, r);
                return op == Op_::POW ? TrySimplifyPow(l, r) : NO_OPERAND;
            }

            size_t TrySimplifyAlgebraic(size_t i, Op_ op, size_t l, size_t r) {
                if (IsExtremumOp(op) && l == r)
                    return l;
                if (op == Op_::ADD || op == Op_::SUB)
                    return TrySimplifyAddSub(op, l, r);
                if (op == Op_::MUL)
                    return TrySimplifyMul(l, r, !compared_.Contains(i));
                return TrySimplifyDivOrPow(i, op, l, r);
            }

            void MarkBoundedInput(Slot_ rawSlot, size_t mapped) {
                if (rawSlot != NO_SLOT && degreeGuarded_[rawSlot])
                    isBoundedFinite_[mapped] = true;
            }

            void ValidateNodeOperands(const Node_& node, size_t i, Arity_ arity) const {
                const bool validLeft = node.left_ < i;
                const bool validRight = arity == Arity_::UNARY ? node.right_ == NO_SLOT : node.right_ < i;
                const bool validThird = arity == Arity_::TERNARY ? node.third_ < i : node.third_ == NO_SLOT;
                Admit(validLeft && validRight && validThird, "Invalid JIT operand");
            }

            bool IsBoundedExtremum(Op_ op, size_t l, size_t r) const {
                if (!IsExtremumOp(op))
                    return false;
                return isBoundedFinite_[l] && isBoundedFinite_[r];
            }

            size_t SimplifySelect(size_t i, const Node_& node) {
                ValidateNodeOperands(node, i, Arity_::TERNARY);
                const size_t c = remap_[node.left_];
                const size_t t = remap_[node.right_];
                const size_t f = remap_[node.third_];
                MarkBoundedInput(node.right_, t);
                MarkBoundedInput(node.third_, f);
                if (t == f)
                    return t;
                const bool active = isActive_[t] || isActive_[f];
                return EmitNode(Op_::SELECT, c, t, f, active, isBoundedFinite_[t] && isBoundedFinite_[f]);
            }

            size_t SimplifyUnary(size_t i, const Node_& node) {
                ValidateNodeOperands(node, i, Arity_::UNARY);
                const size_t l = remap_[node.left_];
                MarkBoundedInput(node.left_, l);
                if (const size_t folded = TryFold(node.op_, l, NO_OPERAND, true); folded != NO_OPERAND)
                    return folded;
                if (const size_t reduced = TrySimplifyUnary(node.op_, l); reduced != NO_OPERAND)
                    return reduced;
                const bool active = !IsMaskOp(node.op_) && isActive_[l];
                return EmitNode(node.op_, l, NO_OPERAND, NO_OPERAND, active, false);
            }

            size_t SimplifyBinary(size_t i, const Node_& node) {
                ValidateNodeOperands(node, i, Arity_::BINARY);
                const size_t l = remap_[node.left_];
                const size_t r = remap_[node.right_];
                MarkBoundedInput(node.left_, l);
                MarkBoundedInput(node.right_, r);
                if (const size_t folded = TryFold(node.op_, l, r, false); folded != NO_OPERAND)
                    return folded;
                if (const size_t reduced = TrySimplifyAlgebraic(i, node.op_, l, r); reduced != NO_OPERAND)
                    return reduced;
                const bool active = !IsMaskOp(node.op_) && (isActive_[l] || isActive_[r]);
                return EmitNode(node.op_, l, r, NO_OPERAND, active, IsBoundedExtremum(node.op_, l, r));
            }

            size_t SimplifyNonConstant(size_t i, const Node_& node) {
                const Arity_ arity = OpArity(node.op_);
                if (arity == Arity_::TERNARY)
                    return SimplifySelect(i, node);
                if (arity == Arity_::UNARY)
                    return SimplifyUnary(i, node);
                return SimplifyBinary(i, node);
            }

            static bool IsHoistableLoopOp(Op_ op) {
                return op != Op_::PARAM && op != Op_::LOOKUP2D && op != Op_::LOOP && op != Op_::LOOP_OUT;
            }

            template <class F_> static void VisitNodeOps(const Node_& n, const F_& fn) {
                if (n.op_ == Op_::CONSTANT || n.op_ == Op_::PARAM)
                    return;
                if (n.left_ != NO_SLOT)
                    fn(n.left_);
                if (n.right_ != NO_SLOT)
                    fn(n.right_);
                if (n.op_ == Op_::SELECT && n.third_ != NO_SLOT)
                    fn(n.third_);
            }

            static Node_ RemapNodeOps(Node_ n, const std::vector<size_t>& slotMap) {
                if (n.op_ == Op_::CONSTANT || n.op_ == Op_::PARAM)
                    return n;
                if (n.left_ != NO_SLOT)
                    n.left_ = static_cast<Slot_>(slotMap[n.left_]);
                if (n.right_ != NO_SLOT)
                    n.right_ = static_cast<Slot_>(slotMap[n.right_]);
                if (n.op_ == Op_::SELECT && n.third_ != NO_SLOT)
                    n.third_ = static_cast<Slot_>(slotMap[n.third_]);
                return n;
            }

            static std::vector<bool> BuildGuardedMask(const Graph_& body) {
                std::vector<bool> guarded(body.Slots(), false);
                const auto mark = [&](const std::vector<size_t>& vec) {
                    for (const size_t s : vec)
                        if (s < guarded.size())
                            guarded[s] = true;
                };
                mark(body.guards_.spots_);
                mark(body.guards_.denominators_);
                mark(body.guards_.degrees_);
                return guarded;
            }

            static bool NodeOperandsInvariant(const Node_& n, const std::vector<bool>& isInv) {
                bool ok = true;
                VisitNodeOps(n, [&](size_t op) { ok = ok && isInv[op]; });
                return ok;
            }

            static void MarkBodyInvariantNodes(
                const Graph_& body, size_t origInv, const ComparisonInputs_& compared, std::vector<bool>* isInv) {
                const size_t first = body.Inputs();
                const auto guarded = BuildGuardedMask(body);
                isInv->assign(body.Slots(), false);
                for (size_t i = 0; i < origInv; ++i)
                    (*isInv)[i] = true;
                for (size_t i = first; i < body.Slots(); ++i) {
                    const auto& n = body.nodes_[i - first];
                    if (n.op_ == Op_::CONSTANT)
                        (*isInv)[i] = true;
                    else if (!guarded[i] && !compared.Contains(i) && IsHoistableLoopOp(n.op_))
                        (*isInv)[i] = NodeOperandsInvariant(n, *isInv);
                }
            }

            static bool IsHoistableSlot(const Graph_& body, size_t s, const std::vector<bool>& isInv) {
                return s >= body.Inputs() && isInv[s] && body.nodes_[s - body.Inputs()].op_ != Op_::CONSTANT;
            }

            static std::vector<size_t> CollectInvariantFrontier(const Graph_& body, const std::vector<bool>& isInv) {
                const size_t first = body.Inputs();
                std::vector<bool> isFront(body.Slots(), false);
                for (size_t i = first; i < body.Slots(); ++i)
                    if (!isInv[i])
                        VisitNodeOps(body.nodes_[i - first], [&](size_t s) { isFront[s] = isFront[s] || IsHoistableSlot(body, s, isInv); });
                for (const size_t o : body.outputs_)
                    if (IsHoistableSlot(body, o, isInv))
                        isFront[o] = true;
                std::vector<size_t> frontier;
                for (size_t i = first; i < body.Slots(); ++i)
                    if (isFront[i])
                        frontier.push_back(i);
                return frontier;
            }

            static std::vector<bool> MarkHoistedDeps(const Graph_& body, const std::vector<size_t>& frontier) {
                const size_t first = body.Inputs();
                std::vector<bool> needed(body.Slots(), false);
                for (const size_t f : frontier)
                    needed[f] = true;
                for (size_t i = body.Slots(); i-- > first;)
                    if (needed[i])
                        VisitNodeOps(body.nodes_[i - first], [&](size_t op) {
                            if (op >= first)
                                needed[op] = true;
                        });
                return needed;
            }

            static void CollectHoistedSubgraph(
                const Graph_& body, size_t origInv, const std::vector<size_t>& frontier, HoistedBody_* hoisted) {
                const size_t first = body.Inputs();
                const auto needed = MarkHoistedDeps(body, frontier);
                std::vector<size_t> localMap(body.Slots(), NO_OPERAND);
                for (size_t i = 0; i < origInv; ++i)
                    localMap[i] = i;
                hoisted->origInv_ = origInv;
                for (size_t i = first; i < body.Slots(); ++i) {
                    if (!needed[i])
                        continue;
                    localMap[i] = origInv + hoisted->nodes_.size();
                    hoisted->nodes_.push_back(RemapNodeOps(body.nodes_[i - first], localMap));
                }
                hoisted->frontierLocal_.reserve(frontier.size());
                for (const size_t f : frontier)
                    hoisted->frontierLocal_.push_back(localMap[f] - origInv);
            }

            static Graph_ RebuildHoistedBody(const Graph_& body,
                                             size_t origInv,
                                             const std::vector<bool>& isInv,
                                             const std::vector<size_t>& frontier) {
                const size_t extra = frontier.size();
                const size_t first = body.Inputs();
                Graph_ nb{body.active_ + extra, body.normals_, body.passiveParams_};
                nb.tables_ = body.tables_;
                std::vector<size_t> slotMap(body.Slots(), NO_OPERAND);
                for (size_t i = 0; i < origInv; ++i)
                    slotMap[i] = i;
                for (size_t i = origInv; i < first; ++i)
                    slotMap[i] = i + extra;
                for (size_t h = 0; h < extra; ++h)
                    slotMap[frontier[h]] = origInv + h;
                for (size_t i = first; i < body.Slots(); ++i)
                    if (!IsHoistableSlot(body, i, isInv))
                        slotMap[i] = nb.Push(RemapNodeOps(body.nodes_[i - first], slotMap)).slot_;
                nb.outputs_.reserve(body.outputs_.size());
                for (const size_t o : body.outputs_)
                    nb.outputs_.push_back(slotMap[o]);
                nb.root_ = nb.outputs_.front();
                nb.guards_ = body.guards_;
                nb.guards_.Visit([&](size_t& s) { s = slotMap[s]; });
                return nb;
            }

            size_t ReplayHoistedSelect(size_t l, size_t r, size_t t) {
                if (isConst_[l])
                    return constVal_[l] != 0.0 ? r : t;
                if (r == t)
                    return r;
                return EmitNode(Op_::SELECT, l, r, t, isActive_[r] || isActive_[t], isBoundedFinite_[r] && isBoundedFinite_[t]);
            }

            size_t ReplayHoistedUnary(Op_ op, size_t l) {
                if (const size_t folded = TryFold(op, l, NO_OPERAND, true); folded != NO_OPERAND)
                    return folded;
                if (const size_t reduced = TrySimplifyUnary(op, l); reduced != NO_OPERAND)
                    return reduced;
                return EmitNode(op, l, NO_OPERAND, NO_OPERAND, !IsMaskOp(op) && isActive_[l], false);
            }

            size_t ReplayHoistedBinary(Op_ op, size_t l, size_t r) {
                if (const size_t folded = TryFold(op, l, r, false); folded != NO_OPERAND)
                    return folded;
                if (const size_t reduced = TrySimplifyAlgebraic(NO_OPERAND, op, l, r); reduced != NO_OPERAND)
                    return reduced;
                return EmitNode(op, l, r, NO_OPERAND, !IsMaskOp(op) && (isActive_[l] || isActive_[r]), IsBoundedExtremum(op, l, r));
            }

            size_t ReplayHoistedNode(const Node_& n, const std::vector<size_t>& localMap) {
                if (n.op_ == Op_::CONSTANT)
                    return PushConst(n.literal_);
                const size_t l = localMap[n.left_];
                if (n.op_ == Op_::SELECT)
                    return ReplayHoistedSelect(l, localMap[n.right_], localMap[n.third_]);
                if (OpArity(n.op_) == Arity_::UNARY)
                    return ReplayHoistedUnary(n.op_, l);
                return ReplayHoistedBinary(n.op_, l, localMap[n.right_]);
            }

            size_t SimplifyLoopBody(size_t rawBodyId) {
                Admit(rawBodyId < raw_.loopBodies_.size(), "Invalid JIT loop body");
                if (bodyRemap_[rawBodyId] != NO_OPERAND)
                    return bodyRemap_[rawBodyId];
                const auto& rawBody = *raw_.loopBodies_[rawBodyId];
                const auto& bodyCompared = compared_.Body(rawBodyId);
                Graph_ sBody = Simplify(rawBody.body_, bodyCompared, rawBody.invariants_, false, forwardOnly_);
                HoistedBody_ hoisted;
                size_t newInv = rawBody.invariants_;
                if (rawBody.invariants_ > 0 && !sBody.nodes_.empty()) {
                    const bool preserveBodyOutputs = std::any_of(rawBody.body_.outputs_.begin(), rawBody.body_.outputs_.end(),
                                                                 [&](size_t s) { return bodyCompared.Contains(s); });
                    const auto sCompared = ComparisonArithmetic(sBody, preserveBodyOutputs);
                    std::vector<bool> isInv;
                    MarkBodyInvariantNodes(sBody, rawBody.invariants_, sCompared, &isInv);
                    const auto frontier = CollectInvariantFrontier(sBody, isInv);
                    if (!frontier.empty() && rawBody.invariants_ + frontier.size() <= 64) {
                        CollectHoistedSubgraph(sBody, rawBody.invariants_, frontier, &hoisted);
                        Graph_ rebuilt = RebuildHoistedBody(sBody, rawBody.invariants_, isInv, frontier);
                        const auto rebuiltCompared = ComparisonArithmetic(rebuilt, preserveBodyOutputs);
                        sBody = Simplify(rebuilt, rebuiltCompared, rawBody.invariants_ + frontier.size(), false, forwardOnly_);
                        newInv = rawBody.invariants_ + frontier.size();
                    }
                }
                LoopBody_ simplified{newInv, rawBody.carries_, rawBody.stepParams_, rawBody.stepNormals_,
                                     std::move(sBody), rawBody.stepInputs_};
                const size_t outId = out_.loopBodies_.size();
                out_.loopBodies_.push_back(std::make_shared<const LoopBody_>(std::move(simplified)));
                hoistedBodies_[rawBodyId] = std::move(hoisted);
                bodyRemap_[rawBodyId] = outId;
                return outId;
            }

            bool RemapSlotVector(const std::vector<size_t>& src, size_t limit, std::vector<size_t>* dst) const {
                dst->reserve(src.size());
                bool active = false;
                for (const size_t s : src) {
                    Admit(s < limit, "Invalid JIT loop operand");
                    const size_t mapped = remap_[s];
                    dst->push_back(mapped);
                    active = active || isActive_[mapped];
                }
                return active;
            }

            bool AppendHoistedInvariants(size_t rawBodyId, std::vector<size_t>* invariants) {
                const auto& h = hoistedBodies_[rawBodyId];
                if (h.frontierLocal_.empty())
                    return false;
                std::vector<size_t> localMap(h.origInv_ + h.nodes_.size(), NO_OPERAND);
                for (size_t j = 0; j < h.origInv_; ++j)
                    localMap[j] = (*invariants)[j];
                for (size_t idx = 0; idx < h.nodes_.size(); ++idx)
                    localMap[h.origInv_ + idx] = ReplayHoistedNode(h.nodes_[idx], localMap);
                bool active = false;
                for (const size_t fIdx : h.frontierLocal_) {
                    const size_t outerSlot = localMap[h.origInv_ + fIdx];
                    invariants->push_back(outerSlot);
                    active = active || isActive_[outerSlot];
                }
                return active;
            }

            size_t SimplifyLoop(size_t i, const Node_& node) {
                Admit(node.right_ < raw_.loopCalls_.size() && node.third_ == NO_SLOT, "Invalid JIT loop call");
                const size_t outBodyId = SimplifyLoopBody(node.left_);
                const auto& rawCall = raw_.loopCalls_[node.right_];
                const auto& body = *out_.loopBodies_[outBodyId];
                LoopCall_ mapped;
                mapped.bodyId_ = outBodyId;
                mapped.steps_ = rawCall.steps_;
                mapped.normalOffset_ = rawCall.normalOffset_;
                mapped.stepParams_ = rawCall.stepParams_;
                mapped.outSlots_.assign(body.carries_, NO_OPERAND);
                bool invActive = RemapSlotVector(rawCall.invariants_, i, &mapped.invariants_);
                invActive = AppendHoistedInvariants(node.left_, &mapped.invariants_) || invActive;
                const bool carryActive = RemapSlotVector(rawCall.initCarries_, i, &mapped.initCarries_);
                const bool stepInActive = RemapSlotVector(rawCall.stepInputs_, i, &mapped.stepInputs_);
                const bool hasTables = !body.body_.tables_.empty();
                const size_t outCallId = out_.loopCalls_.size();
                out_.loopCalls_.push_back(std::move(mapped));
                const size_t slot = out_.Push({Op_::LOOP, outBodyId, outCallId}).slot_;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(invActive || carryActive || stepInActive || hasTables);
                isMarket_.push_back(false);
                isBoundedFinite_.push_back(false);
                return slot;
            }

            size_t SimplifyLoopOut(size_t i, const Node_& node) {
                Admit(node.left_ < i && node.third_ == NO_SLOT, "Invalid JIT loop output");
                const size_t loopSlot = remap_[node.left_];
                const size_t first = out_.Inputs();
                Admit(loopSlot >= first && out_.nodes_[loopSlot - first].op_ == Op_::LOOP, "Invalid JIT loop reference");
                const size_t callId = out_.nodes_[loopSlot - first].right_;
                auto& call = out_.loopCalls_[callId];
                Admit(node.right_ < call.outSlots_.size(), "Invalid JIT loop carry index");
                const size_t slot = out_.Push({Op_::LOOP_OUT, loopSlot, node.right_}).slot_;
                call.outSlots_[node.right_] = slot;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(isActive_[loopSlot]);
                isMarket_.push_back(false);
                isBoundedFinite_.push_back(false);
                return slot;
            }

            size_t SimplifyParam(const Node_& node) {
                Admit(node.left_ < raw_.passiveParams_ && node.right_ == NO_SLOT && node.third_ == NO_SLOT, "Invalid JIT passive param");
                const auto it = paramMap_.find(node.left_);
                if (it != paramMap_.end())
                    return it->second;
                const size_t slot = out_.Push({Op_::PARAM, node.left_, NO_OPERAND, 0.0}).slot_;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(false);
                isMarket_.push_back(true);
                isBoundedFinite_.push_back(false);
                paramMap_.emplace(node.left_, slot);
                return slot;
            }

            size_t SimplifyLookup2D(size_t i, const Node_& node) {
                Admit(node.left_ < i && node.right_ < i && node.third_ < raw_.tables_.size(), "Invalid JIT table lookup");
                const size_t x = remap_[node.left_];
                const size_t t = remap_[node.right_];
                const CseKey_ key = MakeCseKey(Op_::LOOKUP2D, x, t, node.third_);
                const auto it = cse_.find(key);
                if (it != cse_.end())
                    return it->second;
                const size_t slot = out_.Push({Op_::LOOKUP2D, x, t, 0.0, node.third_}).slot_;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(true);
                isMarket_.push_back(false);
                isBoundedFinite_.push_back(false);
                cse_.emplace(key, slot);
                return slot;
            }

            size_t SimplifyNode(size_t i, size_t first) {
                const auto& node = raw_.nodes_[i - first];
                if (node.op_ == Op_::CONSTANT) {
                    Admit(node.left_ == NO_SLOT && node.right_ == NO_SLOT && node.third_ == NO_SLOT, "Invalid JIT constant");
                    return PushConst(node.literal_);
                }
                if (node.op_ == Op_::PARAM)
                    return SimplifyParam(node);
                if (node.op_ == Op_::LOOKUP2D)
                    return SimplifyLookup2D(i, node);
                if (node.op_ == Op_::LOOP)
                    return SimplifyLoop(i, node);
                if (node.op_ == Op_::LOOP_OUT)
                    return SimplifyLoopOut(i, node);
                return SimplifyNonConstant(i, node);
            }

            void RemapGuards(const std::vector<size_t>& src, std::vector<size_t>* dst) const {
                dst->reserve(src.size());
                std::vector<bool> seen(out_.Slots(), false);
                for (auto s : src) {
                    const size_t mapped = remap_[s];
                    if (!seen[mapped]) {
                        seen[mapped] = true;
                        dst->push_back(mapped);
                    }
                }
            }

        public:
            explicit Simplifier_(const Graph_& raw, const ComparisonInputs_& compared, size_t marketInputs, bool hoistMarketDiv, bool forwardOnly)
                : raw_(raw), compared_(compared), marketInputs_(marketInputs == NO_OPERAND ? raw.active_ : marketInputs),
                  hoistMarketDiv_(hoistMarketDiv), forwardOnly_(forwardOnly),
                  out_{raw.active_, raw.normals_, raw.passiveParams_}, remap_(raw.Slots(), NO_OPERAND),
                  bodyRemap_(raw.loopBodies_.size(), NO_OPERAND), hoistedBodies_(raw.loopBodies_.size()),
                  isConst_(raw.Inputs(), false), constVal_(raw.Inputs(), 0.0),
                  isActive_(raw.Inputs(), false), isMarket_(raw.Inputs(), false), isBoundedFinite_(raw.Inputs(), false),
                  degreeGuarded_(raw.Slots(), false) {
                const size_t rawSlots = raw_.Slots();
                Admit(rawSlots <= MAX_SLOTS, "Invalid JIT graph");
                ValidateOutputs(rawSlots);
                out_.tables_ = raw_.tables_;
                out_.runtimeStepParams_ = raw_.runtimeStepParams_;
                out_.nodes_.reserve(raw_.nodes_.size());
                constMap_.reserve(64);
                cse_.reserve(raw_.nodes_.size() + 16);
                ValidateGuards(rawSlots);
                InitInputs(raw_.Inputs());
            }

            Graph_ Run() {
                const size_t first = raw_.Inputs();
                const size_t rawSlots = raw_.Slots();
                for (size_t i = first; i < rawSlots; ++i)
                    remap_[i] = SimplifyNode(i, first);
                if (raw_.outputs_.empty()) {
                    out_.root_ = remap_[raw_.root_];
                } else {
                    out_.outputs_.reserve(raw_.outputs_.size());
                    for (const size_t s : raw_.outputs_)
                        out_.outputs_.push_back(remap_[s]);
                    out_.root_ = out_.outputs_.front();
                }
                RemapGuards(raw_.guards_.spots_, &out_.guards_.spots_);
                RemapGuards(raw_.guards_.denominators_, &out_.guards_.denominators_);
                RemapGuards(raw_.guards_.degrees_, &out_.guards_.degrees_);
                return std::move(out_);
            }
        };

        Graph_ Simplify(const Graph_& raw, const ComparisonInputs_& compared, size_t marketInputs, bool hoistMarketDiv, bool forwardOnly) {
            return Simplifier_(raw, compared, marketInputs, hoistMarketDiv, forwardOnly).Run();
        }

        // Logical slots are stable cache keys. Only values read by reverse or by the caller survive the forward sweep.
        struct Primals_ {
            static constexpr std::uint8_t NO_REG = 255;
            static constexpr std::uint8_t FREG_BASE = 6;
            static constexpr std::uint8_t FREG_COUNT = 10;

            struct Use_ {
                bool active_ = false, varies_ = false, reverse_ = false, callerPinned_ = false, uniform_ = false;
            };
            const ComparisonInputs_& compared_;
            std::vector<Use_> use_;
            std::vector<Slot_> address_, market_, path_, fusedMul_;
            std::vector<bool> fusedSkipped_;
            std::vector<std::uint8_t> freg_;
            size_t count_;
            size_t marketEnd_ = 0;
            std::uint8_t fregCount_ = FREG_COUNT;
            size_t spills_ = 0;

            [[nodiscard]] bool Active(Slot_ slot) const { return slot != NO_SLOT && use_[slot].active_; }
            [[nodiscard]] bool MarketValue(Slot_ slot) const { return slot != NO_SLOT && !use_[slot].varies_; }
            [[nodiscard]] bool Varies(Slot_ slot) const { return slot != NO_SLOT && use_[slot].varies_; }
            [[nodiscard]] bool IsInlineConst(const Graph_& g, Slot_ slot) const {
                return slot != NO_SLOT && slot >= g.Inputs() && g.nodes_[slot - g.Inputs()].op_ == Op_::CONSTANT && !use_[slot].callerPinned_;
            }
            [[nodiscard]] bool IsDirectParam(const Graph_& g, Slot_ slot) const {
                return slot != NO_SLOT && slot >= g.Inputs() && g.nodes_[slot - g.Inputs()].op_ == Op_::PARAM && !use_[slot].callerPinned_;
            }
            [[nodiscard]] bool IsUnpinnedStatic(const Graph_& g, Slot_ slot) const { return IsInlineConst(g, slot) || IsDirectParam(g, slot); }

            static bool IsReciprocal(const Graph_& g, const Node_& node) {
                if (node.op_ != Op_::DIV)
                    return false;
                const size_t first = g.Inputs();
                return node.left_ >= first && g.nodes_[node.left_ - first].op_ == Op_::CONSTANT && g.nodes_[node.left_ - first].literal_ == 1.0;
            }

            static bool PinsLeftInReverse(Op_ op) {
                return op == Op_::LOG || op == Op_::ABS || op == Op_::NCDF || op == Op_::ERFC || op == Op_::SELECT;
            }

            bool AnyActiveSlot(const std::vector<size_t>& slots) const {
                for (const size_t s : slots)
                    if (Active(static_cast<Slot_>(s)))
                        return true;
                return false;
            }

            bool BindLoopNode(const Graph_& g, const Node_& node, size_t i) {
                if (node.op_ == Op_::LOOP) {
                    const auto& call = g.loopCalls_[node.right_];
                    const auto& body = *g.loopBodies_[call.bodyId_];
                    use_[i].varies_ = true;
                    use_[i].active_ = AnyActiveSlot(call.invariants_) || AnyActiveSlot(call.initCarries_) || AnyActiveSlot(call.stepInputs_) ||
                                      !body.body_.tables_.empty();
                    return true;
                }
                if (node.op_ == Op_::LOOP_OUT) {
                    use_[i].varies_ = true;
                    use_[i].active_ = Active(node.left_);
                    return true;
                }
                if (node.op_ == Op_::LOOKUP2D) {
                    use_[i].varies_ = Varies(node.left_) || Varies(node.right_);
                    use_[i].active_ = true;
                    return true;
                }
                return false;
            }

            [[nodiscard]] bool NodeActive(const Node_& node) const {
                if (node.op_ == Op_::SELECT)
                    return Active(node.right_) || Active(node.third_);
                return !IsMaskOp(node.op_) && (Active(node.left_) || Active(node.right_));
            }

            [[nodiscard]] bool Uniform(Slot_ slot) const { return slot == NO_SLOT || use_[slot].uniform_; }

            void Bind(const Graph_& g, const Node_& node, size_t i) {
                if (node.op_ == Op_::CONSTANT || node.op_ == Op_::PARAM) {
                    use_[i].uniform_ = true;
                    return;
                }
                if (BindLoopNode(g, node, i))
                    return;
                use_[i].varies_ = Varies(node.left_) || Varies(node.right_) || Varies(node.third_);
                use_[i].active_ = NodeActive(node);
                use_[i].uniform_ = Uniform(node.left_) && Uniform(node.right_) && Uniform(node.third_);
            }

            template <class F_> void PinNonConst(const Graph_& g, Slot_ slot, const F_& pin) const {
                if (slot != NO_SLOT && !IsUnpinnedStatic(g, slot))
                    pin(slot);
            }

            template <class F_> void PinDiv(const Graph_& g, size_t i, const Node_& node, const F_& pin) const {
                if (IsReciprocal(g, node)) {
                    if (Active(node.right_))
                        pin(i);
                    return;
                }
                PinNonConst(g, node.right_, pin);
                if (Active(node.right_))
                    pin(i);
            }

            template <class F_> void PinSpecialReverse(const Graph_& g, size_t i, const Node_& node, const F_& pin) const {
                if (node.op_ == Op_::SQRT || node.op_ == Op_::EXP) {
                    pin(i);
                    return;
                }
                if (node.op_ == Op_::NPDF) {
                    pin(i);
                    PinNonConst(g, node.left_, pin);
                    return;
                }
                if (node.op_ == Op_::POW) {
                    pin(i);
                    PinNonConst(g, node.left_, pin);
                    PinNonConst(g, node.right_, pin);
                    return;
                }
                if (PinsLeftInReverse(node.op_))
                    PinNonConst(g, node.left_, pin);
            }

            template <class F_> bool PinLoopOrMul(const Graph_& g, const Node_& node, const F_& pin) const {
                if (node.op_ == Op_::LOOP) {
                    const auto& call = g.loopCalls_[node.right_];
                    for (const size_t s : call.invariants_)
                        PinNonConst(g, static_cast<Slot_>(s), pin);
                    for (const size_t s : call.stepInputs_)
                        PinNonConst(g, static_cast<Slot_>(s), pin);
                    return true;
                }
                if (node.op_ == Op_::LOOP_OUT)
                    return true;
                if (node.op_ == Op_::MUL) {
                    if (Active(node.left_))
                        PinNonConst(g, node.right_, pin);
                    if (Active(node.right_))
                        PinNonConst(g, node.left_, pin);
                    return true;
                }
                return false;
            }

            template <class F_> void PinReverse(const Graph_& g, size_t i, const Node_& node, const F_& pin) const {
                if (PinLoopOrMul(g, node, pin))
                    return;
                if (node.op_ == Op_::LOOKUP2D) {
                    PinNonConst(g, node.left_, pin);
                    PinNonConst(g, node.right_, pin);
                    return;
                }
                if (node.op_ == Op_::DIV) {
                    PinDiv(g, i, node, pin);
                    return;
                }
                if (IsExtremumOp(node.op_)) {
                    PinNonConst(g, node.left_, pin);
                    PinNonConst(g, node.right_, pin);
                    return;
                }
                PinSpecialReverse(g, i, node, pin);
            }

            template <class F_> void PinMarketSlot(const Graph_& g, Slot_ arg, const F_& pin) const {
                if (MarketValue(arg) && !IsUnpinnedStatic(g, arg))
                    pin(arg);
            }

            template <class F_> void PinLoopMarketArgs(const Graph_& g, const LoopCall_& call, const F_& pin) const {
                for (const size_t s : call.invariants_)
                    PinMarketSlot(g, static_cast<Slot_>(s), pin);
                for (const size_t s : call.initCarries_)
                    PinMarketSlot(g, static_cast<Slot_>(s), pin);
                for (const size_t s : call.stepInputs_)
                    PinMarketSlot(g, static_cast<Slot_>(s), pin);
            }

            template <class F_> void PinFusedMarketArgs(const Graph_& g, const Node_& node, Slot_ m, const F_& pin) const {
                const auto& mul = g.nodes_[m - g.Inputs()];
                const Slot_ other = node.left_ == m ? node.right_ : node.left_;
                for (auto arg : {mul.left_, mul.right_, other})
                    PinMarketSlot(g, arg, pin);
            }

            static bool IsStaticOrLoopOut(Op_ op) { return op == Op_::LOOP_OUT || op == Op_::CONSTANT || op == Op_::PARAM; }

            template <class F_> void PinMarketArgs(const Graph_& g, const Node_& node, Slot_ i, const F_& pin) const {
                if (!g.normals_ || IsStaticOrLoopOut(node.op_))
                    return;
                if (node.op_ == Op_::LOOP) {
                    PinLoopMarketArgs(g, g.loopCalls_[node.right_], pin);
                    return;
                }
                if (fusedMul_[i] != NO_SLOT) {
                    PinFusedMarketArgs(g, node, fusedMul_[i], pin);
                    return;
                }
                if (node.op_ == Op_::LOOKUP2D) {
                    PinMarketSlot(g, node.left_, pin);
                    PinMarketSlot(g, node.right_, pin);
                    return;
                }
                for (auto arg : {node.left_, node.right_, node.third_})
                    PinMarketSlot(g, arg, pin);
            }

            [[nodiscard]] bool ShouldPlaceInPath(const Graph_& g, Slot_ i, bool forceAllPath) const {
                return forceAllPath || use_[i].varies_ || !g.normals_;
            }

            [[nodiscard]] bool IsSkippedPartitionNode(const Node_& node, Slot_ i, const std::vector<Slot_>& last) const {
                const bool unpinnedStatic = (node.op_ == Op_::CONSTANT || node.op_ == Op_::PARAM) && !use_[i].callerPinned_;
                return !last[i] || fusedSkipped_[i] || unpinnedStatic;
            }

            template <class F_> void Partition(const Graph_& g, const std::vector<Slot_>& last, bool forceAllPath, const F_& pin) {
                const auto first = g.Inputs();
                const auto end = g.Slots();
                for (Slot_ i = static_cast<Slot_>(first); i < end; ++i) {
                    const auto& node = g.nodes_[i - first];
                    if (IsSkippedPartitionNode(node, i, last))
                        continue;
                    if (ShouldPlaceInPath(g, i, forceAllPath)) {
                        path_.push_back(i);
                        if (!forceAllPath)
                            PinMarketArgs(g, node, i, pin);
                    } else {
                        market_.push_back(i);
                    }
                }
            }

            using Pinned_ = std::array<Slot_, 128>;
            using Slots_ = std::vector<Slot_>;

            bool ReuseMarket(const Graph_& g, Pinned_* pinned, Slot_ i) {
                const auto first = g.Inputs();
                const auto& node = g.nodes_[i - first];
                auto& match = (*pinned)[(31U * node.left_ + node.right_ + 997U * node.third_) % pinned->size()];
                if (match != NO_SLOT && g.nodes_[match - first] == node) {
                    address_[i] = address_[match];
                    return true;
                }
                match = i;
                return false;
            }

            void ReleaseSlot(Slot_ arg, Slot_ i, size_t first, const Slots_& last, Slots_* available, std::vector<std::uint8_t>* freeRegs) const {
                if (arg == NO_SLOT || arg < first || last[arg] != i)
                    return;
                if (freg_[arg] != NO_REG) {
                    if (freeRegs)
                        freeRegs->push_back(freg_[arg]);
                } else if (address_[arg] != NO_SLOT) {
                    available->push_back(address_[arg]);
                }
            }

            void ReleaseLoop(const LoopCall_& call,
                             Slot_ i,
                             size_t first,
                             const Slots_& last,
                             Slots_* available,
                             std::vector<std::uint8_t>* freeRegs) const {
                std::vector<Slot_> seen;
                seen.reserve(call.invariants_.size() + call.initCarries_.size() + call.stepInputs_.size());
                const auto visit = [&](size_t raw) {
                    const auto arg = static_cast<Slot_>(raw);
                    if (std::find(seen.begin(), seen.end(), arg) == seen.end()) {
                        seen.push_back(arg);
                        ReleaseSlot(arg, i, first, last, available, freeRegs);
                    }
                };
                for (const size_t s : call.invariants_)
                    visit(s);
                for (const size_t s : call.initCarries_)
                    visit(s);
                for (const size_t s : call.stepInputs_)
                    visit(s);
            }

            void ReleaseFused(const Graph_& g,
                              const Node_& node,
                              Slot_ i,
                              size_t first,
                              const Slots_& last,
                              Slots_* available,
                              std::vector<std::uint8_t>* freeRegs) const {
                const Slot_ m = fusedMul_[i];
                const auto& mul = g.nodes_[m - first];
                const Slot_ other = node.left_ == m ? node.right_ : node.left_;
                ReleaseSlot(mul.left_, i, first, last, available, freeRegs);
                if (mul.right_ != mul.left_)
                    ReleaseSlot(mul.right_, i, first, last, available, freeRegs);
                if (other != mul.left_ && other != mul.right_)
                    ReleaseSlot(other, i, first, last, available, freeRegs);
            }

            void ReleaseDirectOperands(const Node_& node,
                                       Slot_ i,
                                       size_t first,
                                       const Slots_& last,
                                       Slots_* available,
                                       std::vector<std::uint8_t>* freeRegs) const {
                ReleaseSlot(node.left_, i, first, last, available, freeRegs);
                if (node.right_ != node.left_)
                    ReleaseSlot(node.right_, i, first, last, available, freeRegs);
                if (node.op_ != Op_::LOOKUP2D && node.third_ != node.left_ && node.third_ != node.right_)
                    ReleaseSlot(node.third_, i, first, last, available, freeRegs);
            }

            void Release(const Graph_& g,
                         const Node_& node,
                         Slot_ i,
                         size_t first,
                         const Slots_& last,
                         Slots_* available,
                         std::vector<std::uint8_t>* freeRegs) const {
                if (node.op_ == Op_::LOOP) {
                    ReleaseLoop(g.loopCalls_[node.right_], i, first, last, available, freeRegs);
                    return;
                }
                if (node.op_ == Op_::LOOP_OUT || node.op_ == Op_::CONSTANT || node.op_ == Op_::PARAM)
                    return;
                if (fusedMul_[i] != NO_SLOT) {
                    ReleaseFused(g, node, i, first, last, available, freeRegs);
                    return;
                }
                ReleaseDirectOperands(node, i, first, last, available, freeRegs);
            }

            Slot_ Allocate(Slots_* available) {
                if (available->empty())
                    return static_cast<Slot_>(count_++);
                const auto result = available->back();
                available->pop_back();
                return result;
            }

            void AssignMarket(const Graph_& g, const Slots_& last, Slots_* available, std::vector<std::uint8_t>* freeRegs) {
                const auto first = g.Inputs();
                const auto end = g.Slots();
                Pinned_ pinned;
                pinned.fill(NO_SLOT);
                size_t kept = 0;
                for (size_t pos = 0; pos < market_.size(); ++pos) {
                    const auto i = market_[pos];
                    Release(g, g.nodes_[i - first], i, first, last, available, freeRegs);
                    // Share permanent market value slots while preserving separate ordered reverse pullbacks.
                    if (fusedMul_[i] == NO_SLOT && last[i] == end && ReuseMarket(g, &pinned, i))
                        continue;
                    market_[kept++] = i;
                    if (pos + 1 < market_.size() && last[i] == market_[pos + 1])
                        continue;
                    address_[i] = Allocate(available);
                }
                market_.resize(kept);
            }

            [[nodiscard]] bool PassesInYmm0(const Graph_& g, size_t pos, Slot_ i, const Slots_& last) const {
                if (pos + 1 >= path_.size() || last[i] != path_[pos + 1])
                    return false;
                return g.nodes_[path_[pos + 1] - g.Inputs()].op_ != Op_::LOOP;
            }

            void ExpirePathRegs(Slot_ i, const Slots_& last, Slots_* activeRegs, std::vector<std::uint8_t>* freeRegs) const {
                size_t keep = 0;
                for (size_t k = 0; k < activeRegs->size(); ++k) {
                    const Slot_ v = (*activeRegs)[k];
                    if (last[v] <= i)
                        freeRegs->push_back(freg_[v]);
                    else
                        (*activeRegs)[keep++] = v;
                }
                activeRegs->resize(keep);
            }

            static bool BetterEvictVictim(Slot_ cur, Slot_ prev, const Slots_& last, const std::vector<std::uint16_t>& useCount) {
                return last[cur] > last[prev] || (last[cur] == last[prev] && useCount[cur] < useCount[prev]);
            }

            static size_t PickEvictVictim(const Slots_& activeRegs, const Slots_& last, const std::vector<std::uint16_t>& useCount) {
                size_t best = 0;
                for (size_t k = 1; k < activeRegs.size(); ++k)
                    if (BetterEvictVictim(activeRegs[k], activeRegs[best], last, useCount))
                        best = k;
                return best;
            }

            void AllocatePathReg(Slot_ i,
                                 const Slots_& last,
                                 const std::vector<std::uint16_t>& useCount,
                                 Slots_* activeRegs,
                                 std::vector<std::uint8_t>* freeRegs) {
                if (!freeRegs->empty()) {
                    freg_[i] = freeRegs->back();
                    freeRegs->pop_back();
                    activeRegs->push_back(i);
                    return;
                }
                ++spills_;
                if (activeRegs->empty())
                    return;
                const size_t idx = PickEvictVictim(*activeRegs, last, useCount);
                const Slot_ victim = (*activeRegs)[idx];
                if (!BetterEvictVictim(victim, i, last, useCount))
                    return;
                freg_[i] = freg_[victim];
                freg_[victim] = NO_REG;
                (*activeRegs)[idx] = i;
            }

            void SelectPathRegs(const Graph_& g,
                                const Slots_& last,
                                const std::vector<std::uint16_t>& useCount,
                                bool allowYmm0,
                                std::vector<std::uint8_t>* freeRegs) {
                const auto first = g.Inputs();
                const auto end = g.Slots();
                Slots_ activeRegs;
                activeRegs.reserve(fregCount_);
                for (size_t pos = 0; pos < path_.size(); ++pos) {
                    const auto i = path_[pos];
                    const auto& node = g.nodes_[i - first];
                    ExpirePathRegs(i, last, &activeRegs, freeRegs);
                    if (node.op_ == Op_::LOOP || (allowYmm0 && PassesInYmm0(g, pos, i, last)) || last[i] >= end)
                        continue;
                    AllocatePathReg(i, last, useCount, &activeRegs, freeRegs);
                }
            }

            void AssignPathMemory(const Graph_& g, const Slots_& last, bool allowYmm0, Slots_* available) {
                const auto first = g.Inputs();
                for (size_t pos = 0; pos < path_.size(); ++pos) {
                    const auto i = path_[pos];
                    const auto& node = g.nodes_[i - first];
                    Release(g, node, i, first, last, available, nullptr);
                    if (node.op_ == Op_::LOOP || (allowYmm0 && PassesInYmm0(g, pos, i, last)) || freg_[i] != NO_REG)
                        continue;
                    address_[i] = Allocate(available);
                }
            }

            void Assign(const Graph_& g,
                        const Slots_& last,
                        const std::vector<std::uint16_t>& useCount,
                        bool allowYmm0,
                        bool separatePathSlots) {
                Slots_ available;
                std::vector<std::uint8_t> freeRegs;
                freeRegs.reserve(fregCount_);
                for (std::uint8_t r = fregCount_; r > 0; --r)
                    freeRegs.push_back(r - 1);
                AssignMarket(g, last, &available, &freeRegs);
                marketEnd_ = count_;
                if (separatePathSlots)
                    available.clear();
                SelectPathRegs(g, last, useCount, allowYmm0, &freeRegs);
                AssignPathMemory(g, last, allowYmm0, &available);
            }

            void MarkSingleOperand(Slot_ arg, size_t i, Slots_* last, std::vector<std::uint16_t>* useCount) {
                if (arg == NO_SLOT)
                    return;
                ++(*useCount)[arg];
                if (!(*last)[arg])
                    (*last)[arg] = static_cast<Slot_>(i);
                if (use_[i].reverse_ && Active(arg))
                    use_[arg].reverse_ = true;
            }

            void MarkLoopOperands(const LoopCall_& call, size_t i, Slots_* last, std::vector<std::uint16_t>* useCount) {
                for (const size_t s : call.invariants_)
                    MarkSingleOperand(static_cast<Slot_>(s), i, last, useCount);
                for (const size_t s : call.initCarries_)
                    MarkSingleOperand(static_cast<Slot_>(s), i, last, useCount);
                for (const size_t s : call.stepInputs_)
                    MarkSingleOperand(static_cast<Slot_>(s), i, last, useCount);
            }

            void MarkOperands(const Graph_& g, const Node_& node, size_t i, Slots_* last, std::vector<std::uint16_t>* useCount) {
                if (node.op_ == Op_::LOOP) {
                    MarkLoopOperands(g.loopCalls_[node.right_], i, last, useCount);
                    return;
                }
                if (node.op_ == Op_::LOOP_OUT) {
                    MarkSingleOperand(node.left_, i, last, useCount);
                    return;
                }
                if (node.op_ == Op_::LOOKUP2D) {
                    MarkSingleOperand(node.left_, i, last, useCount);
                    MarkSingleOperand(node.right_, i, last, useCount);
                    return;
                }
                for (auto arg : {node.left_, node.right_, node.third_})
                    MarkSingleOperand(arg, i, last, useCount);
            }

            [[nodiscard]] bool CanFuseMul(const Graph_& g,
                                          Slot_ m,
                                          Slot_ i,
                                          bool forceAllPath,
                                          const std::vector<std::uint16_t>& useCount,
                                          const Slots_& last) const {
                const size_t first = g.Inputs();
                return m >= first && g.nodes_[m - first].op_ == Op_::MUL && useCount[m] == 1 && last[m] == i && !use_[m].callerPinned_ &&
                       ShouldPlaceInPath(g, m, forceAllPath) == ShouldPlaceInPath(g, i, forceAllPath);
            }

            [[nodiscard]] Slot_ FindFusableMul(const Graph_& g,
                                               const Node_& node,
                                               Slot_ i,
                                               bool forceAllPath,
                                               const std::vector<std::uint16_t>& useCount,
                                               const Slots_& last) const {
                if (!last[i] || (node.op_ != Op_::ADD && node.op_ != Op_::SUB) || node.left_ == node.right_)
                    return NO_SLOT;
                if (CanFuseMul(g, node.right_, i, forceAllPath, useCount, last))
                    return node.right_;
                return CanFuseMul(g, node.left_, i, forceAllPath, useCount, last) ? node.left_ : NO_SLOT;
            }

            void PlanFmaFusion(const Graph_& g, const std::vector<std::uint16_t>& useCount, bool forceAllPath, Slots_* last) {
                const size_t first = g.Inputs();
                const auto end = static_cast<Slot_>(g.Slots());
                for (Slot_ i = static_cast<Slot_>(first); i < end; ++i) {
                    if (compared_.Contains(i))
                        continue;
                    const Slot_ m = FindFusableMul(g, g.nodes_[i - first], i, forceAllPath, useCount, *last);
                    if (m == NO_SLOT)
                        continue;
                    const auto& mul = g.nodes_[m - first];
                    (*last)[mul.left_] = std::max((*last)[mul.left_], i);
                    (*last)[mul.right_] = std::max((*last)[mul.right_], i);
                    fusedMul_[i] = m;
                    fusedSkipped_[m] = true;
                }
            }

            void InitBindAndLoopPins(const Graph_& g, bool forceAllPath, Slots_* last) {
                const size_t first = g.Inputs();
                const auto end = static_cast<Slot_>(g.Slots());
                for (size_t i = 0; i < first; ++i) {
                    address_[i] = static_cast<Slot_>(i);
                    use_[i] = {i < g.active_, forceAllPath || i >= g.active_, false, false};
                }
                for (size_t i = first; i < end; ++i) {
                    Bind(g, g.nodes_[i - first], i);
                    if (g.nodes_[i - first].op_ == Op_::LOOP)
                        (*last)[i] = end;
                }
            }

            template <class F_> static void PinLoopStepInputs(const Graph_& g, const F_& pinCaller) {
                for (const auto& call : g.loopCalls_) {
                    for (const size_t s : call.stepInputs_) {
                        Admit(s < g.active_ || s >= g.Inputs(), "Unsupported JIT loop step input");
                        pinCaller(s);
                    }
                }
            }

            template <class F_>
            void MarkBackward(const Graph_& g, const F_& pin, Slots_* last, std::vector<std::uint16_t>* useCount) {
                const size_t first = g.Inputs();
                for (size_t i = g.Slots(); i-- > first;) {
                    const auto& node = g.nodes_[i - first];
                    if (!(*last)[i] || node.op_ == Op_::CONSTANT || node.op_ == Op_::PARAM)
                        continue;
                    MarkOperands(g, node, i, last, useCount);
                    if (use_[i].reverse_)
                        PinReverse(g, i, node, pin);
                }
            }

            Primals_(const Graph_& g,
                     Guards_* guards,
                     const ComparisonInputs_& compared,
                     bool forceAllPath = false,
                     bool forwardOnly = false,
                     bool enableFma = false,
                     std::uint8_t fregCount = FREG_COUNT,
                     bool allowYmm0 = true,
                     bool separatePathSlots = false)
                : compared_(compared), use_(g.Slots()), address_(g.Slots(), NO_SLOT), fusedMul_(g.Slots(), NO_SLOT), fusedSkipped_(g.Slots(), false),
                  freg_(g.Slots(), NO_REG), count_(g.Inputs()), fregCount_(fregCount) {
                const auto end = static_cast<Slot_>(g.Slots());
                std::vector<Slot_> last(end, 0);
                std::vector<std::uint16_t> useCount(end, 0);
                InitBindAndLoopPins(g, forceAllPath, &last);
                const auto pinCaller = [&](size_t slot) {
                    Admit(slot < end, "Invalid JIT output");
                    last[slot] = end;
                    use_[slot].callerPinned_ = true;
                };
                const auto pin = [&](size_t slot) {
                    Admit(slot < end, "Invalid JIT output");
                    last[slot] = end;
                };
                for (size_t k = 0; k < g.OutputCount(); ++k) {
                    const size_t out = g.OutputAt(k);
                    pinCaller(out);
                    use_[out].reverse_ = !forwardOnly && use_[out].active_;
                }
                guards->Visit(pinCaller);
                PinLoopStepInputs(g, pinCaller);
                MarkBackward(g, pin, &last, &useCount);
                if (enableFma)
                    PlanFmaFusion(g, useCount, forceAllPath, &last);
                Partition(g, last, forceAllPath, pin);
                Assign(g, last, useCount, allowYmm0, separatePathSlots);
                guards->Visit([&](size_t& slot) { slot = address_[slot]; });
            }

            void PinLoopInputRegs(const LoopBody_& lb, std::uint8_t minFreeReg) {
                if (minFreeReg >= fregCount_)
                    return;
                std::array<bool, 32> used{};
                for (const auto i : path_)
                    if (freg_[i] != NO_REG)
                        used[freg_[i]] = true;
                std::vector<std::uint8_t> avail;
                avail.reserve(fregCount_ - minFreeReg);
                for (std::uint8_t r = minFreeReg; r < fregCount_; ++r)
                    if (!used[r])
                        avail.push_back(r);
                if (avail.empty())
                    return;
                const size_t first = lb.body_.Inputs();
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                std::vector<std::uint32_t> uses(lb.body_.active_, 0);
                const auto countArg = [&](Slot_ s) {
                    if (s != NO_SLOT && s < lb.body_.active_)
                        ++uses[s];
                };
                for (const auto i : path_) {
                    const auto& n = lb.body_.nodes_[i - first];
                    if (fusedMul_[i] != NO_SLOT) {
                        const auto& mul = lb.body_.nodes_[fusedMul_[i] - first];
                        const Slot_ other = n.left_ == fusedMul_[i] ? n.right_ : n.left_;
                        countArg(mul.left_);
                        countArg(mul.right_);
                        countArg(other);
                        continue;
                    }
                    if (n.op_ == Op_::LOOKUP2D) {
                        countArg(n.left_);
                        countArg(n.right_);
                    } else {
                        countArg(n.left_);
                        countArg(n.right_);
                        countArg(n.third_);
                    }
                }
                size_t nextAvail = 0;
                std::vector<size_t> carryOrder;
                carryOrder.reserve(lb.carries_);
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (uses[carryBase + k] > 0)
                        carryOrder.push_back(carryBase + k);
                std::stable_sort(carryOrder.begin(), carryOrder.end(), [&](size_t a, size_t b) { return uses[a] > uses[b]; });
                for (const size_t slot : carryOrder) {
                    if (nextAvail >= avail.size())
                        return;
                    freg_[slot] = avail[nextAvail++];
                }
                std::vector<size_t> invOrder;
                invOrder.reserve(lb.invariants_);
                for (size_t j = 0; j < lb.invariants_; ++j)
                    if (uses[j] > 0)
                        invOrder.push_back(j);
                std::stable_sort(invOrder.begin(), invOrder.end(), [&](size_t a, size_t b) { return uses[a] > uses[b]; });
                for (const size_t slot : invOrder) {
                    if (nextAvail >= avail.size())
                        return;
                    freg_[slot] = avail[nextAvail++];
                }
            }
        };

        struct CompiledCode_ {
            virtual ~CompiledCode_() = default;
            [[nodiscard]] virtual size_t CodeBytes() const = 0;
            [[nodiscard]] virtual Kernel_ Kernel(const std::shared_ptr<const CompiledCode_>& owner, bool hit) const = 0;
        };

        template <bool AVX512_> class Code_ final : public CompiledCode_, private Xbyak::CodeGenerator {
            using VReg = std::conditional_t<AVX512_, Xbyak::Zmm, Xbyak::Ymm>;
            using I32Reg = std::conditional_t<AVX512_, Xbyak::Ymm, Xbyak::Xmm>;
            using PackType_ = std::conditional_t<AVX512_, Pack512_, Pack_>;
            static constexpr size_t LANES = AVX512_ ? 8 : 4;
            static constexpr size_t PACK_BYTES = LANES * sizeof(double);
            static constexpr int PB = static_cast<int>(PACK_BYTES);
            static constexpr int NUM_VREGS = AVX512_ ? 32 : 16;
            static constexpr std::uint8_t FREG_COUNT = AVX512_ ? 26 : 10;
            static constexpr std::uint8_t DUAL_FREG_BASE = 10;
            static constexpr std::uint8_t DUAL_FREG_COUNT = static_cast<std::uint8_t>((NUM_VREGS - DUAL_FREG_BASE) / 2);
            static constexpr Slot_ REV_REGS = AVX512_ ? 29 : 13;
            static constexpr Slot_ DUAL_REV_REGS = AVX512_ ? 14 : 6;
            static constexpr size_t MAX_DUAL_PATH_NODES = 240;
            static constexpr size_t MAX_DUAL_FRAME_BYTES = 3584;
            static constexpr int LOOP_FWD_FLAG_OFF = (NUM_VREGS - 6) * PB;
            static constexpr int LOOP_FWD_OUTER_OFF = LOOP_FWD_FLAG_OFF + 8;
            static constexpr int LOOP_FWD_STEPIN_OFF = LOOP_FWD_FLAG_OFF + 16;
            static constexpr int LOOP_FWD_BRACKET_OFF = LOOP_FWD_FLAG_OFF + 24;
            static constexpr int LOOP_REV_OUTER_OFF = (NUM_VREGS - 3) * PB;
            static constexpr int LOOP_REV_STEPOUT_OFF = LOOP_REV_OUTER_OFF + 8;
            static constexpr int LOOP_REV_STEPIN_OFF = LOOP_REV_OUTER_OFF + 16;
            static constexpr int LOOP_REV_BRACKET_OFF = LOOP_REV_OUTER_OFF + 24;
            static VReg V(int r) { return VReg(r); }
            static I32Reg I32(int r) { return I32Reg(r); }

            enum class LookupColMode_ { SameOnly, DiffOnly, Runtime };

            struct StepBracket_ {
                std::uint32_t loCol_ = 0;
                std::uint32_t sameCol_ = 1;
                double wt_ = 0.0;
            };
            static_assert(sizeof(StepBracket_) == 16);

            struct BodyStepLookup_ {
                size_t rtIdx_ = 0;
                size_t paramIdx_ = 0;
            };

            struct StepBracketPlan_ {
                size_t paramByteOff_ = 0;
                size_t bracketByteOff_ = 0;
                size_t steps_ = 0;
                size_t stepParams_ = 0;
                std::vector<BodyStepLookup_> lookups_;
            };

            static void ResolveStepBracketsHost(std::uint8_t* space,
                                                const Lookup2DRuntime_* tables,
                                                const StepBracketPlan_* plans,
                                                size_t planCount) noexcept {
                for (size_t p = 0; p < planCount; ++p) {
                    const auto& pl = plans[p];
                    const auto* params = reinterpret_cast<const double*>(space + pl.paramByteOff_);
                    auto* dst = reinterpret_cast<StepBracket_*>(space + pl.bracketByteOff_);
                    const size_t nLookups = pl.lookups_.size();
                    for (size_t s = 0; s < pl.steps_; ++s) {
                        const double* sp = params + s * pl.stepParams_;
                        for (size_t e = 0; e < nLookups; ++e) {
                            const auto& lu = pl.lookups_[e];
                            size_t loCol = 0, hiCol = 0;
                            double wt = 0.0;
                            ResolveTimeBracket(tables[lu.rtIdx_], sp[lu.paramIdx_], &loCol, &hiCol, &wt);
                            dst[s * nLookups + e] = {static_cast<std::uint32_t>(loCol), loCol == hiCol ? 1U : 0U, wt};
                        }
                    }
                }
            }

            struct TableSub_ {
                Xbyak::Label findLowerLabel_;
                Xbyak::Label fwdSameLabel_;
                Xbyak::Label fwdDiffLabel_;
                Xbyak::Label fwdDynTLabel_;
                Xbyak::Label fwdPreResolvedLabel_;
                Xbyak::Label revSameLabel_;
                Xbyak::Label revDiffLabel_;
                Xbyak::Label revDynTLabel_;
                Xbyak::Label revPreResolvedLabel_;
                bool usedFwdSame_ = false;
                bool usedFwdDiff_ = false;
                bool usedFwdDynT_ = false;
                bool usedFwdPreResolved_ = false;
                bool usedRevSame_ = false;
                bool usedRevDiff_ = false;
                bool usedRevDynT_ = false;
                bool usedRevPreResolved_ = false;

                bool UsedFwd() const { return usedFwdSame_ || usedFwdDiff_ || usedFwdDynT_ || usedFwdPreResolved_; }
                bool UsedRev() const { return usedRevSame_ || usedRevDiff_ || usedRevDynT_ || usedRevPreResolved_; }
            };

            struct LoopMode_ {
                bool active_ = false;
                size_t invariants_ = 0;
                size_t stepInputs_ = 0;
                size_t carries_ = 0;
                size_t stepParams_ = 0;
                size_t stepNormals_ = 0;
                size_t bodyInputs_ = 0;
                size_t bodyActive_ = 0;
                const std::vector<size_t>* tableMap_ = nullptr;
                bool directStepIn_ = false;
                const std::vector<BodyStepLookup_>* stepLookups_ = nullptr;
            };

            struct CompiledBody_ {
                size_t invariants_ = 0;
                size_t stepInputs_ = 0;
                size_t carries_ = 0;
                size_t stepParams_ = 0;
                size_t stepNormals_ = 0;
                size_t bodyInputs_ = 0;
                size_t bodyActive_ = 0;
                size_t framePacks_ = 0;
                size_t adjPacks_ = 0;
                size_t dualFramePacks_ = 0;
                size_t dualAdjPacks_ = 0;
                bool needsOuter_ = false;
                bool directStepIn_ = false;
                std::vector<BodyStepLookup_> stepLookups_;
                Guards_ guards_;
                Guards_ dualGuards_;
                Xbyak::Label fwdLabel_;
                Xbyak::Label revLabel_;
                Xbyak::Label dualFwdLabel_;
                Xbyak::Label dualRevLabel_;
            };

            size_t primalPacks_ = 0, payoff_ = 0, activeInputs_ = 0;
            size_t forwardSpills_ = 0, reverseSpills_ = 0;
            size_t passiveParams_ = 0, passiveOffset_ = 0;
            size_t loopStepParamCount_ = 0, loopStepParamOffset_ = 0;
            bool runtimeStepParams_ = false;
            EntryProfile_ profile_ = EntryProfile_::ALL;
            bool forwardOnly_ = false;
            bool fma_ = false;
            std::vector<size_t> outputs_;
            std::vector<size_t> outputSeeds_;
            Guards_ guards_;
            std::vector<Lookup2DRuntime_> lookupTables_;
            std::vector<TableSub_> tableSubs_;
            std::vector<size_t> outerTableMap_;
            std::vector<std::vector<size_t>> bodyTableMap_;
            size_t workspacePacks_ = 0;
            size_t loopFailOffset_ = NO_OPERAND;
            size_t loopDiscardOffset_ = NO_OPERAND;
            size_t loopBracketPtrOffset_ = NO_OPERAND;
            size_t loopInvOffset_ = 0;
            size_t loopAdjOffset_ = 0;
            size_t loopInvStride_ = 0;
            size_t loopAdjStride_ = 0;
            std::vector<size_t> loopCarrySeedOffset_;
            std::vector<size_t> loopTapeOffset_;
            std::vector<CompiledBody_> compiledBodies_;
            std::vector<std::pair<const std::vector<double>*, Xbyak::Label>> stepParamPool_;
            std::vector<std::pair<std::vector<std::uint32_t>, Xbyak::Label>> stepU32Pool_;
            std::vector<size_t> callParamIndex_;
            std::vector<size_t> callStepParamByteOff_;
            std::vector<size_t> callStepInIndex_;
            std::vector<size_t> callStaticBracketIdx_;
            std::vector<size_t> callBracketByteOff_;
            std::vector<std::vector<StepBracket_>> staticStepBrackets_;
            std::vector<StepBracketPlan_> stepBracketPlans_;

            static bool IsForwardProfile(EntryProfile_ p) {
                return p == EntryProfile_::FORWARD_ALL || p == EntryProfile_::FORWARD_BATCH || p == EntryProfile_::FORWARD_BATCH_SUM;
            }
            [[nodiscard]] bool EmitAadBatch() const { return profile_ == EntryProfile_::ALL || profile_ == EntryProfile_::AAD_BATCH; }
            [[nodiscard]] bool EmitStandaloneReverse() const { return profile_ == EntryProfile_::ALL; }
            [[nodiscard]] bool EmitForwardSingle() const { return profile_ == EntryProfile_::ALL || profile_ == EntryProfile_::FORWARD_ALL; }
            [[nodiscard]] bool EmitForwardBatch() const {
                return profile_ == EntryProfile_::ALL || profile_ == EntryProfile_::FORWARD_ALL || profile_ == EntryProfile_::FORWARD_BATCH;
            }
            [[nodiscard]] bool EmitForwardBatchSum() const {
                return profile_ == EntryProfile_::ALL || profile_ == EntryProfile_::FORWARD_ALL || profile_ == EntryProfile_::FORWARD_BATCH_SUM;
            }
            struct DualLane_ {
                bool active_ = false;
                bool packB_ = false;
                std::uint8_t fregBase_ = Primals_::FREG_BASE;
                std::uint8_t revRegBase_ = 3;
                size_t marketEnd_ = 0;
                size_t normBytes_ = 0;
                size_t packBAdjOff_ = 0;
                size_t rootSeed_ = NO_OPERAND;
                size_t loopFramePacks_ = 0;
                size_t loopInvStride_ = 0;
                size_t loopAdjStride_ = 0;

                void SetPackA() {
                    packB_ = false;
                    fregBase_ = DUAL_FREG_BASE;
                    revRegBase_ = 3;
                }
                void SetPackB() {
                    packB_ = true;
                    fregBase_ = static_cast<std::uint8_t>(DUAL_FREG_BASE + DUAL_FREG_COUNT);
                    revRegBase_ = static_cast<std::uint8_t>(3 + DUAL_REV_REGS);
                }
            };

            LoopMode_ loopMode_;
            DualLane_ dual_;
            Guards_ dualGuards_;
            std::unique_ptr<Primals_> dualPlan_;
            bool useDualPack_ = false;
            bool useDualLoop_ = false;
            bool checkpoint_ = false;

            struct LoopBlocks_ {
                static constexpr size_t MIN_STEPS = 64;
                size_t steps_, stride_, count_;
                LoopBlocks_(size_t steps, bool enabled)
                    : steps_(steps),
                      stride_(enabled && steps >= MIN_STEPS ? static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(steps)))) : steps),
                      count_(1 + (steps - 1) / stride_) {}

                size_t Length(size_t block) const { return std::min(stride_, steps_ - block * stride_); }
                size_t Saved(size_t block, const CompiledBody_& cb) const { return stride_ * cb.framePacks_ + (block + 1) * cb.carries_; }
            };
            size_t dualFramePacks_ = 0;
            size_t dualAdjOff_ = 0;
            const std::vector<size_t>* loadedFwdInvs_ = nullptr;
            const std::vector<size_t>* activeRevInvs_ = nullptr;
            Xbyak::Label forwardSubLabel_;
            Xbyak::Label reverseSubLabel_;
            Xbyak::Label marketRevSubLabel_;
            std::vector<Slot_> frontierMarket_;
            std::vector<Slot_> marketAdjSlot_;
            size_t marketAdjBase_ = 0;
            bool hoistMarketRev_ = false;
            bool hasPrepare_ = false;
            size_t runOffset_ = 0;
            size_t batchOffset_ = 0;
            size_t forwardOffset_ = 0;
            size_t reverseOffset_ = 0;
            size_t forwardBatchOffset_ = 0;
            size_t forwardBatchSumOffset_ = 0;
            std::unordered_map<std::uint64_t, size_t> constIndex_;
            std::vector<std::pair<std::uint64_t, Xbyak::Label>> constPool_;
            bool usedLaneOffsets_ = false;
            Xbyak::Label laneOffsetsLabel_;

            struct Scratch_ {
                enum class RevScope_ : std::uint8_t { ALL, PATH_ONLY, MARKET_ONLY };
                // Regs 0..2 hold source and temporaries; regs 3..NUM_VREGS-1 hold live adjoints (preserved across math stubs).
                static constexpr Slot_ REGISTERS = REV_REGS;
                std::vector<Slot_> addresses_, freeRegs_, freeMem_, plannedReg_, passTarget_;
                std::vector<bool> inV0_;
                std::array<bool, REGISTERS> inUse_{};
                Slot_ count_ = 0;
                Slot_ fixedSlots_ = 0;
                Slot_ peakCount_ = 0;
                Slot_ regLimit_ = REGISTERS;
                RevScope_ scope_ = RevScope_::ALL;
                const std::vector<Slot_>* prebound_ = nullptr;
                bool usePlanned_ = false;
                size_t spills_ = 0;
                size_t plannedSpills_ = 0;

                Scratch_(const Graph_& g,
                         size_t seed,
                         bool accumulateInputs,
                         const Primals_* plan = nullptr,
                         Slot_ regLimit = REGISTERS,
                         bool planLoops = false,
                         bool allowV0Pass = false,
                         RevScope_ scope = RevScope_::ALL,
                         const std::vector<Slot_>* prebound = nullptr,
                         size_t extraFixed = 0)
                    : addresses_(g.Slots(), NO_SLOT), count_(static_cast<Slot_>(g.active_ + 1 + extraFixed)),
                      fixedSlots_(static_cast<Slot_>(g.active_ + 1 + extraFixed)), peakCount_(static_cast<Slot_>(g.active_ + 1 + extraFixed)),
                      regLimit_(regLimit), scope_(scope), prebound_(prebound) {
                    if (accumulateInputs)
                        for (size_t i = 0; i < g.active_; ++i)
                            addresses_[i] = static_cast<Slot_>(REGISTERS + i);
                    addresses_[g.root_] = static_cast<Slot_>(REGISTERS + seed);
                    ApplyPrebound();
                    InitFree();
                    if (plan && (planLoops || g.loopCalls_.empty()))
                        PlanReverseRegs(g, *plan, true, allowV0Pass && g.loopCalls_.empty());
                }

                static Scratch_ Multi(const Graph_& g,
                                      const Primals_* plan = nullptr,
                                      Slot_ regLimit = REGISTERS,
                                      bool allowV0Pass = false,
                                      RevScope_ scope = RevScope_::ALL,
                                      const std::vector<Slot_>* prebound = nullptr,
                                      size_t extraFixed = 0) {
                    Scratch_ s;
                    s.addresses_.assign(g.Slots(), NO_SLOT);
                    s.count_ = static_cast<Slot_>(g.active_ + g.OutputCount() + extraFixed);
                    s.fixedSlots_ = s.count_;
                    s.peakCount_ = s.count_;
                    s.regLimit_ = regLimit;
                    s.scope_ = scope;
                    s.prebound_ = prebound;
                    for (size_t i = 0; i < g.active_; ++i)
                        s.addresses_[i] = static_cast<Slot_>(REGISTERS + i);
                    s.ApplyPrebound();
                    s.InitFree();
                    if (plan && g.loopCalls_.empty())
                        s.PlanReverseRegs(g, *plan, false, allowV0Pass);
                    return s;
                }

                static Scratch_ Market(const Graph_& g,
                                       const Primals_& plan,
                                       size_t fixedSlots,
                                       const std::vector<Slot_>& frontierMarket) {
                    Scratch_ s;
                    s.addresses_.assign(g.Slots(), NO_SLOT);
                    s.count_ = static_cast<Slot_>(fixedSlots);
                    s.fixedSlots_ = s.count_;
                    s.peakCount_ = s.count_;
                    s.regLimit_ = REGISTERS;
                    s.scope_ = RevScope_::MARKET_ONLY;
                    for (size_t i = 0; i < g.active_; ++i)
                        s.addresses_[i] = static_cast<Slot_>(REGISTERS + i);
                    s.InitFree();
                    s.PlanMarketRegs(g, plan, frontierMarket);
                    return s;
                }

                Slot_ Allocate(Slot_ slot, size_t active) {
                    if (slot < active)
                        return REGISTERS + slot;
                    if (usePlanned_) {
                        if (const Slot_ reg = plannedReg_[slot]; reg != NO_SLOT) {
                            inUse_[reg] = true;
                            return reg;
                        }
                        return AllocSpill();
                    }
                    if (!freeRegs_.empty()) {
                        const Slot_ location = freeRegs_.back();
                        freeRegs_.pop_back();
                        inUse_[location] = true;
                        return location;
                    }
                    return AllocSpill();
                }

                void Release(Slot_ loc) {
                    if (loc < REGISTERS) {
                        inUse_[loc] = false;
                        if (!usePlanned_)
                            freeRegs_.push_back(loc);
                    } else if (loc >= REGISTERS + fixedSlots_) {
                        freeMem_.push_back(loc);
                    }
                }

            private:
                Scratch_() = default;

                void ApplyPrebound() {
                    if (!prebound_)
                        return;
                    for (size_t s = 0; s < prebound_->size(); ++s)
                        if ((*prebound_)[s] != NO_SLOT)
                            addresses_[s] = (*prebound_)[s];
                }

                [[nodiscard]] bool InScope(size_t i, const Primals_& plan) const {
                    if (!plan.use_[i].reverse_)
                        return false;
                    if (scope_ == RevScope_::PATH_ONLY)
                        return plan.Varies(static_cast<Slot_>(i));
                    if (scope_ == RevScope_::MARKET_ONLY)
                        return plan.MarketValue(static_cast<Slot_>(i));
                    return true;
                }

                [[nodiscard]] bool IsPrebound(Slot_ s) const { return prebound_ && (*prebound_)[s] != NO_SLOT; }

                void InitFree() {
                    freeRegs_.reserve(regLimit_);
                    for (Slot_ i = regLimit_; i; --i)
                        freeRegs_.push_back(i - 1);
                }

                Slot_ AllocSpill() {
                    ++spills_;
                    if (!freeMem_.empty()) {
                        const Slot_ location = freeMem_.back();
                        freeMem_.pop_back();
                        return location;
                    }
                    return REGISTERS + count_++;
                }

                template <class F_> static void VisitBinaryRevOperands(const Node_& node, const Primals_& plan, const F_& fn) {
                    if (plan.Active(node.left_))
                        fn(node.left_);
                    if (node.right_ != NO_OPERAND && node.right_ != node.left_ && plan.Active(node.right_))
                        fn(node.right_);
                }

                template <class F_> static void VisitLoopRevOperands(const Graph_& g, const Node_& node, const Primals_& plan, const F_& fn) {
                    const auto& call = g.loopCalls_[node.right_];
                    for (const size_t s : call.initCarries_)
                        if (plan.Active(s))
                            fn(static_cast<Slot_>(s));
                    for (const size_t s : call.invariants_)
                        if (plan.Active(s))
                            fn(static_cast<Slot_>(s));
                    for (const size_t s : call.stepInputs_)
                        if (plan.Active(s))
                            fn(static_cast<Slot_>(s));
                }

                template <class F_> static void VisitSelectRevOperands(const Node_& node, const Primals_& plan, const F_& fn) {
                    if (plan.Active(node.right_))
                        fn(node.right_);
                    if (node.third_ != node.right_ && plan.Active(node.third_))
                        fn(node.third_);
                }

                template <class F_> static void VisitReverseOperands(const Graph_& g, const Node_& node, const Primals_& plan, const F_& fn) {
                    if (node.op_ == Op_::LOOP) {
                        VisitLoopRevOperands(g, node, plan, fn);
                        return;
                    }
                    if (node.op_ == Op_::LOOP_OUT)
                        return;
                    if (node.op_ == Op_::SELECT) {
                        VisitSelectRevOperands(node, plan, fn);
                        return;
                    }
                    if (node.op_ == Op_::LOOKUP2D) {
                        if (plan.Active(node.left_))
                            fn(node.left_);
                        return;
                    }
                    VisitBinaryRevOperands(node, plan, fn);
                }

                static void ExpireRevReg(Slot_ i,
                                         const std::vector<Slot_>& plannedReg,
                                         std::vector<Slot_>* activeRegs,
                                         std::vector<Slot_>* freeRegs) {
                    for (size_t k = 0; k < activeRegs->size(); ++k) {
                        if ((*activeRegs)[k] == i) {
                            freeRegs->push_back(plannedReg[i]);
                            (*activeRegs)[k] = activeRegs->back();
                            activeRegs->pop_back();
                            return;
                        }
                    }
                }

                static bool BetterRevEvictVictim(Slot_ cur, Slot_ prev, Slot_ now, const std::vector<std::uint16_t>& remUses) {
                    const std::uint64_t lhs = static_cast<std::uint64_t>(remUses[cur]) * static_cast<std::uint64_t>(now - prev);
                    const std::uint64_t rhs = static_cast<std::uint64_t>(remUses[prev]) * static_cast<std::uint64_t>(now - cur);
                    return lhs < rhs || (lhs == rhs && cur < prev);
                }

                static size_t PickRevVictim(const std::vector<Slot_>& activeRegs, Slot_ now, const std::vector<std::uint16_t>& remUses) {
                    size_t best = 0;
                    for (size_t k = 1; k < activeRegs.size(); ++k)
                        if (BetterRevEvictVictim(activeRegs[k], activeRegs[best], now, remUses))
                            best = k;
                    return best;
                }

                void AssignPlannedRevReg(Slot_ s,
                                         Slot_ now,
                                         const std::vector<std::uint16_t>& remUses,
                                         std::vector<Slot_>* activeRegs,
                                         std::vector<Slot_>* freeRegs) {
                    if (!freeRegs->empty()) {
                        plannedReg_[s] = freeRegs->back();
                        freeRegs->pop_back();
                        activeRegs->push_back(s);
                        return;
                    }
                    ++plannedSpills_;
                    if (activeRegs->empty())
                        return;
                    const size_t idx = PickRevVictim(*activeRegs, now, remUses);
                    const Slot_ victim = (*activeRegs)[idx];
                    if (!BetterRevEvictVictim(victim, s, now, remUses))
                        return;
                    plannedReg_[s] = plannedReg_[victim];
                    plannedReg_[victim] = NO_SLOT;
                    (*activeRegs)[idx] = s;
                }

                static Slot_ AllocSimSpill(Slot_* simCount, std::vector<Slot_>* simFree) {
                    if (simFree->empty())
                        return (*simCount)++;
                    const Slot_ s = simFree->back();
                    simFree->pop_back();
                    return s;
                }

                [[nodiscard]] bool IsPassedInV0(Slot_ s) const { return !inV0_.empty() && inV0_[s]; }

                [[nodiscard]] bool NeedsSimSpill(
                    Slot_ s, size_t first, size_t i, const std::vector<Slot_>& birth, const std::vector<Slot_>& simSlot) const {
                    return s >= first && !IsPassedInV0(s) && !IsPrebound(s) && birth[s] == i && plannedReg_[s] == NO_SLOT && simSlot[s] == NO_SLOT;
                }

                void SimulateSpillPeak(const Graph_& g, const Primals_& plan, const std::vector<Slot_>& birth) {
                    const size_t first = g.Inputs();
                    Slot_ simCount = fixedSlots_;
                    std::vector<Slot_> simFree;
                    std::vector<Slot_> simSlot(g.Slots(), NO_SLOT);
                    for (size_t i = g.Slots(); i-- > first;) {
                        if (!InScope(i, plan))
                            continue;
                        if (simSlot[i] != NO_SLOT)
                            simFree.push_back(simSlot[i]);
                        VisitReverseOperands(g, g.nodes_[i - first], plan, [&](Slot_ s) {
                            if (NeedsSimSpill(s, first, i, birth, simSlot))
                                simSlot[s] = AllocSimSpill(&simCount, &simFree);
                        });
                    }
                    peakCount_ = simCount;
                }

                static bool IsV0PassableOp(const Node_& node, const Primals_& plan) {
                    const Op_ op = node.op_;
                    if (op == Op_::LOOP || op == Op_::LOOP_OUT || op == Op_::LOOKUP2D || op == Op_::SELECT || op == Op_::POW)
                        return false;
                    if (op == Op_::DIV || IsExtremumOp(op))
                        return plan.Active(node.left_) != plan.Active(node.right_);
                    return true;
                }

                static std::vector<bool> BuildSeededMask(const Graph_& g, bool singleRoot) {
                    std::vector<bool> seeded(g.Slots(), false);
                    if (singleRoot) {
                        seeded[g.root_] = true;
                        return seeded;
                    }
                    for (size_t k = 0; k < g.OutputCount(); ++k)
                        seeded[g.OutputAt(k)] = true;
                    return seeded;
                }

                static void BumpRevUse(Slot_ s, size_t first, std::vector<std::uint16_t>* revUses) {
                    if (s >= first && (*revUses)[s] < std::numeric_limits<std::uint16_t>::max())
                        ++(*revUses)[s];
                }

                static bool IsSelfBinaryRevNode(const Node_& node, size_t first, const Primals_& plan) {
                    const Op_ op = node.op_;
                    if (op == Op_::LOOP || op == Op_::LOOP_OUT || op == Op_::SELECT || op == Op_::LOOKUP2D)
                        return false;
                    return node.right_ == node.left_ && node.left_ >= first && plan.Active(node.left_);
                }

                void RecordReverseOperand(Slot_ s,
                                          size_t i,
                                          size_t first,
                                          bool singleRoot,
                                          Slot_ root,
                                          std::vector<Slot_>* birth,
                                          std::vector<std::uint16_t>* revUses) const {
                    if (IsPrebound(s))
                        return;
                    if (s >= first && (!singleRoot || s != root) && (*birth)[s] == 0)
                        (*birth)[s] = static_cast<Slot_>(i);
                    BumpRevUse(s, first, revUses);
                }

                void ComputeReverseStats(const Graph_& g,
                                         const Primals_& plan,
                                         bool singleRoot,
                                         std::vector<Slot_>* birth,
                                         std::vector<std::uint16_t>* revUses) const {
                    const size_t first = g.Inputs();
                    const size_t slots = g.Slots();
                    birth->assign(slots, 0);
                    revUses->assign(slots, 0);
                    for (size_t i = slots; i-- > first;) {
                        if (!InScope(i, plan))
                            continue;
                        const auto& node = g.nodes_[i - first];
                        VisitReverseOperands(g, node, plan, [&](Slot_ s) { RecordReverseOperand(s, i, first, singleRoot, g.root_, birth, revUses); });
                        if (IsSelfBinaryRevNode(node, first, plan) && !IsPrebound(node.left_))
                            BumpRevUse(node.left_, first, revUses);
                    }
                }

                static bool CanPassV0ToPrev(Slot_ nxt,
                                            size_t i,
                                            const Node_& node,
                                            const Primals_& plan,
                                            const std::vector<bool>& seeded,
                                            const std::vector<Slot_>& birth,
                                            const std::vector<std::uint16_t>& revUses) {
                    if (nxt == NO_SLOT || seeded[nxt] || birth[nxt] != i || revUses[nxt] != 1)
                        return false;
                    return IsV0PassableOp(node, plan) && (node.left_ == nxt || node.right_ == nxt);
                }

                void ComputeV0PassChain(const Graph_& g,
                                        const Primals_& plan,
                                        const std::vector<bool>& seeded,
                                        const std::vector<Slot_>& birth,
                                        const std::vector<std::uint16_t>& revUses) {
                    const size_t first = g.Inputs();
                    const size_t slots = g.Slots();
                    inV0_.assign(slots, false);
                    passTarget_.assign(slots, NO_SLOT);
                    Slot_ prevActive = NO_SLOT;
                    for (size_t i = first; i < slots; ++i) {
                        if (!InScope(i, plan))
                            continue;
                        const Slot_ nxt = prevActive;
                        prevActive = static_cast<Slot_>(i);
                        if (CanPassV0ToPrev(nxt, i, g.nodes_[i - first], plan, seeded, birth, revUses)) {
                            passTarget_[i] = nxt;
                            inV0_[nxt] = true;
                        }
                    }
                }

                static std::vector<std::uint16_t> InitRemUses(size_t first, size_t slots, const std::vector<std::uint16_t>& revUses) {
                    std::vector<std::uint16_t> remUses(slots, 0);
                    for (size_t s = first; s < slots; ++s)
                        remUses[s] = static_cast<std::uint16_t>(std::min<size_t>(revUses[s] + 1U, std::numeric_limits<std::uint16_t>::max()));
                    return remUses;
                }

                void PlanReverseStep(size_t i,
                                     size_t first,
                                     const Graph_& g,
                                     const Primals_& plan,
                                     const std::vector<Slot_>& birth,
                                     std::vector<std::uint16_t>* remUses,
                                     std::vector<Slot_>* activeRegs,
                                     std::vector<Slot_>* freeRegs) {
                    ExpireRevReg(static_cast<Slot_>(i), plannedReg_, activeRegs, freeRegs);
                    VisitReverseOperands(g, g.nodes_[i - first], plan, [&](Slot_ s) {
                        if (s >= first && !IsPassedInV0(s) && !IsPrebound(s) && birth[s] == i)
                            AssignPlannedRevReg(s, static_cast<Slot_>(i), *remUses, activeRegs, freeRegs);
                        if (s >= first && (*remUses)[s] > 1)
                            --(*remUses)[s];
                    });
                }

                void FinishPlannedRegs(const Graph_& g,
                                       const Primals_& plan,
                                       const std::vector<bool>& seeded,
                                       bool singleRoot,
                                       bool allowV0Pass) {
                    const size_t first = g.Inputs();
                    const size_t slots = g.Slots();
                    std::vector<Slot_> birth;
                    std::vector<std::uint16_t> revUses;
                    ComputeReverseStats(g, plan, singleRoot, &birth, &revUses);
                    if (allowV0Pass)
                        ComputeV0PassChain(g, plan, seeded, birth, revUses);
                    auto remUses = InitRemUses(first, slots, revUses);
                    plannedReg_.assign(slots, NO_SLOT);
                    std::vector<Slot_> activeRegs;
                    activeRegs.reserve(regLimit_);
                    std::vector<Slot_> freeRegs = freeRegs_;
                    for (size_t i = slots; i-- > first;)
                        if (InScope(i, plan))
                            PlanReverseStep(i, first, g, plan, birth, &remUses, &activeRegs, &freeRegs);
                    usePlanned_ = true;
                    SimulateSpillPeak(g, plan, birth);
                }

                void PlanReverseRegs(const Graph_& g, const Primals_& plan, bool singleRoot, bool allowV0Pass) {
                    FinishPlannedRegs(g, plan, BuildSeededMask(g, singleRoot), singleRoot, allowV0Pass);
                }

                void PlanMarketRegs(const Graph_& g, const Primals_& plan, const std::vector<Slot_>& frontierMarket) {
                    std::vector<bool> seeded(g.Slots(), false);
                    for (const Slot_ m : frontierMarket)
                        seeded[m] = true;
                    FinishPlannedRegs(g, plan, seeded, false, true);
                }
            };

            [[nodiscard]] bool IsBroadcastParam(Slot_ slot) const {
                return loopMode_.active_ && slot >= loopMode_.bodyActive_ && slot < loopMode_.bodyActive_ + loopMode_.stepParams_;
            }
            [[nodiscard]] bool IsUniformSpaceSlot(Slot_ slot, const Graph_& g, const Primals_& plan) const {
                return !loopMode_.active_ && slot >= g.Inputs() && plan.use_[slot].uniform_ && plan.address_[slot] != NO_SLOT;
            }
            [[nodiscard]] bool IsScalarBroadcast(const Graph_& g, const Primals_& plan, Slot_ slot) const {
                if constexpr (!AVX512_)
                    return false;
                if (plan.IsInlineConst(g, slot) || IsBroadcastParam(slot))
                    return true;
                if (loopMode_.active_)
                    return false;
                return plan.IsDirectParam(g, slot) || IsUniformSpaceSlot(slot, g, plan);
            }
            [[nodiscard]] bool IsNonMemPrimal(const Graph_& g, const Primals_& plan, Slot_ slot) const {
                if constexpr (AVX512_)
                    return false;
                return plan.IsInlineConst(g, slot) || IsBroadcastParam(slot);
            }
            [[nodiscard]] Xbyak::Address Address(size_t index) const { return ptr[rbx + index * PACK_BYTES]; }
            [[nodiscard]] Xbyak::Address NodePrimalAddress(size_t addr) const {
                if (loopMode_.active_) {
                    const size_t base = dual_.packB_ ? dual_.loopFramePacks_ : 0U;
                    return ptr[rbx + (base + loopMode_.carries_ + (addr - loopMode_.bodyInputs_)) * PACK_BYTES];
                }
                if (dual_.packB_ && addr >= dual_.marketEnd_)
                    return ptr[rbp + (addr - dual_.marketEnd_) * PACK_BYTES];
                return Address(addr);
            }
            [[nodiscard]] Xbyak::Address SlotAddress(size_t slot, const Graph_& g) const {
                if (slot >= g.active_ && slot < g.Inputs())
                    return ptr[r12 + (dual_.packB_ ? dual_.normBytes_ : 0U) + (slot - g.active_) * PACK_BYTES];
                if (dual_.packB_ && slot >= dual_.marketEnd_)
                    return ptr[rbp + (slot - dual_.marketEnd_) * PACK_BYTES];
                return Address(slot);
            }
            [[nodiscard]] size_t DualOffset(size_t stride) const { return dual_.packB_ ? stride : 0U; }
            [[nodiscard]] Xbyak::Address LoopPrimalAddress(Slot_ slot, const Primals_& plan) const {
                const size_t invAndStep = loopMode_.invariants_ + loopMode_.stepInputs_;
                if (slot < loopMode_.invariants_)
                    return ptr[r13 + (DualOffset(dual_.loopInvStride_) + slot) * PACK_BYTES];
                if (slot < invAndStep)
                    return loopMode_.directStepIn_ ? ptr[r15 + (slot - loopMode_.invariants_) * PACK_BYTES] : ptr[r13 + slot * PACK_BYTES];
                if (slot < loopMode_.bodyActive_)
                    return ptr[rbx + (DualOffset(dual_.loopFramePacks_) + (slot - invAndStep)) * PACK_BYTES];
                if (slot < loopMode_.bodyInputs_)
                    return ptr[r12 + DualOffset(dual_.normBytes_) + (slot - loopMode_.bodyActive_ - loopMode_.stepParams_) * PACK_BYTES];
                return NodePrimalAddress(plan.address_[slot]);
            }
            [[nodiscard]] Xbyak::Address PrimalAddress(Slot_ slot, const Graph_& g, const Primals_& plan, bool streamNormals) const {
                if (loopMode_.active_)
                    return LoopPrimalAddress(slot, plan);
                if (plan.IsDirectParam(g, slot))
                    return Address(passiveOffset_ + g.nodes_[slot - g.Inputs()].left_);
                if (streamNormals && slot >= g.active_ && slot < g.Inputs())
                    return ptr[r12 + (dual_.packB_ ? dual_.normBytes_ : 0U) + (slot - g.active_) * PACK_BYTES];
                return NodePrimalAddress(plan.address_[slot]);
            }
            [[nodiscard]] Xbyak::Address SeedAddress(size_t k) const {
                if (loopMode_.active_)
                    return ptr[rbp + ((dual_.packB_ ? dual_.loopAdjStride_ : 0U) + loopMode_.bodyActive_ + k) * PACK_BYTES];
                return Address(primalPacks_ + activeInputs_ + k);
            }
            [[nodiscard]] VReg FReg(std::uint8_t idx) const { return VReg(dual_.fregBase_ + idx); }

            Xbyak::Label& ConstLabelBits(std::uint64_t bits) {
                const auto it = constIndex_.find(bits);
                if (it != constIndex_.end())
                    return constPool_[it->second].second;
                const size_t idx = constPool_.size();
                constIndex_.emplace(bits, idx);
                constPool_.emplace_back(bits, Xbyak::Label{});
                return constPool_.back().second;
            }

            static std::uint64_t DoubleBits(double value) {
                std::uint64_t bits = 0;
                std::memcpy(&bits, &value, sizeof(bits));
                return bits;
            }

            Xbyak::Label& ConstLabel(double value) { return ConstLabelBits(DoubleBits(value)); }

            Xbyak::Label& LaneOffsetsLabel() {
                usedLaneOffsets_ = true;
                return laneOffsetsLabel_;
            }

            void EmitConstPool() {
                if (!constPool_.empty()) {
                    align(8);
                    for (auto& [bits, label] : constPool_) {
                        L(label);
                        dq(bits);
                    }
                }
                if (usedLaneOffsets_) {
                    align(32);
                    L(laneOffsetsLabel_);
                    for (std::uint32_t lane = 0; lane < LANES; ++lane)
                        dd(lane * static_cast<std::uint32_t>(sizeof(double)));
                }
            }

            [[nodiscard]] Xbyak::Address BroadcastOperandAddress(Slot_ slot, const Graph_& g, const Primals_& plan) {
                if (plan.IsInlineConst(g, slot))
                    return ptr_b[rip + ConstLabel(g.nodes_[slot - g.Inputs()].literal_)];
                if (IsBroadcastParam(slot))
                    return ptr_b[r14 + (slot - loopMode_.bodyActive_) * sizeof(double)];
                if (!loopMode_.active_ && plan.IsDirectParam(g, slot))
                    return ptr_b[rbx + (passiveOffset_ + g.nodes_[slot - g.Inputs()].left_) * PACK_BYTES];
                return ptr_b[rbx + plan.address_[slot] * PACK_BYTES];
            }

            [[nodiscard]] Xbyak::Address OperandAddress(Slot_ slot, const Graph_& g, const Primals_& plan, bool streamNormals) {
                if constexpr (AVX512_) {
                    if (IsScalarBroadcast(g, plan, slot))
                        return BroadcastOperandAddress(slot, g, plan);
                }
                return PrimalAddress(slot, g, plan, streamNormals);
            }

            [[nodiscard]] bool InReg(Slot_ s, const Primals_& plan, size_t ymm0Node) const {
                return plan.freg_[s] != Primals_::NO_REG || s == ymm0Node;
            }

            [[nodiscard]] VReg RegOf(Slot_ s, const Primals_& plan) const {
                return plan.freg_[s] != Primals_::NO_REG ? FReg(plan.freg_[s]) : V(0);
            }

            void LoadOperandInto(const VReg& dst, Slot_ s, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (plan.freg_[s] != Primals_::NO_REG) {
                    const auto src = FReg(plan.freg_[s]);
                    if (dst != src)
                        vmovapd(dst, src);
                } else if (s == ymm0Node) {
                    if (dst != V(0))
                        vmovapd(dst, V(0));
                } else if (plan.IsInlineConst(g, s)) {
                    vbroadcastsd(dst, ptr[rip + ConstLabel(g.nodes_[s - g.Inputs()].literal_)]);
                } else if (IsBroadcastParam(s)) {
                    vbroadcastsd(dst, ptr[r14 + (s - loopMode_.bodyActive_) * sizeof(double)]);
                } else {
                    vmovapd(dst, PrimalAddress(s, g, plan, streamNormals));
                }
            }

            VReg EnsureReg(Slot_ s, const VReg& fallback, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (InReg(s, plan, ymm0Node))
                    return RegOf(s, plan);
                LoadOperandInto(fallback, s, g, plan, ymm0Node, streamNormals);
                return fallback;
            }

            template <class Op2_> void EmitCmpMask(const VReg& dst, const VReg& src1, const Op2_& src2, int pred) {
                if constexpr (AVX512_) {
                    vcmppd(k1, src1, src2, pred);
                    vpmovm2q(dst, k1);
                } else {
                    vcmppd(dst, src1, src2, pred);
                }
            }

            void EmitAllOnes(const VReg& dst) {
                if constexpr (AVX512_)
                    vpternlogq(dst, dst, dst, 0xff);
                else
                    vpcmpeqq(dst, dst, dst);
            }

            template <class Op2_> void EmitBinaryMemOrReg(Op_ op, const VReg& dst, const VReg& src1, const Op2_& src2) {
                if (IsCmpOp(op)) {
                    EmitCmpMask(dst, src1, src2, CmpPredicate(op));
                    return;
                }
                if (op == Op_::MASK_AND) {
                    vandpd(dst, src1, src2);
                    return;
                }
                if (op == Op_::MASK_OR) {
                    vorpd(dst, src1, src2);
                    return;
                }
                EmitArithBinaryMemOrReg(op, dst, src1, src2);
            }

            template <class Op2_> void EmitArithBinaryMemOrReg(Op_ op, const VReg& dst, const VReg& src1, const Op2_& src2) {
                switch (op) {
                case Op_::ADD:
                    vaddpd(dst, src1, src2);
                    break;
                case Op_::SUB:
                    vsubpd(dst, src1, src2);
                    break;
                case Op_::MUL:
                    vmulpd(dst, src1, src2);
                    break;
                case Op_::DIV:
                    vdivpd(dst, src1, src2);
                    break;
                case Op_::MAX:
                    vmaxpd(dst, src1, src2);
                    break;
                case Op_::MIN:
                    vminpd(dst, src1, src2);
                    break;
                default:
                    throw Unsupported_{"Unsupported JIT operation"};
                }
            }

            void ForwardBinaryPair(Op_ op,
                                   Slot_ firstArg,
                                   Slot_ secondArg,
                                   const VReg& dst,
                                   const Graph_& g,
                                   const Primals_& plan,
                                   size_t ymm0Node,
                                   bool streamNormals) {
                const VReg fb1 = (secondArg == ymm0Node && plan.freg_[secondArg] == Primals_::NO_REG) ? V(1) : V(0);
                const VReg reg1 = EnsureReg(firstArg, fb1, g, plan, ymm0Node, streamNormals);
                if (InReg(secondArg, plan, ymm0Node)) {
                    EmitBinaryMemOrReg(op, dst, reg1, RegOf(secondArg, plan));
                } else if (!IsNonMemPrimal(g, plan, secondArg)) {
                    EmitBinaryMemOrReg(op, dst, reg1, OperandAddress(secondArg, g, plan, streamNormals));
                } else {
                    const VReg fb2 = (reg1 == V(0)) ? V(1) : V(0);
                    LoadOperandInto(fb2, secondArg, g, plan, ymm0Node, streamNormals);
                    EmitBinaryMemOrReg(op, dst, reg1, fb2);
                }
            }

            void ForwardMathStub(size_t output,
                                 const Node_& node,
                                 const Graph_& g,
                                 const Primals_& plan,
                                 size_t ymm0Node,
                                 bool streamNormals,
                                 bool toFReg,
                                 const VReg& dst) {
                const bool binary = IsStubBinaryOp(node.op_);
                if (binary && node.right_ == ymm0Node && plan.freg_[node.right_] == Primals_::NO_REG) {
                    vmovapd(V(1), V(0));
                    if (node.left_ != node.right_)
                        LoadOperandInto(V(0), node.left_, g, plan, NO_OPERAND, streamNormals);
                } else {
                    LoadOperandInto(V(0), node.left_, g, plan, ymm0Node, streamNormals);
                    if (binary)
                        LoadOperandInto(V(1), node.right_, g, plan, NO_OPERAND, streamNormals);
                }
                mov(rax, VectorMathStubs_<AVX512_>::Address(node.op_, plan.compared_.Contains(output)));
                call(rax);
                if (toFReg)
                    vmovapd(dst, V(0));
            }

            void ForwardSqrt(Slot_ arg, const VReg& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (InReg(arg, plan, ymm0Node)) {
                    vsqrtpd(dst, RegOf(arg, plan));
                } else if (!IsNonMemPrimal(g, plan, arg)) {
                    vsqrtpd(dst, OperandAddress(arg, g, plan, streamNormals));
                } else {
                    LoadOperandInto(V(0), arg, g, plan, ymm0Node, streamNormals);
                    vsqrtpd(dst, V(0));
                }
            }

            void
            ForwardInlineUnary(const Node_& node, const VReg& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (node.op_ == Op_::SQRT) {
                    ForwardSqrt(node.left_, dst, g, plan, ymm0Node, streamNormals);
                    return;
                }
                const VReg reg = EnsureReg(node.left_, V(0), g, plan, ymm0Node, streamNormals);
                const VReg tmp = reg == V(1) ? V(2) : V(1);
                if (node.op_ == Op_::NEG) {
                    if constexpr (AVX512_) {
                        vxorpd(dst, reg, ptr_b[rip + ConstLabelBits(0x8000000000000000ULL)]);
                    } else {
                        vbroadcastsd(tmp, ptr[rip + ConstLabelBits(0x8000000000000000ULL)]);
                        vxorpd(dst, reg, tmp);
                    }
                } else if (node.op_ == Op_::ABS) {
                    if constexpr (AVX512_) {
                        vandpd(dst, reg, ptr_b[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                    } else {
                        vbroadcastsd(tmp, ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                        vandpd(dst, reg, tmp);
                    }
                } else {
                    EmitAllOnes(tmp);
                    vxorpd(dst, reg, tmp);
                }
            }

            static bool UsesYmm0(const Node_& node, const Primals_& plan, size_t ymm0Node) {
                if (ymm0Node == NO_OPERAND)
                    return false;
                for (const Slot_ s : {node.left_, node.right_, node.third_})
                    if (s == ymm0Node && plan.freg_[s] == Primals_::NO_REG)
                        return true;
                return false;
            }

            void ForwardSelect(const Node_& node, const VReg& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (UsesYmm0(node, plan, ymm0Node))
                    vmovapd(V(3), V(0));
                const auto loadSel = [&](Slot_ s, const VReg& fb) -> VReg {
                    if (plan.freg_[s] != Primals_::NO_REG)
                        return FReg(plan.freg_[s]);
                    if (s == ymm0Node)
                        return V(3);
                    LoadOperandInto(fb, s, g, plan, NO_OPERAND, streamNormals);
                    return fb;
                };
                const VReg falseReg = loadSel(node.third_, V(0));
                const VReg trueReg = loadSel(node.right_, V(1));
                const VReg condReg = loadSel(node.left_, V(2));
                if constexpr (AVX512_) {
                    vpmovq2m(k1, condReg);
                    vblendmpd(dst | k1, falseReg, trueReg);
                } else {
                    vblendvpd(dst, falseReg, trueReg, condReg);
                }
            }

            void ForwardOrderedBinary(
                const Node_& node, const VReg& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                Slot_ l = node.left_;
                Slot_ r = node.right_;
                if (IsCommutativeOp(node.op_)) {
                    const bool swapForReg = !InReg(l, plan, ymm0Node) && InReg(r, plan, ymm0Node);
                    const bool swapForBcst = IsScalarBroadcast(g, plan, l) && !IsScalarBroadcast(g, plan, r);
                    if (swapForReg || swapForBcst)
                        std::swap(l, r);
                }
                ForwardBinaryPair(node.op_, l, r, dst, g, plan, ymm0Node, streamNormals);
            }

            enum class FmaKind_ : std::uint8_t { ADD, SUB, NMADD };

            template <class Op3_> void EmitFma213(FmaKind_ kind, const VReg& dst, const VReg& mul, const Op3_& addend) {
                if (kind == FmaKind_::ADD)
                    vfmadd213pd(dst, mul, addend);
                else if (kind == FmaKind_::SUB)
                    vfmsub213pd(dst, mul, addend);
                else
                    vfnmadd213pd(dst, mul, addend);
            }

            template <class Op2_> void EmitFma231(FmaKind_ kind, const VReg& dst, const VReg& factor1, const Op2_& factor2) {
                if (kind == FmaKind_::ADD)
                    vfmadd231pd(dst, factor1, factor2);
                else if (kind == FmaKind_::SUB)
                    vfmsub231pd(dst, factor1, factor2);
                else
                    vfnmadd231pd(dst, factor1, factor2);
            }

            VReg LoadFmaReg(Slot_ s, const VReg& fb, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (plan.freg_[s] != Primals_::NO_REG)
                    return FReg(plan.freg_[s]);
                if (s == ymm0Node)
                    return V(3);
                LoadOperandInto(fb, s, g, plan, NO_OPERAND, streamNormals);
                return fb;
            }

            void EmitFmaAliased(FmaKind_ kind,
                                Slot_ otherMul,
                                Slot_ addend,
                                const VReg& dst,
                                const Graph_& g,
                                const Primals_& plan,
                                size_t ymm0Node,
                                bool streamNormals) {
                const VReg regMul = LoadFmaReg(otherMul, V(1), g, plan, ymm0Node, streamNormals);
                if (!InReg(addend, plan, ymm0Node) && !IsNonMemPrimal(g, plan, addend)) {
                    EmitFma213(kind, dst, regMul, OperandAddress(addend, g, plan, streamNormals));
                    return;
                }
                const VReg regC = LoadFmaReg(addend, V(2), g, plan, ymm0Node, streamNormals);
                EmitFma213(kind, dst, regMul, regC);
            }

            void StashYmm0IfNeeded(Slot_ a, Slot_ b, Slot_ c, const Primals_& plan, size_t ymm0Node) {
                if (ymm0Node == NO_OPERAND)
                    return;
                for (const Slot_ s : {a, b, c})
                    if (s == ymm0Node && plan.freg_[s] == Primals_::NO_REG) {
                        vmovapd(V(3), V(0));
                        return;
                    }
            }

            void EmitFmaUnaliased(FmaKind_ kind,
                                  Slot_ a,
                                  Slot_ b,
                                  Slot_ c,
                                  const VReg& dst,
                                  const Graph_& g,
                                  const Primals_& plan,
                                  size_t ymm0Node,
                                  bool streamNormals) {
                if (IsScalarBroadcast(g, plan, a) && !IsScalarBroadcast(g, plan, b))
                    std::swap(a, b);
                const VReg regC = LoadFmaReg(c, dst, g, plan, ymm0Node, streamNormals);
                if (regC != dst)
                    vmovapd(dst, regC);
                const VReg regA = LoadFmaReg(a, V(1), g, plan, ymm0Node, streamNormals);
                if (!InReg(b, plan, ymm0Node) && !IsNonMemPrimal(g, plan, b)) {
                    EmitFma231(kind, dst, regA, OperandAddress(b, g, plan, streamNormals));
                    return;
                }
                const VReg regB = LoadFmaReg(b, V(2), g, plan, ymm0Node, streamNormals);
                EmitFma231(kind, dst, regA, regB);
            }

            void ForwardFma(size_t output,
                            const Node_& node,
                            const VReg& dst,
                            const Graph_& g,
                            const Primals_& plan,
                            size_t ymm0Node,
                            bool streamNormals) {
                const Slot_ m = plan.fusedMul_[output];
                const auto& mul = g.nodes_[m - g.Inputs()];
                const bool mulOnLeft = node.left_ == m;
                const Slot_ a = mul.left_, b = mul.right_, c = mulOnLeft ? node.right_ : node.left_;
                const FmaKind_ kind =
                    node.op_ == Op_::ADD ? FmaKind_::ADD : (mulOnLeft ? FmaKind_::SUB : FmaKind_::NMADD);
                StashYmm0IfNeeded(a, b, c, plan, ymm0Node);
                if (plan.freg_[a] != Primals_::NO_REG && FReg(plan.freg_[a]) == dst) {
                    EmitFmaAliased(kind, b, c, dst, g, plan, ymm0Node, streamNormals);
                    return;
                }
                if (plan.freg_[b] != Primals_::NO_REG && FReg(plan.freg_[b]) == dst) {
                    EmitFmaAliased(kind, a, c, dst, g, plan, ymm0Node, streamNormals);
                    return;
                }
                EmitFmaUnaliased(kind, a, b, c, dst, g, plan, ymm0Node, streamNormals);
            }

            void LoadOuterSpaceReg(const Xbyak::Reg64& dst, int loopStackOff) {
                if (loopMode_.active_)
                    mov(dst, ptr[rsp + loopStackOff]);
                else
                    mov(dst, rbx);
            }

            void LoadLookup2DInputs(const Node_& node, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (node.right_ == ymm0Node && plan.freg_[node.right_] == Primals_::NO_REG) {
                    vmovapd(V(1), V(0));
                    if (node.left_ != node.right_)
                        LoadOperandInto(V(0), node.left_, g, plan, NO_OPERAND, streamNormals);
                    return;
                }
                LoadOperandInto(V(0), node.left_, g, plan, ymm0Node, streamNormals);
                LoadOperandInto(V(1), node.right_, g, plan, NO_OPERAND, streamNormals);
            }

            static bool IsConstNode(const Graph_& g, Slot_ slot) {
                return slot >= g.Inputs() && g.nodes_[slot - g.Inputs()].op_ == Op_::CONSTANT;
            }

            bool EmitConstTimeBracketArgs(const Lookup2DRuntime_& rt, double tVal) {
                size_t loCol = 0, hiCol = 0;
                double wt = 0.0;
                ResolveTimeBracket(rt, tVal, &loCol, &hiCol, &wt);
                mov(r9, loCol);
                if (loCol == hiCol)
                    return true;
                mov(r11, DoubleBits(wt));
                return false;
            }

            [[nodiscard]] size_t FindLoopStepLookup(size_t rtIdx, Slot_ tSlot) const {
                if (!loopMode_.active_ || !loopMode_.stepLookups_ || loopMode_.stepLookups_->empty())
                    return NO_OPERAND;
                if (tSlot < loopMode_.bodyActive_ || tSlot >= loopMode_.bodyActive_ + loopMode_.stepParams_)
                    return NO_OPERAND;
                const size_t paramIdx = tSlot - loopMode_.bodyActive_;
                const auto& list = *loopMode_.stepLookups_;
                for (size_t e = 0; e < list.size(); ++e)
                    if (list[e].rtIdx_ == rtIdx && list[e].paramIdx_ == paramIdx)
                        return e;
                return NO_OPERAND;
            }

            void LoadPreResolvedBracketArgs(int stackOff, size_t entryIdx) {
                mov(r9, ptr[rsp + stackOff]);
                const auto disp = static_cast<std::int32_t>(entryIdx * sizeof(StepBracket_));
                mov(r10d, dword[r9 + disp + 4]);
                mov(r11, qword[r9 + disp + 8]);
                mov(r9d, dword[r9 + disp]);
            }

            void ForwardLookup2D(
                const Node_& node, const VReg& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                const size_t rtIdx = loopMode_.active_ ? (*loopMode_.tableMap_)[node.third_] : outerTableMap_[node.third_];
                auto& tableSub = tableSubs_[rtIdx];
                LoadOuterSpaceReg(r8, LOOP_FWD_OUTER_OFF);
                if (IsConstNode(g, node.right_)) {
                    LoadOperandInto(V(0), node.left_, g, plan, ymm0Node, streamNormals);
                    if (EmitConstTimeBracketArgs(lookupTables_[rtIdx], g.nodes_[node.right_ - g.Inputs()].literal_)) {
                        tableSub.usedFwdSame_ = true;
                        call(tableSub.fwdSameLabel_);
                    } else {
                        tableSub.usedFwdDiff_ = true;
                        call(tableSub.fwdDiffLabel_);
                    }
                } else if (const size_t bIdx = FindLoopStepLookup(rtIdx, node.right_); bIdx != NO_OPERAND) {
                    LoadOperandInto(V(0), node.left_, g, plan, ymm0Node, streamNormals);
                    LoadPreResolvedBracketArgs(LOOP_FWD_BRACKET_OFF, bIdx);
                    tableSub.usedFwdPreResolved_ = true;
                    call(tableSub.fwdPreResolvedLabel_);
                } else {
                    LoadLookup2DInputs(node, g, plan, ymm0Node, streamNormals);
                    tableSub.usedFwdDynT_ = true;
                    call(tableSub.fwdDynTLabel_);
                }
                if (dst != V(0))
                    vmovapd(dst, V(0));
            }

            bool TryForwardLeafOrSpecial(
                const Node_& node, const VReg& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (node.op_ == Op_::CONSTANT) {
                    vbroadcastsd(dst, ptr[rip + ConstLabel(node.literal_)]);
                    return true;
                }
                if (node.op_ == Op_::PARAM) {
                    vmovapd(dst, Address(passiveOffset_ + node.left_));
                    return true;
                }
                if (node.op_ == Op_::LOOKUP2D) {
                    ForwardLookup2D(node, dst, g, plan, ymm0Node, streamNormals);
                    return true;
                }
                return false;
            }

            void ForwardValue(size_t output,
                              const Node_& node,
                              const VReg& dst,
                              const Graph_& g,
                              const Primals_& plan,
                              size_t ymm0Node,
                              bool streamNormals,
                              bool toFReg) {
                if (plan.fusedMul_[output] != NO_SLOT)
                    ForwardFma(output, node, dst, g, plan, ymm0Node, streamNormals);
                else if (TryForwardLeafOrSpecial(node, dst, g, plan, ymm0Node, streamNormals))
                    return;
                else if (IsStubUnaryOp(node.op_) || IsStubBinaryOp(node.op_))
                    ForwardMathStub(output, node, g, plan, ymm0Node, streamNormals, toFReg, dst);
                else if (IsInlineUnaryOp(node.op_))
                    ForwardInlineUnary(node, dst, g, plan, ymm0Node, streamNormals);
                else if (node.op_ == Op_::SELECT)
                    ForwardSelect(node, dst, g, plan, ymm0Node, streamNormals);
                else if (IsExtremumOp(node.op_))
                    // Script extrema select the left operand on ties: vmaxpd(dst, right, left).
                    ForwardBinaryPair(node.op_, node.right_, node.left_, dst, g, plan, ymm0Node, streamNormals);
                else
                    ForwardOrderedBinary(node, dst, g, plan, ymm0Node, streamNormals);
            }

            void LoadLoopForwardInvariants(const LoopCall_& loopCall, const Graph_& g, const Primals_& plan, bool streamNormals) {
                if (loadedFwdInvs_ && *loadedFwdInvs_ == loopCall.invariants_)
                    return;
                for (size_t j = 0; j < loopCall.invariants_.size(); ++j) {
                    LoadOperandInto(V(0), static_cast<Slot_>(loopCall.invariants_[j]), g, plan, NO_OPERAND, streamNormals);
                    vmovapd(Address(loopInvOffset_ + j), V(0));
                }
                loadedFwdInvs_ = &loopCall.invariants_;
            }

            void BindLoopForwardArgs(size_t callId,
                                     const LoopCall_& loopCall,
                                     const CompiledBody_& cb,
                                     const Graph_& g,
                                     bool streamNormals,
                                     Xbyak::Label* batchFail,
                                     const Xbyak::Reg64& guardFlag) {
                lea(rdi, ptr[rbx + loopTapeOffset_[callId] * PACK_BYTES]);
                if (cb.stepNormals_)
                    lea(rsi, streamNormals ? ptr[r12 + loopCall.normalOffset_ * PACK_BYTES]
                                           : ptr[rbx + (g.active_ + loopCall.normalOffset_) * PACK_BYTES]);
                else
                    xor_(esi, esi);
                lea(rdx, ptr[rbx + loopInvOffset_ * PACK_BYTES]);
                if (cb.stepParams_) {
                    if (runtimeStepParams_)
                        lea(rcx, ptr[rbx + static_cast<std::int32_t>(callStepParamByteOff_[callId])]);
                    else
                        lea(rcx, ptr[rip + stepParamPool_[callParamIndex_[callId]].second]);
                } else {
                    xor_(ecx, ecx);
                }
                mov(r8, loopCall.steps_);
                lea(r9, ptr[rbx + loopFailOffset_ * PACK_BYTES]);
                if (batchFail)
                    mov(r10, guardFlag);
                else
                    xor_(r10d, r10d);
                if (cb.needsOuter_)
                    mov(rax, rbx);
                if (cb.directStepIn_)
                    lea(r11, ptr[rbx + loopCall.stepInputs_[0] * PACK_BYTES]);
                else if (cb.stepInputs_)
                    lea(r11, ptr[rip + stepU32Pool_[callStepInIndex_[callId]].second]);
            }

            void CopyCarries(size_t from, size_t to, size_t count) {
                for (size_t k = 0; k < count; ++k) {
                    vmovapd(V(0), Address(from + k));
                    vmovapd(Address(to + k), V(0));
                }
            }

            void OffsetLoopArgs(const CompiledBody_& cb, size_t start, size_t length) {
                if (cb.stepNormals_)
                    add(rsi, static_cast<std::int32_t>(start * cb.stepNormals_ * PACK_BYTES));
                if (cb.stepParams_)
                    add(rcx, static_cast<std::int32_t>(start * cb.stepParams_ * sizeof(double)));
                if (cb.stepInputs_)
                    add(r11, static_cast<std::int32_t>(start * cb.stepInputs_ * (cb.directStepIn_ ? PACK_BYTES : sizeof(std::uint32_t))));
                mov(r8, length);
            }

            void StoreLoopBracketPtr(size_t callId, const CompiledBody_& cb, size_t stepOffset) {
                if (cb.stepLookups_.empty())
                    return;
                const size_t byteDelta = stepOffset * cb.stepLookups_.size() * sizeof(StepBracket_);
                if (runtimeStepParams_) {
                    lea(r10, ptr[rbx + static_cast<std::int32_t>(callBracketByteOff_[callId] + byteDelta)]);
                } else {
                    mov(r10, reinterpret_cast<std::uintptr_t>(staticStepBrackets_[callStaticBracketIdx_[callId]].data()) + byteDelta);
                }
                mov(ptr[rbx + static_cast<std::int32_t>(loopBracketPtrOffset_ * PACK_BYTES)], r10);
            }

            void ForwardLoop(const Node_& node,
                             const Graph_& g,
                             const Primals_& plan,
                             bool streamNormals,
                             Xbyak::Label* batchFail,
                             const Xbyak::Reg64& guardFlag) {
                const size_t bodyId = node.left_;
                const size_t callId = node.right_;
                const auto& loopCall = g.loopCalls_[callId];
                const auto& cb = compiledBodies_[bodyId];
                const size_t tapeOffset = loopTapeOffset_[callId];
                LoadLoopForwardInvariants(loopCall, g, plan, streamNormals);
                for (size_t k = 0; k < loopCall.initCarries_.size(); ++k) {
                    LoadOperandInto(V(0), static_cast<Slot_>(loopCall.initCarries_[k]), g, plan, NO_OPERAND, streamNormals);
                    vmovapd(Address(tapeOffset + k), V(0));
                }
                const LoopBlocks_ blocks(loopCall.steps_, checkpoint_);
                for (size_t b = 0; b < blocks.count_; ++b) {
                    StoreLoopBracketPtr(callId, cb, blocks.count_ > 1 ? b * blocks.stride_ : 0U);
                    BindLoopForwardArgs(callId, loopCall, cb, g, streamNormals, batchFail, guardFlag);
                    if (blocks.count_ > 1) {
                        if (b)
                            CopyCarries(tapeOffset + blocks.stride_ * cb.framePacks_, tapeOffset, cb.carries_);
                        CopyCarries(tapeOffset, tapeOffset + blocks.Saved(b, cb), cb.carries_);
                        OffsetLoopArgs(cb, b * blocks.stride_, blocks.Length(b));
                    }
                    call(cb.fwdLabel_);
                    if (batchFail) {
                        test(eax, eax);
                        jnz(*batchFail, T_NEAR);
                    }
                }
            }

            void ForwardLoopOut(size_t output, const Node_& node, const Graph_& g, const Primals_& plan, size_t* ymm0Node) {
                const size_t callId = g.nodes_[node.left_ - g.Inputs()].right_;
                const auto& call = g.loopCalls_[callId];
                const auto& cb = compiledBodies_[call.bodyId_];
                const size_t stepPacks = dual_.active_ ? (2 * cb.dualFramePacks_) : cb.framePacks_;
                const size_t packOff = dual_.packB_ ? cb.dualFramePacks_ : 0U;
                const LoopBlocks_ blocks(call.steps_, checkpoint_);
                const size_t finalStep = forwardOnly_ ? 0 : blocks.Length(blocks.count_ - 1);
                const size_t finalOffset = loopTapeOffset_[callId] + finalStep * stepPacks + packOff + node.right_;
                const bool toFReg = plan.freg_[output] != Primals_::NO_REG;
                const VReg dst = toFReg ? FReg(plan.freg_[output]) : V(0);
                vmovapd(dst, Address(finalOffset));
                if (plan.address_[output] != NO_SLOT)
                    vmovapd(NodePrimalAddress(plan.address_[output]), dst);
                *ymm0Node = dst == V(0) ? output : NO_OPERAND;
            }

            void Forward(size_t output,
                         const Node_& node,
                         const Graph_& g,
                         const Primals_& plan,
                         size_t* ymm0Node,
                         bool streamNormals,
                         Xbyak::Label* batchFail = nullptr,
                         const Xbyak::Reg64& guardFlag = Xbyak::util::r15) {
                if (node.op_ == Op_::LOOP) {
                    ForwardLoop(node, g, plan, streamNormals, batchFail, guardFlag);
                    *ymm0Node = NO_OPERAND;
                    return;
                }
                if (node.op_ == Op_::LOOP_OUT) {
                    ForwardLoopOut(output, node, g, plan, ymm0Node);
                    return;
                }
                const bool toFReg = plan.freg_[output] != Primals_::NO_REG;
                const VReg dst = toFReg ? FReg(plan.freg_[output]) : V(0);
                ForwardValue(output, node, dst, g, plan, *ymm0Node, streamNormals, toFReg);
                if (plan.address_[output] != NO_SLOT)
                    vmovapd(NodePrimalAddress(plan.address_[output]), dst);
                const bool keepsYmm0 = dst == V(0) || IsStubUnaryOp(node.op_) || IsStubBinaryOp(node.op_);
                *ymm0Node = keepsYmm0 ? output : NO_OPERAND;
            }

            void LoadPrimal(const VReg& dst, Slot_ slot, const Graph_& g, const Primals_& plan, bool streamNormals) {
                if (plan.IsInlineConst(g, slot))
                    vbroadcastsd(dst, ptr[rip + ConstLabel(g.nodes_[slot - g.Inputs()].literal_)]);
                else if (IsBroadcastParam(slot))
                    vbroadcastsd(dst, ptr[r14 + (slot - loopMode_.bodyActive_) * sizeof(double)]);
                else
                    vmovapd(dst, PrimalAddress(slot, g, plan, streamNormals));
            }

            Xbyak::Address AdjointSlot(Slot_ slot) const {
                const size_t idx = slot - Scratch_::REGISTERS;
                if (loopMode_.active_) {
                    if (loopMode_.directStepIn_ && idx >= loopMode_.invariants_ && idx < loopMode_.invariants_ + loopMode_.stepInputs_)
                        return ptr[r15 + (primalPacks_ + (idx - loopMode_.invariants_)) * PACK_BYTES];
                    return ptr[rbp + ((dual_.packB_ ? dual_.loopAdjStride_ : 0U) + idx) * PACK_BYTES];
                }
                if (dual_.packB_ && idx != dual_.rootSeed_)
                    return ptr[rbp + (dual_.packBAdjOff_ + idx) * PACK_BYTES];
                return Address(primalPacks_ + idx);
            }
            [[nodiscard]] VReg Register(Slot_ slot) const { return VReg(dual_.revRegBase_ + slot); }
            VReg PartialRegister(bool accumulate, Slot_ address) const {
                return !accumulate && address < Scratch_::REGISTERS ? Register(address) : V(1);
            }

            void CallReverseUnaryStub(Op_ op, const VReg& input, const VReg& result) {
                // Math stubs clobber only reg 0..5; save reg 0 and live adjoints reg 3..5 (4*PACK_BYTES keeps 16B alignment).
                constexpr int pb = static_cast<int>(PACK_BYTES);
                sub(rsp, 4 * pb);
                vmovupd(ptr[rsp], V(0));
                vmovupd(ptr[rsp + pb], V(3));
                vmovupd(ptr[rsp + 2 * pb], V(4));
                vmovupd(ptr[rsp + 3 * pb], V(5));
                if (input != V(0))
                    vmovapd(V(0), input);
                mov(rax, VectorMathStubs_<AVX512_>::Address(op, false));
                call(rax);
                if (result != V(0))
                    vmovapd(result, V(0));
                vmovupd(V(0), ptr[rsp]);
                vmovupd(V(3), ptr[rsp + pb]);
                vmovupd(V(4), ptr[rsp + 2 * pb]);
                vmovupd(V(5), ptr[rsp + 3 * pb]);
                add(rsp, 4 * pb);
            }

            void EmitPowDerivFallback(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const VReg& part) {
                // Frame (16B aligned): 32B shadow + 3*pb (val/base/exp) + pb (v0) + (NUM_VREGS-3)*pb (v3..vN-1).
                constexpr int pb = static_cast<int>(PACK_BYTES);
                constexpr int v0Off = 32 + 3 * pb;
                constexpr int regsOff = v0Off + pb;
                constexpr int frameBytes = regsOff + (NUM_VREGS - 3) * pb;
                sub(rsp, frameBytes);
                vmovupd(ptr[rsp + v0Off], V(0));
                for (int r = 3; r < NUM_VREGS; ++r)
                    vmovupd(ptr[rsp + regsOff + (r - 3) * pb], VReg(r));
                vmovapd(V(0), NodePrimalAddress(plan.address_[output]));
                vmovupd(ptr[rsp + 32], V(0));
                LoadPrimal(V(0), node.left_, g, plan, streamNormals);
                vmovupd(ptr[rsp + 32 + pb], V(0));
                LoadPrimal(V(0), node.right_, g, plan, streamNormals);
                vmovupd(ptr[rsp + 32 + 2 * pb], V(0));
#ifdef _WIN32
                lea(rcx, ptr[rsp + 32]);
                lea(rdx, ptr[rsp + 32 + pb]);
                lea(r8, ptr[rsp + 32 + 2 * pb]);
#else
                lea(rdi, ptr[rsp + 32]);
                lea(rsi, ptr[rsp + 32 + pb]);
                lea(rdx, ptr[rsp + 32 + 2 * pb]);
#endif
                mov(rax, AVX512_ ? PowDerivAddress8(right) : PowDerivAddress(right));
                vzeroupper();
                call(rax);
                vmovupd(V(2), ptr[rsp + 32]);
                vmovupd(V(0), ptr[rsp + v0Off]);
                for (int r = 3; r < NUM_VREGS; ++r)
                    vmovupd(VReg(r), ptr[rsp + regsOff + (r - 3) * pb]);
                add(rsp, frameBytes);
                vmulpd(part, V(0), V(2));
            }

            void StorePartial(Slot_ address, const VReg& part, bool accumulate) {
                if (address >= Scratch_::REGISTERS) {
                    if (accumulate)
                        vaddpd(part, part, AdjointSlot(address));
                    vmovapd(AdjointSlot(address), part);
                } else if (accumulate) {
                    vaddpd(Register(address), Register(address), part);
                }
            }

            void StoreSubtracted(Slot_ address, const VReg& magnitude, bool accumulate) {
                if (accumulate) {
                    if (address < Scratch_::REGISTERS) {
                        vsubpd(Register(address), Register(address), magnitude);
                    } else {
                        vmovapd(V(2), AdjointSlot(address));
                        vsubpd(V(2), V(2), magnitude);
                        vmovapd(AdjointSlot(address), V(2));
                    }
                    return;
                }
                vxorpd(V(2), V(2), V(2));
                const auto dst = address < Scratch_::REGISTERS ? Register(address) : V(1);
                vsubpd(dst, V(2), magnitude);
                if (address >= Scratch_::REGISTERS)
                    vmovapd(AdjointSlot(address), V(1));
            }

            template <class Op2_> void EmitFmaAccumulate(Slot_ address, const VReg& factor1, const Op2_& factor2, bool subtract) {
                const FmaKind_ kind = subtract ? FmaKind_::NMADD : FmaKind_::ADD;
                if (address < Scratch_::REGISTERS) {
                    EmitFma231(kind, Register(address), factor1, factor2);
                    return;
                }
                vmovapd(V(1), AdjointSlot(address));
                EmitFma231(kind, V(1), factor1, factor2);
                vmovapd(AdjointSlot(address), V(1));
            }

            void StoreDualDivLeft(Slot_ target, const Graph_& graph, Scratch_* scratch) {
                auto& addr = scratch->addresses_[target];
                const bool acc = addr != NO_SLOT;
                if (!acc)
                    addr = scratch->Allocate(target, graph.active_);
                if (addr < Scratch_::REGISTERS) {
                    if (acc)
                        vaddpd(Register(addr), Register(addr), V(2));
                    else
                        vmovapd(Register(addr), V(2));
                } else if (acc) {
                    vaddpd(V(1), V(2), AdjointSlot(addr));
                    vmovapd(AdjointSlot(addr), V(1));
                } else {
                    vmovapd(AdjointSlot(addr), V(2));
                }
            }

            void ReverseDualDiv(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                if (IsNonMemPrimal(graph, plan, node.right_)) {
                    LoadPrimal(V(1), node.right_, graph, plan, streamNormals);
                    vdivpd(V(2), V(0), V(1));
                } else {
                    vdivpd(V(2), V(0), OperandAddress(node.right_, graph, plan, streamNormals));
                }
                StoreDualDivLeft(node.left_, graph, scratch);
                auto& addr = scratch->addresses_[node.right_];
                const bool acc = addr != NO_SLOT;
                if (!acc)
                    addr = scratch->Allocate(node.right_, graph.active_);
                if (fma_ && acc) {
                    EmitFmaAccumulate(addr, V(2), NodePrimalAddress(plan.address_[output]), true);
                } else {
                    vmulpd(V(1), V(2), NodePrimalAddress(plan.address_[output]));
                    StoreSubtracted(addr, V(1), acc);
                }
            }

            void StoreMaskedBranch(Slot_ target, bool secondMask, const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                if (!plan.Active(target))
                    return;
                auto& addr = scratch->addresses_[target];
                const bool acc = addr != NO_SLOT;
                if (!acc)
                    addr = scratch->Allocate(target, graph.active_);
                const auto part = PartialRegister(acc, addr);
                if constexpr (AVX512_)
                    vmovapd(part | (secondMask ? k2 : k1) | T_z, V(0));
                else if (secondMask)
                    vandnpd(part, V(2), V(0));
                else
                    vandpd(part, V(0), V(2));
                StorePartial(addr, part, acc);
            }

            void EmitExtremumMask(const Node_& node, int cmp, const Graph_& graph, const Primals_& plan, bool streamNormals) {
                if constexpr (AVX512_) {
                    vcmppd(k1, V(2), OperandAddress(node.right_, graph, plan, streamNormals), cmp);
                    knotb(k2, k1);
                } else if (IsNonMemPrimal(graph, plan, node.right_)) {
                    LoadPrimal(V(1), node.right_, graph, plan, streamNormals);
                    vcmppd(V(2), V(2), V(1), cmp);
                } else {
                    vcmppd(V(2), V(2), PrimalAddress(node.right_, graph, plan, streamNormals), cmp);
                }
            }

            void ReverseDualExtremum(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                LoadPrimal(V(2), node.left_, graph, plan, streamNormals);
                EmitExtremumMask(node, node.op_ == Op_::MAX ? _CMP_GE_OQ : _CMP_LE_OQ, graph, plan, streamNormals);
                StoreMaskedBranch(node.left_, false, graph, plan, scratch);
                StoreMaskedBranch(node.right_, true, graph, plan, scratch);
            }

            void ReverseSelect(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                LoadPrimal(V(2), node.left_, graph, plan, streamNormals);
                if constexpr (AVX512_) {
                    vpmovq2m(k1, V(2));
                    knotb(k2, k1);
                }
                StoreMaskedBranch(node.right_, false, graph, plan, scratch);
                StoreMaskedBranch(node.third_, true, graph, plan, scratch);
            }

            void PartialMul(const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const VReg& part) {
                const Slot_ other = right ? node.left_ : node.right_;
                if (IsNonMemPrimal(g, plan, other)) {
                    LoadPrimal(V(2), other, g, plan, streamNormals);
                    vmulpd(part, V(0), V(2));
                } else {
                    vmulpd(part, V(0), OperandAddress(other, g, plan, streamNormals));
                }
            }

            void PartialDivBy(Slot_ denom, const Graph_& g, const Primals_& plan, bool streamNormals, const VReg& part) {
                if (IsNonMemPrimal(g, plan, denom)) {
                    LoadPrimal(V(2), denom, g, plan, streamNormals);
                    vdivpd(part, V(0), V(2));
                } else {
                    vdivpd(part, V(0), OperandAddress(denom, g, plan, streamNormals));
                }
            }

            void PartialDiv(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const VReg& part) {
                if (right && Primals_::IsReciprocal(g, node)) {
                    vmulpd(V(2), V(0), NodePrimalAddress(plan.address_[output]));
                    vmulpd(V(2), V(2), NodePrimalAddress(plan.address_[output]));
                    vxorpd(part, part, part);
                    vsubpd(part, part, V(2));
                    return;
                }
                PartialDivBy(node.right_, g, plan, streamNormals, part);
                if (right) {
                    vmulpd(part, part, NodePrimalAddress(plan.address_[output]));
                    vxorpd(V(2), V(2), V(2));
                    vsubpd(part, V(2), part);
                }
            }

            static int ExtremumCompareCode(Op_ op, bool right) {
                if (op == Op_::MAX)
                    return right ? _CMP_LT_OQ : _CMP_GE_OQ;
                return right ? _CMP_GT_OQ : _CMP_LE_OQ;
            }

            void PartialExtremum(const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const VReg& part) {
                LoadPrimal(part, node.left_, g, plan, streamNormals);
                const int cmp = ExtremumCompareCode(node.op_, right);
                if constexpr (AVX512_) {
                    vcmppd(k1, part, OperandAddress(node.right_, g, plan, streamNormals), cmp);
                    vmovapd(part | k1 | T_z, V(0));
                } else {
                    if (IsNonMemPrimal(g, plan, node.right_)) {
                        LoadPrimal(V(2), node.right_, g, plan, streamNormals);
                        vcmppd(part, part, V(2), cmp);
                    } else {
                        vcmppd(part, part, PrimalAddress(node.right_, g, plan, streamNormals), cmp);
                    }
                    vandpd(part, V(0), part);
                }
            }

            void PartialPow(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const VReg& part) {
                Xbyak::Label slow, done;
                LoadPrimal(V(2), node.left_, g, plan, streamNormals);
                vxorpd(part, part, part);
                if constexpr (AVX512_) {
                    vcmppd(k1, V(2), part, _CMP_EQ_OQ);
                    kmovb(eax, k1);
                } else {
                    vcmppd(part, V(2), part, _CMP_EQ_OQ);
                    vmovmskpd(eax, part);
                }
                test(eax, eax);
                jnz(slow, T_NEAR);
                if (right) {
                    CallReverseUnaryStub(Op_::LOG, V(2), V(2));
                    vmulpd(V(2), V(2), NodePrimalAddress(plan.address_[output]));
                    vmulpd(part, V(0), V(2));
                } else {
                    LoadPrimal(part, node.right_, g, plan, streamNormals);
                    vmulpd(part, part, NodePrimalAddress(plan.address_[output]));
                    vdivpd(part, part, V(2));
                    vmulpd(part, V(0), part);
                }
                jmp(done, T_NEAR);
                L(slow);
                EmitPowDerivFallback(output, node, g, plan, right, streamNormals, part);
                L(done);
            }

            void EmitMulConst(const VReg& dst, const VReg& src, double c) {
                if constexpr (AVX512_) {
                    vmulpd(dst, src, ptr_b[rip + ConstLabel(c)]);
                } else {
                    const VReg tmp = (dst == src) ? V(1) : dst;
                    vbroadcastsd(tmp, ptr[rip + ConstLabel(c)]);
                    vmulpd(dst, src, tmp);
                }
            }

            void
            PartialSpecialUnary(size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool streamNormals, const VReg& part) {
                if (node.op_ == Op_::SQRT) {
                    EmitMulConst(V(2), V(0), 0.5);
                    vdivpd(part, V(2), NodePrimalAddress(plan.address_[output]));
                    return;
                }
                if (node.op_ == Op_::ABS) {
                    LoadPrimal(V(2), node.left_, g, plan, streamNormals);
                    vxorpd(part, part, part);
                    if constexpr (AVX512_) {
                        vcmppd(k1, V(2), part, _CMP_GT_OQ);
                        vsubpd(part, part, V(0));
                        vblendmpd(part | k1, part, V(0));
                    } else {
                        vcmppd(V(2), V(2), part, _CMP_GT_OQ);
                        vsubpd(part, part, V(0));
                        vblendvpd(part, part, V(0), V(2));
                    }
                    return;
                }
                if (node.op_ == Op_::NCDF) {
                    LoadPrimal(V(2), node.left_, g, plan, streamNormals);
                    CallReverseUnaryStub(Op_::NPDF, V(2), V(2));
                    vmulpd(part, V(0), V(2));
                    return;
                }
                if (node.op_ == Op_::NPDF) {
                    LoadPrimal(V(2), node.left_, g, plan, streamNormals);
                    vmulpd(V(2), V(2), NodePrimalAddress(plan.address_[output]));
                    vmulpd(V(2), V(0), V(2));
                    vxorpd(part, part, part);
                    vsubpd(part, part, V(2));
                    return;
                }
                if (node.op_ == Op_::ERFC) {
                    LoadPrimal(V(2), node.left_, g, plan, streamNormals);
                    vmulpd(V(2), V(2), V(2));
                    vxorpd(part, part, part);
                    vsubpd(V(2), part, V(2));
                    CallReverseUnaryStub(Op_::EXP, V(2), V(2));
                    EmitMulConst(V(2), V(2), NEG_TWO_OVER_SQRT_PI);
                    vmulpd(part, V(0), V(2));
                    return;
                }
                throw Unsupported_{"Invalid JIT reverse operation"};
            }

            void PartialSub(bool right, const VReg& part) {
                if (right) {
                    vxorpd(part, part, part);
                    vsubpd(part, part, V(0));
                } else {
                    vmovapd(part, V(0));
                }
            }

            void PartialNonlinear(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const VReg& part) {
                if (node.op_ == Op_::MUL)
                    PartialMul(node, g, plan, right, streamNormals, part);
                else if (node.op_ == Op_::DIV)
                    PartialDiv(output, node, g, plan, right, streamNormals, part);
                else if (node.op_ == Op_::LOG)
                    PartialDivBy(node.left_, g, plan, streamNormals, part);
                else if (IsExtremumOp(node.op_))
                    PartialExtremum(node, g, plan, right, streamNormals, part);
                else if (node.op_ == Op_::POW)
                    PartialPow(output, node, g, plan, right, streamNormals, part);
                else
                    PartialSpecialUnary(output, node, g, plan, streamNormals, part);
            }

            void
            Partial(size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const VReg& part) {
                if (node.op_ == Op_::ADD) {
                    vmovapd(part, V(0));
                    return;
                }
                if (node.op_ == Op_::SUB) {
                    PartialSub(right, part);
                    return;
                }
                if (node.op_ == Op_::EXP) {
                    vmulpd(part, V(0), NodePrimalAddress(plan.address_[output]));
                    return;
                }
                PartialNonlinear(output, node, g, plan, right, streamNormals, part);
            }

            void AccumulateAdd(Slot_ address) {
                if (address < Scratch_::REGISTERS) {
                    vaddpd(Register(address), Register(address), V(0));
                } else {
                    vaddpd(V(1), V(0), AdjointSlot(address));
                    vmovapd(AdjointSlot(address), V(1));
                }
            }

            static bool IsAdditiveReverse(Op_ op, bool right) { return op == Op_::ADD || (op == Op_::SUB && !right); }

            bool TryFastReverseFmaSpecial(
                size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Slot_ address) {
                if (node.op_ == Op_::SQRT) {
                    vbroadcastsd(V(2), ptr[rip + ConstLabel(0.5)]);
                    vdivpd(V(2), V(2), NodePrimalAddress(plan.address_[output]));
                    EmitFmaAccumulate(address, V(0), V(2), false);
                    return true;
                }
                if (node.op_ == Op_::NCDF) {
                    LoadPrimal(V(2), node.left_, graph, plan, streamNormals);
                    CallReverseUnaryStub(Op_::NPDF, V(2), V(2));
                    EmitFmaAccumulate(address, V(0), V(2), false);
                    return true;
                }
                if (node.op_ == Op_::NPDF) {
                    LoadPrimal(V(2), node.left_, graph, plan, streamNormals);
                    vmulpd(V(2), V(2), NodePrimalAddress(plan.address_[output]));
                    EmitFmaAccumulate(address, V(0), V(2), true);
                    return true;
                }
                if (node.op_ == Op_::ERFC) {
                    LoadPrimal(V(2), node.left_, graph, plan, streamNormals);
                    vmulpd(V(2), V(2), V(2));
                    vxorpd(V(1), V(1), V(1));
                    vsubpd(V(2), V(1), V(2));
                    CallReverseUnaryStub(Op_::EXP, V(2), V(2));
                    EmitMulConst(V(2), V(2), NEG_TWO_OVER_SQRT_PI);
                    EmitFmaAccumulate(address, V(0), V(2), false);
                    return true;
                }
                return false;
            }

            bool TryFastReverseFma(size_t output,
                                   const Node_& node,
                                   const Graph_& graph,
                                   const Primals_& plan,
                                   bool right,
                                   bool streamNormals,
                                   Slot_ address,
                                   bool accumulate) {
                if (!fma_ || !accumulate)
                    return false;
                if (node.op_ == Op_::MUL) {
                    const Slot_ other = right ? node.left_ : node.right_;
                    if (IsNonMemPrimal(graph, plan, other)) {
                        LoadPrimal(V(2), other, graph, plan, streamNormals);
                        EmitFmaAccumulate(address, V(0), V(2), false);
                    } else {
                        EmitFmaAccumulate(address, V(0), OperandAddress(other, graph, plan, streamNormals), false);
                    }
                    return true;
                }
                if (node.op_ == Op_::EXP) {
                    EmitFmaAccumulate(address, V(0), NodePrimalAddress(plan.address_[output]), false);
                    return true;
                }
                if (node.op_ == Op_::DIV && right) {
                    if (Primals_::IsReciprocal(graph, node))
                        vmulpd(V(2), V(0), NodePrimalAddress(plan.address_[output]));
                    else
                        PartialDivBy(node.right_, graph, plan, streamNormals, V(2));
                    EmitFmaAccumulate(address, V(2), NodePrimalAddress(plan.address_[output]), true);
                    return true;
                }
                return TryFastReverseFmaSpecial(output, node, graph, plan, streamNormals, address);
            }

            bool TryFastReverseReciprocal(
                size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool right, Slot_ address, bool accumulate) {
                if (!right || !Primals_::IsReciprocal(graph, node))
                    return false;
                vmulpd(V(1), V(0), NodePrimalAddress(plan.address_[output]));
                vmulpd(V(1), V(1), NodePrimalAddress(plan.address_[output]));
                StoreSubtracted(address, V(1), accumulate);
                return true;
            }

            bool TryFastReverseOperand(size_t output,
                                       const Node_& node,
                                       const Graph_& graph,
                                       const Primals_& plan,
                                       bool right,
                                       bool streamNormals,
                                       Slot_ address,
                                       bool accumulate) {
                if (accumulate && IsAdditiveReverse(node.op_, right)) {
                    AccumulateAdd(address);
                    return true;
                }
                if (node.op_ == Op_::NEG || (accumulate && node.op_ == Op_::SUB)) {
                    StoreSubtracted(address, V(0), accumulate);
                    return true;
                }
                return TryFastReverseFma(output, node, graph, plan, right, streamNormals, address, accumulate) ||
                       TryFastReverseReciprocal(output, node, graph, plan, right, address, accumulate);
            }

            void ReverseOperand(
                size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool right, bool streamNormals, Scratch_* scratch) {
                const auto target = right ? node.right_ : node.left_;
                if (!plan.Active(target))
                    return;
                auto& address = scratch->addresses_[target];
                const bool accumulate = address != NO_SLOT;
                if (!accumulate)
                    address = scratch->Allocate(target, graph.active_);
                if (TryFastReverseOperand(output, node, graph, plan, right, streamNormals, address, accumulate))
                    return;
                const auto part = PartialRegister(accumulate, address);
                Partial(output, node, graph, plan, right, streamNormals, part);
                StorePartial(address, part, accumulate);
            }

            void AccumulateFromSlot(Slot_ target, size_t srcPack, const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                if (!plan.Active(target))
                    return;
                auto& addr = scratch->addresses_[target];
                const bool acc = addr != NO_SLOT;
                if (!acc)
                    addr = scratch->Allocate(target, graph.active_);
                vmovapd(V(0), Address(srcPack));
                if (acc) {
                    AccumulateAdd(addr);
                } else if (addr < Scratch_::REGISTERS) {
                    vmovapd(Register(addr), V(0));
                } else {
                    vmovapd(AdjointSlot(addr), V(0));
                }
            }

            void FlushActiveRevInvs(const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                if (!activeRevInvs_)
                    return;
                for (size_t j = 0; j < activeRevInvs_->size(); ++j)
                    AccumulateFromSlot(static_cast<Slot_>((*activeRevInvs_)[j]), loopAdjOffset_ + j, graph, plan, scratch);
                activeRevInvs_ = nullptr;
            }

            void FlushRevInvsIfContains(size_t slot, const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                if (!activeRevInvs_)
                    return;
                if (std::find(activeRevInvs_->begin(), activeRevInvs_->end(), slot) != activeRevInvs_->end())
                    FlushActiveRevInvs(graph, plan, scratch);
            }

            void PrepareLoopReverseInputs(size_t callId,
                                          const LoopCall_& loopCall,
                                          const CompiledBody_& cb,
                                          const Graph_& graph,
                                          const Primals_& plan,
                                          bool streamNormals,
                                          Scratch_* scratch) {
                if (activeRevInvs_ && *activeRevInvs_ != loopCall.invariants_)
                    FlushActiveRevInvs(graph, plan, scratch);
                vxorpd(V(1), V(1), V(1));
                if (!activeRevInvs_) {
                    for (size_t j = 0; j < loopCall.invariants_.size(); ++j) {
                        LoadPrimal(V(0), static_cast<Slot_>(loopCall.invariants_[j]), graph, plan, streamNormals);
                        vmovapd(Address(loopInvOffset_ + j), V(0));
                        vmovapd(Address(loopAdjOffset_ + j), V(1));
                    }
                    activeRevInvs_ = &loopCall.invariants_;
                }
                for (size_t k = 0; k < cb.carries_; ++k) {
                    const size_t outSlot = loopCall.outSlots_[k];
                    const bool live = outSlot != NO_OPERAND && plan.use_[outSlot].reverse_;
                    if (live)
                        vmovapd(V(0), Address(loopCarrySeedOffset_[callId] + k));
                    vmovapd(Address(loopAdjOffset_ + cb.bodyActive_ + k), live ? V(0) : V(1));
                }
            }

            size_t EmitStepOutAdjTable(const LoopCall_& loopCall, const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                std::vector<std::uint32_t> offsets;
                offsets.reserve(loopCall.stepInputs_.size());
                for (const size_t s : loopCall.stepInputs_) {
                    if (!plan.Active(static_cast<Slot_>(s))) {
                        offsets.push_back(static_cast<std::uint32_t>(loopDiscardOffset_ * PACK_BYTES));
                        continue;
                    }
                    if (s < graph.active_) {
                        const size_t packIdx = primalPacks_ + s;
                        Admit(packIdx * PACK_BYTES <= std::numeric_limits<std::uint32_t>::max(), "JIT step adjoint offset limit");
                        offsets.push_back(static_cast<std::uint32_t>(packIdx * PACK_BYTES));
                        continue;
                    }
                    FlushRevInvsIfContains(s, graph, plan, scratch);
                    auto& addr = scratch->addresses_[s];
                    if (addr == NO_SLOT) {
                        addr = Scratch_::REGISTERS + scratch->count_++;
                        vxorpd(V(0), V(0), V(0));
                        vmovapd(AdjointSlot(addr), V(0));
                    } else if (addr < Scratch_::REGISTERS) {
                        const Slot_ reg = addr;
                        addr = Scratch_::REGISTERS + scratch->count_++;
                        vmovapd(AdjointSlot(addr), Register(reg));
                        scratch->Release(reg);
                    }
                    const size_t packIdx = primalPacks_ + (addr - Scratch_::REGISTERS);
                    Admit(packIdx * PACK_BYTES <= std::numeric_limits<std::uint32_t>::max(), "JIT step adjoint offset limit");
                    offsets.push_back(static_cast<std::uint32_t>(packIdx * PACK_BYTES));
                }
                const size_t idx = stepU32Pool_.size();
                stepU32Pool_.emplace_back(std::move(offsets), Xbyak::Label{});
                return idx;
            }

            void BindLoopReverseStepInArgs(
                size_t callId, size_t stepOutIdx, size_t last, const LoopCall_& loopCall, const CompiledBody_& cb) {
                if (cb.directStepIn_) {
                    const size_t lastSlot = loopCall.stepInputs_[0] + last * cb.stepInputs_;
                    lea(rax, ptr[rbx + lastSlot * PACK_BYTES]);
                    return;
                }
                if (!cb.stepInputs_)
                    return;
                const size_t stepBytes = cb.stepInputs_ * sizeof(std::uint32_t);
                Admit(last * stepBytes <= static_cast<size_t>(std::numeric_limits<std::int32_t>::max()), "JIT step table offset limit");
                lea(r11, ptr[rip + stepU32Pool_[stepOutIdx].second]);
                lea(rax, ptr[rip + stepU32Pool_[callStepInIndex_[callId]].second]);
                if (last > 0) {
                    add(r11, static_cast<std::int32_t>(last * stepBytes));
                    add(rax, static_cast<std::int32_t>(last * stepBytes));
                }
            }

            void BindLoopReverseStepArgs(size_t callId,
                                         size_t stepOutIdx,
                                         size_t last,
                                         const LoopCall_& loopCall,
                                         const CompiledBody_& cb,
                                         const Graph_& graph,
                                         bool streamNormals) {
                if (cb.stepNormals_) {
                    const size_t lastNorm = loopCall.normalOffset_ + last * cb.stepNormals_;
                    lea(rsi, streamNormals ? ptr[r12 + lastNorm * PACK_BYTES] : ptr[rbx + (graph.active_ + lastNorm) * PACK_BYTES]);
                } else {
                    xor_(esi, esi);
                }
                if (cb.stepParams_) {
                    if (runtimeStepParams_) {
                        lea(rcx, ptr[rbx + static_cast<std::int32_t>(callStepParamByteOff_[callId] + last * cb.stepParams_ * sizeof(double))]);
                    } else {
                        lea(rcx, ptr[rip + stepParamPool_[callParamIndex_[callId]].second]);
                        if (last > 0)
                            add(rcx, static_cast<std::int32_t>(last * cb.stepParams_ * sizeof(double)));
                    }
                } else {
                    xor_(ecx, ecx);
                }
                if (cb.needsOuter_)
                    mov(r10, rbx);
                BindLoopReverseStepInArgs(callId, stepOutIdx, last, loopCall, cb);
            }

            void ReplayLoopBlock(size_t callId, const Graph_& graph, const LoopBlocks_& blocks, size_t b, bool streamNormals) {
                const auto& loopCall = graph.loopCalls_[callId];
                const auto& cb = compiledBodies_[loopCall.bodyId_];
                const size_t tape = loopTapeOffset_[callId];
                CopyCarries(tape + blocks.Saved(b, cb), tape, cb.carries_);
                // Reverse adjoints also occupy registers 3–5, outside the forward save set.
                sub(rsp, 3 * PB);
                for (int i = 0; i < 3; ++i)
                    vmovupd(ptr[rsp + i * PB], VReg(3 + i));
                StoreLoopBracketPtr(callId, cb, b * blocks.stride_);
                BindLoopForwardArgs(callId, loopCall, cb, graph, streamNormals, nullptr, r15);
                OffsetLoopArgs(cb, b * blocks.stride_, blocks.Length(b));
                call(cb.fwdLabel_);
                for (int i = 0; i < 3; ++i)
                    vmovupd(VReg(3 + i), ptr[rsp + i * PB]);
                add(rsp, 3 * PB);
            }

            void ReverseLoop(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                const size_t bodyId = node.left_;
                const size_t callId = node.right_;
                const auto& loopCall = graph.loopCalls_[callId];
                const auto& cb = compiledBodies_[bodyId];
                const size_t stepOutIdx = (cb.stepInputs_ && !cb.directStepIn_) ? EmitStepOutAdjTable(loopCall, graph, plan, scratch) : NO_OPERAND;
                PrepareLoopReverseInputs(callId, loopCall, cb, graph, plan, streamNormals, scratch);
                const LoopBlocks_ blocks(loopCall.steps_, checkpoint_);
                for (size_t b = blocks.count_; b-- > 0;) {
                    if (blocks.count_ > 1)
                        ReplayLoopBlock(callId, graph, blocks, b, streamNormals);
                    const size_t length = blocks.Length(b);
                    const size_t last = b * blocks.stride_ + length - 1;
                    const size_t lastTape = loopTapeOffset_[callId] + (length - 1) * cb.framePacks_;
                    StoreLoopBracketPtr(callId, cb, last);
                    lea(rdi, ptr[rbx + lastTape * PACK_BYTES]);
                    lea(rdx, ptr[rbx + loopInvOffset_ * PACK_BYTES]);
                    mov(r8, length);
                    lea(r9, ptr[rbx + loopAdjOffset_ * PACK_BYTES]);
                    BindLoopReverseStepArgs(callId, stepOutIdx, last, loopCall, cb, graph, streamNormals);
                    call(cb.revLabel_);
                }
                for (size_t k = 0; k < loopCall.initCarries_.size(); ++k)
                    AccumulateFromSlot(static_cast<Slot_>(loopCall.initCarries_[k]), loopAdjOffset_ + cb.bodyActive_ + k, graph, plan, scratch);
            }

            void ReverseLoopOut(const Node_& node, const Graph_& graph) {
                const size_t callId = graph.nodes_[node.left_ - graph.Inputs()].right_;
                const size_t seedOff = dual_.packB_ ? compiledBodies_[graph.loopCalls_[callId].bodyId_].carries_ : 0U;
                vmovapd(Address(loopCarrySeedOffset_[callId] + seedOff + node.right_), V(0));
            }

            void ReverseLookup2D(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                const size_t rtIdx = loopMode_.active_ ? (*loopMode_.tableMap_)[node.third_] : outerTableMap_[node.third_];
                auto& tableSub = tableSubs_[rtIdx];
                LoadPrimal(V(1), node.left_, graph, plan, streamNormals);
                LoadOuterSpaceReg(r8, LOOP_REV_OUTER_OFF);
                if (IsConstNode(graph, node.right_)) {
                    if (EmitConstTimeBracketArgs(lookupTables_[rtIdx], graph.nodes_[node.right_ - graph.Inputs()].literal_)) {
                        tableSub.usedRevSame_ = true;
                        call(tableSub.revSameLabel_);
                    } else {
                        tableSub.usedRevDiff_ = true;
                        call(tableSub.revDiffLabel_);
                    }
                } else if (const size_t bIdx = FindLoopStepLookup(rtIdx, node.right_); bIdx != NO_OPERAND) {
                    LoadPreResolvedBracketArgs(LOOP_REV_BRACKET_OFF, bIdx);
                    tableSub.usedRevPreResolved_ = true;
                    call(tableSub.revPreResolvedLabel_);
                } else {
                    LoadPrimal(V(2), node.right_, graph, plan, streamNormals);
                    tableSub.usedRevDynT_ = true;
                    call(tableSub.revDynTLabel_);
                }
                if (!plan.Active(node.left_))
                    return;
                auto& address = scratch->addresses_[node.left_];
                const bool accumulate = address != NO_SLOT;
                if (!accumulate)
                    address = scratch->Allocate(node.left_, graph.active_);
                if (!accumulate && address < Scratch_::REGISTERS)
                    vmovapd(Register(address), V(1));
                else
                    StorePartial(address, V(1), accumulate);
            }

            bool
            TryReverseSpecial(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                if (node.op_ == Op_::LOOP_OUT) {
                    ReverseLoopOut(node, graph);
                    return true;
                }
                if (node.op_ == Op_::LOOKUP2D) {
                    ReverseLookup2D(node, graph, plan, streamNormals, scratch);
                    return true;
                }
                if (node.op_ == Op_::SELECT) {
                    ReverseSelect(node, graph, plan, streamNormals, scratch);
                    return true;
                }
                if (!plan.Active(node.left_) || !plan.Active(node.right_))
                    return false;
                if (node.op_ == Op_::DIV) {
                    ReverseDualDiv(output, node, graph, plan, streamNormals, scratch);
                    return true;
                }
                if (IsExtremumOp(node.op_)) {
                    ReverseDualExtremum(node, graph, plan, streamNormals, scratch);
                    return true;
                }
                return false;
            }

            void EmitPartialToV0(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals) {
                if (IsAdditiveReverse(node.op_, right))
                    return;
                if (node.op_ == Op_::NEG || (node.op_ == Op_::SUB && right)) {
                    vxorpd(V(1), V(1), V(1));
                    vsubpd(V(0), V(1), V(0));
                    return;
                }
                if (node.op_ == Op_::EXP) {
                    vmulpd(V(0), V(0), NodePrimalAddress(plan.address_[output]));
                    return;
                }
                if (node.op_ == Op_::MUL) {
                    PartialMul(node, g, plan, right, streamNormals, V(0));
                    return;
                }
                Partial(output, node, g, plan, right, streamNormals, V(1));
                vmovapd(V(0), V(1));
            }

            void ReverseNode(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                if (!scratch->passTarget_.empty() && scratch->passTarget_[output] != NO_SLOT) {
                    const bool passRight = node.right_ == scratch->passTarget_[output];
                    const Slot_ other = passRight ? node.left_ : node.right_;
                    if (other != NO_OPERAND)
                        ReverseOperand(output, node, graph, plan, !passRight, streamNormals, scratch);
                    EmitPartialToV0(output, node, graph, plan, passRight, streamNormals);
                    return;
                }
                if (TryReverseSpecial(output, node, graph, plan, streamNormals, scratch))
                    return;
                ReverseOperand(output, node, graph, plan, false, streamNormals, scratch);
                ReverseOperand(output, node, graph, plan, true, streamNormals, scratch);
            }

            void ReverseSingle(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                if (node.op_ == Op_::LOOP) {
                    ReverseLoop(node, graph, plan, true, scratch);
                    return;
                }
                if (scratch->inV0_.empty() || !scratch->inV0_[output]) {
                    const auto source = scratch->addresses_[output];
                    if (source < Scratch_::REGISTERS)
                        vmovapd(V(0), Register(source));
                    else
                        vmovapd(V(0), AdjointSlot(source));
                    if (output != graph.root_)
                        scratch->Release(source);
                }
                ReverseNode(output, node, graph, plan, true, scratch);
            }

            struct LoopRevPins_ {
                std::vector<Slot_> prebound_;
                std::vector<Slot_> carryReg_;
                std::vector<Slot_> seedReg_;
                std::vector<std::pair<size_t, Slot_>> invRegs_;
                Slot_ bodyRegEnd_ = REV_REGS;
                Slot_ maxRegEnd_ = REV_REGS;
            };

            void LoadSeed(const VReg& dst, size_t k, const LoopRevPins_* pins) {
                if (pins && k < pins->seedReg_.size() && pins->seedReg_[k] != NO_SLOT)
                    vmovapd(dst, Register(pins->seedReg_[k]));
                else
                    vmovapd(dst, SeedAddress(k));
            }

            void AddSeed(const VReg& dst, size_t k, const LoopRevPins_* pins) {
                if (pins && k < pins->seedReg_.size() && pins->seedReg_[k] != NO_SLOT)
                    vaddpd(dst, dst, Register(pins->seedReg_[k]));
                else
                    vaddpd(dst, dst, SeedAddress(k));
            }

            void AccumulateDirectOutputSeed(size_t s, size_t k, const LoopRevPins_* pins) {
                const Slot_ dstSlot = (pins && pins->prebound_[s] != NO_SLOT) ? pins->prebound_[s] : static_cast<Slot_>(Scratch_::REGISTERS + s);
                if (dstSlot < Scratch_::REGISTERS) {
                    AddSeed(Register(dstSlot), k, pins);
                    return;
                }
                const auto adjSlot = AdjointSlot(dstSlot);
                LoadSeed(V(0), k, pins);
                vaddpd(V(0), V(0), adjSlot);
                vmovapd(adjSlot, V(0));
            }

            void LoadMultiReverseSource(
                size_t i, const Graph_& graph, const std::vector<size_t>& seeds, Scratch_* scratch, const LoopRevPins_* pins = nullptr) {
                if (!scratch->inV0_.empty() && scratch->inV0_[i])
                    return;
                const Slot_ source = scratch->addresses_[i];
                if (source != NO_SLOT) {
                    if (source < Scratch_::REGISTERS)
                        vmovapd(V(0), Register(source));
                    else
                        vmovapd(V(0), AdjointSlot(source));
                    scratch->Release(source);
                    for (const size_t k : seeds)
                        AddSeed(V(0), k, pins);
                    return;
                }
                Admit(!seeds.empty(), "Unreachable reverse node");
                LoadSeed(V(0), seeds[0], pins);
                for (size_t idx = 1; idx < seeds.size(); ++idx)
                    AddSeed(V(0), seeds[idx], pins);
            }

            [[nodiscard]] bool ShouldSkipReverseNode(size_t i, const Primals_& plan, bool skipMarket) const {
                return !plan.use_[i].reverse_ || (skipMarket && plan.MarketValue(static_cast<Slot_>(i)));
            }

            Scratch_ MakeSingleReverseScratch(
                const Graph_& graph, size_t seed, const Primals_& plan, Slot_ regLimit, bool planLoops, bool allowV0Pass) const {
                const auto scope = hoistMarketRev_ ? Scratch_::RevScope_::PATH_ONLY : Scratch_::RevScope_::ALL;
                const auto* prebound = hoistMarketRev_ ? &marketAdjSlot_ : nullptr;
                const size_t extra = hoistMarketRev_ ? frontierMarket_.size() : 0U;
                return Scratch_(graph, seed, true, &plan, regLimit, planLoops, allowV0Pass, scope, prebound, extra);
            }

            Scratch_ MakeMultiReverseScratch(
                const Graph_& graph, const Primals_& plan, bool skipMarket, const LoopRevPins_* pins = nullptr) const {
                if (pins)
                    return Scratch_::Multi(graph, &plan, pins->bodyRegEnd_, true, Scratch_::RevScope_::ALL, &pins->prebound_, 0U);
                const auto scope = skipMarket ? Scratch_::RevScope_::PATH_ONLY : Scratch_::RevScope_::ALL;
                const auto* prebound = skipMarket ? &marketAdjSlot_ : nullptr;
                const size_t extra = skipMarket ? frontierMarket_.size() : 0U;
                return Scratch_::Multi(graph, &plan, Scratch_::REGISTERS, true, scope, prebound, extra);
            }

            std::vector<std::vector<size_t>> CollectMultiOutputSeeds(const Graph_& graph, const LoopRevPins_* pins = nullptr) {
                std::vector<std::vector<size_t>> seedsAt(graph.Slots());
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    const size_t s = graph.OutputAt(k);
                    seedsAt[s].push_back(k);
                    if (s < graph.active_)
                        AccumulateDirectOutputSeed(s, k, pins);
                }
                return seedsAt;
            }

            void EmitMultiReverse(const Graph_& graph,
                                  const Primals_& plan,
                                  bool streamNormals,
                                  size_t* maxAdjPacks = nullptr,
                                  bool skipMarket = false,
                                  const LoopRevPins_* pins = nullptr) {
                const size_t first = graph.Inputs();
                const auto seedsAt = CollectMultiOutputSeeds(graph, pins);
                activeRevInvs_ = nullptr;
                Scratch_ scratch = MakeMultiReverseScratch(graph, plan, skipMarket, pins);
                for (size_t i = graph.Slots(); i-- > first;) {
                    if (ShouldSkipReverseNode(i, plan, skipMarket))
                        continue;
                    const auto& node = graph.nodes_[i - first];
                    if (node.op_ == Op_::LOOP) {
                        ReverseLoop(node, graph, plan, streamNormals, &scratch);
                        continue;
                    }
                    FlushRevInvsIfContains(i, graph, plan, &scratch);
                    LoadMultiReverseSource(i, graph, seedsAt[i], &scratch, pins);
                    ReverseNode(i, node, graph, plan, streamNormals, &scratch);
                }
                FlushActiveRevInvs(graph, plan, &scratch);
                reverseSpills_ += scratch.spills_;
                if (maxAdjPacks)
                    *maxAdjPacks = std::max(*maxAdjPacks, static_cast<size_t>(scratch.count_));
                else
                    workspacePacks_ = std::max(workspacePacks_, primalPacks_ + scratch.count_);
            }

            static constexpr std::uint8_t FPCLASS_NONFINITE = 0x99U; // QNaN | +Inf | -Inf | SNaN
            static constexpr std::uint8_t FPCLASS_BAD_DENOM = 0x9FU; // QNaN | +0 | -0 | +Inf | -Inf | SNaN
            static constexpr std::uint8_t FPCLASS_ZERO = 0x06U;      // +0 | -0

            void EmitAvx512DegreeGuard(const VReg& val, const Xbyak::Opmask& dstMask) {
                if constexpr (AVX512_) {
                    // Valid iff (val >= EPSILON && val <= 1 - EPSILON) || val == +-0.0 || val == 1.0.
                    vcmppd(k1, val, ptr_b[rip + ConstLabel(EPSILON)], _CMP_GE_OQ);
                    vcmppd(k1 | k1, val, ptr_b[rip + ConstLabel(1.0 - EPSILON)], _CMP_LE_OQ);
                    vfpclasspd(k2, val, FPCLASS_ZERO);
                    korb(k1, k1, k2);
                    vcmppd(k2, val, ptr_b[rip + ConstLabel(1.0)], _CMP_EQ_OQ);
                    korb(k1, k1, k2);
                    knotb(k1, k1);
                    korb(dstMask, dstMask, k1);
                }
            }

            void EmitBatchGuardsAvx512(const Graph_& graph, const Primals_& plan, const Guards_& guards, Xbyak::Label* batchFail) {
                if constexpr (AVX512_) {
                    kxorb(k5, k5, k5);
                    for (size_t k = 0; k < graph.OutputCount(); ++k) {
                        const auto addr = PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true);
                        vfpclasspd(k1, zword[addr.getRegExp()], FPCLASS_NONFINITE);
                        korb(k5, k5, k1);
                    }
                    for (const auto slot : guards.spots_) {
                        vfpclasspd(k1, zword[SlotAddress(slot, graph).getRegExp()], FPCLASS_NONFINITE);
                        korb(k5, k5, k1);
                    }
                    for (const auto slot : guards.denominators_) {
                        vfpclasspd(k1, zword[SlotAddress(slot, graph).getRegExp()], FPCLASS_BAD_DENOM);
                        korb(k5, k5, k1);
                    }
                    for (const auto slot : guards.degrees_) {
                        vmovapd(V(0), SlotAddress(slot, graph));
                        EmitAvx512DegreeGuard(V(0), k5);
                    }
                    kortestb(k5, k5);
                    jnz(*batchFail, T_NEAR);
                }
            }

            void EmitBatchGuardsAvx2Checks(const Graph_& graph, const Primals_& plan, const Guards_& guards) {
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    vandpd(V(0), V(6), PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vcmppd(V(0), V(0), V(7), _CMP_NLT_UQ);
                    vorpd(V(5), V(5), V(0));
                }
                for (const auto slot : guards.spots_) {
                    vandpd(V(0), V(6), SlotAddress(slot, graph));
                    vcmppd(V(0), V(0), V(7), _CMP_NLT_UQ);
                    vorpd(V(5), V(5), V(0));
                }
                for (const auto slot : guards.denominators_) {
                    vmovapd(V(0), SlotAddress(slot, graph));
                    vandpd(V(1), V(6), V(0));
                    vcmppd(V(1), V(1), V(7), _CMP_NLT_UQ);
                    vcmppd(V(2), V(0), V(8), _CMP_EQ_OQ);
                    vorpd(V(1), V(1), V(2));
                    vorpd(V(5), V(5), V(1));
                }
                for (const auto slot : guards.degrees_) {
                    vmovapd(V(0), SlotAddress(slot, graph));
                    vcmppd(V(1), V(0), V(9), _CMP_GE_OQ);
                    vcmppd(V(2), V(0), V(10), _CMP_LE_OQ);
                    vandpd(V(1), V(1), V(2));
                    vcmppd(V(2), V(0), V(8), _CMP_EQ_OQ);
                    vorpd(V(1), V(1), V(2));
                    vcmppd(V(2), V(0), V(11), _CMP_EQ_OQ);
                    vorpd(V(1), V(1), V(2));
                    vandnpd(V(1), V(1), V(12));
                    vorpd(V(5), V(5), V(1));
                }
            }

            void EmitBatchGuards(const Graph_& graph, const Primals_& plan, const Guards_& guards, Xbyak::Label* batchFail) {
                if constexpr (AVX512_) {
                    EmitBatchGuardsAvx512(graph, plan, guards, batchFail);
                    return;
                }
                vxorpd(V(5), V(5), V(5));
                vbroadcastsd(V(6), ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                vbroadcastsd(V(7), ptr[rip + ConstLabelBits(0x7ff0000000000000ULL)]);
                if (!guards.denominators_.empty() || !guards.degrees_.empty())
                    vxorpd(V(8), V(8), V(8));
                if (!guards.degrees_.empty()) {
                    vbroadcastsd(V(9), ptr[rip + ConstLabel(EPSILON)]);
                    vbroadcastsd(V(10), ptr[rip + ConstLabel(1.0 - EPSILON)]);
                    vbroadcastsd(V(11), ptr[rip + ConstLabel(1.0)]);
                    EmitAllOnes(V(12));
                }
                EmitBatchGuardsAvx2Checks(graph, plan, guards);
                vmovmskpd(eax, V(5));
                test(eax, eax);
                jnz(*batchFail, T_NEAR);
            }

            void EmitSinglePackEntry(const Graph_& raw, const Graph_& graph, Xbyak::Label* batchBody) {
#ifdef _WIN32
                const auto& arg1 = rcx;
#else
                const auto& arg1 = rdi;
#endif
                endbr64();
                if (graph.active_ > 0) {
                    Xbyak::Label zeroLoop;
                    const bool preserveSeed = !raw.IsMultiOutput() && raw.root_ < graph.active_;
                    if (preserveSeed)
                        vmovapd(V(1), ptr[arg1 + (primalPacks_ + raw.root_) * PACK_BYTES]);
                    vxorpd(V(0), V(0), V(0));
                    lea(r8, ptr[arg1 + primalPacks_ * PACK_BYTES]);
                    mov(eax, static_cast<std::uint32_t>(graph.active_));
                    L(zeroLoop);
                    vmovapd(ptr[r8], V(0));
                    add(r8, PACK_BYTES);
                    dec(eax);
                    jnz(zeroLoop);
                    if (preserveSeed)
                        vmovapd(ptr[arg1 + (primalPacks_ + raw.root_) * PACK_BYTES], V(1));
                }
#ifdef _WIN32
                lea(rdx, ptr[rcx + graph.active_ * PACK_BYTES]);
                mov(r8d, 1);
                xor_(r9d, r9d);
#else
                lea(rsi, ptr[rdi + graph.active_ * PACK_BYTES]);
                mov(edx, 1);
                xor_(ecx, ecx);
#endif
                jmp(*batchBody, T_NEAR);
            }

            void EmitTrivialRootSeed(const Graph_& raw, const Graph_& graph) {
                if (graph.root_ >= graph.active_)
                    return;
                if (raw.root_ >= graph.active_) {
                    vmovapd(V(0), AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + raw.Seed())));
                    vaddpd(V(0), V(0), AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)));
                    vmovapd(AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)), V(0));
                } else {
                    Xbyak::Label doneTrivial;
                    test(r15, r15);
                    jz(doneTrivial);
                    vmovapd(V(0), AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.active_)));
                    vaddpd(V(0), V(0), AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)));
                    vmovapd(AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)), V(0));
                    L(doneTrivial);
                }
            }

            void EmitSpacePrologue() {
                // 1 push (8B) + 8B return address (+ 2 Win64 pushes = 16B) keep rsp 16-byte aligned.
                push(rbx);
#ifdef _WIN32
                push(rdi);
                push(rsi);
                sub(rsp, 160);
                for (int r = 6; r < 16; ++r)
                    vmovdqu(ptr[rsp + (r - 6) * 16], Xbyak::Xmm(r));
                mov(rbx, rcx);
#else
                mov(rbx, rdi);
#endif
            }

            void EmitSpaceEpilogue() {
#ifdef _WIN32
                for (int r = 6; r < 16; ++r)
                    vmovdqu(Xbyak::Xmm(r), ptr[rsp + (r - 6) * 16]);
                add(rsp, 160);
#endif
                vzeroupper();
#ifdef _WIN32
                pop(rsi);
                pop(rdi);
#endif
                pop(rbx);
                ret();
            }

            void ReleaseBuildState() {
                // Generated instructions retain lookupTables_ and guards_, but all pools have been emitted.
                const auto release = [](auto& buffer) { std::decay_t<decltype(buffer)>().swap(buffer); };
                release(stepParamPool_);
                release(stepU32Pool_);
                release(constPool_);
                release(constIndex_);
                release(compiledBodies_);
                release(tableSubs_);
                release(outerTableMap_);
                release(bodyTableMap_);
                release(callStepInIndex_);
                release(callParamIndex_);
                release(callStepParamByteOff_);
                release(callStaticBracketIdx_);
                release(callBracketByteOff_);
                release(loopCarrySeedOffset_);
                release(loopTapeOffset_);
                release(frontierMarket_);
                release(marketAdjSlot_);
                dualPlan_.reset();
                dualGuards_ = {};
            }

            void EmitStepParamPool() {
                if (stepParamPool_.empty())
                    return;
                align(8);
                for (auto& [values, label] : stepParamPool_) {
                    L(label);
                    for (double v : *values) {
                        std::uint64_t bits;
                        std::memcpy(&bits, &v, sizeof(bits));
                        dq(bits);
                    }
                }
            }

            void EmitStepU32Pool() {
                if (stepU32Pool_.empty())
                    return;
                align(4);
                for (auto& [values, label] : stepU32Pool_) {
                    L(label);
                    for (const std::uint32_t v : values)
                        dd(v);
                }
            }

            void ZeroLoopFailMasks() {
                if (loopFailOffset_ == NO_OPERAND)
                    return;
                vxorpd(V(0), V(0), V(0));
                vmovapd(Address(loopFailOffset_), V(0));
                vmovapd(Address(loopFailOffset_ + 1), V(0));
                vmovapd(Address(loopFailOffset_ + 2), V(0));
            }

            void LoadLoopGuardValue(const VReg& dst, size_t physSlot, const CompiledBody_& cb) {
                const size_t invAndStep = cb.invariants_ + cb.stepInputs_;
                if (physSlot < cb.invariants_) {
                    vmovapd(dst, ptr[r13 + (DualOffset(dual_.loopInvStride_) + physSlot) * PACK_BYTES]);
                } else if (physSlot < invAndStep) {
                    vmovapd(dst, cb.directStepIn_ ? ptr[r15 + (physSlot - cb.invariants_) * PACK_BYTES] : ptr[r13 + physSlot * PACK_BYTES]);
                } else if (physSlot < cb.bodyActive_) {
                    vmovapd(dst, ptr[rbx + (DualOffset(dual_.loopFramePacks_) + (physSlot - invAndStep)) * PACK_BYTES]);
                } else if (physSlot < cb.bodyActive_ + cb.stepParams_) {
                    vbroadcastsd(dst, ptr[r14 + (physSlot - cb.bodyActive_) * sizeof(double)]);
                } else if (physSlot < cb.bodyInputs_) {
                    vmovapd(dst, ptr[r12 + DualOffset(dual_.normBytes_) + (physSlot - cb.bodyActive_ - cb.stepParams_) * PACK_BYTES]);
                } else {
                    vmovapd(dst, ptr[rbx + (DualOffset(dual_.loopFramePacks_) + cb.carries_ + (physSlot - cb.bodyInputs_)) * PACK_BYTES]);
                }
            }

            void EmitLoopStepGuardChecksAvx512(const CompiledBody_& cb, const Guards_& guards) {
                if constexpr (AVX512_) {
                    for (const auto slot : guards.spots_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        vfpclasspd(k1, V(0), FPCLASS_NONFINITE);
                        korb(k5, k5, k1);
                    }
                    for (const auto slot : guards.denominators_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        vfpclasspd(k1, V(0), FPCLASS_BAD_DENOM);
                        korb(k6, k6, k1);
                    }
                    for (const auto slot : guards.degrees_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        EmitAvx512DegreeGuard(V(0), k7);
                    }
                }
            }

            void EmitLoopStepGuardsAvx512(const CompiledBody_& cb, const Guards_& guards, Xbyak::Label* failRet) {
                if constexpr (AVX512_) {
                    kxorb(k5, k5, k5);
                    kxorb(k6, k6, k6);
                    kxorb(k7, k7, k7);
                    EmitLoopStepGuardChecksAvx512(cb, guards);
                    Xbyak::Label clean;
                    korb(k1, k5, k6);
                    kortestb(k1, k7);
                    jz(clean, T_NEAR);
                    vpmovm2q(V(5), k5);
                    vorpd(V(5), V(5), ptr[rbp]);
                    vmovapd(ptr[rbp], V(5));
                    vpmovm2q(V(5), k6);
                    vorpd(V(5), V(5), ptr[rbp + PACK_BYTES]);
                    vmovapd(ptr[rbp + PACK_BYTES], V(5));
                    vpmovm2q(V(5), k7);
                    vorpd(V(5), V(5), ptr[rbp + 2 * PACK_BYTES]);
                    vmovapd(ptr[rbp + 2 * PACK_BYTES], V(5));
                    cmp(qword[rsp + LOOP_FWD_FLAG_OFF], 0);
                    jne(*failRet, T_NEAR);
                    L(clean);
                }
            }

            void EmitLoopGuardFailureCommit(size_t maskIdx, Xbyak::Label* failRet) {
                Xbyak::Label clean;
                vmovmskpd(eax, V(5));
                test(eax, eax);
                jz(clean, T_NEAR);
                if (maskIdx == 0) {
                    vorpd(V(5), V(5), ptr[rbp]);
                    vmovapd(ptr[rbp], V(5));
                } else {
                    vorpd(V(5), V(5), ptr[rbp + maskIdx * PACK_BYTES]);
                    vmovapd(ptr[rbp + maskIdx * PACK_BYTES], V(5));
                }
                cmp(qword[rsp + LOOP_FWD_FLAG_OFF], 0);
                jne(*failRet, T_NEAR);
                L(clean);
            }

            void EmitLoopStepGuards(const CompiledBody_& cb, const Guards_& guards, Xbyak::Label* failRet) {
                if constexpr (AVX512_) {
                    EmitLoopStepGuardsAvx512(cb, guards, failRet);
                    return;
                }
                // Keep all guard temporaries in V(0..5) so resident loop carries/invariants in FRegs (V(6..15)) survive untouched.
                const bool needAbsInf = !guards.spots_.empty() || !guards.denominators_.empty();
                if (needAbsInf) {
                    vbroadcastsd(V(3), ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                    vbroadcastsd(V(4), ptr[rip + ConstLabelBits(0x7ff0000000000000ULL)]);
                }
                if (!guards.spots_.empty()) {
                    vxorpd(V(5), V(5), V(5));
                    for (const auto slot : guards.spots_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        vandpd(V(0), V(3), V(0));
                        vcmppd(V(0), V(0), V(4), _CMP_NLT_UQ);
                        vorpd(V(5), V(5), V(0));
                    }
                    EmitLoopGuardFailureCommit(0U, failRet);
                }
                if (!guards.denominators_.empty()) {
                    vxorpd(V(5), V(5), V(5));
                    vxorpd(V(2), V(2), V(2));
                    for (const auto slot : guards.denominators_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        vandpd(V(1), V(3), V(0));
                        vcmppd(V(1), V(1), V(4), _CMP_NLT_UQ);
                        vorpd(V(5), V(5), V(1));
                        vcmppd(V(1), V(0), V(2), _CMP_EQ_OQ);
                        vorpd(V(5), V(5), V(1));
                    }
                    EmitLoopGuardFailureCommit(1U, failRet);
                }
                if (!guards.degrees_.empty()) {
                    vxorpd(V(5), V(5), V(5));
                    EmitAllOnes(V(4));
                    for (const auto slot : guards.degrees_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        vbroadcastsd(V(3), ptr[rip + ConstLabel(EPSILON)]);
                        vcmppd(V(1), V(0), V(3), _CMP_GE_OQ);
                        vbroadcastsd(V(3), ptr[rip + ConstLabel(1.0 - EPSILON)]);
                        vcmppd(V(2), V(0), V(3), _CMP_LE_OQ);
                        vandpd(V(1), V(1), V(2));
                        vxorpd(V(3), V(3), V(3));
                        vcmppd(V(2), V(0), V(3), _CMP_EQ_OQ);
                        vorpd(V(1), V(1), V(2));
                        vbroadcastsd(V(3), ptr[rip + ConstLabel(1.0)]);
                        vcmppd(V(2), V(0), V(3), _CMP_EQ_OQ);
                        vorpd(V(1), V(1), V(2));
                        vandnpd(V(1), V(1), V(4));
                        vorpd(V(5), V(5), V(1));
                    }
                    EmitLoopGuardFailureCommit(2U, failRet);
                }
            }

            static bool GuardsContainCarry(const CompiledBody_& cb, const Guards_& guards) {
                const auto check = [&](const std::vector<size_t>& slots) {
                    for (const size_t s : slots)
                        if (s >= cb.invariants_ + cb.stepInputs_ && s < cb.bodyActive_)
                            return true;
                    return false;
                };
                return check(guards.spots_) || check(guards.denominators_) || check(guards.degrees_);
            }

            [[nodiscard]] bool CanDirectForwardCarries(const LoopBody_& lb, const CompiledBody_& cb, const Guards_& guards) const {
                return forwardOnly_ && lb.carries_ <= 4 && !GuardsContainCarry(cb, guards);
            }

            void EmitLoopGuardConsts(const Guards_& guards) {
                if constexpr (AVX512_)
                    return;
                vbroadcastsd(V(6), ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                vbroadcastsd(V(7), ptr[rip + ConstLabelBits(0x7ff0000000000000ULL)]);
                if (!guards.denominators_.empty() || !guards.degrees_.empty())
                    vxorpd(V(8), V(8), V(8));
                if (!guards.degrees_.empty()) {
                    vbroadcastsd(V(9), ptr[rip + ConstLabel(EPSILON)]);
                    vbroadcastsd(V(10), ptr[rip + ConstLabel(1.0 - EPSILON)]);
                    vbroadcastsd(V(11), ptr[rip + ConstLabel(1.0)]);
                }
            }

            void EmitLoopDualGuardChecksAvx512(const CompiledBody_& cb, const Guards_& guards, const Xbyak::Opmask& dstMask) {
                if constexpr (AVX512_) {
                    for (const auto slot : guards.spots_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        vfpclasspd(k1, V(0), FPCLASS_NONFINITE);
                        korb(dstMask, dstMask, k1);
                    }
                    for (const auto slot : guards.denominators_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        vfpclasspd(k1, V(0), FPCLASS_BAD_DENOM);
                        korb(dstMask, dstMask, k1);
                    }
                    for (const auto slot : guards.degrees_) {
                        LoadLoopGuardValue(V(0), slot, cb);
                        EmitAvx512DegreeGuard(V(0), dstMask);
                    }
                }
            }

            void EmitLoopDualGuardChecksAvx2(const CompiledBody_& cb, const Guards_& guards, const VReg& dstMask) {
                for (const auto slot : guards.spots_) {
                    LoadLoopGuardValue(V(0), slot, cb);
                    vandpd(V(0), V(6), V(0));
                    vcmppd(V(0), V(0), V(7), _CMP_NLT_UQ);
                    vorpd(dstMask, dstMask, V(0));
                }
                for (const auto slot : guards.denominators_) {
                    LoadLoopGuardValue(V(0), slot, cb);
                    vandpd(V(1), V(6), V(0));
                    vcmppd(V(1), V(1), V(7), _CMP_NLT_UQ);
                    vcmppd(V(2), V(0), V(8), _CMP_EQ_OQ);
                    vorpd(V(1), V(1), V(2));
                    vorpd(dstMask, dstMask, V(1));
                }
                for (const auto slot : guards.degrees_) {
                    LoadLoopGuardValue(V(0), slot, cb);
                    vcmppd(V(1), V(0), V(9), _CMP_NGE_UQ);
                    vcmppd(V(2), V(0), V(10), _CMP_NLE_UQ);
                    vorpd(V(1), V(1), V(2));
                    vcmppd(V(2), V(0), V(8), _CMP_NEQ_UQ);
                    vandpd(V(1), V(1), V(2));
                    vcmppd(V(2), V(0), V(11), _CMP_NEQ_UQ);
                    vandpd(V(1), V(1), V(2));
                    vorpd(dstMask, dstMask, V(1));
                }
            }

            void EmitLoopDualStepGuards(const CompiledBody_& cb, Xbyak::Label* failRetA, Xbyak::Label* failRetB) {
                Xbyak::Label done;
                if constexpr (AVX512_) {
                    kxorb(k5, k5, k5);
                    dual_.SetPackA();
                    EmitLoopDualGuardChecksAvx512(cb, cb.dualGuards_, k5);
                    kxorb(k6, k6, k6);
                    dual_.SetPackB();
                    EmitLoopDualGuardChecksAvx512(cb, cb.dualGuards_, k6);
                    kortestb(k5, k6);
                    jz(done);
                    cmp(qword[rsp + LOOP_FWD_FLAG_OFF], 0);
                    je(done);
                    kortestb(k5, k5);
                    jnz(*failRetA, T_NEAR);
                    jmp(*failRetB, T_NEAR);
                } else {
                    EmitLoopGuardConsts(cb.dualGuards_);
                    vxorpd(V(5), V(5), V(5));
                    dual_.SetPackA();
                    EmitLoopDualGuardChecksAvx2(cb, cb.dualGuards_, V(5));
                    vxorpd(V(9), V(9), V(9));
                    dual_.SetPackB();
                    EmitLoopDualGuardChecksAvx2(cb, cb.dualGuards_, V(9));
                    vorpd(V(0), V(5), V(9));
                    vmovmskpd(eax, V(0));
                    test(eax, eax);
                    jz(done);
                    cmp(qword[rsp + LOOP_FWD_FLAG_OFF], 0);
                    je(done);
                    vmovmskpd(eax, V(5));
                    test(eax, eax);
                    jnz(*failRetA, T_NEAR);
                    jmp(*failRetB, T_NEAR);
                }
                L(done);
            }

            void AdvanceLoopForwardPtrs(const LoopBody_& lb, const CompiledBody_& cb) {
                if (forwardOnly_) {
                    if (!CanDirectForwardCarries(lb, cb, cb.guards_)) {
                        for (size_t k = 0; k < lb.carries_; ++k) {
                            vmovapd(V(0), ptr[rbx + (cb.framePacks_ + k) * PACK_BYTES]);
                            vmovapd(ptr[rbx + k * PACK_BYTES], V(0));
                        }
                    }
                } else {
                    add(rbx, static_cast<std::int32_t>(cb.framePacks_ * PACK_BYTES));
                }
                if (lb.stepNormals_)
                    add(r12, static_cast<std::int32_t>(lb.stepNormals_ * PACK_BYTES));
                if (lb.stepParams_)
                    add(r14, static_cast<std::int32_t>(lb.stepParams_ * sizeof(double)));
                if (cb.directStepIn_)
                    add(r15, static_cast<std::int32_t>(lb.stepInputs_ * PACK_BYTES));
                if (!cb.stepLookups_.empty())
                    add(qword[rsp + LOOP_FWD_BRACKET_OFF], static_cast<std::int32_t>(cb.stepLookups_.size() * sizeof(StepBracket_)));
            }

            static bool HasCarryOutputAlias(const LoopBody_& lb) {
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                for (size_t k = 0; k < lb.carries_; ++k)
                    for (size_t j = k + 1; j < lb.carries_; ++j)
                        if (lb.body_.outputs_[j] == carryBase + k)
                            return true;
                return false;
            }

            void LoadSingleLoopResidentInputs(const LoopBody_& lb, const Primals_& bPlan) {
                for (size_t j = 0; j < lb.invariants_; ++j)
                    if (bPlan.freg_[j] != Primals_::NO_REG)
                        vmovapd(FReg(bPlan.freg_[j]), ptr[r13 + j * PACK_BYTES]);
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                        vmovapd(FReg(bPlan.freg_[carryBase + k]), ptr[rbx + k * PACK_BYTES]);
            }

            void FlushSingleLoopResidentCarries(const LoopBody_& lb, const Primals_& bPlan, const CompiledBody_& cb) {
                if (!CanDirectForwardCarries(lb, cb, cb.guards_))
                    return;
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                        vmovapd(ptr[rbx + k * PACK_BYTES], FReg(bPlan.freg_[carryBase + k]));
            }

            void StoreSingleLoopCarries(const LoopBody_& lb, const Primals_& bPlan, const CompiledBody_& cb) {
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                const bool aliased = HasCarryOutputAlias(lb);
                if (CanDirectForwardCarries(lb, cb, cb.guards_)) {
                    if (!aliased) {
                        for (size_t k = 0; k < lb.carries_; ++k) {
                            const Slot_ out = static_cast<Slot_>(lb.body_.outputs_[k]);
                            const std::uint8_t cReg = bPlan.freg_[carryBase + k];
                            if (cReg != Primals_::NO_REG) {
                                LoadOperandInto(FReg(cReg), out, lb.body_, bPlan, NO_OPERAND, true);
                            } else {
                                LoadOperandInto(V(0), out, lb.body_, bPlan, NO_OPERAND, true);
                                vmovapd(ptr[rbx + k * PACK_BYTES], V(0));
                            }
                        }
                        return;
                    }
                    for (size_t k = 0; k < lb.carries_; ++k)
                        LoadOperandInto(V(static_cast<int>(k)), static_cast<Slot_>(lb.body_.outputs_[k]), lb.body_, bPlan, NO_OPERAND, true);
                    for (size_t k = 0; k < lb.carries_; ++k) {
                        const std::uint8_t cReg = bPlan.freg_[carryBase + k];
                        if (cReg != Primals_::NO_REG)
                            vmovapd(FReg(cReg), V(static_cast<int>(k)));
                        else
                            vmovapd(ptr[rbx + k * PACK_BYTES], V(static_cast<int>(k)));
                    }
                    return;
                }
                for (size_t k = 0; k < lb.carries_; ++k) {
                    const Slot_ out = static_cast<Slot_>(lb.body_.outputs_[k]);
                    const std::uint8_t cReg = bPlan.freg_[carryBase + k];
                    if (!aliased && cReg != Primals_::NO_REG) {
                        const VReg reg = FReg(cReg);
                        LoadOperandInto(reg, out, lb.body_, bPlan, NO_OPERAND, true);
                        vmovapd(ptr[rbx + (cb.framePacks_ + k) * PACK_BYTES], reg);
                    } else {
                        LoadOperandInto(V(0), out, lb.body_, bPlan, NO_OPERAND, true);
                        vmovapd(ptr[rbx + (cb.framePacks_ + k) * PACK_BYTES], V(0));
                    }
                }
                if (aliased) {
                    for (size_t k = 0; k < lb.carries_; ++k)
                        if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                            vmovapd(FReg(bPlan.freg_[carryBase + k]), ptr[rbx + (cb.framePacks_ + k) * PACK_BYTES]);
                }
            }

            void EmitLoopForwardStep(const LoopBody_& lb, const Primals_& bPlan, const CompiledBody_& cb, Xbyak::Label* failRet) {
                const size_t bFirst = lb.body_.Inputs();
                size_t ymm0Node = NO_OPERAND;
                for (auto i : bPlan.path_)
                    Forward(i, lb.body_.nodes_[i - bFirst], lb.body_, bPlan, &ymm0Node, true);
                StoreSingleLoopCarries(lb, bPlan, cb);
                if (!cb.guards_.Empty())
                    EmitLoopStepGuards(cb, cb.guards_, failRet);
                AdvanceLoopForwardPtrs(lb, cb);
            }

            void AdvanceLoopDualForwardPtrs(const LoopBody_& lb, const CompiledBody_& cb) {
                const size_t df = cb.dualFramePacks_;
                if (forwardOnly_) {
                    if (!CanDirectForwardCarries(lb, cb, cb.dualGuards_)) {
                        for (size_t k = 0; k < lb.carries_; ++k) {
                            vmovapd(V(0), ptr[rbx + (2 * df + k) * PACK_BYTES]);
                            vmovapd(ptr[rbx + k * PACK_BYTES], V(0));
                            vmovapd(V(1), ptr[rbx + (2 * df + lb.carries_ + k) * PACK_BYTES]);
                            vmovapd(ptr[rbx + (df + k) * PACK_BYTES], V(1));
                        }
                    }
                } else {
                    add(rbx, static_cast<std::int32_t>(2 * df * PACK_BYTES));
                }
                if (lb.stepNormals_)
                    add(r12, static_cast<std::int32_t>(lb.stepNormals_ * PACK_BYTES));
                if (lb.stepParams_)
                    add(r14, static_cast<std::int32_t>(lb.stepParams_ * sizeof(double)));
                if (cb.directStepIn_)
                    add(r15, static_cast<std::int32_t>(lb.stepInputs_ * PACK_BYTES));
                if (!cb.stepLookups_.empty())
                    add(qword[rsp + LOOP_FWD_BRACKET_OFF], static_cast<std::int32_t>(cb.stepLookups_.size() * sizeof(StepBracket_)));
            }

            [[nodiscard]] bool CanUseDualMathStub(size_t idx, const Node_& node, const Primals_& plan) const {
                return fma_ && (node.op_ == Op_::EXP || node.op_ == Op_::LOG) && plan.fusedMul_[idx] == NO_SLOT && !plan.compared_.Contains(idx);
            }

            void LoadDualLoopResidentInputs(const LoopBody_& lb, const Primals_& bPlan, const CompiledBody_& cb) {
                const size_t df = cb.dualFramePacks_;
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                dual_.SetPackA();
                for (size_t j = 0; j < lb.invariants_; ++j)
                    if (bPlan.freg_[j] != Primals_::NO_REG)
                        vmovapd(FReg(bPlan.freg_[j]), ptr[r13 + j * PACK_BYTES]);
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                        vmovapd(FReg(bPlan.freg_[carryBase + k]), ptr[rbx + k * PACK_BYTES]);
                dual_.SetPackB();
                for (size_t j = 0; j < lb.invariants_; ++j)
                    if (bPlan.freg_[j] != Primals_::NO_REG)
                        vmovapd(FReg(bPlan.freg_[j]), ptr[r13 + (dual_.loopInvStride_ + j) * PACK_BYTES]);
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                        vmovapd(FReg(bPlan.freg_[carryBase + k]), ptr[rbx + (df + k) * PACK_BYTES]);
            }

            void FlushDualLoopResidentCarries(const LoopBody_& lb, const Primals_& bPlan, const CompiledBody_& cb) {
                if (!CanDirectForwardCarries(lb, cb, cb.dualGuards_))
                    return;
                const size_t df = cb.dualFramePacks_;
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                dual_.SetPackA();
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                        vmovapd(ptr[rbx + k * PACK_BYTES], FReg(bPlan.freg_[carryBase + k]));
                dual_.SetPackB();
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                        vmovapd(ptr[rbx + (df + k) * PACK_BYTES], FReg(bPlan.freg_[carryBase + k]));
            }

            void StoreLoopDualCarriesForPack(const LoopBody_& lb,
                                             const Primals_& bPlan,
                                             size_t memBase,
                                             bool direct,
                                             bool aliased) {
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                if (direct) {
                    if (!aliased) {
                        for (size_t k = 0; k < lb.carries_; ++k) {
                            const Slot_ out = static_cast<Slot_>(lb.body_.outputs_[k]);
                            const std::uint8_t cReg = bPlan.freg_[carryBase + k];
                            if (cReg != Primals_::NO_REG) {
                                LoadOperandInto(FReg(cReg), out, lb.body_, bPlan, NO_OPERAND, true);
                            } else {
                                LoadOperandInto(V(0), out, lb.body_, bPlan, NO_OPERAND, true);
                                vmovapd(ptr[rbx + (memBase + k) * PACK_BYTES], V(0));
                            }
                        }
                        return;
                    }
                    for (size_t k = 0; k < lb.carries_; ++k)
                        LoadOperandInto(V(static_cast<int>(k)), static_cast<Slot_>(lb.body_.outputs_[k]), lb.body_, bPlan, NO_OPERAND, true);
                    for (size_t k = 0; k < lb.carries_; ++k) {
                        const std::uint8_t cReg = bPlan.freg_[carryBase + k];
                        if (cReg != Primals_::NO_REG)
                            vmovapd(FReg(cReg), V(static_cast<int>(k)));
                        else
                            vmovapd(ptr[rbx + (memBase + k) * PACK_BYTES], V(static_cast<int>(k)));
                    }
                    return;
                }
                for (size_t k = 0; k < lb.carries_; ++k) {
                    const Slot_ out = static_cast<Slot_>(lb.body_.outputs_[k]);
                    const std::uint8_t cReg = bPlan.freg_[carryBase + k];
                    if (!aliased && cReg != Primals_::NO_REG) {
                        const VReg reg = FReg(cReg);
                        LoadOperandInto(reg, out, lb.body_, bPlan, NO_OPERAND, true);
                        vmovapd(ptr[rbx + (memBase + k) * PACK_BYTES], reg);
                    } else {
                        LoadOperandInto(V(0), out, lb.body_, bPlan, NO_OPERAND, true);
                        vmovapd(ptr[rbx + (memBase + k) * PACK_BYTES], V(0));
                    }
                }
                if (aliased) {
                    for (size_t k = 0; k < lb.carries_; ++k)
                        if (bPlan.freg_[carryBase + k] != Primals_::NO_REG)
                            vmovapd(FReg(bPlan.freg_[carryBase + k]), ptr[rbx + (memBase + k) * PACK_BYTES]);
                }
            }

            void StoreLoopDualCarries(const LoopBody_& lb, const Primals_& bPlan, const CompiledBody_& cb) {
                const size_t df = cb.dualFramePacks_;
                const bool direct = CanDirectForwardCarries(lb, cb, cb.dualGuards_);
                const bool aliased = HasCarryOutputAlias(lb);
                const size_t baseA = direct ? 0U : (2U * df);
                const size_t baseB = direct ? df : (forwardOnly_ ? (2U * df + lb.carries_) : (3U * df));
                dual_.SetPackA();
                StoreLoopDualCarriesForPack(lb, bPlan, baseA, direct, aliased);
                dual_.SetPackB();
                StoreLoopDualCarriesForPack(lb, bPlan, baseB, direct, aliased);
            }

            void EmitLoopDualForwardStep(const LoopBody_& lb,
                                         const Primals_& bPlan,
                                         const CompiledBody_& cb,
                                         Xbyak::Label* failRetA,
                                         Xbyak::Label* failRetB) {
                const size_t bFirst = lb.body_.Inputs();
                for (const auto i : bPlan.path_) {
                    const auto& node = lb.body_.nodes_[i - bFirst];
                    if (CanUseDualMathStub(i, node, bPlan)) {
                        EmitDualMathStub(i, node, lb.body_, bPlan);
                        continue;
                    }
                    size_t noA = NO_OPERAND, noB = NO_OPERAND;
                    dual_.SetPackA();
                    Forward(i, node, lb.body_, bPlan, &noA, true);
                    dual_.SetPackB();
                    Forward(i, node, lb.body_, bPlan, &noB, true);
                }
                StoreLoopDualCarries(lb, bPlan, cb);
                if (!cb.dualGuards_.Empty())
                    EmitLoopDualStepGuards(cb, failRetA, failRetB);
                AdvanceLoopDualForwardPtrs(lb, cb);
            }

            static int MaxPathFRegBeforeLoop(const Graph_& graph, const Primals_& plan) {
                const size_t first = graph.Inputs();
                size_t lastLoopPos = 0;
                bool hasLoop = false;
                for (size_t pos = 0; pos < plan.path_.size(); ++pos) {
                    if (graph.nodes_[plan.path_[pos] - first].op_ == Op_::LOOP) {
                        lastLoopPos = pos;
                        hasLoop = true;
                    }
                }
                if (!hasLoop)
                    return static_cast<int>(Primals_::FREG_BASE);
                int maxEnd = static_cast<int>(Primals_::FREG_BASE);
                for (size_t pos = 0; pos < lastLoopPos; ++pos) {
                    const std::uint8_t r = plan.freg_[plan.path_[pos]];
                    if (r != Primals_::NO_REG)
                        maxEnd = std::max(maxEnd, static_cast<int>(Primals_::FREG_BASE) + static_cast<int>(r) + 1);
                }
                return maxEnd;
            }

            static int BodyForwardClobberEnd(const Primals_& bPlan) {
                int maxEnd = static_cast<int>(Primals_::FREG_BASE);
                for (const std::uint8_t r : bPlan.freg_)
                    if (r != Primals_::NO_REG)
                        maxEnd = std::max(maxEnd, static_cast<int>(Primals_::FREG_BASE) + static_cast<int>(r) + 1);
                return maxEnd;
            }

            void EmitLoopFRegPrologue(int saveEnd) {
                for (int r = 6; r < saveEnd; ++r)
                    vmovupd(ptr[rsp + (r - 6) * PB], VReg(r));
            }

            void EmitLoopFRegEpilogue(int saveEnd) {
                for (int r = 6; r < saveEnd; ++r)
                    vmovupd(VReg(r), ptr[rsp + (r - 6) * PB]);
            }

            void EmitLoopDualForwardBody(const LoopBody_& lb, const Primals_& bPlan, CompiledBody_* cb, bool saveFRegs) {
                Xbyak::Label fwdLoop, doneRet, failRetA, failRetB;
                const int stackBytes = cb->needsOuter_ ? (LOOP_FWD_FLAG_OFF + 40) : (LOOP_FWD_FLAG_OFF + 8);
                const int saveEnd = saveFRegs ? NUM_VREGS : 6;
                L(cb->dualFwdLabel_);
                push(rbx);
                push(rbp);
                push(r12);
                push(r13);
                push(r14);
                push(r15);
                sub(rsp, stackBytes);
                EmitLoopFRegPrologue(saveEnd);
                InitLoopForwardState(lb, *cb);
                LoadDualLoopResidentInputs(lb, bPlan, *cb);
                L(fwdLoop);
                EmitLoopDualForwardStep(lb, bPlan, *cb, &failRetA, &failRetB);
                if (cb->directStepIn_)
                    dec(qword[rsp + LOOP_FWD_STEPIN_OFF]);
                else
                    dec(r15);
                jnz(fwdLoop, T_NEAR);
                FlushDualLoopResidentCarries(lb, bPlan, *cb);
                xor_(eax, eax);

                L(doneRet);
                EmitLoopFRegEpilogue(saveEnd);
                add(rsp, stackBytes);
                pop(r15);
                pop(r14);
                pop(r13);
                pop(r12);
                pop(rbp);
                pop(rbx);
                ret();

                if (!cb->dualGuards_.Empty()) {
                    L(failRetA);
                    mov(eax, 1);
                    jmp(doneRet, T_NEAR);
                    L(failRetB);
                    mov(eax, 2);
                    jmp(doneRet, T_NEAR);
                }
            }

            void EmitLoopForwardGather(size_t invariants, size_t stepInputs) {
                Xbyak::Label gatherLoop;
                mov(r8, ptr[rsp + LOOP_FWD_OUTER_OFF]);
                mov(r9, ptr[rsp + LOOP_FWD_STEPIN_OFF]);
                lea(r10, ptr[r13 + invariants * PACK_BYTES]);
                mov(ecx, static_cast<std::uint32_t>(stepInputs));
                L(gatherLoop);
                mov(eax, dword[r9]);
                vmovapd(V(0), ptr[r8 + rax]);
                vmovapd(ptr[r10], V(0));
                add(r9, static_cast<std::int32_t>(sizeof(std::uint32_t)));
                add(r10, static_cast<std::int32_t>(PACK_BYTES));
                dec(ecx);
                jnz(gatherLoop);
                mov(ptr[rsp + LOOP_FWD_STEPIN_OFF], r9);
            }

            void InitLoopForwardState(const LoopBody_& lb, const CompiledBody_& cb) {
                mov(rbx, rdi);
                mov(r12, rsi);
                mov(r13, rdx);
                mov(r14, rcx);
                mov(rbp, r9);
                mov(ptr[rsp + LOOP_FWD_FLAG_OFF], r10);
                if (cb.needsOuter_)
                    mov(ptr[rsp + LOOP_FWD_OUTER_OFF], rax);
                if (!cb.stepLookups_.empty()) {
                    mov(r10, ptr[rax + static_cast<std::int32_t>(loopBracketPtrOffset_ * PACK_BYTES)]);
                    mov(ptr[rsp + LOOP_FWD_BRACKET_OFF], r10);
                }
                if (cb.directStepIn_) {
                    mov(ptr[rsp + LOOP_FWD_STEPIN_OFF], r8);
                    mov(r15, r11);
                } else {
                    mov(r15, r8);
                    if (lb.stepInputs_)
                        mov(ptr[rsp + LOOP_FWD_STEPIN_OFF], r11);
                }
            }

            void EmitLoopForwardBody(const LoopBody_& lb, const Primals_& bPlan, CompiledBody_* cb, int outerLiveFRegEnd) {
                Xbyak::Label fwdLoop, doneRet, failRet;
                const int stackBytes = cb->needsOuter_ ? (LOOP_FWD_FLAG_OFF + 40) : (LOOP_FWD_FLAG_OFF + 8);
                const int saveEnd = std::min(outerLiveFRegEnd, BodyForwardClobberEnd(bPlan));
                L(cb->fwdLabel_);
                push(rbx);
                push(rbp);
                push(r12);
                push(r13);
                push(r14);
                push(r15);
                sub(rsp, stackBytes);
                EmitLoopFRegPrologue(saveEnd);
                InitLoopForwardState(lb, *cb);
                LoadSingleLoopResidentInputs(lb, bPlan);

                L(fwdLoop);
                if (lb.stepInputs_ && !cb->directStepIn_)
                    EmitLoopForwardGather(lb.invariants_, lb.stepInputs_);
                EmitLoopForwardStep(lb, bPlan, *cb, &failRet);
                if (cb->directStepIn_)
                    dec(qword[rsp + LOOP_FWD_STEPIN_OFF]);
                else
                    dec(r15);
                jnz(fwdLoop, T_NEAR);
                FlushSingleLoopResidentCarries(lb, bPlan, *cb);
                xor_(eax, eax);

                L(doneRet);
                EmitLoopFRegEpilogue(saveEnd);
                add(rsp, stackBytes);
                pop(r15);
                pop(r14);
                pop(r13);
                pop(r12);
                pop(rbp);
                pop(rbx);
                ret();

                if (!cb->guards_.Empty()) {
                    L(failRet);
                    mov(eax, 1);
                    jmp(doneRet, T_NEAR);
                }
            }

            void EmitLoopReverseGather(size_t invariants, size_t stepInputs) {
                Xbyak::Label gatherLoop;
                mov(r8, ptr[rsp + LOOP_REV_OUTER_OFF]);
                mov(r9, ptr[rsp + LOOP_REV_STEPIN_OFF]);
                lea(r10, ptr[r13 + invariants * PACK_BYTES]);
                lea(r11, ptr[rbp + invariants * PACK_BYTES]);
                vxorpd(V(1), V(1), V(1));
                mov(ecx, static_cast<std::uint32_t>(stepInputs));
                L(gatherLoop);
                mov(eax, dword[r9]);
                vmovapd(V(0), ptr[r8 + rax]);
                vmovapd(ptr[r10], V(0));
                vmovapd(ptr[r11], V(1));
                add(r9, static_cast<std::int32_t>(sizeof(std::uint32_t)));
                add(r10, static_cast<std::int32_t>(PACK_BYTES));
                add(r11, static_cast<std::int32_t>(PACK_BYTES));
                dec(ecx);
                jnz(gatherLoop);
                sub(qword[rsp + LOOP_REV_STEPIN_OFF], static_cast<std::int32_t>(stepInputs * sizeof(std::uint32_t)));
            }

            void EmitLoopReverseScatter(size_t invariants, size_t stepInputs) {
                Xbyak::Label scatterLoop;
                mov(r8, ptr[rsp + LOOP_REV_OUTER_OFF]);
                mov(r9, ptr[rsp + LOOP_REV_STEPOUT_OFF]);
                lea(r10, ptr[rbp + invariants * PACK_BYTES]);
                mov(ecx, static_cast<std::uint32_t>(stepInputs));
                L(scatterLoop);
                mov(eax, dword[r9]);
                vmovapd(V(0), ptr[r10]);
                vaddpd(V(0), V(0), ptr[r8 + rax]);
                vmovapd(ptr[r8 + rax], V(0));
                add(r9, static_cast<std::int32_t>(sizeof(std::uint32_t)));
                add(r10, static_cast<std::int32_t>(PACK_BYTES));
                dec(ecx);
                jnz(scatterLoop);
                sub(qword[rsp + LOOP_REV_STEPOUT_OFF], static_cast<std::int32_t>(stepInputs * sizeof(std::uint32_t)));
            }

            void AdvanceLoopReversePtrs(const LoopBody_& lb, const CompiledBody_& cb) {
                sub(rbx, static_cast<std::int32_t>(cb.framePacks_ * PACK_BYTES));
                if (lb.stepNormals_)
                    sub(r12, static_cast<std::int32_t>(lb.stepNormals_ * PACK_BYTES));
                if (lb.stepParams_)
                    sub(r14, static_cast<std::int32_t>(lb.stepParams_ * sizeof(double)));
                if (cb.directStepIn_)
                    sub(r15, static_cast<std::int32_t>(lb.stepInputs_ * PACK_BYTES));
                if (!cb.stepLookups_.empty())
                    sub(qword[rsp + LOOP_REV_BRACKET_OFF], static_cast<std::int32_t>(cb.stepLookups_.size() * sizeof(StepBracket_)));
            }

            static void CountBodyNodeRevInputUses(
                const Node_& node, const Primals_& bPlan, size_t activeLimit, std::vector<std::uint32_t>* uses) {
                const auto bump = [&](Slot_ s) {
                    if (s != NO_SLOT && s < activeLimit && bPlan.Active(s))
                        ++(*uses)[s];
                };
                if (node.op_ == Op_::SELECT) {
                    bump(node.right_);
                    bump(node.third_);
                    return;
                }
                if (node.op_ == Op_::LOOKUP2D) {
                    bump(node.left_);
                    return;
                }
                bump(node.left_);
                bump(node.right_);
            }

            static std::vector<std::uint32_t> CountLoopRevInputUses(const LoopBody_& lb, const Primals_& bPlan) {
                std::vector<std::uint32_t> uses(lb.body_.active_, 0);
                const size_t first = lb.body_.Inputs();
                for (size_t i = first; i < lb.body_.Slots(); ++i)
                    if (bPlan.use_[i].reverse_)
                        CountBodyNodeRevInputUses(lb.body_.nodes_[i - first], bPlan, lb.body_.active_, &uses);
                for (size_t k = 0; k < lb.body_.OutputCount(); ++k) {
                    const size_t out = lb.body_.OutputAt(k);
                    if (out < lb.body_.active_ && bPlan.Active(static_cast<Slot_>(out)))
                        ++uses[out];
                }
                return uses;
            }

            static void AssignCarryRevPins(
                const LoopBody_& lb, const std::vector<std::uint32_t>& uses, Slot_ regLimit, Slot_* nextReg, LoopRevPins_* pins) {
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                std::vector<size_t> order;
                order.reserve(lb.carries_);
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (uses[carryBase + k] > 0)
                        order.push_back(k);
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return uses[carryBase + a] > uses[carryBase + b]; });
                for (const size_t k : order) {
                    if (*nextReg >= regLimit)
                        return;
                    const Slot_ cReg = (*nextReg)++;
                    pins->carryReg_[k] = cReg;
                    pins->prebound_[carryBase + k] = cReg;
                    if (*nextReg < regLimit)
                        pins->seedReg_[k] = (*nextReg)++;
                }
            }

            static void AssignInvRevPins(
                const LoopBody_& lb, const std::vector<std::uint32_t>& uses, Slot_ regLimit, Slot_* nextReg, LoopRevPins_* pins) {
                std::vector<size_t> order;
                order.reserve(lb.invariants_);
                for (size_t j = 0; j < lb.invariants_; ++j)
                    if (uses[j] > 0)
                        order.push_back(j);
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return uses[a] > uses[b]; });
                for (const size_t j : order) {
                    if (*nextReg >= regLimit)
                        return;
                    const Slot_ reg = (*nextReg)++;
                    pins->prebound_[j] = reg;
                    pins->invRegs_.emplace_back(j, reg);
                }
            }

            static LoopRevPins_ PlanLoopReversePins(const LoopBody_& lb, const Primals_& bPlan, Slot_ regLimit, bool allowV0Pass) {
                LoopRevPins_ pins;
                pins.prebound_.assign(lb.body_.Slots(), NO_SLOT);
                pins.carryReg_.assign(lb.carries_, NO_SLOT);
                pins.seedReg_.assign(lb.carries_, NO_SLOT);
                const Scratch_ probe = Scratch_::Multi(lb.body_, &bPlan, regLimit, allowV0Pass);
                if (!probe.usePlanned_) {
                    pins.bodyRegEnd_ = regLimit;
                    pins.maxRegEnd_ = regLimit;
                    return pins;
                }
                Slot_ bodyEnd = 0;
                for (const Slot_ reg : probe.plannedReg_)
                    if (reg != NO_SLOT)
                        bodyEnd = std::max<Slot_>(bodyEnd, static_cast<Slot_>(reg + 1));
                pins.bodyRegEnd_ = bodyEnd;
                Slot_ nextReg = bodyEnd;
                if (nextReg < regLimit) {
                    const auto uses = CountLoopRevInputUses(lb, bPlan);
                    AssignCarryRevPins(lb, uses, regLimit, &nextReg, &pins);
                    AssignInvRevPins(lb, uses, regLimit, &nextReg, &pins);
                }
                pins.maxRegEnd_ = nextReg;
                return pins;
            }

            void LoadLoopRevPinsForPack(const LoopBody_& lb, const LoopRevPins_& pins, size_t adjBase) {
                const size_t seedBase = lb.invariants_ + lb.stepInputs_ + lb.carries_;
                for (const auto& [invSlot, reg] : pins.invRegs_)
                    vmovapd(Register(reg), ptr[rbp + (adjBase + invSlot) * PACK_BYTES]);
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (pins.seedReg_[k] != NO_SLOT)
                        vmovapd(Register(pins.seedReg_[k]), ptr[rbp + (adjBase + seedBase + k) * PACK_BYTES]);
            }

            void FlushLoopRevPinsForPack(const LoopBody_& lb, const LoopRevPins_& pins, size_t adjBase) {
                const size_t seedBase = lb.invariants_ + lb.stepInputs_ + lb.carries_;
                for (const auto& [invSlot, reg] : pins.invRegs_)
                    vmovapd(ptr[rbp + (adjBase + invSlot) * PACK_BYTES], Register(reg));
                for (size_t k = 0; k < lb.carries_; ++k)
                    if (pins.seedReg_[k] != NO_SLOT)
                        vmovapd(ptr[rbp + (adjBase + seedBase + k) * PACK_BYTES], Register(pins.seedReg_[k]));
            }

            void ZeroLoopRevCarriesForPack(const LoopBody_& lb, const LoopRevPins_& pins, size_t adjBase) {
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                bool zeroedV0 = false;
                for (size_t k = 0; k < lb.carries_; ++k) {
                    if (pins.carryReg_[k] != NO_SLOT) {
                        const VReg reg = Register(pins.carryReg_[k]);
                        vxorpd(reg, reg, reg);
                        continue;
                    }
                    if (!zeroedV0) {
                        vxorpd(V(0), V(0), V(0));
                        zeroedV0 = true;
                    }
                    vmovapd(ptr[rbp + (adjBase + carryBase + k) * PACK_BYTES], V(0));
                }
            }

            void CommitLoopRevCarriesForPack(const LoopBody_& lb, const LoopRevPins_& pins, size_t adjBase) {
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                const size_t seedBase = carryBase + lb.carries_;
                for (size_t k = 0; k < lb.carries_; ++k) {
                    const Slot_ cReg = pins.carryReg_[k];
                    const Slot_ sReg = pins.seedReg_[k];
                    if (cReg != NO_SLOT && sReg != NO_SLOT) {
                        vmovapd(Register(sReg), Register(cReg));
                    } else if (cReg != NO_SLOT) {
                        vmovapd(ptr[rbp + (adjBase + seedBase + k) * PACK_BYTES], Register(cReg));
                    } else {
                        vmovapd(V(0), ptr[rbp + (adjBase + carryBase + k) * PACK_BYTES]);
                        vmovapd(ptr[rbp + (adjBase + seedBase + k) * PACK_BYTES], V(0));
                    }
                }
            }

            void EmitLoopReverseStep(const LoopBody_& lb, const Primals_& bPlan, const LoopRevPins_& pins, CompiledBody_* cb) {
                if (lb.stepInputs_ && !cb->directStepIn_)
                    EmitLoopReverseGather(lb.invariants_, lb.stepInputs_);
                ZeroLoopRevCarriesForPack(lb, pins, 0U);
                EmitMultiReverse(lb.body_, bPlan, true, &cb->adjPacks_, false, &pins);
                if (lb.stepInputs_ && !cb->directStepIn_)
                    EmitLoopReverseScatter(lb.invariants_, lb.stepInputs_);
                CommitLoopRevCarriesForPack(lb, pins, 0U);
                AdvanceLoopReversePtrs(lb, *cb);
            }

            void InitLoopReverseState(const LoopBody_& lb, const CompiledBody_& cb) {
                mov(rbx, rdi);
                mov(r12, rsi);
                mov(r13, rdx);
                mov(r14, rcx);
                mov(rbp, r9);
                if (cb.needsOuter_)
                    mov(ptr[rsp + LOOP_REV_OUTER_OFF], r10);
                if (cb.directStepIn_) {
                    mov(ptr[rsp + LOOP_REV_STEPIN_OFF], r8);
                    mov(r15, rax);
                } else {
                    mov(r15, r8);
                    if (lb.stepInputs_) {
                        mov(ptr[rsp + LOOP_REV_STEPOUT_OFF], r11);
                        mov(ptr[rsp + LOOP_REV_STEPIN_OFF], rax);
                    }
                }
                if (!cb.stepLookups_.empty()) {
                    mov(r11, ptr[r10 + static_cast<std::int32_t>(loopBracketPtrOffset_ * PACK_BYTES)]);
                    mov(ptr[rsp + LOOP_REV_BRACKET_OFF], r11);
                }
            }

            void EmitLoopReverseBody(const LoopBody_& lb, const Primals_& bPlan, CompiledBody_* cb) {
                Xbyak::Label revLoop;
                const int stackBytes = cb->needsOuter_ ? (LOOP_REV_OUTER_OFF + 40) : (LOOP_REV_OUTER_OFF + 8);
                const LoopRevPins_ pins = PlanLoopReversePins(lb, bPlan, REV_REGS, true);
                const int revEnd = 3 + static_cast<int>(pins.maxRegEnd_);
                L(cb->revLabel_);
                push(rbx);
                push(rbp);
                push(r12);
                push(r13);
                push(r14);
                push(r15);
                sub(rsp, stackBytes);
                for (int r = 3; r < revEnd; ++r)
                    vmovupd(ptr[rsp + (r - 3) * PB], VReg(r));
                InitLoopReverseState(lb, *cb);
                LoadLoopRevPinsForPack(lb, pins, 0U);
                L(revLoop);
                EmitLoopReverseStep(lb, bPlan, pins, cb);
                if (cb->directStepIn_)
                    dec(qword[rsp + LOOP_REV_STEPIN_OFF]);
                else
                    dec(r15);
                jnz(revLoop, T_NEAR);
                FlushLoopRevPinsForPack(lb, pins, 0U);
                for (int r = 3; r < revEnd; ++r)
                    vmovupd(VReg(r), ptr[rsp + (r - 3) * PB]);
                add(rsp, stackBytes);
                pop(r15);
                pop(r14);
                pop(r13);
                pop(r12);
                pop(rbp);
                pop(rbx);
                ret();
            }

            std::vector<std::vector<size_t>> CollectDualOutputSeeds(const Graph_& graph, const LoopRevPins_& pins) {
                std::vector<std::vector<size_t>> seedsAt(graph.Slots());
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    const size_t s = graph.OutputAt(k);
                    seedsAt[s].push_back(k);
                    if (s < graph.active_) {
                        dual_.SetPackA();
                        AccumulateDirectOutputSeed(s, k, &pins);
                        dual_.SetPackB();
                        AccumulateDirectOutputSeed(s, k, &pins);
                    }
                }
                return seedsAt;
            }

            void EmitDualMultiReverse(const Graph_& graph, const Primals_& plan, const LoopRevPins_& pins, size_t* maxAdjPacks) {
                const size_t first = graph.Inputs();
                const size_t slots = graph.Slots();
                const auto seedsAt = CollectDualOutputSeeds(graph, pins);
                Scratch_ scratchA = Scratch_::Multi(graph, &plan, pins.bodyRegEnd_, false, Scratch_::RevScope_::ALL, &pins.prebound_, 0U);
                Scratch_ scratchB = Scratch_::Multi(graph, &plan, pins.bodyRegEnd_, false, Scratch_::RevScope_::ALL, &pins.prebound_, 0U);
                for (size_t i = slots; i-- > first;) {
                    if (!plan.use_[i].reverse_)
                        continue;
                    const auto& node = graph.nodes_[i - first];
                    dual_.SetPackA();
                    LoadMultiReverseSource(i, graph, seedsAt[i], &scratchA, &pins);
                    ReverseNode(i, node, graph, plan, true, &scratchA);
                    dual_.SetPackB();
                    LoadMultiReverseSource(i, graph, seedsAt[i], &scratchB, &pins);
                    ReverseNode(i, node, graph, plan, true, &scratchB);
                }
                *maxAdjPacks = std::max(*maxAdjPacks, static_cast<size_t>(scratchA.count_));
            }

            void EmitLoopDualReverseStep(const LoopBody_& lb, const Primals_& bPlan, const LoopRevPins_& pins, CompiledBody_* cb) {
                dual_.SetPackA();
                ZeroLoopRevCarriesForPack(lb, pins, 0U);
                dual_.SetPackB();
                ZeroLoopRevCarriesForPack(lb, pins, loopAdjStride_);
                EmitDualMultiReverse(lb.body_, bPlan, pins, &cb->dualAdjPacks_);
                dual_.SetPackA();
                CommitLoopRevCarriesForPack(lb, pins, 0U);
                dual_.SetPackB();
                CommitLoopRevCarriesForPack(lb, pins, loopAdjStride_);
                sub(rbx, static_cast<std::int32_t>(2 * cb->dualFramePacks_ * PACK_BYTES));
                if (lb.stepNormals_)
                    sub(r12, static_cast<std::int32_t>(lb.stepNormals_ * PACK_BYTES));
                if (lb.stepParams_)
                    sub(r14, static_cast<std::int32_t>(lb.stepParams_ * sizeof(double)));
                if (cb->directStepIn_)
                    sub(r15, static_cast<std::int32_t>(lb.stepInputs_ * PACK_BYTES));
                if (!cb->stepLookups_.empty())
                    sub(qword[rsp + LOOP_REV_BRACKET_OFF], static_cast<std::int32_t>(cb->stepLookups_.size() * sizeof(StepBracket_)));
            }

            void EmitLoopDualReverseBody(const LoopBody_& lb, const Primals_& bPlan, CompiledBody_* cb) {
                Xbyak::Label revLoop;
                const int stackBytes = cb->needsOuter_ ? (LOOP_REV_OUTER_OFF + 40) : (LOOP_REV_OUTER_OFF + 8);
                const LoopRevPins_ pins = PlanLoopReversePins(lb, bPlan, DUAL_REV_REGS, false);
                const int dualRegs = static_cast<int>(pins.maxRegEnd_);
                const auto saveRestoreDual = [&](bool save) {
                    const auto touch = [&](int r) {
                        if (save)
                            vmovupd(ptr[rsp + (r - 3) * PB], VReg(r));
                        else
                            vmovupd(VReg(r), ptr[rsp + (r - 3) * PB]);
                    };
                    for (int k = 0; k < dualRegs; ++k)
                        touch(3 + k);
                    for (int k = 0; k < dualRegs; ++k)
                        touch(3 + static_cast<int>(DUAL_REV_REGS) + k);
                };
                L(cb->dualRevLabel_);
                push(rbx);
                push(rbp);
                push(r12);
                push(r13);
                push(r14);
                push(r15);
                sub(rsp, stackBytes);
                saveRestoreDual(true);
                InitLoopReverseState(lb, *cb);
                dual_.SetPackA();
                LoadLoopRevPinsForPack(lb, pins, 0U);
                dual_.SetPackB();
                LoadLoopRevPinsForPack(lb, pins, loopAdjStride_);
                L(revLoop);
                EmitLoopDualReverseStep(lb, bPlan, pins, cb);
                if (cb->directStepIn_)
                    dec(qword[rsp + LOOP_REV_STEPIN_OFF]);
                else
                    dec(r15);
                jnz(revLoop, T_NEAR);
                dual_.SetPackA();
                FlushLoopRevPinsForPack(lb, pins, 0U);
                dual_.SetPackB();
                FlushLoopRevPinsForPack(lb, pins, loopAdjStride_);
                saveRestoreDual(false);
                add(rsp, stackBytes);
                pop(r15);
                pop(r14);
                pop(r13);
                pop(r12);
                pop(rbp);
                pop(rbx);
                ret();
            }

            static bool SameLookupTable(const Lookup2DRuntime_& rt, const Table2D_& t) {
                if (rt.baseSlot_ != t.baseSlot_ || rt.rows_ != t.rows_ || rt.cols_ != t.cols_ || rt.ts_ != t.ts_)
                    return false;
                return std::equal(t.xs_.begin(), t.xs_.end(), rt.xs_.begin());
            }

            size_t InternLookupTable(const Table2D_& t, size_t activeLimit) {
                Admit(t.baseSlot_ + t.rows_ * t.cols_ <= activeLimit, "JIT table outside active inputs");
                for (size_t i = 0; i < lookupTables_.size(); ++i) {
                    if (SameLookupTable(lookupTables_[i], t))
                        return i;
                }
                lookupTables_.push_back(Lookup2DRuntime_::Build(t));
                return lookupTables_.size() - 1;
            }

            void InitLookupTables(const Graph_& graph) {
                const auto mapTables = [&](const std::vector<Table2D_>& tables, std::vector<size_t>* map) {
                    map->reserve(tables.size());
                    for (const auto& t : tables)
                        map->push_back(InternLookupTable(t, graph.active_));
                };
                mapTables(graph.tables_, &outerTableMap_);
                bodyTableMap_.resize(graph.loopBodies_.size());
                for (size_t b = 0; b < graph.loopBodies_.size(); ++b)
                    mapTables(graph.loopBodies_[b]->body_.tables_, &bodyTableMap_[b]);
                tableSubs_.resize(lookupTables_.size());
            }

            void ScanLoopStepLookups(const Graph_& graph) {
                for (size_t b = 0; b < graph.loopBodies_.size(); ++b) {
                    const auto& lb = *graph.loopBodies_[b];
                    auto& cb = compiledBodies_[b];
                    for (const auto& n : lb.body_.nodes_) {
                        if (n.op_ != Op_::LOOKUP2D)
                            continue;
                        if (n.right_ < lb.body_.active_ || n.right_ >= lb.body_.active_ + lb.stepParams_)
                            continue;
                        const size_t rtIdx = bodyTableMap_[b][n.third_];
                        const size_t paramIdx = n.right_ - lb.body_.active_;
                        const bool dup = std::any_of(cb.stepLookups_.begin(), cb.stepLookups_.end(), [&](const BodyStepLookup_& e) {
                            return e.rtIdx_ == rtIdx && e.paramIdx_ == paramIdx;
                        });
                        if (!dup)
                            cb.stepLookups_.push_back({rtIdx, paramIdx});
                    }
                    if (!cb.stepLookups_.empty())
                        cb.needsOuter_ = true;
                }
            }

            void EmitFmaOrMulAdd(const VReg& acc, const VReg& factor1, const VReg& factor2) {
                if (fma_) {
                    vfmadd231pd(acc, factor1, factor2);
                } else {
                    vmulpd(factor2, factor1, factor2);
                    vaddpd(acc, acc, factor2);
                }
            }

            void EmitBroadcastI32(const I32Reg& dst, std::uint32_t val) {
                mov(eax, val);
                if constexpr (AVX512_) {
                    vpbroadcastd(dst, eax);
                } else {
                    const Xbyak::Xmm x(dst.getIdx());
                    vmovd(x, eax);
                    vpbroadcastd(dst, x);
                }
            }

            void EmitUnpackI32ToRegsAvx2(const I32Reg& idx) {
                if constexpr (!AVX512_) {
                    vmovq(rcx, idx);
                    mov(eax, ecx);
                    shr(rcx, 32);
                    vpextrq(r9, idx, 1);
                    mov(edx, r9d);
                    shr(r9, 32);
                }
            }

            void EmitLoad4ByRegsAvx2(const VReg& dst, const Xbyak::Reg64& base, int scale, const VReg& tmp) {
                if constexpr (!AVX512_) {
                    const Xbyak::Xmm lo(dst.getIdx());
                    const Xbyak::Xmm hi(tmp.getIdx());
                    if (scale == 8) {
                        vmovsd(lo, ptr[base + rax * 8]);
                        vmovhpd(lo, lo, ptr[base + rcx * 8]);
                        vmovsd(hi, ptr[base + rdx * 8]);
                        vmovhpd(hi, hi, ptr[base + r9 * 8]);
                    } else {
                        vmovsd(lo, ptr[base + rax]);
                        vmovhpd(lo, lo, ptr[base + rcx]);
                        vmovsd(hi, ptr[base + rdx]);
                        vmovhpd(hi, hi, ptr[base + r9]);
                    }
                    vinsertf128(dst, dst, hi, 1);
                }
            }

            void EmitScatter4VecRegAvx2(const Xbyak::Reg64& base, const VReg& vecReg, const Xbyak::Xmm& tmp) {
                if constexpr (!AVX512_) {
                    const Xbyak::Xmm lo(vecReg.getIdx());
                    vaddsd(tmp, lo, ptr[base + rax]);
                    vmovsd(ptr[base + rax], tmp);
                    vunpckhpd(tmp, lo, lo);
                    vaddsd(tmp, tmp, ptr[base + rcx]);
                    vmovsd(ptr[base + rcx], tmp);
                    vextractf128(lo, vecReg, 1);
                    vaddsd(tmp, lo, ptr[base + rdx]);
                    vmovsd(ptr[base + rdx], tmp);
                    vunpckhpd(tmp, lo, lo);
                    vaddsd(tmp, tmp, ptr[base + r9]);
                    vmovsd(ptr[base + r9], tmp);
                }
            }

            void EmitFindLowerLaneAvx2(const Lookup2DRuntime_& rt, const Xbyak::Xmm& xLane) {
                if constexpr (!AVX512_) {
                    if (rt.rows_ <= 65) {
                        const size_t chunks = (rt.rows_ - 2 + LANES - 1) / LANES;
                        vbroadcastsd(V(2), xLane);
                        for (size_t c = 0; c < chunks; ++c) {
                            const auto disp = static_cast<std::int32_t>((1 + c * LANES) * sizeof(double));
                            vcmppd(V(3), V(2), ptr[rsi + disp], _CMP_GE_OQ);
                            vmovmskpd(edx, V(3));
                            if (c == 0) {
                                mov(eax, edx);
                            } else {
                                shl(rdx, static_cast<int>(c * LANES));
                                or_(rax, rdx);
                            }
                        }
                        not_(rax);
                        bsf(rax, rax);
                        mov(edx, static_cast<std::uint32_t>(rt.rows_ - 2));
                        cmp(eax, edx);
                        cmova(eax, edx);
                        return;
                    }
                    xor_(eax, eax);
                    mov(ecx, static_cast<std::uint32_t>(rt.rows_ - 1));
                    Xbyak::Label bLoop, bDone;
                    L(bLoop);
                    lea(rdx, ptr[rax + 1]);
                    cmp(rdx, rcx);
                    jae(bDone);
                    lea(rdx, ptr[rax + rcx]);
                    shr(rdx, 1);
                    vucomisd(xLane, ptr[rsi + rdx * 8]);
                    cmovae(rax, rdx);
                    cmovb(rcx, rdx);
                    jmp(bLoop);
                    L(bDone);
                    mov(edx, static_cast<std::uint32_t>(rt.rows_ - 2));
                    cmp(eax, edx);
                    cmova(eax, edx);
                }
            }

            void EmitFindLowerNonUniformAvx2(const Lookup2DRuntime_& rt, int scratchOff) {
                if constexpr (!AVX512_) {
                    vmovapd(V(1), V(0));
                    EmitFindLowerLaneAvx2(rt, xmm1);
                    mov(dword[rsp + scratchOff], eax);
                    vpermilpd(xmm1, xmm1, 1);
                    EmitFindLowerLaneAvx2(rt, xmm1);
                    mov(dword[rsp + scratchOff + 4], eax);
                    vextractf128(xmm1, V(0), 1);
                    EmitFindLowerLaneAvx2(rt, xmm1);
                    mov(dword[rsp + scratchOff + 8], eax);
                    vpermilpd(xmm1, xmm1, 1);
                    EmitFindLowerLaneAvx2(rt, xmm1);
                    mov(r9d, eax);
                    mov(eax, dword[rsp + scratchOff]);
                    mov(ecx, dword[rsp + scratchOff + 4]);
                    mov(edx, dword[rsp + scratchOff + 8]);
                    EmitLoad4ByRegsAvx2(V(2), rsi, 8, V(4));
                    EmitLoad4ByRegsAvx2(V(3), rdi, 8, V(4));
                }
            }

            void EmitScaleRegsToByteOffsetsAvx2(std::int32_t rowStride) {
                if constexpr (!AVX512_) {
                    imul(rax, rax, rowStride);
                    imul(rcx, rcx, rowStride);
                    imul(rdx, rdx, rowStride);
                    imul(r9, r9, rowStride);
                }
            }

            void EmitScaleScalarToPackOffsets() {
                if constexpr (AVX512_) {
                    vpslld(I32(1), I32(1), 3);
                    vmovdqu(I32(2), ptr[rip + LaneOffsetsLabel()]);
                    vpaddd(I32(1), I32(1), I32(2));
                } else {
                    shl(rax, 2);
                    shl(rcx, 2);
                    add(rcx, 8);
                    shl(rdx, 2);
                    add(rdx, 16);
                    shl(r9, 2);
                    add(r9, 24);
                }
            }

            void EmitGatherPd(const VReg& dst, const Xbyak::Reg64& base, const I32Reg& idx, int scale, const VReg& avx2Tmp) {
                if constexpr (AVX512_) {
                    kxnorw(k1, k1, k1);
                    if (scale == 8)
                        vgatherdpd(dst | k1, ptr[base + idx * 8]);
                    else
                        vgatherdpd(dst | k1, ptr[base + idx]);
                } else {
                    EmitUnpackI32ToRegsAvx2(idx);
                    EmitLoad4ByRegsAvx2(dst, base, scale, avx2Tmp);
                }
            }

            void EmitMask64To32Avx2(const Xbyak::Xmm& dst, const Xbyak::Ymm& src, const Xbyak::Xmm& tmp) {
                vextracti128(tmp, src, 1);
                vshufps(dst, Xbyak::Xmm(src.getIdx()), tmp, 0x88);
            }

            void EmitScatterAdd512(const Xbyak::Reg64& base, const I32Reg& idx, const VReg& addend, const VReg& tmp) {
                if constexpr (AVX512_) {
                    kxnorw(k1, k1, k1);
                    vgatherdpd(tmp | k1, ptr[base + idx]);
                    vaddpd(tmp, tmp, addend);
                    kxnorw(k1, k1, k1);
                    vscatterdpd(ptr[base + idx] | k1, tmp);
                }
            }

            void EmitResolveTimeBracketInline(const Lookup2DRuntime_& rt, const Xbyak::Xmm& tReg) {
                if (rt.cols_ == 1) {
                    xor_(r9d, r9d);
                    mov(r10d, 1);
                    return;
                }
                Xbyak::Label searchT, binLoop, binDone, doneT;
                mov(rsi, reinterpret_cast<std::uintptr_t>(rt.ts_.data()));
                xor_(r9d, r9d);
                mov(r10d, 1);
                vmovsd(xmm4, ptr[rsi]);
                vucomisd(tReg, xmm4);
                jbe(doneT, T_NEAR);
                vmovsd(xmm4, ptr[rsi + static_cast<std::int32_t>((rt.cols_ - 1) * sizeof(double))]);
                vucomisd(tReg, xmm4);
                jb(searchT, T_NEAR);
                mov(r9, rt.cols_ - 1);
                jmp(doneT, T_NEAR);

                L(searchT);
                xor_(eax, eax);
                mov(rcx, rt.cols_ - 1);
                L(binLoop);
                lea(rdx, ptr[rax + 1]);
                cmp(rdx, rcx);
                jae(binDone);
                lea(rdx, ptr[rax + rcx]);
                shr(rdx, 1);
                vmovsd(xmm4, ptr[rsi + rdx * 8]);
                vucomisd(xmm4, tReg);
                cmovbe(rax, rdx);
                cmova(rcx, rdx);
                jmp(binLoop);
                L(binDone);
                mov(r9, rax);
                xor_(r10d, r10d);
                vsubsd(xmm4, tReg, ptr[rsi + rax * 8]);
                mov(rdi, reinterpret_cast<std::uintptr_t>(rt.invDt_.data()));
                vmulsd(xmm4, xmm4, ptr[rdi + rax * 8]);
                vmovq(r11, xmm4);
                L(doneT);
            }

            void EmitFindLowerUniformFixup512(const Lookup2DRuntime_& rt) {
                if constexpr (AVX512_) {
                    Xbyak::Label doneFix;
                    vcmppd(k2, V(0), V(2), _CMP_LT_OQ);
                    vcmppd(k3, V(0), V(3), _CMP_GE_OQ);
                    vcmppd(k1, V(0), ptr_b[rsi + static_cast<std::int32_t>((rt.rows_ - 1) * sizeof(double))], _CMP_LT_OQ);
                    kandw(k3, k3, k1);
                    korw(k1, k2, k3);
                    kmovb(eax, k1);
                    test(eax, eax);
                    jz(doneFix, T_NEAR);
                    EmitBroadcastI32(I32(4), 1);
                    vpsubd(I32(1) | k2, I32(1), I32(4));
                    vpaddd(I32(1) | k3, I32(1), I32(4));
                    vpxor(I32(4), I32(4), I32(4));
                    vpmaxsd(I32(1), I32(1), I32(4));
                    vpminsd(I32(1), I32(1), I32(5));
                    EmitGatherPd(V(2), rsi, I32(1), 8, V(4));
                    L(doneFix);
                }
            }

            void EmitFindLowerUniformFixupAvx2(const Lookup2DRuntime_& rt) {
                if constexpr (!AVX512_) {
                    Xbyak::Label doneFix;
                    vcmppd(V(4), V(0), V(2), _CMP_LT_OQ);
                    vcmppd(V(3), V(0), V(3), _CMP_GE_OQ);
                    vbroadcastsd(V(5), ptr[rsi + static_cast<std::int32_t>((rt.rows_ - 1) * sizeof(double))]);
                    vcmppd(V(5), V(0), V(5), _CMP_LT_OQ);
                    vandpd(V(3), V(3), V(5));
                    vorpd(V(5), V(4), V(3));
                    vmovmskpd(eax, V(5));
                    test(eax, eax);
                    jz(doneFix, T_NEAR);
                    EmitMask64To32Avx2(xmm4, ymm4, xmm5);
                    EmitMask64To32Avx2(xmm3, ymm3, xmm5);
                    vpaddd(xmm1, xmm1, xmm4);
                    vpsubd(xmm1, xmm1, xmm3);
                    vpxor(xmm4, xmm4, xmm4);
                    vpmaxsd(xmm1, xmm1, xmm4);
                    EmitBroadcastI32(xmm5, static_cast<std::uint32_t>(rt.rows_ - 2));
                    vpminsd(xmm1, xmm1, xmm5);
                    EmitGatherPd(V(2), rsi, I32(1), 8, V(4));
                    L(doneFix);
                }
            }

            void EmitFindLowerUniformVec(const Lookup2DRuntime_& rt) {
                vbroadcastsd(V(2), ptr[rip + ConstLabel(rt.x0_)]);
                vsubpd(V(2), V(0), V(2));
                vbroadcastsd(V(3), ptr[rip + ConstLabel(rt.invUniformDx_)]);
                vmulpd(V(2), V(2), V(3));
                vcvttpd2dq(I32(1), V(2));
                vpxor(I32(2), I32(2), I32(2));
                vpmaxsd(I32(1), I32(1), I32(2));
                EmitBroadcastI32(I32(5), static_cast<std::uint32_t>(rt.rows_ - 2));
                vpminsd(I32(1), I32(1), I32(5));
                if constexpr (AVX512_) {
                    EmitGatherPd(V(2), rsi, I32(1), 8, V(4));
                    lea(rax, ptr[rsi + static_cast<std::int32_t>(sizeof(double))]);
                    EmitGatherPd(V(3), rax, I32(1), 8, V(4));
                    EmitFindLowerUniformFixup512(rt);
                } else {
                    EmitUnpackI32ToRegsAvx2(I32(1));
                    EmitLoad4ByRegsAvx2(V(2), rsi, 8, V(4));
                    add(rsi, static_cast<std::int32_t>(sizeof(double)));
                    EmitLoad4ByRegsAvx2(V(3), rsi, 8, V(4));
                    sub(rsi, static_cast<std::int32_t>(sizeof(double)));
                    EmitFindLowerUniformFixupAvx2(rt);
                }
            }

            void EmitExactUniformNearKnotTest(const Lookup2DRuntime_& rt, const Xbyak::Label& slowFix) {
                const double hiBound = static_cast<double>(rt.rows_) - 1.5;
                if constexpr (AVX512_) {
                    vsubpd(V(3), V(2), ptr_b[rip + ConstLabel(0.5)]);
                    vandpd(V(3), V(3), ptr_b[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                    vcmppd(k1, V(3), ptr_b[rip + ConstLabel(0.5 - 1e-9)], _CMP_GT_OQ);
                    vcmppd(k1 | k1, V(4), ptr_b[rip + ConstLabel(0.5)], _CMP_GT_OQ);
                    vcmppd(k1 | k1, V(4), ptr_b[rip + ConstLabel(hiBound)], _CMP_LT_OQ);
                    kortestb(k1, k1);
                    jnz(slowFix, T_NEAR);
                } else {
                    vbroadcastsd(V(5), ptr[rip + ConstLabel(0.5)]);
                    vsubpd(V(3), V(2), V(5));
                    vbroadcastsd(V(5), ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                    vandpd(V(3), V(3), V(5));
                    vbroadcastsd(V(5), ptr[rip + ConstLabel(0.5 - 1e-9)]);
                    vcmppd(V(3), V(3), V(5), _CMP_GT_OQ);
                    vbroadcastsd(V(5), ptr[rip + ConstLabel(0.5)]);
                    vcmppd(V(5), V(4), V(5), _CMP_GT_OQ);
                    vandpd(V(3), V(3), V(5));
                    vbroadcastsd(V(5), ptr[rip + ConstLabel(hiBound)]);
                    vcmppd(V(5), V(4), V(5), _CMP_LT_OQ);
                    vandpd(V(3), V(3), V(5));
                    vmovmskpd(eax, V(3));
                    test(eax, eax);
                    jnz(slowFix, T_NEAR);
                }
            }

            void EmitExactUniformFastClampW(const Lookup2DRuntime_& rt) {
                const auto xMaxDisp = static_cast<std::int32_t>((rt.rows_ - 1) * sizeof(double));
                vxorpd(V(4), V(4), V(4));
                vmaxpd(V(2), V(2), V(4));
                vbroadcastsd(V(4), ptr[rip + ConstLabel(1.0)]);
                vminpd(V(2), V(2), V(4));
                if constexpr (AVX512_) {
                    vcmppd(k2, V(0), ptr_b[rsi + xMaxDisp], _CMP_GE_OQ);
                    vmovapd(V(2) | k2, V(4));
                } else {
                    vbroadcastsd(V(5), ptr[rsi + xMaxDisp]);
                    vcmppd(V(5), V(0), V(5), _CMP_GE_OQ);
                    vblendvpd(V(2), V(2), V(4), V(5));
                }
                vmovapd(V(0), V(2));
                vbroadcastsd(V(3), ptr[rip + ConstLabel(rt.invUniformDx_)]);
            }

            void EmitFindLowerAndWeightExactUniformVec(const Lookup2DRuntime_& rt) {
                Xbyak::Label slowFix, doneW;
                if constexpr (AVX512_) {
                    vsubpd(V(4), V(0), ptr_b[rip + ConstLabel(rt.x0_)]);
                    vmulpd(V(4), V(4), ptr_b[rip + ConstLabel(rt.invUniformDx_)]);
                } else {
                    vbroadcastsd(V(2), ptr[rip + ConstLabel(rt.x0_)]);
                    vbroadcastsd(V(3), ptr[rip + ConstLabel(rt.invUniformDx_)]);
                    vsubpd(V(4), V(0), V(2));
                    vmulpd(V(4), V(4), V(3));
                }
                vcvttpd2dq(I32(1), V(4));
                vpxor(I32(2), I32(2), I32(2));
                vpmaxsd(I32(1), I32(1), I32(2));
                EmitBroadcastI32(I32(5), static_cast<std::uint32_t>(rt.rows_ - 2));
                vpminsd(I32(1), I32(1), I32(5));
                vcvtdq2pd(V(2), I32(1));
                vsubpd(V(2), V(4), V(2));
                EmitExactUniformNearKnotTest(rt, slowFix);
                EmitExactUniformFastClampW(rt);
                jmp(doneW, T_NEAR);

                L(slowFix);
                EmitFindLowerUniformVec(rt);
                EmitComputeBracketWeight(rt, true);
                L(doneW);
            }

            void EmitFindLowerScanVec(const Lookup2DRuntime_& rt) {
                if constexpr (AVX512_) {
                    vpxor(I32(1), I32(1), I32(1));
                    EmitBroadcastI32(I32(3), 1);
                    for (size_t k = 1; k + 1 < rt.rows_; ++k) {
                        vcmppd(k1, V(0), ptr_b[rsi + static_cast<std::int32_t>(k * sizeof(double))], _CMP_GE_OQ);
                        vpaddd(I32(1) | k1, I32(1), I32(3));
                    }
                    EmitGatherPd(V(2), rsi, I32(1), 8, V(4));
                } else {
                    vpxor(V(1), V(1), V(1));
                    vpxor(V(5), V(5), V(5));
                    for (size_t k = 1; k + 1 < rt.rows_; ++k) {
                        vbroadcastsd(V(2), ptr[rsi + static_cast<std::int32_t>(k * sizeof(double))]);
                        vcmppd(V(2), V(0), V(2), _CMP_GE_OQ);
                        if (k & 1U)
                            vpsubq(V(1), V(1), V(2));
                        else
                            vpsubq(V(5), V(5), V(2));
                    }
                    vpaddq(V(1), V(1), V(5));
                    EmitMask64To32Avx2(xmm1, ymm1, xmm2);
                    EmitUnpackI32ToRegsAvx2(I32(1));
                    EmitLoad4ByRegsAvx2(V(2), rsi, 8, V(4));
                    EmitLoad4ByRegsAvx2(V(3), rdi, 8, V(4));
                }
            }

            void EmitFindLowerBinaryVec(const Lookup2DRuntime_& rt, int cntOff) {
                size_t iters = 0;
                for (size_t span = 1; span < rt.rows_ - 1; span <<= 1)
                    ++iters;
                vpxor(I32(1), I32(1), I32(1));
                EmitBroadcastI32(I32(5), static_cast<std::uint32_t>(rt.rows_ - 1));
                mov(dword[rsp + cntOff], static_cast<std::uint32_t>(iters));
                Xbyak::Label binLoop;
                L(binLoop);
                vpaddd(I32(3), I32(1), I32(5));
                vpsrld(I32(3), I32(3), 1);
                EmitGatherPd(V(2), rsi, I32(3), 8, V(4));
                if constexpr (AVX512_) {
                    vcmppd(k1, V(0), V(2), _CMP_GE_OQ);
                    vmovdqu32(I32(1) | k1, I32(3));
                    knotw(k1, k1);
                    vmovdqu32(I32(5) | k1, I32(3));
                } else {
                    vcmppd(V(2), V(0), V(2), _CMP_GE_OQ);
                    EmitMask64To32Avx2(xmm2, ymm2, xmm4);
                    vpblendvb(xmm1, xmm1, xmm3, xmm2);
                    vpblendvb(xmm5, xmm3, xmm5, xmm2);
                }
                dec(dword[rsp + cntOff]);
                jnz(binLoop);
                EmitGatherPd(V(2), rsi, I32(1), 8, V(4));
            }

            void EmitFindLowerFallbackVec(const Lookup2DRuntime_& rt, int scratchOff) {
                if (rt.uniformX_)
                    EmitFindLowerUniformVec(rt);
                else if (rt.rows_ <= 24)
                    EmitFindLowerScanVec(rt);
                else
                    EmitFindLowerBinaryVec(rt, scratchOff);
                EmitComputeBracketWeight(rt, true);
            }

            void EmitFindLowerAndWeightVec(const Lookup2DRuntime_& rt, int scratchOff, std::int32_t rowStride) {
                if (rt.rows_ == 2) {
                    vpxor(I32(1), I32(1), I32(1));
                    vbroadcastsd(V(2), ptr[rsi]);
                    EmitComputeBracketWeight(rt, true);
                    return;
                }
                if (rt.exactUniformX_) {
                    EmitFindLowerAndWeightExactUniformVec(rt);
                } else if (!AVX512_ && !rt.uniformX_) {
                    if (rt.rows_ <= 24)
                        EmitFindLowerScanVec(rt);
                    else
                        EmitFindLowerNonUniformAvx2(rt, scratchOff);
                    EmitComputeBracketWeight(rt, false);
                    EmitScaleRegsToByteOffsetsAvx2(rowStride);
                    return;
                } else {
                    EmitFindLowerFallbackVec(rt, scratchOff);
                }
                EmitRowByteOffsets(rowStride);
                if constexpr (!AVX512_)
                    EmitUnpackI32ToRegsAvx2(I32(1));
            }

            void EmitRowByteOffsets(std::int32_t rowStride) {
                EmitBroadcastI32(I32(2), static_cast<std::uint32_t>(rowStride));
                vpmulld(I32(1), I32(1), I32(2));
            }

            void EmitComputeBracketWeight(const Lookup2DRuntime_& rt, bool loadInvDx) {
                const auto xMaxDisp = static_cast<std::int32_t>((rt.rows_ - 1) * sizeof(double));
                if constexpr (AVX512_) {
                    vcmppd(k2, V(0), ptr_b[rsi + xMaxDisp], _CMP_GE_OQ);
                    if (loadInvDx) {
                        if (rt.rows_ == 2)
                            vbroadcastsd(V(3), ptr[rdi]);
                        else
                            EmitGatherPd(V(3), rdi, I32(1), 8, V(4));
                    }
                    vsubpd(V(0), V(0), V(2));
                    vmulpd(V(0), V(0), V(3));
                    vbroadcastsd(V(0) | k2, ptr[rip + ConstLabel(1.0)]);
                } else {
                    vbroadcastsd(V(5), ptr[rsi + xMaxDisp]);
                    vcmppd(V(5), V(0), V(5), _CMP_GE_OQ);
                    if (loadInvDx) {
                        if (rt.rows_ == 2)
                            vbroadcastsd(V(3), ptr[rdi]);
                        else
                            EmitGatherPd(V(3), rdi, I32(1), 8, V(4));
                    }
                    vsubpd(V(0), V(0), V(2));
                    vmulpd(V(0), V(0), V(3));
                    vbroadcastsd(V(2), ptr[rip + ConstLabel(1.0)]);
                    vblendvpd(V(0), V(0), V(2), V(5));
                }
            }

            void EmitLookup2DFindLowerCall(
                const Lookup2DRuntime_& rt, const TableSub_& tableSub, bool useFindSub, int scratchOff, std::int32_t rowStride) {
                if (useFindSub)
                    call(tableSub.findLowerLabel_);
                else
                    EmitFindLowerAndWeightVec(rt, scratchOff, rowStride);
            }

            template <LookupColMode_ Mode_> void EmitLookup2DFwdRow1(const Lookup2DRuntime_& rt) {
                lea(r8, ptr[r8 + static_cast<std::int32_t>(rt.scalarBasePack_ * PACK_BYTES)]);
                lea(r8, ptr[r8 + r9 * 8]);
                vbroadcastsd(V(3), ptr[r8]);
                if constexpr (Mode_ != LookupColMode_::SameOnly) {
                    Xbyak::Label doneCol;
                    if constexpr (Mode_ == LookupColMode_::Runtime) {
                        test(r10d, r10d);
                        jnz(doneCol, T_NEAR);
                    }
                    vbroadcastsd(V(5), ptr[r8 + 8]);
                    vmovq(Xbyak::Xmm(1), r11);
                    vbroadcastsd(V(1), Xbyak::Xmm(1));
                    vsubpd(V(5), V(5), V(3));
                    EmitFmaOrMulAdd(V(3), V(1), V(5));
                    if constexpr (Mode_ == LookupColMode_::Runtime)
                        L(doneCol);
                }
                vsubpd(V(4), V(0), V(0));
                vaddpd(V(0), V(3), V(4));
                ret();
            }

            void EmitLookup2DLoadColPair(const Lookup2DRuntime_& rt, const Xbyak::Reg64& loBase, const Xbyak::Reg64& hiBase,
                                         const VReg& loDst, const VReg& hiDst, const VReg& maskTmp) {
                if (rt.rows_ == 2) {
                    vbroadcastsd(loDst, ptr[loBase]);
                    vbroadcastsd(hiDst, ptr[hiBase]);
                } else if constexpr (AVX512_) {
                    EmitGatherPd(loDst, loBase, I32(1), 1, maskTmp);
                    EmitGatherPd(hiDst, hiBase, I32(1), 1, maskTmp);
                } else {
                    EmitLoad4ByRegsAvx2(loDst, loBase, 1, maskTmp);
                    EmitLoad4ByRegsAvx2(hiDst, hiBase, 1, maskTmp);
                }
            }

            template <LookupColMode_ Mode_>
            void EmitLookup2DFwdMulti(const Lookup2DRuntime_& rt, const TableSub_& tableSub, bool useFindSub) {
                constexpr int fwdFrame = PB + 16;
                const auto rowStride = static_cast<std::int32_t>(rt.cols_ * sizeof(double));
                sub(rsp, fwdFrame);
                vsubpd(V(1), V(0), V(0));
                vmovupd(ptr[rsp], V(1));
                lea(r8, ptr[r8 + static_cast<std::int32_t>(rt.scalarBasePack_ * PACK_BYTES)]);
                lea(r8, ptr[r8 + r9 * 8]);
                mov(rsi, reinterpret_cast<std::uintptr_t>(rt.xs_.data()));
                mov(rdi, reinterpret_cast<std::uintptr_t>(rt.invDx_.data()));
                vbroadcastsd(V(2), ptr[rsi]);
                vbroadcastsd(V(3), ptr[rsi + static_cast<std::int32_t>((rt.rows_ - 1) * sizeof(double))]);
                vmaxpd(V(0), V(0), V(2));
                vminpd(V(0), V(0), V(3));
                EmitLookup2DFindLowerCall(rt, tableSub, useFindSub, PB, rowStride);
                lea(rsi, ptr[r8 + rowStride]);
                EmitLookup2DLoadColPair(rt, r8, rsi, V(2), V(3), V(4));
                vsubpd(V(3), V(3), V(2));
                EmitFmaOrMulAdd(V(2), V(0), V(3));
                if constexpr (Mode_ != LookupColMode_::SameOnly) {
                    Xbyak::Label doneCol;
                    if constexpr (Mode_ == LookupColMode_::Runtime) {
                        test(r10d, r10d);
                        jnz(doneCol, T_NEAR);
                    }
                    add(r8, 8);
                    add(rsi, 8);
                    EmitLookup2DLoadColPair(rt, r8, rsi, V(3), V(5), V(4));
                    vsubpd(V(5), V(5), V(3));
                    EmitFmaOrMulAdd(V(3), V(0), V(5));
                    vmovq(Xbyak::Xmm(5), r11);
                    vbroadcastsd(V(5), Xbyak::Xmm(5));
                    vsubpd(V(3), V(3), V(2));
                    EmitFmaOrMulAdd(V(2), V(5), V(3));
                    if constexpr (Mode_ == LookupColMode_::Runtime)
                        L(doneCol);
                }
                vaddpd(V(0), V(2), ptr[rsp]);
                add(rsp, fwdFrame);
                ret();
            }

            template <LookupColMode_ Mode_>
            void EmitLookup2DFwdCore(const Lookup2DRuntime_& rt, const TableSub_& tableSub, bool useFindSub) {
                if (rt.rows_ == 1)
                    EmitLookup2DFwdRow1<Mode_>(rt);
                else
                    EmitLookup2DFwdMulti<Mode_>(rt, tableSub, useFindSub);
            }

            void EmitLookup2DFwdRuntimeSub(const Lookup2DRuntime_& rt, TableSub_* tableSub, bool useFindSub) {
                Xbyak::Label fwdBody;
                if (tableSub->usedFwdSame_) {
                    L(tableSub->fwdSameLabel_);
                    mov(r10d, 1);
                    jmp(fwdBody, T_NEAR);
                }
                if (tableSub->usedFwdDiff_) {
                    L(tableSub->fwdDiffLabel_);
                    xor_(r10d, r10d);
                    if (tableSub->usedFwdDynT_)
                        jmp(fwdBody, T_NEAR);
                }
                if (tableSub->usedFwdDynT_) {
                    L(tableSub->fwdDynTLabel_);
                    EmitResolveTimeBracketInline(rt, Xbyak::Xmm(1));
                }
                L(fwdBody);
                if (tableSub->usedFwdPreResolved_)
                    L(tableSub->fwdPreResolvedLabel_);
                EmitLookup2DFwdCore<LookupColMode_::Runtime>(rt, *tableSub, useFindSub);
            }

            void EmitLookup2DFwdSub(const Lookup2DRuntime_& rt, TableSub_* tableSub, bool useFindSub) {
                const bool needSame = tableSub->usedFwdSame_ || tableSub->usedFwdDynT_ || tableSub->usedFwdPreResolved_;
                const bool needDiff = rt.cols_ > 1 && (tableSub->usedFwdDiff_ || tableSub->usedFwdDynT_ || tableSub->usedFwdPreResolved_);
                if (needSame && needDiff) {
                    EmitLookup2DFwdRuntimeSub(rt, tableSub, useFindSub);
                    return;
                }
                if (tableSub->usedFwdDynT_) {
                    L(tableSub->fwdDynTLabel_);
                    EmitResolveTimeBracketInline(rt, Xbyak::Xmm(1));
                }
                if (needSame) {
                    L(tableSub->fwdSameLabel_);
                    if (tableSub->usedFwdPreResolved_)
                        L(tableSub->fwdPreResolvedLabel_);
                    EmitLookup2DFwdCore<LookupColMode_::SameOnly>(rt, *tableSub, useFindSub);
                } else {
                    L(tableSub->fwdDiffLabel_);
                    EmitLookup2DFwdCore<LookupColMode_::DiffOnly>(rt, *tableSub, useFindSub);
                }
            }

            void EmitZeroAdjFastExit(Xbyak::Label* zeroRet) {
                vxorpd(V(2), V(2), V(2));
                if constexpr (AVX512_) {
                    vcmppd(k1, V(0), V(2), _CMP_NEQ_UQ);
                    kmovb(eax, k1);
                } else {
                    vcmppd(V(2), V(0), V(2), _CMP_NEQ_UQ);
                    vmovmskpd(eax, V(2));
                }
                test(eax, eax);
                jz(*zeroRet, T_NEAR);
            }

            void EmitLookup2DRevSaveFrame(int revFrame) {
                sub(rsp, revFrame);
                vmovupd(ptr[rsp], V(3));
                vmovupd(ptr[rsp + PB], V(4));
                vmovupd(ptr[rsp + 2 * PB], V(5));
                vmovupd(ptr[rsp + 3 * PB], V(0));
                vmovupd(ptr[rsp + 4 * PB], V(1));
            }

            void EmitLookup2DRevRestoreFrame(int revFrame) {
                vmovupd(V(3), ptr[rsp]);
                vmovupd(V(4), ptr[rsp + PB]);
                vmovupd(V(5), ptr[rsp + 2 * PB]);
                add(rsp, revFrame);
                ret();
            }

            template <bool SameCol_> void EmitLookup2DRevRow1Scatter() {
                if constexpr (SameCol_) {
                    vaddpd(V(4), V(4), ptr[r8]);
                    vmovapd(ptr[r8], V(4));
                } else {
                    vmovq(Xbyak::Xmm(1), r11);
                    vbroadcastsd(V(1), Xbyak::Xmm(1));
                    vbroadcastsd(V(3), ptr[rip + ConstLabel(1.0)]);
                    vsubpd(V(3), V(3), V(1));
                    vmulpd(V(5), V(4), V(3));
                    vaddpd(V(5), V(5), ptr[r8]);
                    vmovapd(ptr[r8], V(5));
                    vmulpd(V(5), V(4), V(1));
                    vaddpd(V(5), V(5), ptr[r8 + PB]);
                    vmovapd(ptr[r8 + PB], V(5));
                }
            }

            template <LookupColMode_ Mode_> void EmitLookup2DRevRow1(const Lookup2DRuntime_& rt, int revFrame) {
                vmovupd(V(0), ptr[rsp + 4 * PB]);
                vsubpd(V(4), V(0), V(0));
                if constexpr (AVX512_) {
                    vcmppd(k1, V(4), V(4), _CMP_EQ_OQ);
                    vmovupd(V(4) | k1 | T_z, ptr[rsp + 3 * PB]);
                } else {
                    vcmppd(V(4), V(4), V(4), _CMP_EQ_OQ);
                    vandpd(V(4), V(4), ptr[rsp + 3 * PB]);
                }
                add(r9, static_cast<std::int32_t>(rt.adjBaseSlot_));
                shl(r9, AVX512_ ? 6 : 5);
                add(r8, r9);
                if constexpr (Mode_ == LookupColMode_::SameOnly) {
                    EmitLookup2DRevRow1Scatter<true>();
                } else if constexpr (Mode_ == LookupColMode_::DiffOnly) {
                    EmitLookup2DRevRow1Scatter<false>();
                } else {
                    Xbyak::Label diffLbl, doneLbl;
                    test(r10d, r10d);
                    jz(diffLbl, T_NEAR);
                    EmitLookup2DRevRow1Scatter<true>();
                    jmp(doneLbl, T_NEAR);
                    L(diffLbl);
                    EmitLookup2DRevRow1Scatter<false>();
                    L(doneLbl);
                }
                vxorpd(V(1), V(1), V(1));
                EmitLookup2DRevRestoreFrame(revFrame);
            }

            void EmitLookup2DRevPrepareMasks(const Lookup2DRuntime_& rt) {
                vmovupd(V(0), ptr[rsp + 4 * PB]);
                vsubpd(V(1), V(0), V(0));
                if constexpr (AVX512_) {
                    vcmppd(k1, V(1), V(1), _CMP_EQ_OQ);
                    vmovupd(V(2) | k1 | T_z, ptr[rsp + 3 * PB]);
                } else {
                    vcmppd(V(1), V(1), V(1), _CMP_EQ_OQ);
                    vandpd(V(2), V(1), ptr[rsp + 3 * PB]);
                }
                vmovupd(ptr[rsp + 3 * PB], V(2));
                vbroadcastsd(V(3), ptr[rsi]);
                vbroadcastsd(V(4), ptr[rsi + static_cast<std::int32_t>((rt.rows_ - 1) * sizeof(double))]);
                vxorpd(V(5), V(5), V(5));
                if constexpr (AVX512_) {
                    vcmppd(k4, V(0), V(3), _CMP_GT_OQ);
                    vcmppd(k2, V(0), V(4), _CMP_LT_OQ);
                    kandw(k4, k4, k2);
                    vcmppd(k2, V(2), V(5), _CMP_NEQ_UQ);
                    kandw(k4, k4, k2);
                } else {
                    vcmppd(V(1), V(0), V(3), _CMP_GT_OQ);
                    vcmppd(V(5), V(0), V(4), _CMP_LT_OQ);
                    vandpd(V(1), V(1), V(5));
                    vxorpd(V(5), V(5), V(5));
                    vcmppd(V(5), V(2), V(5), _CMP_NEQ_UQ);
                    vandpd(V(1), V(1), V(5));
                    vmovupd(ptr[rsp + 4 * PB], V(1));
                }
                vmaxpd(V(0), V(0), V(3));
                vminpd(V(0), V(0), V(4));
            }

            template <LookupColMode_ Mode_> void EmitLookup2DRevComputeDx(const Lookup2DRuntime_& rt, std::int32_t rowStride) {
                lea(rsi, ptr[r8 + rowStride]);
                EmitLookup2DLoadColPair(rt, r8, rsi, V(2), V(5), V(4));
                vsubpd(V(5), V(5), V(2));
                if constexpr (Mode_ != LookupColMode_::SameOnly) {
                    Xbyak::Label skipDiffDx;
                    if constexpr (Mode_ == LookupColMode_::Runtime) {
                        cmp(dword[rsp + 7 * PB], 0);
                        jnz(skipDiffDx, T_NEAR);
                    }
                    vmovq(Xbyak::Xmm(2), r11);
                    vbroadcastsd(V(2), Xbyak::Xmm(2));
                    vbroadcastsd(V(4), ptr[rip + ConstLabel(1.0)]);
                    vsubpd(V(4), V(4), V(2));
                    vmulpd(V(5), V(5), V(4));
                    vmovupd(ptr[rsp + 6 * PB], V(5));
                    add(r8, 8);
                    add(rsi, 8);
                    EmitLookup2DLoadColPair(rt, r8, rsi, V(2), V(4), V(5));
                    vsubpd(V(4), V(4), V(2));
                    vmovq(Xbyak::Xmm(2), r11);
                    vbroadcastsd(V(2), Xbyak::Xmm(2));
                    vmovupd(V(5), ptr[rsp + 6 * PB]);
                    EmitFmaOrMulAdd(V(5), V(2), V(4));
                    if constexpr (Mode_ == LookupColMode_::Runtime)
                        L(skipDiffDx);
                }
                vmulpd(V(5), V(5), V(3));
                vmulpd(V(5), V(5), ptr[rsp + 3 * PB]);
                if constexpr (AVX512_) {
                    vmovapd(V(2) | k4 | T_z, V(5));
                    vmovupd(ptr[rsp + 4 * PB], V(2));
                } else {
                    vandpd(V(5), V(5), ptr[rsp + 4 * PB]);
                    vmovupd(ptr[rsp + 4 * PB], V(5));
                }
            }

            template <bool SameCol_> void EmitLookup2DRevScatterRow2(std::int32_t rowStride) {
                lea(rdx, ptr[r10 + rowStride]);
                if constexpr (SameCol_) {
                    vaddpd(V(2), V(2), ptr[r10]);
                    vmovapd(ptr[r10], V(2));
                    vaddpd(V(3), V(3), ptr[rdx]);
                    vmovapd(ptr[rdx], V(3));
                } else {
                    vmovq(Xbyak::Xmm(5), r11);
                    vbroadcastsd(V(5), Xbyak::Xmm(5));
                    vbroadcastsd(V(0), ptr[rip + ConstLabel(1.0)]);
                    vsubpd(V(0), V(0), V(5));
                    vmulpd(V(4), V(2), V(0));
                    vaddpd(V(4), V(4), ptr[r10]);
                    vmovapd(ptr[r10], V(4));
                    vmulpd(V(4), V(2), V(5));
                    vaddpd(V(4), V(4), ptr[r10 + PB]);
                    vmovapd(ptr[r10 + PB], V(4));
                    vmulpd(V(4), V(3), V(0));
                    vaddpd(V(4), V(4), ptr[rdx]);
                    vmovapd(ptr[rdx], V(4));
                    vmulpd(V(4), V(3), V(5));
                    vaddpd(V(4), V(4), ptr[rdx + PB]);
                    vmovapd(ptr[rdx + PB], V(4));
                }
            }

            template <bool SameCol_> void EmitLookup2DRevScatter512(std::int32_t rowStride) {
                lea(rdx, ptr[r10 + rowStride]);
                if constexpr (SameCol_) {
                    EmitScatterAdd512(r10, I32(1), V(2), V(4));
                    EmitScatterAdd512(rdx, I32(1), V(3), V(4));
                } else {
                    vmovq(Xbyak::Xmm(5), r11);
                    vbroadcastsd(V(5), Xbyak::Xmm(5));
                    vbroadcastsd(V(0), ptr[rip + ConstLabel(1.0)]);
                    vsubpd(V(0), V(0), V(5));
                    lea(rcx, ptr[r10 + PB]);
                    lea(rax, ptr[rdx + PB]);
                    vmovupd(ptr[rsp + 6 * PB], V(3));
                    vmulpd(V(3), V(2), V(0));
                    EmitScatterAdd512(r10, I32(1), V(3), V(4));
                    vmulpd(V(3), V(2), V(5));
                    EmitScatterAdd512(rcx, I32(1), V(3), V(4));
                    vmovupd(V(2), ptr[rsp + 6 * PB]);
                    vmulpd(V(3), V(2), V(0));
                    EmitScatterAdd512(rdx, I32(1), V(3), V(4));
                    vmulpd(V(3), V(2), V(5));
                    EmitScatterAdd512(rax, I32(1), V(3), V(4));
                }
            }

            template <bool SameCol_> void EmitLookup2DRevScatterAvx2(std::int32_t rowStride) {
                lea(rdi, ptr[r10 + rowStride]);
                if constexpr (SameCol_) {
                    EmitScatter4VecRegAvx2(r10, V(2), xmm1);
                    EmitScatter4VecRegAvx2(rdi, V(3), xmm1);
                } else {
                    vmovq(Xbyak::Xmm(5), r11);
                    vbroadcastsd(V(5), Xbyak::Xmm(5));
                    vbroadcastsd(V(0), ptr[rip + ConstLabel(1.0)]);
                    vsubpd(V(0), V(0), V(5));
                    vmulpd(V(4), V(2), V(0));
                    EmitScatter4VecRegAvx2(r10, V(4), xmm1);
                    add(r10, PB);
                    vmulpd(V(4), V(2), V(5));
                    EmitScatter4VecRegAvx2(r10, V(4), xmm1);
                    vmulpd(V(4), V(3), V(0));
                    EmitScatter4VecRegAvx2(rdi, V(4), xmm1);
                    add(rdi, PB);
                    vmulpd(V(4), V(3), V(5));
                    EmitScatter4VecRegAvx2(rdi, V(4), xmm1);
                }
            }

            template <bool SameCol_> void EmitLookup2DRevScatterMode(const Lookup2DRuntime_& rt, std::int32_t rowStride) {
                if (rt.rows_ == 2)
                    EmitLookup2DRevScatterRow2<SameCol_>(rowStride);
                else if constexpr (AVX512_)
                    EmitLookup2DRevScatter512<SameCol_>(rowStride);
                else
                    EmitLookup2DRevScatterAvx2<SameCol_>(rowStride);
            }

            template <LookupColMode_ Mode_>
            void EmitLookup2DRevCore(const Lookup2DRuntime_& rt, int revFrame, const TableSub_& tableSub, bool useFindSub) {
                if (rt.rows_ == 1) {
                    EmitLookup2DRevRow1<Mode_>(rt, revFrame);
                    return;
                }
                const auto scalarRowStride = static_cast<std::int32_t>(rt.cols_ * sizeof(double));
                const auto packRowStride = static_cast<std::int32_t>(rt.cols_ * PACK_BYTES);
                if constexpr (Mode_ == LookupColMode_::Runtime)
                    mov(dword[rsp + 7 * PB], r10d);
                mov(r10, r9);
                add(r10, static_cast<std::int32_t>(rt.adjBaseSlot_));
                shl(r10, AVX512_ ? 6 : 5);
                add(r10, r8);
                lea(r8, ptr[r8 + static_cast<std::int32_t>(rt.scalarBasePack_ * PACK_BYTES)]);
                lea(r8, ptr[r8 + r9 * 8]);
                mov(rsi, reinterpret_cast<std::uintptr_t>(rt.xs_.data()));
                mov(rdi, reinterpret_cast<std::uintptr_t>(rt.invDx_.data()));
                EmitLookup2DRevPrepareMasks(rt);
                EmitLookup2DFindLowerCall(rt, tableSub, useFindSub, 5 * PB, scalarRowStride);
                EmitLookup2DRevComputeDx<Mode_>(rt, scalarRowStride);
                if (rt.rows_ > 2)
                    EmitScaleScalarToPackOffsets();
                vmovupd(V(2), ptr[rsp + 3 * PB]);
                vmulpd(V(3), V(2), V(0));
                vsubpd(V(2), V(2), V(3));
                if constexpr (Mode_ == LookupColMode_::SameOnly) {
                    EmitLookup2DRevScatterMode<true>(rt, packRowStride);
                } else if constexpr (Mode_ == LookupColMode_::DiffOnly) {
                    EmitLookup2DRevScatterMode<false>(rt, packRowStride);
                } else {
                    Xbyak::Label diffScatter, doneScatter;
                    cmp(dword[rsp + 7 * PB], 0);
                    jz(diffScatter, T_NEAR);
                    EmitLookup2DRevScatterMode<true>(rt, packRowStride);
                    jmp(doneScatter, T_NEAR);
                    L(diffScatter);
                    EmitLookup2DRevScatterMode<false>(rt, packRowStride);
                    L(doneScatter);
                }
                vmovupd(V(1), ptr[rsp + 4 * PB]);
                EmitLookup2DRevRestoreFrame(revFrame);
            }

            void EmitLookup2DRevRuntimeSub(
                const Lookup2DRuntime_& rt, TableSub_* tableSub, bool useFindSub, Xbyak::Label* zeroRet, int revFrame) {
                Xbyak::Label revBody;
                if (tableSub->usedRevSame_) {
                    L(tableSub->revSameLabel_);
                    EmitZeroAdjFastExit(zeroRet);
                    EmitLookup2DRevSaveFrame(revFrame);
                    mov(r10d, 1);
                    jmp(revBody, T_NEAR);
                }
                if (tableSub->usedRevDiff_) {
                    L(tableSub->revDiffLabel_);
                    EmitZeroAdjFastExit(zeroRet);
                    EmitLookup2DRevSaveFrame(revFrame);
                    xor_(r10d, r10d);
                    if (tableSub->usedRevPreResolved_ || tableSub->usedRevDynT_)
                        jmp(revBody, T_NEAR);
                }
                if (tableSub->usedRevPreResolved_) {
                    L(tableSub->revPreResolvedLabel_);
                    EmitZeroAdjFastExit(zeroRet);
                    EmitLookup2DRevSaveFrame(revFrame);
                    if (tableSub->usedRevDynT_)
                        jmp(revBody, T_NEAR);
                }
                if (tableSub->usedRevDynT_) {
                    L(tableSub->revDynTLabel_);
                    vmovq(rdx, Xbyak::Xmm(2));
                    EmitZeroAdjFastExit(zeroRet);
                    EmitLookup2DRevSaveFrame(revFrame);
                    vmovq(Xbyak::Xmm(2), rdx);
                    EmitResolveTimeBracketInline(rt, Xbyak::Xmm(2));
                }
                L(revBody);
                EmitLookup2DRevCore<LookupColMode_::Runtime>(rt, revFrame, *tableSub, useFindSub);
            }

            void EmitLookup2DRevSingleSub(
                const Lookup2DRuntime_& rt, TableSub_* tableSub, bool useFindSub, bool needSame, Xbyak::Label* zeroRet, int revFrame) {
                Xbyak::Label bodyLbl;
                if (tableSub->usedRevDynT_) {
                    L(tableSub->revDynTLabel_);
                    vmovq(rdx, Xbyak::Xmm(2));
                    EmitZeroAdjFastExit(zeroRet);
                    EmitLookup2DRevSaveFrame(revFrame);
                    vmovq(Xbyak::Xmm(2), rdx);
                    EmitResolveTimeBracketInline(rt, Xbyak::Xmm(2));
                    if (tableSub->usedRevSame_ || tableSub->usedRevPreResolved_)
                        jmp(bodyLbl, T_NEAR);
                }
                if (needSame) {
                    if (tableSub->usedRevSame_ || tableSub->usedRevPreResolved_) {
                        if (tableSub->usedRevSame_)
                            L(tableSub->revSameLabel_);
                        if (tableSub->usedRevPreResolved_)
                            L(tableSub->revPreResolvedLabel_);
                        EmitZeroAdjFastExit(zeroRet);
                        EmitLookup2DRevSaveFrame(revFrame);
                    }
                    L(bodyLbl);
                    EmitLookup2DRevCore<LookupColMode_::SameOnly>(rt, revFrame, *tableSub, useFindSub);
                } else {
                    L(tableSub->revDiffLabel_);
                    EmitZeroAdjFastExit(zeroRet);
                    EmitLookup2DRevSaveFrame(revFrame);
                    EmitLookup2DRevCore<LookupColMode_::DiffOnly>(rt, revFrame, *tableSub, useFindSub);
                }
            }

            void EmitLookup2DRevSub(const Lookup2DRuntime_& rt, TableSub_* tableSub, bool useFindSub) {
                constexpr int revFrame = 7 * PB + 16;
                const bool needSame = tableSub->usedRevSame_ || tableSub->usedRevDynT_ || tableSub->usedRevPreResolved_;
                const bool needDiff = rt.cols_ > 1 && (tableSub->usedRevDiff_ || tableSub->usedRevDynT_ || tableSub->usedRevPreResolved_);
                Xbyak::Label zeroRet;
                if (needSame && needDiff)
                    EmitLookup2DRevRuntimeSub(rt, tableSub, useFindSub, &zeroRet, revFrame);
                else
                    EmitLookup2DRevSingleSub(rt, tableSub, useFindSub, needSame, &zeroRet, revFrame);
                L(zeroRet);
                vxorpd(V(1), V(1), V(1));
                ret();
            }

            void EmitLookup2DFindLowerSub(const Lookup2DRuntime_& rt, TableSub_* tableSub) {
                L(tableSub->findLowerLabel_);
                const bool needsScratch = !rt.uniformX_ && rt.rows_ > 24;
                if (needsScratch)
                    sub(rsp, 16);
                EmitFindLowerAndWeightVec(rt, 0, static_cast<std::int32_t>(rt.cols_ * sizeof(double)));
                if (needsScratch)
                    add(rsp, 16);
                ret();
            }

            void EmitLookup2DSubroutines() {
                for (size_t i = 0; i < lookupTables_.size(); ++i) {
                    const auto& rt = lookupTables_[i];
                    auto& tableSub = tableSubs_[i];
                    const bool usedFwd = tableSub.UsedFwd();
                    const bool usedRev = !forwardOnly_ && tableSub.UsedRev();
                    const bool useFindSub = rt.rows_ > 2 && usedFwd && usedRev;
                    if (useFindSub)
                        EmitLookup2DFindLowerSub(rt, &tableSub);
                    if (usedFwd)
                        EmitLookup2DFwdSub(rt, &tableSub, useFindSub);
                    if (usedRev)
                        EmitLookup2DRevSub(rt, &tableSub, useFindSub);
                }
            }

            static bool IsContiguousActiveStepInputs(const std::vector<size_t>& slots, size_t expected, size_t active) {
                if (slots.size() != expected || slots.empty())
                    return false;
                const size_t base = slots[0];
                if (base + expected > active)
                    return false;
                for (size_t i = 1; i < expected; ++i)
                    if (slots[i] != base + i)
                        return false;
                return true;
            }

            static bool CanUseDirectStepInputs(size_t bodyId, const LoopBody_& lb, const Graph_& graph) {
                if (lb.stepInputs_ == 0)
                    return false;
                bool used = false;
                for (const auto& call : graph.loopCalls_) {
                    if (call.bodyId_ != bodyId)
                        continue;
                    used = true;
                    if (!IsContiguousActiveStepInputs(call.stepInputs_, call.steps_ * lb.stepInputs_, graph.active_))
                        return false;
                }
                return used;
            }

            void PlanLoopBodies(const Graph_& graph, const ComparisonInputs_& compared, std::vector<Primals_>* bodyPlans) {
                compiledBodies_.resize(graph.loopBodies_.size());
                bodyPlans->reserve(graph.loopBodies_.size());
                for (size_t b = 0; b < graph.loopBodies_.size(); ++b) {
                    const auto& lb = *graph.loopBodies_[b];
                    auto& cb = compiledBodies_[b];
                    cb.invariants_ = lb.invariants_;
                    cb.stepInputs_ = lb.stepInputs_;
                    cb.carries_ = lb.carries_;
                    cb.stepParams_ = lb.stepParams_;
                    cb.stepNormals_ = lb.stepNormals_;
                    cb.bodyInputs_ = lb.body_.Inputs();
                    cb.bodyActive_ = lb.body_.active_;
                    cb.needsOuter_ = lb.stepInputs_ > 0 || !lb.body_.tables_.empty();
                    cb.directStepIn_ = CanUseDirectStepInputs(b, lb, graph);
                    cb.guards_ = lb.body_.guards_;
                    bodyPlans->emplace_back(lb.body_, &cb.guards_, compared.Body(b), true, forwardOnly_, fma_, FREG_COUNT);
                    bodyPlans->back().PinLoopInputRegs(lb, 0U);
                    forwardSpills_ += bodyPlans->back().spills_;
                    cb.framePacks_ = lb.carries_ + (bodyPlans->back().count_ - lb.body_.Inputs());
                    cb.adjPacks_ = forwardOnly_ ? 0 : (lb.body_.Slots() + lb.carries_);
                }
            }

            void EmitOneDualLoopBody(const Graph_& graph, const LoopBody_& lb, const Primals_& dualPlan, CompiledBody_* cb, bool saveDualFRegs) {
                const size_t reservedDualAdj = cb->dualAdjPacks_;
                cb->dualAdjPacks_ = forwardOnly_ ? 0 : (lb.body_.active_ + lb.carries_);
                dual_.active_ = true;
                dual_.normBytes_ = graph.normals_ * PACK_BYTES;
                dual_.loopFramePacks_ = cb->dualFramePacks_;
                dual_.loopInvStride_ = loopInvStride_;
                dual_.loopAdjStride_ = loopAdjStride_;
                EmitLoopDualForwardBody(lb, dualPlan, cb, saveDualFRegs);
                if (!forwardOnly_) {
                    EmitLoopDualReverseBody(lb, dualPlan, cb);
                    Admit(cb->dualAdjPacks_ <= reservedDualAdj, "JIT dual loop adjoint budget exceeded");
                }
                dual_ = DualLane_{};
            }

            void EmitLoopBodies(const Graph_& graph,
                                const Primals_& outerPlan,
                                const std::vector<Primals_>& bodyPlans,
                                const std::vector<Primals_>& dualBodyPlans) {
                const int outerLiveFRegEnd = checkpoint_ ? NUM_VREGS : MaxPathFRegBeforeLoop(graph, outerPlan);
                const bool saveDualFRegs = useDualLoop_ && MaxPathFRegBeforeLoop(graph, *dualPlan_) > static_cast<int>(Primals_::FREG_BASE);
                for (size_t b = 0; b < graph.loopBodies_.size(); ++b) {
                    const auto& lb = *graph.loopBodies_[b];
                    auto& cb = compiledBodies_[b];
                    const size_t reservedAdj = cb.adjPacks_;
                    cb.adjPacks_ = forwardOnly_ ? 0 : (lb.body_.active_ + lb.carries_);
                    if (cb.directStepIn_) {
                        Admit(static_cast<size_t>(primalPacks_ + cb.stepInputs_) * PACK_BYTES <=
                                  static_cast<size_t>(std::numeric_limits<std::int32_t>::max()),
                              "JIT direct step input offset limit");
                    }
                    loopMode_ = {true,          lb.invariants_,    lb.stepInputs_,    lb.carries_,        lb.stepParams_,
                                 lb.stepNormals_, lb.body_.Inputs(), lb.body_.active_,  &bodyTableMap_[b], cb.directStepIn_,
                                 &cb.stepLookups_};
                    EmitLoopForwardBody(lb, bodyPlans[b], &cb, outerLiveFRegEnd);
                    if (!forwardOnly_) {
                        EmitLoopReverseBody(lb, bodyPlans[b], &cb);
                        Admit(cb.adjPacks_ <= reservedAdj, "JIT loop adjoint budget exceeded");
                    }
                    if (useDualLoop_)
                        EmitOneDualLoopBody(graph, lb, dualBodyPlans[b], &cb, saveDualFRegs);
                    loopMode_ = {};
                }
            }

            void RegisterLoopStepInputs(size_t callIdx, const LoopCall_& call, const Primals_& plan) {
                if (call.stepInputs_.empty())
                    return;
                std::vector<std::uint32_t> offsets;
                offsets.reserve(call.stepInputs_.size());
                for (const size_t s : call.stepInputs_) {
                    const Slot_ addr = plan.address_[s];
                    Admit(addr != NO_SLOT && static_cast<size_t>(addr) * PACK_BYTES <= std::numeric_limits<std::uint32_t>::max(),
                          "JIT step input offset limit");
                    offsets.push_back(static_cast<std::uint32_t>(static_cast<size_t>(addr) * PACK_BYTES));
                }
                callStepInIndex_[callIdx] = stepU32Pool_.size();
                stepU32Pool_.emplace_back(std::move(offsets), Xbyak::Label{});
            }

            size_t LoopCallTapePacks(const LoopCall_& call, const CompiledBody_& cb) const {
                const LoopBlocks_ blocks(call.steps_, checkpoint_);
                if (blocks.count_ > 1)
                    return blocks.Saved(blocks.count_, cb);
                const size_t single = forwardOnly_ ? (cb.framePacks_ + cb.carries_) : (call.steps_ * cb.framePacks_ + cb.carries_);
                if (!useDualLoop_)
                    return single;
                const size_t dual = forwardOnly_ ? (2 * cb.dualFramePacks_ + 2 * cb.carries_) : ((call.steps_ + 1) * 2 * cb.dualFramePacks_);
                return std::max(single, dual);
            }

            void RegisterLoopCallAux(size_t callIdx, const LoopCall_& call, const CompiledBody_& cb, const Primals_& plan) {
                if (!runtimeStepParams_ && !call.stepParams_.empty()) {
                    callParamIndex_[callIdx] = stepParamPool_.size();
                    stepParamPool_.emplace_back(&call.stepParams_, Xbyak::Label{});
                }
                if (!cb.directStepIn_)
                    RegisterLoopStepInputs(callIdx, call, plan);
            }

            size_t PlanLoopWorkspace(const Graph_& graph, const Primals_& plan, size_t basePacks) {
                if (graph.loopCalls_.empty())
                    return basePacks;
                size_t maxInv = 0, maxAdj = 0;
                bool anyStepLookups = false;
                for (const auto& cb : compiledBodies_) {
                    maxInv = std::max(maxInv, cb.invariants_ + cb.stepInputs_);
                    maxAdj = std::max(maxAdj, std::max(cb.adjPacks_, cb.dualAdjPacks_));
                    anyStepLookups = anyStepLookups || !cb.stepLookups_.empty();
                }
                loopInvStride_ = maxInv;
                loopAdjStride_ = maxAdj;
                const size_t mul = useDualLoop_ ? 2 : 1;
                loopFailOffset_ = basePacks;
                loopDiscardOffset_ = loopFailOffset_ + 3;
                size_t metaCursor = loopDiscardOffset_ + 1;
                if (anyStepLookups)
                    loopBracketPtrOffset_ = metaCursor++;
                loopInvOffset_ = metaCursor;
                loopAdjOffset_ = loopInvOffset_ + mul * maxInv;
                size_t cursor = loopAdjOffset_ + mul * maxAdj;
                const size_t nCalls = graph.loopCalls_.size();
                runtimeStepParams_ = graph.runtimeStepParams_;
                loopCarrySeedOffset_.resize(nCalls);
                loopTapeOffset_.resize(nCalls);
                callParamIndex_.assign(nCalls, NO_OPERAND);
                callStepParamByteOff_.assign(nCalls, NO_OPERAND);
                callStepInIndex_.assign(nCalls, NO_OPERAND);
                callStaticBracketIdx_.assign(nCalls, NO_OPERAND);
                callBracketByteOff_.assign(nCalls, NO_OPERAND);
                if (runtimeStepParams_) {
                    size_t totalDoubles = 0;
                    for (size_t c = 0; c < nCalls; ++c) {
                        if (!graph.loopCalls_[c].stepParams_.empty()) {
                            callStepParamByteOff_[c] = totalDoubles * sizeof(double);
                            totalDoubles += graph.loopCalls_[c].stepParams_.size();
                        }
                    }
                    loopStepParamCount_ = totalDoubles;
                    if (totalDoubles > 0) {
                        loopStepParamOffset_ = cursor;
                        const size_t paramPacks = (totalDoubles + LANES - 1) / LANES;
                        Admit(cursor + paramPacks <= (size_t{1} << 25), "JIT workspace offset limit");
                        cursor += paramPacks;
                        for (size_t c = 0; c < nCalls; ++c)
                            if (callStepParamByteOff_[c] != NO_OPERAND)
                                callStepParamByteOff_[c] += loopStepParamOffset_ * PACK_BYTES;
                    }
                }
                if (anyStepLookups) {
                    staticStepBrackets_.reserve(nCalls);
                    stepBracketPlans_.reserve(nCalls);
                }
                for (size_t c = 0; c < nCalls; ++c) {
                    const auto& call = graph.loopCalls_[c];
                    const auto& cb = compiledBodies_[call.bodyId_];
                    if (!cb.stepLookups_.empty()) {
                        const size_t nBrackets = call.steps_ * cb.stepLookups_.size();
                        if (runtimeStepParams_) {
                            const size_t bPacks = (nBrackets * sizeof(StepBracket_) + PACK_BYTES - 1) / PACK_BYTES;
                            Admit((cursor + bPacks) * PACK_BYTES <= static_cast<size_t>(std::numeric_limits<std::int32_t>::max()),
                                  "JIT workspace offset limit");
                            callBracketByteOff_[c] = cursor * PACK_BYTES;
                            cursor += bPacks;
                            stepBracketPlans_.push_back(
                                {callStepParamByteOff_[c], callBracketByteOff_[c], call.steps_, cb.stepParams_, cb.stepLookups_});
                        } else {
                            std::vector<StepBracket_> brackets;
                            brackets.reserve(nBrackets);
                            for (size_t s = 0; s < call.steps_; ++s) {
                                const double* sp = call.stepParams_.data() + s * cb.stepParams_;
                                for (const auto& lu : cb.stepLookups_) {
                                    size_t loCol = 0, hiCol = 0;
                                    double wt = 0.0;
                                    ResolveTimeBracket(lookupTables_[lu.rtIdx_], sp[lu.paramIdx_], &loCol, &hiCol, &wt);
                                    brackets.push_back({static_cast<std::uint32_t>(loCol), loCol == hiCol ? 1U : 0U, wt});
                                }
                            }
                            callStaticBracketIdx_[c] = staticStepBrackets_.size();
                            staticStepBrackets_.push_back(std::move(brackets));
                        }
                    }
                    loopCarrySeedOffset_[c] = cursor;
                    if (!forwardOnly_)
                        cursor += mul * cb.carries_;
                    loopTapeOffset_[c] = cursor;
                    const size_t tapePacks = LoopCallTapePacks(call, cb);
                    Admit(cursor + tapePacks <= (size_t{1} << 25), "JIT workspace offset limit");
                    cursor += tapePacks;
                    RegisterLoopCallAux(c, call, cb, plan);
                }
                return cursor;
            }

            void EmitPackScalarLookupTables() {
                for (const auto& rt : lookupTables_) {
                    const size_t nVals = rt.rows_ * rt.cols_;
                    if (nVals == 0)
                        continue;
                    Xbyak::Label packLoop;
                    lea(rsi, ptr[rbx + static_cast<std::int32_t>(rt.baseSlot_ * PACK_BYTES)]);
                    lea(rdi, ptr[rbx + static_cast<std::int32_t>(rt.scalarBasePack_ * PACK_BYTES)]);
                    mov(rcx, static_cast<std::uint64_t>(nVals));
                    L(packLoop);
                    vmovsd(xmm0, ptr[rsi]);
                    vmovsd(ptr[rdi], xmm0);
                    add(rsi, PB);
                    add(rdi, 8);
                    dec(rcx);
                    jnz(packLoop);
                }
            }

            void EmitResolveStepBracketsCall() {
                if (!runtimeStepParams_ || stepBracketPlans_.empty())
                    return;
#ifdef _WIN32
                sub(rsp, 32);
                mov(rcx, rbx);
                mov(rdx, reinterpret_cast<std::uintptr_t>(lookupTables_.data()));
                mov(r8, reinterpret_cast<std::uintptr_t>(stepBracketPlans_.data()));
                mov(r9, static_cast<std::uint64_t>(stepBracketPlans_.size()));
                mov(rax, reinterpret_cast<std::uintptr_t>(&ResolveStepBracketsHost));
                call(rax);
                add(rsp, 32);
#else
                mov(rdi, rbx);
                mov(rsi, reinterpret_cast<std::uintptr_t>(lookupTables_.data()));
                mov(rdx, reinterpret_cast<std::uintptr_t>(stepBracketPlans_.data()));
                mov(rcx, static_cast<std::uint64_t>(stepBracketPlans_.size()));
                mov(rax, reinterpret_cast<std::uintptr_t>(&ResolveStepBracketsHost));
                call(rax);
#endif
            }

            void EmitPrepareEntry(const Graph_& graph, const Primals_& plan) {
                const bool hasRuntimeBrackets = runtimeStepParams_ && !stepBracketPlans_.empty();
                if (plan.market_.empty() && lookupTables_.empty() && !hasRuntimeBrackets)
                    return;
                hasPrepare_ = true;
                const auto first = graph.Inputs();
                endbr64();
                EmitSpacePrologue();
                EmitPackScalarLookupTables();
                EmitResolveStepBracketsCall();
                size_t ymm0Node = NO_OPERAND;
                for (auto i : plan.market_)
                    Forward(i, graph.nodes_[i - first], graph, plan, &ymm0Node, false);
                EmitSpaceEpilogue();
            }

            [[nodiscard]] bool UseSharedForwardSub(const Graph_& graph, const Primals_& plan) const {
                return !graph.loopCalls_.empty() || (useDualPack_ && !EmitForwardBatch()) || (!useDualPack_ && plan.path_.size() >= 128);
            }

            [[nodiscard]] bool UseSharedLoopReverse(const Graph_& raw, const Graph_& graph, const Primals_& plan) const {
                return EmitStandaloneReverse() && (!graph.loopCalls_.empty() || (!useDualPack_ && plan.path_.size() >= 128)) &&
                       (raw.IsMultiOutput() || graph.root_ >= graph.active_);
            }

            void EmitForwardPathSub(const Graph_& graph, const Primals_& plan) {
                if (!UseSharedForwardSub(graph, plan))
                    return;
                Xbyak::Label subFail;
                L(forwardSubLabel_);
                // Caller holds rsp % 16 == 0; call + push(rbp) preserves 16-byte alignment.
                push(rbp);
                mov(rbp, r11);
                ZeroLoopFailMasks();
                loadedFwdInvs_ = nullptr;
                const auto first = graph.Inputs();
                size_t ymm0Node = NO_OPERAND;
                for (auto i : plan.path_)
                    Forward(i, graph.nodes_[i - first], graph, plan, &ymm0Node, true, &subFail, rbp);
                xor_(eax, eax);
                pop(rbp);
                ret();
                L(subFail);
                mov(eax, 1);
                pop(rbp);
                ret();
            }

            void EmitZeroMarketAdjoints() {
                if (!hoistMarketRev_)
                    return;
                vxorpd(V(0), V(0), V(0));
                if (frontierMarket_.size() <= 16) {
                    for (size_t idx = 0; idx < frontierMarket_.size(); ++idx)
                        vmovapd(Address(primalPacks_ + marketAdjBase_ + idx), V(0));
                    return;
                }
                Xbyak::Label zeroLoop;
                lea(rax, Address(primalPacks_ + marketAdjBase_));
                mov(ecx, static_cast<std::uint32_t>(frontierMarket_.size()));
                L(zeroLoop);
                vmovapd(ptr[rax], V(0));
                add(rax, PB);
                dec(ecx);
                jnz(zeroLoop);
            }

            void LoadMarketReverseSource(size_t i, Scratch_* scratch) {
                if (!scratch->inV0_.empty() && scratch->inV0_[i])
                    return;
                const Slot_ source = scratch->addresses_[i];
                const Slot_ frontier = marketAdjSlot_[i];
                if (source != NO_SLOT) {
                    if (source < Scratch_::REGISTERS)
                        vmovapd(V(0), Register(source));
                    else
                        vmovapd(V(0), AdjointSlot(source));
                    scratch->Release(source);
                    if (frontier != NO_SLOT)
                        vaddpd(V(0), V(0), AdjointSlot(frontier));
                    return;
                }
                Admit(frontier != NO_SLOT, "Unreachable market reverse node");
                vmovapd(V(0), AdjointSlot(frontier));
            }

            void EmitMarketReverseSub(const Graph_& graph, const Primals_& plan) {
                if (!hoistMarketRev_)
                    return;
                L(marketRevSubLabel_);
                // Caller holds rsp % 16 == 0; call + sub(rsp, 8) preserves 16-byte alignment.
                sub(rsp, 8);
                const size_t first = graph.Inputs();
                Scratch_ scratch = Scratch_::Market(graph, plan, marketAdjBase_ + frontierMarket_.size(), frontierMarket_);
                for (size_t i = graph.Slots(); i-- > first;) {
                    if (!plan.use_[i].reverse_ || !plan.MarketValue(static_cast<Slot_>(i)))
                        continue;
                    LoadMarketReverseSource(i, &scratch);
                    ReverseNode(i, graph.nodes_[i - first], graph, plan, false, &scratch);
                }
                reverseSpills_ += scratch.spills_;
                workspacePacks_ = std::max(workspacePacks_, primalPacks_ + scratch.count_);
                add(rsp, 8);
                ret();
            }

            void EmitReversePathSub(const Graph_& raw, const Graph_& graph, const Primals_& plan) {
                if (!UseSharedLoopReverse(raw, graph, plan))
                    return;
                L(reverseSubLabel_);
                // Caller holds rsp % 16 == 0; call + sub(rsp, 8) preserves 16-byte alignment.
                sub(rsp, 8);
                EmitMultiReverse(graph, plan, true, nullptr, hoistMarketRev_);
                add(rsp, 8);
                ret();
            }

            void EmitForwardEntry(const Graph_& graph, Xbyak::Label* forwardBatchBody) {
                forwardOffset_ = getSize();
                endbr64();
#ifdef _WIN32
                lea(rdx, ptr[rcx + graph.active_ * PACK_BYTES]);
                mov(r8d, 1);
                xor_(r9d, r9d);
#else
                lea(rsi, ptr[rdi + graph.active_ * PACK_BYTES]);
                mov(edx, 1);
                xor_(ecx, ecx);
#endif
                jmp(*forwardBatchBody, T_NEAR);
            }

            void EmitReverseEntry(const Graph_& raw, const Graph_& graph, const Primals_& plan) {
                reverseOffset_ = getSize();
                endbr64();
                if (!UseSharedLoopReverse(raw, graph, plan)) {
                    EmitSpacePrologue();
                    EmitZeroMarketAdjoints();
                    EmitMultiReverse(graph, plan, false, nullptr, hoistMarketRev_);
                    if (hoistMarketRev_)
                        call(marketRevSubLabel_);
                    EmitSpaceEpilogue();
                    return;
                }
                push(rbx);
                push(r12);
#ifdef _WIN32
                push(rdi);
                push(rsi);
#endif
                sub(rsp, 8);
#ifdef _WIN32
                sub(rsp, 160);
                for (int r = 6; r < 16; ++r)
                    vmovdqu(ptr[rsp + (r - 6) * 16], Xbyak::Xmm(r));
                mov(rbx, rcx);
#else
                mov(rbx, rdi);
#endif
                lea(r12, ptr[rbx + graph.active_ * PACK_BYTES]);
                EmitZeroMarketAdjoints();
                call(reverseSubLabel_);
                if (hoistMarketRev_)
                    call(marketRevSubLabel_);
#ifdef _WIN32
                for (int r = 6; r < 16; ++r)
                    vmovdqu(Xbyak::Xmm(r), ptr[rsp + (r - 6) * 16]);
                add(rsp, 160);
#endif
                vzeroupper();
                add(rsp, 8);
#ifdef _WIN32
                pop(rsi);
                pop(rdi);
#endif
                pop(r12);
                pop(rbx);
                ret();
            }

            void EmitBatchPrologue() {
                // 5 pushes (40B) + 8B return address (+ 2 Win64 pushes = 16B) keep rsp 16-byte aligned.
                push(rbx);
                push(r12);
                push(r13);
                push(r14);
                push(r15);
#ifdef _WIN32
                push(rdi);
                push(rsi);
                sub(rsp, 160);
                for (int r = 6; r < 16; ++r)
                    vmovdqu(ptr[rsp + (r - 6) * 16], Xbyak::Xmm(r));
                mov(rbx, rcx);
                mov(r12, rdx);
                mov(r13, r8);
                mov(r15, r9);
#else
                mov(rbx, rdi);
                mov(r12, rsi);
                mov(r13, rdx);
                mov(r15, rcx);
#endif
            }

            void EmitEpilogue() {
#ifdef _WIN32
                for (int r = 6; r < 16; ++r)
                    vmovdqu(Xbyak::Xmm(r), ptr[rsp + (r - 6) * 16]);
                add(rsp, 160);
#endif
                vzeroupper();
#ifdef _WIN32
                pop(rsi);
                pop(rdi);
#endif
                pop(r15);
                pop(r14);
                pop(r13);
                pop(r12);
                pop(rbx);
                ret();
            }

            void EmitForwardBatchEntry(const Graph_& graph, const Primals_& plan, Xbyak::Label* forwardBatchBody) {
                forwardBatchOffset_ = getSize();
                endbr64();
                L(*forwardBatchBody);
                EmitBatchPrologue();
                Xbyak::Label loop, done, skipStore;
                xor_(r14d, r14d);
                test(r13, r13);
                jz(done, T_NEAR);

                const auto first = graph.Inputs();
                const size_t outCount = graph.OutputCount();
                L(loop);
                if (UseSharedForwardSub(graph, plan)) {
                    xor_(r11d, r11d);
                    call(forwardSubLabel_);
                } else {
                    ZeroLoopFailMasks();
                    loadedFwdInvs_ = nullptr;
                    size_t ymm0Node = NO_OPERAND;
                    for (auto i : plan.path_)
                        Forward(i, graph.nodes_[i - first], graph, plan, &ymm0Node, true);
                }
                test(r15, r15);
                jz(skipStore, T_NEAR);
                for (size_t k = 0; k < outCount; ++k) {
                    vmovapd(V(0), PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vmovapd(ptr[r15 + k * PACK_BYTES], V(0));
                }
                add(r15, static_cast<std::int32_t>(outCount * PACK_BYTES));
                L(skipStore);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * PACK_BYTES));
                inc(r14);
                cmp(r14, r13);
                jb(loop, T_NEAR);

                L(done);
                EmitEpilogue();
            }

            void EmitDualStackSetup(size_t framePacks) {
                const int frameBytes = static_cast<int>(framePacks * PACK_BYTES);
                push(rbp);
                mov(rax, rsp);
                sub(rsp, frameBytes + PB);
                and_(rsp, -PB);
                mov(rbp, rsp);
                mov(ptr[rbp + frameBytes], rax);
            }

            void EmitDualStackRestore(size_t framePacks) {
                const int frameBytes = static_cast<int>(framePacks * PACK_BYTES);
                mov(rsp, ptr[rbp + frameBytes]);
                pop(rbp);
            }

            void EmitDualFailRecompute(Xbyak::Label* forwardBatchBody, Xbyak::Label* batchFail) {
                if (!EmitForwardBatch()) {
                    xor_(r11d, r11d);
                    call(forwardSubLabel_);
                    jmp(*batchFail, T_NEAR);
                    return;
                }
#ifdef _WIN32
                sub(rsp, 32);
                mov(rcx, rbx);
                mov(rdx, r12);
                mov(r8d, 1);
                xor_(r9d, r9d);
                call(*forwardBatchBody);
                add(rsp, 32);
#else
                mov(rdi, rbx);
                mov(rsi, r12);
                mov(edx, 1);
                xor_(ecx, ecx);
                call(*forwardBatchBody);
#endif
                jmp(*batchFail, T_NEAR);
            }

            void EmitDualMathStub(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan) {
                dual_.SetPackA();
                LoadOperandInto(V(0), node.left_, graph, plan, NO_OPERAND, true);
                dual_.SetPackB();
                LoadOperandInto(V(1), node.left_, graph, plan, NO_OPERAND, true);
                mov(rax, VectorMathStubs_<AVX512_>::DualAddress(node.op_));
                call(rax);
                dual_.SetPackA();
                if (plan.freg_[output] != Primals_::NO_REG)
                    vmovapd(FReg(plan.freg_[output]), V(0));
                if (plan.address_[output] != NO_SLOT)
                    vmovapd(NodePrimalAddress(plan.address_[output]), V(0));
                dual_.SetPackB();
                if (plan.freg_[output] != Primals_::NO_REG)
                    vmovapd(FReg(plan.freg_[output]), V(1));
                if (plan.address_[output] != NO_SLOT)
                    vmovapd(NodePrimalAddress(plan.address_[output]), V(1));
            }

            void ForwardDualLoop(
                const Node_& node, const Graph_& graph, const Primals_& plan, Xbyak::Label* dualFailA, Xbyak::Label* dualFailB) {
                const size_t bodyId = node.left_;
                const size_t callId = node.right_;
                const auto& loopCall = graph.loopCalls_[callId];
                const auto& cb = compiledBodies_[bodyId];
                const size_t tapeOffset = loopTapeOffset_[callId];
                for (size_t j = 0; j < loopCall.invariants_.size(); ++j) {
                    const Slot_ inv = static_cast<Slot_>(loopCall.invariants_[j]);
                    dual_.SetPackA();
                    LoadOperandInto(V(0), inv, graph, plan, NO_OPERAND, true);
                    vmovapd(Address(loopInvOffset_ + j), V(0));
                    dual_.SetPackB();
                    LoadOperandInto(V(1), inv, graph, plan, NO_OPERAND, true);
                    vmovapd(Address(loopInvOffset_ + loopInvStride_ + j), V(1));
                }
                for (size_t k = 0; k < loopCall.initCarries_.size(); ++k) {
                    const Slot_ init = static_cast<Slot_>(loopCall.initCarries_[k]);
                    dual_.SetPackA();
                    LoadOperandInto(V(0), init, graph, plan, NO_OPERAND, true);
                    vmovapd(Address(tapeOffset + k), V(0));
                    dual_.SetPackB();
                    LoadOperandInto(V(1), init, graph, plan, NO_OPERAND, true);
                    vmovapd(Address(tapeOffset + cb.dualFramePacks_ + k), V(1));
                }
                StoreLoopBracketPtr(callId, cb, 0U);
                BindLoopForwardArgs(callId, loopCall, cb, graph, true, dualFailA, r15);
                call(cb.dualFwdLabel_);
                if (dualFailA) {
                    cmp(eax, 1);
                    je(*dualFailA, T_NEAR);
                    cmp(eax, 2);
                    je(*dualFailB, T_NEAR);
                }
            }

            void EmitDualBatchForward(
                const Graph_& graph, const Primals_& plan, Xbyak::Label* dualFailA = nullptr, Xbyak::Label* dualFailB = nullptr) {
                if (useDualLoop_)
                    ZeroLoopFailMasks();
                const auto first = graph.Inputs();
                for (const auto i : plan.path_) {
                    const auto& node = graph.nodes_[i - first];
                    if (node.op_ == Op_::LOOP) {
                        ForwardDualLoop(node, graph, plan, dualFailA, dualFailB);
                        continue;
                    }
                    // Let ForwardMathStub select scalar rounding for comparison inputs in each pack.
                    if (CanUseDualMathStub(i, node, plan)) {
                        EmitDualMathStub(i, node, graph, plan);
                        continue;
                    }
                    size_t noYmmA = NO_OPERAND;
                    size_t noYmmB = NO_OPERAND;
                    dual_.SetPackA();
                    Forward(i, node, graph, plan, &noYmmA, true);
                    dual_.SetPackB();
                    Forward(i, node, graph, plan, &noYmmB, true);
                }
            }

            void EmitDualGuardsAndPayoff(
                const Graph_& graph, const Primals_& plan, Xbyak::Label* dualFailA, Xbyak::Label* dualFailB) {
                dual_.SetPackA();
                EmitBatchGuards(graph, plan, dualGuards_, dualFailA);
                dual_.SetPackB();
                EmitBatchGuards(graph, plan, dualGuards_, dualFailB);
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    const Slot_ outSlot = static_cast<Slot_>(graph.OutputAt(k));
                    vmovapd(V(0), ptr[r15 + k * PACK_BYTES]);
                    dual_.SetPackA();
                    vaddpd(V(0), V(0), PrimalAddress(outSlot, graph, plan, true));
                    dual_.SetPackB();
                    vaddpd(V(0), V(0), PrimalAddress(outSlot, graph, plan, true));
                    vmovapd(ptr[r15 + k * PACK_BYTES], V(0));
                }
            }

            void EmitDualAdjointInit(size_t active) {
                if (active == 0 && !hoistMarketRev_)
                    return;
                vxorpd(V(0), V(0), V(0));
                for (size_t i = 0; i < active; ++i)
                    vmovapd(ptr[rbp + (dualAdjOff_ + i) * PACK_BYTES], V(0));
                if (hoistMarketRev_)
                    for (size_t idx = 0; idx < frontierMarket_.size(); ++idx)
                        vmovapd(ptr[rbp + (dualAdjOff_ + marketAdjBase_ + idx) * PACK_BYTES], V(0));
            }

            void EmitDualAdjointFold(size_t active) {
                for (size_t i = 0; i < active; ++i) {
                    vmovapd(V(0), Address(primalPacks_ + i));
                    vaddpd(V(0), V(0), ptr[rbp + (dualAdjOff_ + i) * PACK_BYTES]);
                    vmovapd(Address(primalPacks_ + i), V(0));
                }
                if (hoistMarketRev_) {
                    for (size_t idx = 0; idx < frontierMarket_.size(); ++idx) {
                        const size_t slot = marketAdjBase_ + idx;
                        vmovapd(V(0), Address(primalPacks_ + slot));
                        vaddpd(V(0), V(0), ptr[rbp + (dualAdjOff_ + slot) * PACK_BYTES]);
                        vmovapd(Address(primalPacks_ + slot), V(0));
                    }
                }
            }

            void PrepareDualLoopReverseSeeds(
                size_t callId, const LoopCall_& loopCall, const CompiledBody_& cb, const Graph_& graph, const Primals_& plan) {
                vxorpd(V(1), V(1), V(1));
                for (size_t j = 0; j < loopCall.invariants_.size(); ++j) {
                    const Slot_ inv = static_cast<Slot_>(loopCall.invariants_[j]);
                    dual_.SetPackA();
                    LoadPrimal(V(0), inv, graph, plan, true);
                    vmovapd(Address(loopInvOffset_ + j), V(0));
                    vmovapd(Address(loopAdjOffset_ + j), V(1));
                    dual_.SetPackB();
                    LoadPrimal(V(0), inv, graph, plan, true);
                    vmovapd(Address(loopInvOffset_ + loopInvStride_ + j), V(0));
                    vmovapd(Address(loopAdjOffset_ + loopAdjStride_ + j), V(1));
                }
                for (size_t k = 0; k < cb.carries_; ++k) {
                    const size_t outSlot = loopCall.outSlots_[k];
                    const bool live = outSlot != NO_OPERAND && plan.use_[outSlot].reverse_;
                    if (live)
                        vmovapd(V(0), Address(loopCarrySeedOffset_[callId] + k));
                    vmovapd(Address(loopAdjOffset_ + cb.bodyActive_ + k), live ? V(0) : V(1));
                    if (live)
                        vmovapd(V(0), Address(loopCarrySeedOffset_[callId] + cb.carries_ + k));
                    vmovapd(Address(loopAdjOffset_ + loopAdjStride_ + cb.bodyActive_ + k), live ? V(0) : V(1));
                }
            }

            void AccumulateDualLoopOutputs(const std::vector<size_t>& slots,
                                           size_t adjBase,
                                           const Graph_& graph,
                                           const Primals_& plan,
                                           Scratch_* scratchA,
                                           Scratch_* scratchB) {
                for (size_t k = 0; k < slots.size(); ++k) {
                    const Slot_ target = static_cast<Slot_>(slots[k]);
                    dual_.SetPackA();
                    AccumulateFromSlot(target, adjBase + k, graph, plan, scratchA);
                    dual_.SetPackB();
                    AccumulateFromSlot(target, adjBase + loopAdjStride_ + k, graph, plan, scratchB);
                }
            }

            void ReverseDualLoop(const Node_& node,
                                 const Graph_& graph,
                                 const Primals_& plan,
                                 Scratch_* scratchA,
                                 Scratch_* scratchB) {
                const size_t bodyId = node.left_;
                const size_t callId = node.right_;
                const auto& loopCall = graph.loopCalls_[callId];
                const auto& cb = compiledBodies_[bodyId];
                PrepareDualLoopReverseSeeds(callId, loopCall, cb, graph, plan);
                const size_t last = loopCall.steps_ - 1;
                const size_t lastTape = loopTapeOffset_[callId] + last * 2 * cb.dualFramePacks_;
                StoreLoopBracketPtr(callId, cb, last);
                lea(rdi, ptr[rbx + lastTape * PACK_BYTES]);
                lea(rdx, ptr[rbx + loopInvOffset_ * PACK_BYTES]);
                mov(r8, loopCall.steps_);
                lea(r9, ptr[rbx + loopAdjOffset_ * PACK_BYTES]);
                BindLoopReverseStepArgs(callId, NO_OPERAND, last, loopCall, cb, graph, true);
                call(cb.dualRevLabel_);
                AccumulateDualLoopOutputs(loopCall.initCarries_, loopAdjOffset_ + cb.bodyActive_, graph, plan, scratchA, scratchB);
                AccumulateDualLoopOutputs(loopCall.invariants_, loopAdjOffset_, graph, plan, scratchA, scratchB);
            }

            void EmitDualReverse(const Graph_& raw, const Graph_& graph, const Primals_& plan) {
                const auto first = graph.Inputs();
                Scratch_ scratchA = MakeSingleReverseScratch(graph, raw.Seed(), plan, DUAL_REV_REGS, true, false);
                Scratch_ scratchB = MakeSingleReverseScratch(graph, raw.Seed(), plan, DUAL_REV_REGS, true, false);
                for (size_t i = graph.Slots(); i-- > first;) {
                    if (ShouldSkipReverseNode(i, plan, hoistMarketRev_))
                        continue;
                    const auto& node = graph.nodes_[i - first];
                    if (node.op_ == Op_::LOOP) {
                        ReverseDualLoop(node, graph, plan, &scratchA, &scratchB);
                        continue;
                    }
                    dual_.SetPackA();
                    ReverseSingle(i, node, graph, plan, &scratchA);
                    dual_.SetPackB();
                    ReverseSingle(i, node, graph, plan, &scratchB);
                }
                Admit(scratchB.count_ <= dualFramePacks_ - dualAdjOff_, "JIT dual reverse frame overflow");
                workspacePacks_ = std::max(workspacePacks_, primalPacks_ + scratchA.count_);
            }

            void EmitDualForwardSumLoop(const Graph_& graph, Xbyak::Label* forwardBatchBody, Xbyak::Label* tailStart, Xbyak::Label* batchFail) {
                const size_t fwdFramePacks = dualPlan_->count_ - dualPlan_->marketEnd_;
                Xbyak::Label dualLoop, dualFailA, dualFailB;
                cmp(r13, 2);
                jb(*tailStart, T_NEAR);
                EmitDualStackSetup(fwdFramePacks);
                dual_.active_ = true;
                dual_.marketEnd_ = dualPlan_->marketEnd_;
                dual_.normBytes_ = graph.normals_ * PACK_BYTES;
                dual_.packBAdjOff_ = 0;
                dual_.rootSeed_ = NO_OPERAND;
                L(dualLoop);
                EmitDualBatchForward(graph, *dualPlan_, &dualFailA, &dualFailB);
                EmitDualGuardsAndPayoff(graph, *dualPlan_, &dualFailA, &dualFailB);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(2 * graph.normals_ * PACK_BYTES));
                add(r14, 2);
                lea(rax, ptr[r14 + 2]);
                cmp(rax, r13);
                jbe(dualLoop, T_NEAR);
                dual_ = DualLane_{};
                EmitDualStackRestore(fwdFramePacks);
                jmp(*tailStart, T_NEAR);

                L(dualFailB);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * PACK_BYTES));
                inc(r14);
                L(dualFailA);
                EmitDualStackRestore(fwdFramePacks);
                EmitDualFailRecompute(forwardBatchBody, batchFail);
            }

            void EmitForwardBatchSumEntry(const Graph_& graph, const Primals_& plan, Xbyak::Label* forwardBatchBody) {
                forwardBatchSumOffset_ = getSize();
                endbr64();
                EmitBatchPrologue();
                Xbyak::Label tailStart, loop, done, fail;
                xor_(r14d, r14d);
                test(r13, r13);
                jz(done, T_NEAR);
                if (useDualPack_)
                    EmitDualForwardSumLoop(graph, forwardBatchBody, &tailStart, &fail);

                L(tailStart);
                cmp(r14, r13);
                jae(done, T_NEAR);
                L(loop);
                EmitBatchForward(graph, plan, &fail);
                EmitBatchGuards(graph, plan, guards_, &fail);
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    vmovapd(V(0), ptr[r15 + k * PACK_BYTES]);
                    vaddpd(V(0), V(0), PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vmovapd(ptr[r15 + k * PACK_BYTES], V(0));
                }
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * PACK_BYTES));
                inc(r14);
                cmp(r14, r13);
                jb(loop, T_NEAR);

                L(done);
                xor_(eax, eax);
                EmitEpilogue();

                L(fail);
                EmitBatchFailure(graph);
            }

            void EmitBatchFailure(const Graph_& graph) {
                if (graph.normals_) {
                    Xbyak::Label copyNormals;
                    mov(r8, r12);
                    lea(r9, ptr[rbx + graph.active_ * PACK_BYTES]);
                    mov(ecx, static_cast<std::uint32_t>(graph.normals_));
                    L(copyNormals);
                    vmovapd(V(0), ptr[r8]);
                    vmovapd(ptr[r9], V(0));
                    add(r8, PACK_BYTES);
                    add(r9, PACK_BYTES);
                    dec(ecx);
                    jnz(copyNormals);
                }
                lea(rax, ptr[r14 + 1]);
                EmitEpilogue();
            }

            void EmitBatchForward(const Graph_& graph, const Primals_& plan, Xbyak::Label* batchFail) {
                if (UseSharedForwardSub(graph, plan)) {
                    mov(r11, r15);
                    call(forwardSubLabel_);
                    test(eax, eax);
                    jnz(*batchFail, T_NEAR);
                    return;
                }
                const auto first = graph.Inputs();
                ZeroLoopFailMasks();
                loadedFwdInvs_ = nullptr;
                size_t ymm0Node = NO_OPERAND;
                for (auto i : plan.path_)
                    Forward(i, graph.nodes_[i - first], graph, plan, &ymm0Node, true, batchFail);
            }

            void EmitBatchReverse(const Graph_& raw, const Graph_& graph, const Primals_& plan) {
                if (UseSharedLoopReverse(raw, graph, plan)) {
                    call(reverseSubLabel_);
                    return;
                }
                if (raw.IsMultiOutput()) {
                    EmitMultiReverse(graph, plan, true, nullptr, hoistMarketRev_);
                    return;
                }
                const auto first = graph.Inputs();
                activeRevInvs_ = nullptr;
                Scratch_ scratch = MakeSingleReverseScratch(graph, raw.Seed(), plan, Scratch_::REGISTERS, false, true);
                EmitTrivialRootSeed(raw, graph);
                for (size_t i = graph.Slots(); i-- > first;) {
                    if (ShouldSkipReverseNode(i, plan, hoistMarketRev_))
                        continue;
                    if (graph.nodes_[i - first].op_ != Op_::LOOP)
                        FlushRevInvsIfContains(i, graph, plan, &scratch);
                    ReverseSingle(i, graph.nodes_[i - first], graph, plan, &scratch);
                }
                FlushActiveRevInvs(graph, plan, &scratch);
                reverseSpills_ += scratch.spills_;
                workspacePacks_ = std::max(workspacePacks_, primalPacks_ + scratch.count_);
            }

            void EmitPathAndReverse(const Graph_& raw, const Graph_& graph, const Primals_& plan, Xbyak::Label* batchFail) {
                EmitBatchForward(graph, plan, batchFail);
                Xbyak::Label skipGuards;
                test(r15, r15);
                jz(skipGuards, T_NEAR);
                EmitBatchGuards(graph, plan, guards_, batchFail);
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    vmovapd(V(0), ptr[r15 + k * PACK_BYTES]);
                    vaddpd(V(0), V(0), PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vmovapd(ptr[r15 + k * PACK_BYTES], V(0));
                }
                L(skipGuards);
                EmitBatchReverse(raw, graph, plan);
            }

            void EmitDualAadLoop(
                const Graph_& raw, const Graph_& graph, Xbyak::Label* forwardBatchBody, Xbyak::Label* tailStart, Xbyak::Label* batchFail) {
                Xbyak::Label dualLoop, dualSkipGuards, dualFailA, dualFailB;
                cmp(r13, 2);
                jb(*tailStart, T_NEAR);
                EmitDualStackSetup(dualFramePacks_);
                EmitDualAdjointInit(graph.active_);
                dual_.active_ = true;
                dual_.marketEnd_ = dualPlan_->marketEnd_;
                dual_.normBytes_ = graph.normals_ * PACK_BYTES;
                dual_.packBAdjOff_ = dualAdjOff_;
                dual_.rootSeed_ = raw.Seed();
                L(dualLoop);
                EmitDualBatchForward(graph, *dualPlan_, &dualFailA, &dualFailB);
                test(r15, r15);
                jz(dualSkipGuards, T_NEAR);
                EmitDualGuardsAndPayoff(graph, *dualPlan_, &dualFailA, &dualFailB);
                L(dualSkipGuards);
                EmitDualReverse(raw, graph, *dualPlan_);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(2 * graph.normals_ * PACK_BYTES));
                add(r14, 2);
                lea(rax, ptr[r14 + 2]);
                cmp(rax, r13);
                jbe(dualLoop, T_NEAR);
                dual_ = DualLane_{};
                EmitDualAdjointFold(graph.active_);
                EmitDualStackRestore(dualFramePacks_);
                jmp(*tailStart, T_NEAR);

                L(dualFailB);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * PACK_BYTES));
                inc(r14);
                L(dualFailA);
                EmitDualStackRestore(dualFramePacks_);
                EmitDualFailRecompute(forwardBatchBody, batchFail);
            }

            void EmitFullAadEntries(const Graph_& raw, const Graph_& graph, const Primals_& plan, Xbyak::Label* forwardBatchBody) {
                EmitReversePathSub(raw, graph, plan);
                EmitMarketReverseSub(graph, plan);
                runOffset_ = getSize();
                Xbyak::Label batchBody, tailStart, batchLoop, batchDone, batchExit, batchFail;
                EmitSinglePackEntry(raw, graph, &batchBody);
                batchOffset_ = getSize();
                endbr64();
                L(batchBody);
                EmitBatchPrologue();
                xor_(r14d, r14d);
                test(r13, r13);
                jz(batchExit, T_NEAR);
                EmitZeroMarketAdjoints();
                if (useDualPack_)
                    EmitDualAadLoop(raw, graph, forwardBatchBody, &tailStart, &batchFail);
                L(tailStart);
                cmp(r14, r13);
                jae(batchDone, T_NEAR);
                L(batchLoop);
                EmitPathAndReverse(raw, graph, plan, &batchFail);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * PACK_BYTES));
                inc(r14);
                cmp(r14, r13);
                jb(batchLoop, T_NEAR);
                L(batchDone);
                if (hoistMarketRev_)
                    call(marketRevSubLabel_);
                L(batchExit);
                xor_(eax, eax);
                EmitEpilogue();
                L(batchFail);
                EmitBatchFailure(graph);
                if (EmitStandaloneReverse())
                    EmitReverseEntry(raw, graph, plan);
            }

            [[nodiscard]] size_t CountDualMathStubs(const Graph_& graph, const Primals_& plan) const {
                const size_t first = graph.Inputs();
                size_t count = 0;
                for (const auto i : plan.path_) {
                    const Op_ op = graph.nodes_[i - first].op_;
                    if (op == Op_::EXP || op == Op_::LOG)
                        ++count;
                }
                return count;
            }

            [[nodiscard]] bool EligibleForDualPack(const Graph_& raw, const Graph_& graph, const Primals_& plan) const {
                if (!fma_ || !graph.loopCalls_.empty() || !graph.tables_.empty())
                    return false;
                if (raw.IsMultiOutput() || graph.root_ < graph.active_)
                    return false;
                return !plan.path_.empty() && plan.path_.size() <= MAX_DUAL_PATH_NODES && CountDualMathStubs(graph, plan) >= 3;
            }

            [[nodiscard]] bool AllLoopBodiesDualEligible() const {
                for (const auto& cb : compiledBodies_)
                    if (cb.stepInputs_ > 0 && !cb.directStepIn_)
                        return false;
                return true;
            }

            [[nodiscard]] bool EligibleForDualLoopPack(const Graph_& raw, const Graph_& graph) const {
                const bool okHeader = fma_ && !graph.loopCalls_.empty() && graph.tables_.empty();
                if (!okHeader || raw.IsMultiOutput() || graph.root_ < graph.active_ || !AllLoopBodiesDualEligible())
                    return false;
                size_t totalSteps = 0;
                for (const auto& call : graph.loopCalls_)
                    totalSteps += call.steps_;
                return totalSteps >= 4;
            }

            [[nodiscard]] bool DualBodyMeetsBudget(const LoopBody_& lb,
                                                   const CompiledBody_& cb,
                                                   const Primals_& singlePlan,
                                                   const Primals_& dualPlan) const {
                // Keep dual-pack unrolling to compact loop bodies so even AVX-512 codegen stays compact (< 16 KiB).
                constexpr size_t maxNodes = 40U;
                if (lb.body_.nodes_.size() > maxNodes || dualPlan.spills_ > singlePlan.spills_)
                    return false;
                if (!AVX512_ && !cb.dualGuards_.degrees_.empty())
                    return false;
                if (forwardOnly_ || AVX512_)
                    return true;
                const Scratch_ singleRev = Scratch_::Multi(lb.body_, &singlePlan, REV_REGS);
                const Scratch_ dualRev = Scratch_::Multi(lb.body_, &dualPlan, DUAL_REV_REGS);
                return dualRev.plannedSpills_ <= singleRev.plannedSpills_;
            }

            bool PlanDualLoopBodies(const Graph_& graph,
                                    const ComparisonInputs_& compared,
                                    const std::vector<Primals_>& bodyPlans,
                                    std::vector<Primals_>* dualBodyPlans) {
                dualBodyPlans->reserve(graph.loopBodies_.size());
                size_t totalMath = 0;
                for (size_t b = 0; b < graph.loopBodies_.size(); ++b) {
                    const auto& lb = *graph.loopBodies_[b];
                    auto& cb = compiledBodies_[b];
                    cb.dualGuards_ = lb.body_.guards_;
                    dualBodyPlans->emplace_back(lb.body_, &cb.dualGuards_, compared.Body(b), true, forwardOnly_, fma_, DUAL_FREG_COUNT, false,
                                                false);
                    if (!DualBodyMeetsBudget(lb, cb, bodyPlans[b], dualBodyPlans->back()))
                        return false;
                    dualBodyPlans->back().PinLoopInputRegs(lb, 0U);
                    totalMath += CountDualMathStubs(lb.body_, dualBodyPlans->back());
                    cb.dualFramePacks_ = lb.carries_ + (dualBodyPlans->back().count_ - lb.body_.Inputs());
                    cb.dualAdjPacks_ = forwardOnly_ ? 0 : (lb.body_.Slots() + lb.carries_);
                }
                if (totalMath == 0)
                    return false;
                size_t estTape = 0;
                for (const auto& call : graph.loopCalls_) {
                    const auto& cb = compiledBodies_[call.bodyId_];
                    estTape += forwardOnly_ ? (2 * cb.dualFramePacks_ + 2 * cb.carries_) : ((call.steps_ + 1) * 2 * cb.dualFramePacks_);
                }
                const size_t maxTapeBytes = AVX512_ ? (1024U * 1024U) : (192U * 1024U);
                return estTape * PACK_BYTES <= maxTapeBytes;
            }

            template <class F_> static void VisitNodeMarketOperands(const Node_& n, const F_& mark) {
                if (n.op_ == Op_::SELECT) {
                    mark(n.right_);
                    mark(n.third_);
                    return;
                }
                mark(n.left_);
                if (n.op_ != Op_::LOOKUP2D && n.right_ != NO_OPERAND)
                    mark(n.right_);
            }

            void MarkFrontierMarketOperands(const Graph_& graph, const Primals_& plan, size_t first, std::vector<bool>* isFrontier) const {
                const auto mark = [&](Slot_ s) {
                    if (s >= first && plan.MarketValue(s) && plan.use_[s].reverse_)
                        (*isFrontier)[s] = true;
                };
                for (size_t i = first; i < graph.Slots(); ++i) {
                    if (!plan.use_[i].reverse_ || !plan.Varies(static_cast<Slot_>(i)))
                        continue;
                    const auto& n = graph.nodes_[i - first];
                    if (n.op_ == Op_::LOOP) {
                        const auto& call = graph.loopCalls_[n.right_];
                        for (const size_t s : call.invariants_)
                            mark(static_cast<Slot_>(s));
                        for (const size_t s : call.initCarries_)
                            mark(static_cast<Slot_>(s));
                        for (const size_t s : call.stepInputs_)
                            mark(static_cast<Slot_>(s));
                    } else if (n.op_ != Op_::LOOP_OUT) {
                        VisitNodeMarketOperands(n, mark);
                    }
                }
            }

            [[nodiscard]] bool AllOutputsVary(const Graph_& graph, const Primals_& plan) const {
                for (size_t k = 0; k < graph.OutputCount(); ++k)
                    if (!plan.Varies(static_cast<Slot_>(graph.OutputAt(k))))
                        return false;
                return true;
            }

            [[nodiscard]] bool EligibleForMarketReverseHoist(const Graph_& graph, const Primals_& plan) const {
                return !forwardOnly_ && !plan.market_.empty() && graph.normals_ > 0 && AllOutputsVary(graph, plan);
            }

            void InitMarketReversePlan(const Graph_& graph, const Primals_& plan) {
                if (!EligibleForMarketReverseHoist(graph, plan))
                    return;
                const size_t first = graph.Inputs();
                std::vector<bool> isFrontier(graph.Slots(), false);
                MarkFrontierMarketOperands(graph, plan, first, &isFrontier);
                for (size_t i = first; i < graph.Slots(); ++i)
                    if (isFrontier[i])
                        frontierMarket_.push_back(static_cast<Slot_>(i));
                const bool hasLoops = !graph.loopCalls_.empty();
                const bool okSize = hasLoops ? (plan.market_.size() >= 4 && !frontierMarket_.empty() && frontierMarket_.size() <= 512)
                                             : (frontierMarket_.size() >= 4 && frontierMarket_.size() <= 32);
                if (!okSize) {
                    frontierMarket_.clear();
                    return;
                }
                marketAdjBase_ = graph.active_ + graph.OutputCount();
                marketAdjSlot_.assign(graph.Slots(), NO_SLOT);
                for (size_t idx = 0; idx < frontierMarket_.size(); ++idx)
                    marketAdjSlot_[frontierMarket_[idx]] = static_cast<Slot_>(Scratch_::REGISTERS + marketAdjBase_ + idx);
                hoistMarketRev_ = true;
            }

            bool CheckDualReverseBudget(const Graph_& raw, const Graph_& graph, const Primals_& plan, const Primals_& dp, size_t* adjPacks) const {
                if (forwardOnly_)
                    return true;
                const Scratch_ singleChk = MakeSingleReverseScratch(graph, raw.Seed(), plan, REV_REGS, true, false);
                const Scratch_ dualChk = MakeSingleReverseScratch(graph, raw.Seed(), dp, DUAL_REV_REGS, true, false);
                if (dualChk.plannedSpills_ > singleChk.plannedSpills_ + 2)
                    return false;
                *adjPacks = dualChk.peakCount_;
                return true;
            }

            bool CommitDualPackPlan(const Graph_& raw,
                                    const Graph_& graph,
                                    const Primals_& plan,
                                    bool loopOk,
                                    std::vector<Primals_>* dualBodyPlans) {
                Guards_ dg = graph.guards_;
                auto dp = std::make_unique<Primals_>(graph, &dg, plan.compared_, false, forwardOnly_, fma_, DUAL_FREG_COUNT, false, true);
                size_t adjPacks = 0;
                const size_t pathPrimals = dp->count_ - dp->marketEnd_;
                const size_t maxExtraSpills = loopOk ? 2U : 0U;
                if (dp->spills_ > plan.spills_ + maxExtraSpills || !CheckDualReverseBudget(raw, graph, plan, *dp, &adjPacks))
                    return false;
                if ((pathPrimals + adjPacks + 2) * PACK_BYTES > MAX_DUAL_FRAME_BYTES)
                    return false;
                dualGuards_ = std::move(dg);
                dualPlan_ = std::move(dp);
                dualAdjOff_ = pathPrimals;
                dualFramePacks_ = pathPrimals + adjPacks;
                useDualPack_ = true;
                useDualLoop_ = loopOk;
                (void)dualBodyPlans;
                return true;
            }

            void InitPackPlan(const Graph_& raw,
                              const Graph_& graph,
                              const ComparisonInputs_& compared,
                              const Primals_& plan,
                              const std::vector<Primals_>& bodyPlans,
                              std::vector<Primals_>* dualBodyPlans) {
                checkpoint_ = ShouldCheckpoint(raw, graph);
                if (checkpoint_)
                    return;
                const bool flatOk = EligibleForDualPack(raw, graph, plan);
                const bool loopOk = !flatOk && EligibleForDualLoopPack(raw, graph);
                if (!flatOk && !loopOk)
                    return;
                if (loopOk && !PlanDualLoopBodies(graph, compared, bodyPlans, dualBodyPlans)) {
                    dualBodyPlans->clear();
                    return;
                }
                if (!CommitDualPackPlan(raw, graph, plan, loopOk, dualBodyPlans))
                    dualBodyPlans->clear();
            }

            template <class E_, class B_, class FB_>
            void BindEntryPtrs(std::uint8_t* base, E_* prep, E_* run, E_* fwd, E_* rev, B_* runB, FB_* fwdB, B_* fwdSum) const {
                *prep = hasPrepare_ ? reinterpret_cast<E_>(base) : nullptr;
                *fwd = EmitForwardSingle() ? reinterpret_cast<E_>(base + forwardOffset_) : nullptr;
                *fwdB = EmitForwardBatch() ? reinterpret_cast<FB_>(base + forwardBatchOffset_) : nullptr;
                *fwdSum = EmitForwardBatchSum() ? reinterpret_cast<B_>(base + forwardBatchSumOffset_) : nullptr;
                if (EmitAadBatch()) {
                    *run = reinterpret_cast<E_>(base + runOffset_);
                    *runB = reinterpret_cast<B_>(base + batchOffset_);
                }
                if (EmitStandaloneReverse())
                    *rev = reinterpret_cast<E_>(base + reverseOffset_);
            }

            bool ShouldCheckpoint(const Graph_& raw, const Graph_& graph) const {
                return raw.checkpoint_ && !forwardOnly_ && std::any_of(graph.loopCalls_.begin(), graph.loopCalls_.end(), [](const auto& call) {
                           return call.steps_ >= LoopBlocks_::MIN_STEPS;
                       });
            }

        public:
            explicit Code_(const Graph_& raw, EntryProfile_ profile = EntryProfile_::ALL)
                : CodeGenerator(4096, Xbyak::AutoGrow), profile_(profile), forwardOnly_(IsForwardProfile(profile)), fma_(AVX512_ || HasFma()) {
                const Graph_ graph = Simplify(raw, ComparisonArithmetic(raw, raw.preserveOutputRounding_), NO_OPERAND, true, forwardOnly_);
                guards_ = graph.guards_;
                const auto slots = graph.Slots();
                Admit(slots <= MAX_SLOTS && graph.root_ < slots, "Invalid JIT graph");
                // Simplification can expose a multiply or remap the slots and loop body IDs.
                const auto compared = ComparisonArithmetic(graph, raw.preserveOutputRounding_);
                const Primals_ plan(graph, &guards_, compared, false, forwardOnly_, fma_, FREG_COUNT);
                std::vector<Primals_> bodyPlans;
                std::vector<Primals_> dualBodyPlans;
                PlanLoopBodies(graph, compared, &bodyPlans);
                InitMarketReversePlan(graph, plan);
                InitPackPlan(raw, graph, compared, plan, bodyPlans, &dualBodyPlans);
                forwardSpills_ += plan.spills_;
                activeInputs_ = graph.active_;
                passiveParams_ = graph.passiveParams_;
                passiveOffset_ = useDualPack_ ? std::max(plan.count_, dualPlan_->count_) : plan.count_;
                InitLookupTables(graph);
                ScanLoopStepLookups(graph);
                size_t tableCursor = passiveOffset_ + passiveParams_;
                for (auto& rt : lookupTables_) {
                    const size_t nVals = rt.rows_ * rt.cols_;
                    const size_t packs = (nVals + LANES - 1) / LANES;
                    Admit((tableCursor + packs) * PACK_BYTES <= static_cast<size_t>(std::numeric_limits<std::int32_t>::max()),
                          "JIT workspace offset limit");
                    rt.scalarBasePack_ = tableCursor;
                    tableCursor += packs;
                }
                primalPacks_ = PlanLoopWorkspace(graph, plan, tableCursor);
                EmitPrepareEntry(graph, plan);
                EmitLoopBodies(graph, plan, bodyPlans, dualBodyPlans);
                for (auto& rt : lookupTables_)
                    rt.adjBaseSlot_ = primalPacks_ + rt.baseSlot_;
                const size_t outCount = graph.OutputCount();
                outputs_.reserve(outCount);
                outputSeeds_.reserve(outCount);
                for (size_t k = 0; k < outCount; ++k) {
                    outputs_.push_back(plan.address_[graph.OutputAt(k)]);
                    outputSeeds_.push_back(primalPacks_ + activeInputs_ + k);
                }
                payoff_ = outputs_.front();
                const size_t marketAdjPacks = hoistMarketRev_ ? frontierMarket_.size() : 0U;
                workspacePacks_ = forwardOnly_ ? primalPacks_ : (primalPacks_ + activeInputs_ + outCount + marketAdjPacks);

                Xbyak::Label forwardBatchBody;
                EmitForwardPathSub(graph, plan);
                if (EmitAadBatch())
                    EmitFullAadEntries(raw, graph, plan, &forwardBatchBody);

                if (EmitForwardSingle())
                    EmitForwardEntry(graph, &forwardBatchBody);
                if (EmitForwardBatch())
                    EmitForwardBatchEntry(graph, plan, &forwardBatchBody);
                if (EmitForwardBatchSum())
                    EmitForwardBatchSumEntry(graph, plan, &forwardBatchBody);

                EmitLookup2DSubroutines();
                EmitConstPool();
                EmitStepParamPool();
                EmitStepU32Pool();
                readyRE();
                ReleaseBuildState();
            }

            [[nodiscard]] size_t CodeBytes() const override { return getSize(); }

            [[nodiscard]] Kernel_ Kernel(const std::shared_ptr<const CompiledCode_>& owner, bool hit) const override {
                const auto base = getCode<std::uint8_t*>();
                Kernel_ k{owner,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          getSize(),
                          workspacePacks_,
                          primalPacks_,
                          payoff_,
                          activeInputs_,
                          outputs_,
                          outputSeeds_,
                          &guards_,
                          loopFailOffset_,
                          hit,
                          AVX512_ ? Isa_::AVX512 : Isa_::AVX2,
                          LANES,
                          forwardSpills_,
                          reverseSpills_,
                          base,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          passiveParams_,
                          passiveOffset_,
                          loopStepParamCount_,
                          loopStepParamOffset_};
                if constexpr (AVX512_) {
                    BindEntryPtrs(base, &k.prepare512_, &k.run512_, &k.forward512_, &k.reverse512_, &k.runBatch512_, &k.forwardBatch512_,
                                  &k.forwardBatchSum512_);
                } else {
                    BindEntryPtrs(base, &k.prepare_, &k.run_, &k.forward_, &k.reverse_, &k.runBatch_, &k.forwardBatch_, &k.forwardBatchSum_);
                }
                return k;
            }
        };

        std::uint64_t Mix64(std::uint64_t h, std::uint64_t v) {
            h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return h;
        }

        std::uint64_t HashGraph(const Graph_& g);

        std::uint64_t HashLoopCalls(std::uint64_t h, const Graph_& g) {
            h = Mix64(h, g.loopBodies_.size());
            for (const auto& lb : g.loopBodies_) {
                h = Mix64(h, lb->invariants_);
                h = Mix64(h, lb->stepInputs_);
                h = Mix64(h, lb->carries_);
                h = Mix64(h, lb->stepParams_);
                h = Mix64(h, lb->stepNormals_);
                h = Mix64(h, HashGraph(lb->body_));
            }
            h = Mix64(h, g.loopCalls_.size());
            for (const auto& c : g.loopCalls_) {
                h = Mix64(h, c.bodyId_);
                h = Mix64(h, c.steps_);
                h = Mix64(h, c.normalOffset_);
                for (const size_t s : c.invariants_)
                    h = Mix64(h, s);
                for (const size_t s : c.initCarries_)
                    h = Mix64(h, s);
                for (const size_t s : c.outSlots_)
                    h = Mix64(h, s);
                h = Mix64(h, c.stepInputs_.size());
                for (const size_t s : c.stepInputs_)
                    h = Mix64(h, s);
                h = Mix64(h, c.stepParams_.size());
                if (!g.runtimeStepParams_) {
                    for (double v : c.stepParams_) {
                        std::uint64_t bits;
                        std::memcpy(&bits, &v, sizeof(bits));
                        h = Mix64(h, bits);
                    }
                }
            }
            return h;
        }

        std::uint64_t HashDoubleVector(std::uint64_t h, const std::vector<double>& vals) {
            h = Mix64(h, vals.size());
            for (double v : vals) {
                std::uint64_t bits;
                std::memcpy(&bits, &v, sizeof(bits));
                h = Mix64(h, bits);
            }
            return h;
        }

        std::uint64_t HashTables(std::uint64_t h, const std::vector<Table2D_>& tables) {
            h = Mix64(h, tables.size());
            for (const auto& t : tables) {
                h = Mix64(h, t.baseSlot_);
                h = Mix64(h, t.rows_);
                h = Mix64(h, t.cols_);
                h = HashDoubleVector(h, t.xs_);
                h = HashDoubleVector(h, t.ts_);
            }
            return h;
        }

        std::uint64_t HashGraph(const Graph_& g) {
            std::uint64_t h = 0xcbf29ce484222325ULL;
            h = Mix64(h, g.active_);
            h = Mix64(h, g.normals_);
            h = Mix64(h, g.passiveParams_);
            h = Mix64(h, g.root_);
            h = Mix64(h, g.portfolio_ | (static_cast<unsigned>(g.checkpoint_) << 1) | (static_cast<unsigned>(g.preserveOutputRounding_) << 2) |
                             (static_cast<unsigned>(g.runtimeStepParams_) << 3));
            h = Mix64(h, g.outputs_.size());
            for (const size_t s : g.outputs_)
                h = Mix64(h, s);
            h = Mix64(h, g.nodes_.size());
            for (const auto& n : g.nodes_) {
                const std::uint64_t op = (static_cast<std::uint64_t>(n.op_) << 48) | (static_cast<std::uint64_t>(n.left_) << 32) |
                                         (static_cast<std::uint64_t>(n.right_) << 16) | n.third_;
                h = Mix64(h, op);
                if (n.op_ == Op_::CONSTANT) {
                    std::uint64_t bits;
                    std::memcpy(&bits, &n.literal_, sizeof(bits));
                    h = Mix64(h, bits);
                }
            }
            for (const auto* list : {&g.guards_.spots_, &g.guards_.denominators_, &g.guards_.degrees_}) {
                h = Mix64(h, list->size());
                for (auto s : *list)
                    h = Mix64(h, s);
            }
            h = HashTables(h, g.tables_);
            return HashLoopCalls(h, g);
        }

        size_t ParseEnvBudget(const char* name, size_t fallback) {
            const char* raw = std::getenv(name);
            if (!raw || !*raw)
                return fallback;
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(raw, &end, 10);
            if (end == raw || *end != '\0')
                return fallback;
            return static_cast<size_t>(parsed);
        }

        class KernelCache_ {
            static constexpr size_t DEFAULT_MAX_ENTRIES = 64;
            static constexpr size_t DEFAULT_MAX_CODE_BYTES = 16U * 1024U * 1024U;
            static constexpr size_t DEMAND_SLOTS = 256;
            struct Entry_ {
                std::uint64_t hash_;
                Isa_ isa_;
                EntryProfile_ profile_;
                size_t codeBytes_;
                Graph_ graph_;
                std::shared_ptr<const CompiledCode_> code_;
            };
            std::mutex mutex_;
            std::list<Entry_> lru_;
            std::unordered_multimap<std::uint64_t, std::list<Entry_>::iterator> index_;
            size_t maxEntries_ = ParseEnvBudget("DAL_JIT_CACHE_MAX_ENTRIES", DEFAULT_MAX_ENTRIES);
            size_t maxCodeBytes_ = ParseEnvBudget("DAL_JIT_CACHE_MAX_CODE_BYTES", DEFAULT_MAX_CODE_BYTES);
            size_t totalCodeBytes_ = 0;
            size_t hits_ = 0;
            size_t misses_ = 0;
            size_t evictions_ = 0;
            struct Demand_ {
                std::uint64_t hash_ = 0;
                size_t paths_ = 0;
            };
            std::array<Demand_, DEMAND_SLOTS> demand_{};

            bool ReadyToCompileLocked(std::uint64_t hash, size_t nodes, size_t paths) {
                // A collision can reset the estimate. Kernel reuse always checks graph equality.
                auto& request = demand_[hash % DEMAND_SLOTS];
                if (request.hash_ != hash)
                    request = {hash, 0};
                const size_t threshold = std::clamp<size_t>(nodes * 8, 256, 4096);
                if (paths >= threshold || request.paths_ + paths >= threshold) {
                    request.paths_ = 0;
                    return true;
                }
                request.paths_ += paths;
                return false;
            }

            std::shared_ptr<const CompiledCode_> FindLocked(std::uint64_t hash, Isa_ isa, EntryProfile_ profile, const Graph_& graph) {
                const auto range = index_.equal_range(hash);
                for (auto it = range.first; it != range.second; ++it) {
                    if (it->second->isa_ == isa && it->second->profile_ == profile && it->second->graph_ == graph) {
                        lru_.splice(lru_.begin(), lru_, it->second);
                        return it->second->code_;
                    }
                }
                return {};
            }

            void EvictOldestLocked() {
                const auto victim = std::prev(lru_.end());
                totalCodeBytes_ -= victim->codeBytes_;
                ++evictions_;
                const auto vrange = index_.equal_range(victim->hash_);
                for (auto vit = vrange.first; vit != vrange.second; ++vit) {
                    if (vit->second == victim) {
                        index_.erase(vit);
                        break;
                    }
                }
                lru_.pop_back();
            }

            void TrimToBudgetLocked(size_t reserveEntries, size_t reserveBytes) {
                while (!lru_.empty() &&
                       (lru_.size() + reserveEntries > maxEntries_ || totalCodeBytes_ + reserveBytes > maxCodeBytes_))
                    EvictOldestLocked();
            }

            static std::shared_ptr<const CompiledCode_> BuildCode(const Graph_& graph, Isa_ isa, EntryProfile_ profile) {
                try {
                    if (isa == Isa_::AVX512)
                        return std::make_shared<Code_<true>>(graph, profile);
                    return std::make_shared<Code_<false>>(graph, profile);
                } catch (const Xbyak::Error&) {
                    throw Unsupported_{"Native code allocation or emission failed"};
                }
            }

        public:
            static KernelCache_& Instance() {
                static KernelCache_ cache;
                return cache;
            }

            CacheStats_ Stats() {
                std::lock_guard<std::mutex> lock(mutex_);
                return {lru_.size(), totalCodeBytes_, maxEntries_, maxCodeBytes_, hits_, misses_, evictions_};
            }

            void Configure(size_t maxEntries, size_t maxCodeBytes) {
                std::lock_guard<std::mutex> lock(mutex_);
                maxEntries_ = maxEntries;
                maxCodeBytes_ = maxCodeBytes;
                TrimToBudgetLocked(0, 0);
            }

            void Clear(bool resetStats) {
                std::lock_guard<std::mutex> lock(mutex_);
                lru_.clear();
                index_.clear();
                totalCodeBytes_ = 0;
                demand_.fill(Demand_{});
                if (resetStats) {
                    hits_ = 0;
                    misses_ = 0;
                    evictions_ = 0;
                }
            }

            Kernel_ GetOrCompile(const Graph_& graph, Isa_ isa, EntryProfile_ profile, size_t adaptivePaths) {
                const std::uint64_t hash =
                    Mix64(Mix64(HashGraph(graph), static_cast<std::uint64_t>(isa)), static_cast<std::uint64_t>(profile));
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (auto existing = FindLocked(hash, isa, profile, graph)) {
                        ++hits_;
                        return existing->Kernel(existing, true);
                    }
                    if (adaptivePaths)
                        Admit(ReadyToCompileLocked(hash, graph.nodes_.size(), adaptivePaths), "Adaptive JIT: small uncached request");
                }
                const auto compileStart = std::chrono::steady_clock::now();
                auto compiled = BuildCode(graph, isa, profile);
                const double compileSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - compileStart).count();
                ExecutionTelemetry_::Instance().RecordCompile(compileSeconds);
                const size_t codeBytes = compiled->CodeBytes();
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (auto existing = FindLocked(hash, isa, profile, graph)) {
                        ++hits_;
                        return existing->Kernel(existing, true);
                    }
                    ++misses_;
                    if (maxEntries_ > 0 && codeBytes <= maxCodeBytes_) {
                        TrimToBudgetLocked(1, codeBytes);
                        lru_.push_front(Entry_{hash, isa, profile, codeBytes, graph, compiled});
                        index_.emplace(hash, lru_.begin());
                        totalCodeBytes_ += codeBytes;
                    }
                }
                return compiled->Kernel(compiled, false);
            }
        };

        unsigned CollectNonFiniteMask8(const std::vector<size_t>& slots, const Pack512_* space, size_t lanes) {
            unsigned mask = 0;
            for (const auto slot : slots)
                for (size_t l = 0; l < lanes; ++l)
                    if (!std::isfinite(space[slot][l]))
                        mask |= (1U << l);
            return mask;
        }

        unsigned CollectBadDenomMask8(const std::vector<size_t>& slots, const Pack512_* space, size_t lanes) {
            unsigned mask = 0;
            for (const auto slot : slots)
                for (size_t l = 0; l < lanes; ++l)
                    if (!std::isfinite(space[slot][l]) || space[slot][l] == 0.0)
                        mask |= (1U << l);
            return mask;
        }

        unsigned CollectBadDegreeMask8(const std::vector<size_t>& slots, const Pack512_* space, size_t lanes) {
            unsigned mask = 0;
            for (const auto slot : slots)
                for (size_t l = 0; l < lanes; ++l) {
                    const double v = space[slot][l];
                    const bool ok = v == 0.0 || v == 1.0 || (v >= EPSILON && v <= 1.0 - EPSILON);
                    if (!ok)
                        mask |= (1U << l);
                }
            return mask;
        }

        unsigned CollectLoopFailBits8(const Pack512_& pack, size_t lanes) {
            unsigned mask = 0;
            for (size_t l = 0; l < lanes; ++l) {
                std::uint64_t bits = 0;
                std::memcpy(&bits, &pack[l], sizeof(bits));
                if (bits != 0)
                    mask |= (1U << l);
            }
            return mask;
        }
        Kernel_ CompileImpl(const Graph_& graph, Isa_ isa, bool requireRuntimeSupport, EntryProfile_ profile, size_t adaptivePaths = 0) {
            const Isa_ resolved = isa == Isa_::AUTO ? ActiveIsa() : isa;
            if (requireRuntimeSupport) {
                Admit(resolved == Isa_::AVX512 ? HasAvx512() : HasAvx2(),
                      resolved == Isa_::AVX512 ? "AVX-512 unavailable" : "AVX2 unavailable");
            } else {
                Admit(resolved == Isa_::AVX2 || resolved == Isa_::AVX512, "Unsupported JIT ISA");
            }
            return KernelCache_::Instance().GetOrCompile(graph, resolved, profile, adaptivePaths);
        }
    } // namespace

    bool Available() { return HasAvx2(); }
    bool Avx512Available() { return HasAvx512(); }
    Isa_ ActiveIsa() { return ResolveConfiguredIsa(); }
    CacheStats_ KernelCacheStats() { return KernelCache_::Instance().Stats(); }
    void ConfigureKernelCache(size_t maxEntries, size_t maxCodeBytes) { KernelCache_::Instance().Configure(maxEntries, maxCodeBytes); }
    void ClearKernelCache(bool resetStats) { KernelCache_::Instance().Clear(resetStats); }

    void Kernel_::Validate(const Pack512_* space, size_t lanes) const {
        unsigned spots = CollectNonFiniteMask8(guards_->spots_, space, lanes);
        unsigned divisions = CollectBadDenomMask8(guards_->denominators_, space, lanes);
        unsigned badDegrees = CollectBadDegreeMask8(guards_->degrees_, space, lanes);
        if (loopFailOffset_ != NO_OPERAND) {
            spots |= CollectLoopFailBits8(space[loopFailOffset_], lanes);
            divisions |= CollectLoopFailBits8(space[loopFailOffset_ + 1], lanes);
            badDegrees |= CollectLoopFailBits8(space[loopFailOffset_ + 2], lanes);
        }
        const unsigned payoff = CollectNonFiniteMask8(outputs_, space, lanes);
        const unsigned failed = spots | divisions | badDegrees | payoff;
        if (failed) {
            const unsigned first = failed & (~failed + 1U);
            Admit(!(first & spots), "Non-finite model path");
            Admit(!(first & divisions), "Invalid division");
            Admit(!(first & badDegrees), "Branch near smoothing boundary");
            throw Unsupported_{"Non-finite JIT payoff"};
        }
    }

    DAL_JIT_TARGET_AVX2 void Kernel_::Validate(const Pack_* space, size_t lanes) const {
        const auto zero = _mm256_setzero_pd();
        auto spots = zero, divisions = zero;
        auto valid = _mm256_castsi256_pd(_mm256_set1_epi64x(-1));
        if (loopFailOffset_ != NO_OPERAND) {
            spots = _mm256_or_pd(spots, _mm256_load_pd(space[loopFailOffset_].data()));
            divisions = _mm256_or_pd(divisions, _mm256_load_pd(space[loopFailOffset_ + 1].data()));
            valid = _mm256_andnot_pd(_mm256_load_pd(space[loopFailOffset_ + 2].data()), valid);
        }
        for (const auto slot : guards_->spots_)
            spots = _mm256_or_pd(spots, NonFinite(_mm256_load_pd(space[slot].data())));
        for (const auto slot : guards_->denominators_) {
            const auto value = _mm256_load_pd(space[slot].data());
            const auto bad = _mm256_or_pd(NonFinite(value), _mm256_cmp_pd(value, zero, _CMP_EQ_OQ));
            divisions = _mm256_or_pd(divisions, bad);
        }
        for (const auto slot : guards_->degrees_) {
            const auto value = _mm256_load_pd(space[slot].data());
            const auto lower = _mm256_cmp_pd(value, _mm256_set1_pd(EPSILON), _CMP_GE_OQ);
            const auto upper = _mm256_cmp_pd(value, _mm256_set1_pd(1.0 - EPSILON), _CMP_LE_OQ);
            const auto atZero = _mm256_cmp_pd(value, zero, _CMP_EQ_OQ);
            const auto atOne = _mm256_cmp_pd(value, _mm256_set1_pd(1.0), _CMP_EQ_OQ);
            valid = _mm256_and_pd(valid, _mm256_or_pd(_mm256_or_pd(atZero, atOne), _mm256_and_pd(lower, upper)));
        }
        auto payoff = zero;
        for (const auto slot : outputs_)
            payoff = _mm256_or_pd(payoff, NonFinite(_mm256_load_pd(space[slot].data())));
        const auto invalid = _mm256_or_pd(payoff, _mm256_or_pd(spots, divisions));
        const unsigned failed = (~_mm256_movemask_pd(valid) | _mm256_movemask_pd(invalid)) & ((1U << lanes) - 1);
        if (failed) {
            // Preserve lane order and the first failing check within that lane.
            const unsigned first = failed & (~failed + 1U);
            Admit(!(first & _mm256_movemask_pd(spots)), "Non-finite model path");
            Admit(!(first & _mm256_movemask_pd(divisions)), "Invalid division");
            Admit(first & _mm256_movemask_pd(valid), "Branch near smoothing boundary");
            throw Unsupported_{"Non-finite JIT payoff"};
        }
    }

    Kernel_ Compile(const Graph_& graph, Isa_ isa, bool requireRuntimeSupport, EntryProfile_ profile) {
        return CompileImpl(graph, isa, requireRuntimeSupport, profile);
    }

    Kernel_ Compile(const Graph_& graph, Isa_ isa, bool requireRuntimeSupport) {
        return CompileImpl(graph, isa, requireRuntimeSupport, EntryProfile_::ALL);
    }

    Kernel_ Compile(const Graph_& graph) { return CompileImpl(graph, Isa_::AVX2, true, EntryProfile_::ALL); }

    Kernel_ CompileWide(const Graph_& graph, EntryProfile_ profile) { return CompileImpl(graph, Isa_::AUTO, true, profile); }
    Kernel_ CompileWide(const Graph_& graph) { return CompileImpl(graph, Isa_::AUTO, true, EntryProfile_::ALL); }
    Kernel_ CompileAdaptive(const Graph_& graph, size_t paths, EntryProfile_ profile) {
        return CompileImpl(graph, Isa_::AUTO, true, profile, paths);
    }
    Kernel_ CompileAdaptive(const Graph_& graph, size_t paths, bool forwardOnly) {
        return CompileImpl(graph, Isa_::AUTO, true, forwardOnly ? EntryProfile_::FORWARD_ALL : EntryProfile_::ALL, paths);
    }

    Kernel_ CompileForward(const Graph_& graph) { return CompileImpl(graph, Isa_::AVX2, true, EntryProfile_::FORWARD_ALL); }

    Kernel_ CompileForwardWide(const Graph_& graph) { return CompileImpl(graph, Isa_::AUTO, true, EntryProfile_::FORWARD_ALL); }
#else
    bool Available() { return false; }
    bool Avx512Available() { return false; }
    Isa_ ActiveIsa() { return Isa_::AVX2; }
    CacheStats_ KernelCacheStats() { return {}; }
    void ConfigureKernelCache(size_t, size_t) {}
    void ClearKernelCache(bool) {}
    void Kernel_::Validate(const Pack_*, size_t) const { throw Unsupported_{"Native JIT disabled"}; }
    void Kernel_::Validate(const Pack512_*, size_t) const { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ Compile(const Graph_&) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ Compile(const Graph_&, Isa_, bool) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ Compile(const Graph_&, Isa_, bool, EntryProfile_) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ CompileWide(const Graph_&) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ CompileWide(const Graph_&, EntryProfile_) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ CompileAdaptive(const Graph_&, size_t, bool) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ CompileAdaptive(const Graph_&, size_t, EntryProfile_) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ CompileForward(const Graph_&) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ CompileForwardWide(const Graph_&) { throw Unsupported_{"Native JIT disabled"}; }
#endif
} // namespace Dal::AAD::Jit
