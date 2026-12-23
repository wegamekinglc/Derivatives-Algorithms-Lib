#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <list>
#include <mutex>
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
#define DAL_JIT_ALWAYS_INLINE __forceinline
#else
#define DAL_JIT_TARGET_AVX2 __attribute__((target("avx2")))
#define DAL_JIT_ALWAYS_INLINE __attribute__((always_inline)) inline
#endif

namespace Dal::AAD::Jit {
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
        };

        CpuFeatures_ DetectCpuFeatures() {
            int info[4];
            __cpuid(info, 1);
            if ((info[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6)
                return {};
            const bool fma = (info[2] & 0x1000) != 0;
            __cpuidex(info, 7, 0);
            return {(info[1] & 0x20) != 0, fma};
        }

        const CpuFeatures_& Features() {
            static const CpuFeatures_ features = DetectCpuFeatures();
            return features;
        }

        bool HasAvx2() { return Features().avx2_; }
        bool HasFma() { return Features().fma_; }
#else
        bool HasAvx2() {
            static const bool supported = __builtin_cpu_supports("avx2");
            return supported;
        }

        bool HasFma() {
            static const bool supported = __builtin_cpu_supports("fma");
            return supported;
        }
#endif

        DAL_JIT_TARGET_AVX2 __m256d NonFinite(__m256d value) {
            const auto magnitude = _mm256_andnot_pd(_mm256_set1_pd(-0.0), value);
            return _mm256_cmp_pd(magnitude, _mm256_set1_pd(std::numeric_limits<double>::infinity()), _CMP_NLT_UQ);
        }

        struct Lookup2DRuntime_ {
            size_t baseSlot_ = 0;
            size_t adjBaseSlot_ = 0;
            size_t rows_ = 0;
            size_t cols_ = 0;
            std::vector<double> xs_;
            std::vector<double> invDx_;
            std::vector<double> ts_;
            std::vector<double> invDt_;
            bool uniformX_ = false;
            bool uniformT_ = false;
            double x0_ = 0.0;
            double invUniformDx_ = 0.0;
            double t0_ = 0.0;
            double invUniformDt_ = 0.0;

            static void DetectUniform(const std::vector<double>& grid, bool* uniform, double* g0, double* invStep) {
                if (grid.size() < 2)
                    return;
                const double step = (grid.back() - grid.front()) / static_cast<double>(grid.size() - 1);
                bool ok = step > 0.0;
                for (size_t i = 1; ok && i < grid.size(); ++i)
                    ok = std::abs((grid[i] - grid[i - 1]) - step) <= 1e-11 * std::max(1.0, std::abs(step));
                if (ok) {
                    *uniform = true;
                    *g0 = grid.front();
                    *invStep = 1.0 / step;
                }
            }

            static Lookup2DRuntime_ Build(const Table2D_& t) {
                Lookup2DRuntime_ rt;
                rt.baseSlot_ = t.baseSlot_;
                rt.rows_ = t.rows_;
                rt.cols_ = t.cols_;
                rt.xs_ = t.xs_;
                rt.ts_ = t.ts_;
                rt.invDx_.resize(t.rows_ > 1 ? t.rows_ - 1 : 0);
                for (size_t i = 0; i + 1 < t.rows_; ++i)
                    rt.invDx_[i] = 1.0 / (t.xs_[i + 1] - t.xs_[i]);
                rt.invDt_.resize(t.cols_ > 1 ? t.cols_ - 1 : 0);
                for (size_t j = 0; j + 1 < t.cols_; ++j)
                    rt.invDt_[j] = 1.0 / (t.ts_[j + 1] - t.ts_[j]);
                DetectUniform(t.xs_, &rt.uniformX_, &rt.x0_, &rt.invUniformDx_);
                DetectUniform(t.ts_, &rt.uniformT_, &rt.t0_, &rt.invUniformDt_);
                return rt;
            }
        };

        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE bool IsFiniteVex(double v) noexcept { return (v - v) == 0.0; }

        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE size_t
        FindLowerUniformVex(const double* grid, size_t n, double value, double g0, double invStep) noexcept {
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

        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE size_t FindLowerBinaryVex(const double* grid, size_t n, double value) noexcept {
            size_t lo = 0, hi = n - 1;
            while (lo + 1 < hi) {
                const size_t mid = (lo + hi) >> 1;
                const bool goRight = grid[mid] <= value;
                lo = goRight ? mid : lo;
                hi = goRight ? hi : mid;
            }
            return lo;
        }

        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE size_t
        FindLowerVex(const double* grid, size_t n, double value, bool uniform, double g0, double invStep) noexcept {
            return uniform ? FindLowerUniformVex(grid, n, value, g0, invStep) : FindLowerBinaryVex(grid, n, value);
        }

        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE void
        ResolveTimeBracketVex(const Lookup2DRuntime_& rt, double t, size_t* loCol, size_t* hiCol, double* wt) noexcept {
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
            const size_t lo = FindLowerVex(ts, cols, t, rt.uniformT_, rt.t0_, rt.invUniformDt_);
            *loCol = lo;
            *hiCol = lo + 1;
            *wt = (t - ts[lo]) * rt.invDt_[lo];
        }

        template <bool SameCol_>
        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE double
        RowVolVex(const Pack_* outerSpace, size_t base, size_t cols, size_t loCol, double wt, size_t r, size_t lane) noexcept {
            const size_t idx = base + r * cols + loCol;
            const double v0 = outerSpace[idx][lane];
            if constexpr (SameCol_)
                return v0;
            return v0 + wt * (outerSpace[idx + 1][lane] - v0);
        }

        template <bool SameCol_>
        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE void EvalLookup2DForwardImpl(const Lookup2DRuntime_* rt,
                                                                               const Pack_* outerSpace,
                                                                               const double* xPack,
                                                                               size_t loCol,
                                                                               double wt,
                                                                               double* outPack) noexcept {
            const size_t rows = rt->rows_;
            const size_t cols = rt->cols_;
            const size_t base = rt->baseSlot_;
            const double* xs = rt->xs_.data();
            const double* invDx = rt->invDx_.data();
            const bool uniformX = rt->uniformX_;
            const double x0 = rt->x0_, invUniformDx = rt->invUniformDx_;
            const double xMin = xs[0], xMax = xs[rows - 1];
            for (size_t lane = 0; lane < 4; ++lane) {
                const double x = xPack[lane];
                if (!IsFiniteVex(x)) {
                    outPack[lane] = std::numeric_limits<double>::quiet_NaN();
                    continue;
                }
                if (rows == 1 || x <= xMin) {
                    outPack[lane] = RowVolVex<SameCol_>(outerSpace, base, cols, loCol, wt, 0, lane);
                    continue;
                }
                if (x >= xMax) {
                    outPack[lane] = RowVolVex<SameCol_>(outerSpace, base, cols, loCol, wt, rows - 1, lane);
                    continue;
                }
                const size_t lo = FindLowerVex(xs, rows, x, uniformX, x0, invUniformDx);
                const double wx = (x - xs[lo]) * invDx[lo];
                const double v0 = RowVolVex<SameCol_>(outerSpace, base, cols, loCol, wt, lo, lane);
                const double v1 = RowVolVex<SameCol_>(outerSpace, base, cols, loCol, wt, lo + 1, lane);
                outPack[lane] = v0 + wx * (v1 - v0);
            }
        }

        DAL_JIT_TARGET_AVX2 void EvalLookup2DForward(const Lookup2DRuntime_* rt,
                                                     const Pack_* outerSpace,
                                                     const double* xPack,
                                                     const double* tPack,
                                                     double* outPack) noexcept {
            size_t loCol = 0, hiCol = 0;
            double wt = 0.0;
            ResolveTimeBracketVex(*rt, tPack[0], &loCol, &hiCol, &wt);
            if (loCol == hiCol)
                EvalLookup2DForwardImpl<true>(rt, outerSpace, xPack, loCol, wt, outPack);
            else
                EvalLookup2DForwardImpl<false>(rt, outerSpace, xPack, loCol, wt, outPack);
        }

        template <bool SameCol_>
        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE void AddRowAdjVex(Pack_* outerSpace,
                                                                    size_t adjBase,
                                                                    size_t cols,
                                                                    size_t loCol,
                                                                    double oneMinusWt,
                                                                    double wt,
                                                                    size_t r,
                                                                    size_t lane,
                                                                    double delta) noexcept {
            const size_t idx = adjBase + r * cols + loCol;
            if constexpr (SameCol_) {
                outerSpace[idx][lane] += delta;
            } else {
                outerSpace[idx][lane] += delta * oneMinusWt;
                outerSpace[idx + 1][lane] += delta * wt;
            }
        }

        template <bool SameCol_>
        DAL_JIT_TARGET_AVX2 DAL_JIT_ALWAYS_INLINE void EvalLookup2DReverseImpl(const Lookup2DRuntime_* rt,
                                                                               Pack_* outerSpace,
                                                                               const double* xPack,
                                                                               const double* adjOutPack,
                                                                               size_t loCol,
                                                                               double wt,
                                                                               double* adjXPack) noexcept {
            const size_t rows = rt->rows_;
            const size_t cols = rt->cols_;
            const size_t base = rt->baseSlot_;
            const size_t adjBase = rt->adjBaseSlot_;
            const double* xs = rt->xs_.data();
            const double* invDx = rt->invDx_.data();
            const bool uniformX = rt->uniformX_;
            const double x0 = rt->x0_, invUniformDx = rt->invUniformDx_;
            const double xMin = xs[0], xMax = xs[rows - 1];
            const double oneMinusWt = 1.0 - wt;
            for (size_t lane = 0; lane < 4; ++lane) {
                const double adj = adjOutPack[lane];
                if (adj == 0.0) {
                    adjXPack[lane] = 0.0;
                    continue;
                }
                const double x = xPack[lane];
                if (!IsFiniteVex(x)) {
                    adjXPack[lane] = 0.0;
                    continue;
                }
                if (rows == 1 || x <= xMin) {
                    adjXPack[lane] = 0.0;
                    AddRowAdjVex<SameCol_>(outerSpace, adjBase, cols, loCol, oneMinusWt, wt, 0, lane, adj);
                    continue;
                }
                if (x >= xMax) {
                    adjXPack[lane] = 0.0;
                    AddRowAdjVex<SameCol_>(outerSpace, adjBase, cols, loCol, oneMinusWt, wt, rows - 1, lane, adj);
                    continue;
                }
                const size_t lo = FindLowerVex(xs, rows, x, uniformX, x0, invUniformDx);
                const double wx = (x - xs[lo]) * invDx[lo];
                const double v0 = RowVolVex<SameCol_>(outerSpace, base, cols, loCol, wt, lo, lane);
                const double v1 = RowVolVex<SameCol_>(outerSpace, base, cols, loCol, wt, lo + 1, lane);
                adjXPack[lane] = adj * (v1 - v0) * invDx[lo];
                AddRowAdjVex<SameCol_>(outerSpace, adjBase, cols, loCol, oneMinusWt, wt, lo, lane, adj * (1.0 - wx));
                AddRowAdjVex<SameCol_>(outerSpace, adjBase, cols, loCol, oneMinusWt, wt, lo + 1, lane, adj * wx);
            }
        }

        DAL_JIT_TARGET_AVX2 void EvalLookup2DReverse(const Lookup2DRuntime_* rt,
                                                     Pack_* outerSpace,
                                                     const double* xPack,
                                                     const double* tPack,
                                                     const double* adjOutPack,
                                                     double* adjXPack) noexcept {
            const double a0 = adjOutPack[0], a1 = adjOutPack[1], a2 = adjOutPack[2], a3 = adjOutPack[3];
            if (a0 == 0.0 && a1 == 0.0 && a2 == 0.0 && a3 == 0.0) {
                adjXPack[0] = 0.0;
                adjXPack[1] = 0.0;
                adjXPack[2] = 0.0;
                adjXPack[3] = 0.0;
                return;
            }
            size_t loCol = 0, hiCol = 0;
            double wt = 0.0;
            ResolveTimeBracketVex(*rt, tPack[0], &loCol, &hiCol, &wt);
            if (loCol == hiCol)
                EvalLookup2DReverseImpl<true>(rt, outerSpace, xPack, adjOutPack, loCol, wt, adjXPack);
            else
                EvalLookup2DReverseImpl<false>(rt, outerSpace, xPack, adjOutPack, loCol, wt, adjXPack);
        }

        // Fast-path AVX2+FMA math stubs clobber only YMM0..YMM5 and RAX; YMM6..YMM15 stay live across calls.
        class VectorMathStubs_ final : private Xbyak::CodeGenerator {
            size_t expOffset_ = 0;
            size_t logOffset_ = 0;
            size_t ncdfOffset_ = 0;
            size_t npdfOffset_ = 0;
            size_t erfcOffset_ = 0;
            size_t powOffset_ = 0;
            Xbyak::Label expLabel_;
            Xbyak::Label logLabel_;
            Xbyak::Label ncdfLabel_;

            void EmitVec4(Xbyak::Label* label, std::uint64_t bits) {
                align(32);
                L(*label);
                dq(bits);
                dq(bits);
                dq(bits);
                dq(bits);
            }

            void EmitVec4Double(Xbyak::Label* label, double value) {
                std::uint64_t bits;
                std::memcpy(&bits, &value, sizeof(bits));
                EmitVec4(label, bits);
            }

            void EmitSlowFallback(Op_ op) {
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

            void EmitSlowBinaryFallback(Op_ op) {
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

            void EmitExp(bool fma) {
                align(32);
                expOffset_ = getSize();
                L(expLabel_);
                endbr64();
                if (!fma) {
                    EmitSlowFallback(Op_::EXP);
                    return;
                }
                Xbyak::Label slow;
                Xbyak::Label cAbsMask, cMax, cInvLn2, cShift, cLn2Hi, cLn2Lo, cOne;
                Xbyak::Label c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13;

                vandpd(ymm1, ymm0, ptr[rip + cAbsMask]);
                vcmppd(ymm1, ymm1, ptr[rip + cMax], _CMP_LE_OQ);
                vmovmskpd(eax, ymm1);
                cmp(eax, 15);
                jne(slow, T_NEAR);

                vmovapd(ymm1, ptr[rip + cShift]);
                vfmadd231pd(ymm1, ymm0, ptr[rip + cInvLn2]);
                vpsllq(ymm5, ymm1, 52);
                vsubpd(ymm1, ymm1, ptr[rip + cShift]);
                vfnmadd231pd(ymm0, ymm1, ptr[rip + cLn2Hi]);
                vfnmadd231pd(ymm0, ymm1, ptr[rip + cLn2Lo]);

                vmulpd(ymm1, ymm0, ymm0);
                vmovapd(ymm2, ptr[rip + c12]);
                vmovapd(ymm3, ptr[rip + c13]);
                vfmadd213pd(ymm2, ymm1, ptr[rip + c10]);
                vfmadd213pd(ymm3, ymm1, ptr[rip + c11]);
                vfmadd213pd(ymm2, ymm1, ptr[rip + c8]);
                vfmadd213pd(ymm3, ymm1, ptr[rip + c9]);
                vfmadd213pd(ymm2, ymm1, ptr[rip + c6]);
                vfmadd213pd(ymm3, ymm1, ptr[rip + c7]);
                vfmadd213pd(ymm2, ymm1, ptr[rip + c4]);
                vfmadd213pd(ymm3, ymm1, ptr[rip + c5]);
                vfmadd213pd(ymm2, ymm1, ptr[rip + c2]);
                vfmadd213pd(ymm3, ymm1, ptr[rip + c3]);
                vfmadd231pd(ymm2, ymm3, ymm0);
                vfmadd213pd(ymm2, ymm1, ymm0);
                vaddpd(ymm0, ymm2, ptr[rip + cOne]);
                vmulpd(ymm0, ymm0, ymm5);
                ret();

                L(slow);
                EmitSlowFallback(Op_::EXP);

                EmitVec4(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVec4Double(&cMax, 700.0);
                EmitVec4Double(&cInvLn2, 1.44269504088896340736);
                EmitVec4Double(&cShift, 6755399441056767.0);
                EmitVec4Double(&cLn2Hi, 0x1.62e42fefa39efp-1);
                EmitVec4Double(&cLn2Lo, 0x1.abc9e3b39803fp-56);
                EmitVec4Double(&cOne, 1.0);
                EmitVec4Double(&c2, 1.0 / 2.0);
                EmitVec4Double(&c3, 1.0 / 6.0);
                EmitVec4Double(&c4, 1.0 / 24.0);
                EmitVec4Double(&c5, 1.0 / 120.0);
                EmitVec4Double(&c6, 1.0 / 720.0);
                EmitVec4Double(&c7, 1.0 / 5040.0);
                EmitVec4Double(&c8, 1.0 / 40320.0);
                EmitVec4Double(&c9, 1.0 / 362880.0);
                EmitVec4Double(&c10, 1.0 / 3628800.0);
                EmitVec4Double(&c11, 1.0 / 39916800.0);
                EmitVec4Double(&c12, 1.0 / 479001600.0);
                EmitVec4Double(&c13, 1.0 / 6227020800.0);
            }

            void EmitLog(bool fma) {
                align(32);
                logOffset_ = getSize();
                L(logLabel_);
                endbr64();
                if (!fma) {
                    EmitSlowFallback(Op_::LOG);
                    return;
                }
                Xbyak::Label slow;
                Xbyak::Label cDblMin, cDblMax, cAdd, cTwo52, cBiasF, cMantMask, cOffset, cOne, cLn2Hi, cLn2Lo;
                Xbyak::Label c3, c5, c7, c9, c11, c13, c15, c17, c19;

                vcmppd(ymm1, ymm0, ptr[rip + cDblMin], _CMP_GE_OQ);
                vcmppd(ymm2, ymm0, ptr[rip + cDblMax], _CMP_LE_OQ);
                vandpd(ymm1, ymm1, ymm2);
                vmovmskpd(eax, ymm1);
                cmp(eax, 15);
                jne(slow, T_NEAR);

                vpaddq(ymm1, ymm0, ptr[rip + cAdd]);
                vpsrlq(ymm5, ymm1, 52);
                vpor(ymm5, ymm5, ptr[rip + cTwo52]);
                vsubpd(ymm5, ymm5, ptr[rip + cBiasF]);
                vpand(ymm1, ymm1, ptr[rip + cMantMask]);
                vpaddq(ymm1, ymm1, ptr[rip + cOffset]);
                vsubpd(ymm2, ymm1, ptr[rip + cOne]);
                vaddpd(ymm1, ymm1, ptr[rip + cOne]);
                vdivpd(ymm0, ymm2, ymm1);
                vmulpd(ymm1, ymm0, ymm0);
                vmulpd(ymm4, ymm1, ymm1);

                vmovapd(ymm2, ptr[rip + c19]);
                vmovapd(ymm3, ptr[rip + c17]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + c15]);
                vfmadd213pd(ymm3, ymm4, ptr[rip + c13]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + c11]);
                vfmadd213pd(ymm3, ymm4, ptr[rip + c9]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + c7]);
                vfmadd213pd(ymm3, ymm4, ptr[rip + c5]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + c3]);
                vfmadd231pd(ymm2, ymm3, ymm1);

                vmulpd(ymm1, ymm0, ymm1);
                vmulpd(ymm2, ymm1, ymm2);
                vfmadd231pd(ymm2, ymm5, ptr[rip + cLn2Lo]);
                vaddpd(ymm0, ymm0, ymm0);
                vaddpd(ymm0, ymm0, ymm2);
                vfmadd231pd(ymm0, ymm5, ptr[rip + cLn2Hi]);
                ret();

                L(slow);
                EmitSlowFallback(Op_::LOG);

                EmitVec4Double(&cDblMin, std::numeric_limits<double>::min());
                EmitVec4Double(&cDblMax, std::numeric_limits<double>::max());
                EmitVec4(&cAdd, 0x00095f619980c433ULL);
                EmitVec4(&cTwo52, 0x4330000000000000ULL);
                EmitVec4Double(&cBiasF, 4503599627371519.0);
                EmitVec4(&cMantMask, 0x000fffffffffffffULL);
                EmitVec4(&cOffset, 0x3fe6a09e667f3bcdULL);
                EmitVec4Double(&cOne, 1.0);
                EmitVec4Double(&cLn2Hi, 0x1.62e42fefa39efp-1);
                EmitVec4Double(&cLn2Lo, 0x1.abc9e3b39803fp-56);
                EmitVec4Double(&c3, 2.0 / 3.0);
                EmitVec4Double(&c5, 2.0 / 5.0);
                EmitVec4Double(&c7, 2.0 / 7.0);
                EmitVec4Double(&c9, 2.0 / 9.0);
                EmitVec4Double(&c11, 2.0 / 11.0);
                EmitVec4Double(&c13, 2.0 / 13.0);
                EmitVec4Double(&c15, 2.0 / 15.0);
                EmitVec4Double(&c17, 2.0 / 17.0);
                EmitVec4Double(&c19, 2.0 / 19.0);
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

                vandpd(ymm1, ymm0, ptr[rip + cAbsMask]);
                vcmppd(ymm2, ymm1, ptr[rip + cMax], _CMP_LE_OQ);
                vmovmskpd(eax, ymm2);
                cmp(eax, 15);
                jne(slow, T_NEAR);

                // On entry rsp % 16 == 8; reserve 72B (16B aligned) to hold x and z across call(expLabel_).
                sub(rsp, 72);
                vmovupd(ptr[rsp], ymm0);
                vmovupd(ptr[rsp + 32], ymm1);
                vmulpd(ymm0, ymm1, ymm1);
                vmulpd(ymm0, ymm0, ptr[rip + cNegHalf]);
                call(expLabel_);

                vmovupd(ymm4, ptr[rsp + 32]);
                vmovapd(ymm1, ptr[rip + p6]);
                vmovapd(ymm2, ptr[rip + q7]);
                vfmadd213pd(ymm1, ymm4, ptr[rip + p5]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + q6]);
                vfmadd213pd(ymm1, ymm4, ptr[rip + p4]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + q5]);
                vfmadd213pd(ymm1, ymm4, ptr[rip + p3]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + q4]);
                vfmadd213pd(ymm1, ymm4, ptr[rip + p2]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + q3]);
                vfmadd213pd(ymm1, ymm4, ptr[rip + p1]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + q2]);
                vfmadd213pd(ymm1, ymm4, ptr[rip + p0]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + q1]);
                vfmadd213pd(ymm2, ymm4, ptr[rip + q0]);

                vdivpd(ymm1, ymm1, ymm2);
                vmulpd(ymm1, ymm1, ymm0);
                vmovapd(ymm2, ptr[rip + cOne]);
                vsubpd(ymm2, ymm2, ymm1);
                vmovupd(ymm3, ptr[rsp]);
                vxorpd(ymm4, ymm4, ymm4);
                vcmppd(ymm3, ymm3, ymm4, _CMP_GE_OQ);
                vblendvpd(ymm0, ymm1, ymm2, ymm3);
                add(rsp, 72);
                ret();

                L(slow);
                EmitSlowFallback(Op_::NCDF);

                EmitVec4(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVec4Double(&cMax, 7.0710678118654755);
                EmitVec4Double(&cNegHalf, -0.5);
                EmitVec4Double(&cOne, 1.0);
                // Hart (1968) 5666 rational approximation for NCDF(-|x|).
                EmitVec4Double(&p0, 220.2068679123761);
                EmitVec4Double(&p1, 221.2135961699311);
                EmitVec4Double(&p2, 112.0792914978709);
                EmitVec4Double(&p3, 33.91286607838300);
                EmitVec4Double(&p4, 6.373962203531650);
                EmitVec4Double(&p5, 0.7003830644436881);
                EmitVec4Double(&p6, 0.03526249659989109);
                EmitVec4Double(&q0, 440.4137358247522);
                EmitVec4Double(&q1, 793.8265125199484);
                EmitVec4Double(&q2, 637.3336333788311);
                EmitVec4Double(&q3, 296.5642487796737);
                EmitVec4Double(&q4, 86.78073220294608);
                EmitVec4Double(&q5, 16.06417757920695);
                EmitVec4Double(&q6, 1.755667163182642);
                EmitVec4Double(&q7, 0.08838834764831844);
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
                vcmppd(ymm3, ymm0, ymm0, _CMP_ORD_Q);
                vmovmskpd(eax, ymm3);
                cmp(eax, 15);
                jne(slow, T_NEAR);

                vandpd(ymm1, ymm0, ptr[rip + cAbsMask]);
                vcmppd(ymm2, ymm1, ptr[rip + cTen], _CMP_LE_OQ);
                vandpd(ymm0, ymm0, ymm2);
                sub(rsp, 40);
                vmovupd(ptr[rsp], ymm2);
                vmulpd(ymm0, ymm0, ymm0);
                vmulpd(ymm0, ymm0, ptr[rip + cNegHalf]);
                call(expLabel_);
                vmulpd(ymm0, ymm0, ptr[rip + cInvSqrt2Pi]);
                vmovupd(ymm2, ptr[rsp]);
                vandpd(ymm0, ymm0, ymm2);
                add(rsp, 40);
                ret();

                L(slow);
                EmitSlowFallback(Op_::NPDF);

                EmitVec4(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVec4Double(&cTen, 10.0);
                EmitVec4Double(&cNegHalf, -0.5);
                EmitVec4Double(&cInvSqrt2Pi, 1.0 / M_SQRT_2_PI);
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
                vandpd(ymm1, ymm0, ptr[rip + cAbsMask]);
                vcmppd(ymm1, ymm1, ptr[rip + cMax], _CMP_LE_OQ);
                vmovmskpd(eax, ymm1);
                cmp(eax, 15);
                jne(slow, T_NEAR);

                sub(rsp, 8);
                vmulpd(ymm0, ymm0, ptr[rip + cNegSqrt2]);
                call(ncdfLabel_);
                vaddpd(ymm0, ymm0, ymm0);
                add(rsp, 8);
                ret();

                L(slow);
                EmitSlowFallback(Op_::ERFC);

                EmitVec4(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVec4Double(&cMax, 5.0);
                EmitVec4Double(&cNegSqrt2, -M_SQRT_2);
            }

            void EmitPow(bool fma) {
                align(32);
                powOffset_ = getSize();
                endbr64();
                if (!fma) {
                    EmitSlowBinaryFallback(Op_::POW);
                    return;
                }
                Xbyak::Label slow, cAbsMask, cDblMin, cDblMax;
                vcmppd(ymm2, ymm0, ptr[rip + cDblMin], _CMP_GE_OQ);
                vcmppd(ymm3, ymm0, ptr[rip + cDblMax], _CMP_LE_OQ);
                vandpd(ymm2, ymm2, ymm3);
                vandpd(ymm3, ymm1, ptr[rip + cAbsMask]);
                vcmppd(ymm3, ymm3, ptr[rip + cDblMax], _CMP_LE_OQ);
                vandpd(ymm2, ymm2, ymm3);
                vmovmskpd(eax, ymm2);
                cmp(eax, 15);
                jne(slow, T_NEAR);

                sub(rsp, 40);
                vmovupd(ptr[rsp], ymm1);
                call(logLabel_);
                vmovupd(ymm1, ptr[rsp]);
                vmulpd(ymm0, ymm0, ymm1);
                call(expLabel_);
                add(rsp, 40);
                ret();

                L(slow);
                EmitSlowBinaryFallback(Op_::POW);

                EmitVec4(&cAbsMask, 0x7fffffffffffffffULL);
                EmitVec4Double(&cDblMin, std::numeric_limits<double>::min());
                EmitVec4Double(&cDblMax, std::numeric_limits<double>::max());
            }

        public:
            VectorMathStubs_() : CodeGenerator(16384, Xbyak::DontSetProtectRWE) {
                const bool fma = HasFma();
                EmitExp(fma);
                EmitLog(fma);
                EmitNcdf(fma);
                EmitNpdf(fma);
                EmitErfc(fma);
                EmitPow(fma);
                ready();
                setProtectModeRE();
            }

            [[nodiscard]] std::uintptr_t Address(Op_ op) const {
                const auto base = reinterpret_cast<std::uintptr_t>(getCode<const std::uint8_t*>());
                switch (op) {
                case Op_::EXP:
                    return base + expOffset_;
                case Op_::LOG:
                    return base + logOffset_;
                case Op_::NCDF:
                    return base + ncdfOffset_;
                case Op_::NPDF:
                    return base + npdfOffset_;
                case Op_::ERFC:
                    return base + erfcOffset_;
                case Op_::POW:
                    return base + powOffset_;
                default:
                    throw Unsupported_{"Unsupported JIT math stub"};
                }
            }
        };

        std::uintptr_t FastMathAddress(Op_ op) {
            static const VectorMathStubs_ stubs;
            return stubs.Address(op);
        }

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

        class Simplifier_;
        Graph_ Simplify(const Graph_& raw, size_t marketInputs = NO_OPERAND, bool hoistMarketDiv = true);

        class Simplifier_ {
            const Graph_& raw_;
            size_t marketInputs_;
            bool hoistMarketDiv_;
            Graph_ out_;
            std::vector<size_t> remap_;
            std::vector<size_t> bodyRemap_;
            std::vector<bool> isConst_;
            std::vector<double> constVal_;
            std::vector<bool> isActive_;
            std::vector<bool> isMarket_;
            std::vector<bool> isBoundedFinite_;
            std::vector<bool> degreeGuarded_;
            std::unordered_map<std::uint64_t, size_t> constMap_;
            std::unordered_map<std::uint64_t, size_t> passiveCse_;

            static std::uint64_t PassiveKey(Op_ op, size_t l, size_t r, size_t t) {
                if (IsCommutativeOp(op) && l > r)
                    std::swap(l, r);
                const std::uint64_t lhs = static_cast<std::uint64_t>(l);
                const std::uint64_t rhs = r == NO_OPERAND ? 0xFFFFULL : static_cast<std::uint64_t>(r);
                const std::uint64_t thd = t == NO_OPERAND ? 0xFFFFULL : static_cast<std::uint64_t>(t);
                return (static_cast<std::uint64_t>(op) << 48) | (lhs << 32) | (rhs << 16) | thd;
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

            size_t AppendNode(Op_ op, size_t l, size_t r, size_t t, bool active, bool bounded) {
                const size_t slot = out_.Push({op, l, r, 0.0, t}).slot_;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(active);
                const bool market = isMarket_[l] && (r == NO_OPERAND || isMarket_[r]) && (t == NO_OPERAND || isMarket_[t]);
                isMarket_.push_back(market);
                isBoundedFinite_.push_back(bounded);
                return slot;
            }

            size_t EmitNode(Op_ op, size_t l, size_t r, size_t t, bool active, bool bounded) {
                if (active)
                    return AppendNode(op, l, r, t, true, bounded);
                const std::uint64_t key = PassiveKey(op, l, r, t);
                const auto it = passiveCse_.find(key);
                if (it != passiveCse_.end()) {
                    if (bounded)
                        isBoundedFinite_[it->second] = true;
                    return it->second;
                }
                const size_t slot = AppendNode(op, l, r, t, false, bounded);
                passiveCse_.emplace(key, slot);
                return slot;
            }

            [[nodiscard]] bool IsZero(size_t s) const { return isConst_[s] && constVal_[s] == 0.0 && !std::signbit(constVal_[s]); }
            [[nodiscard]] bool IsOne(size_t s) const { return isConst_[s] && constVal_[s] == 1.0; }
            [[nodiscard]] bool IsBoundedZeroPair(size_t a, size_t b) const { return IsZero(a) && isBoundedFinite_[b]; }

            size_t TryFold(Op_ op, size_t l, size_t r, bool unary) {
                if (IsMaskOp(op) || !isConst_[l] || (!unary && !isConst_[r]))
                    return NO_OPERAND;
                const double folded = FoldConstant(op, constVal_[l], unary ? 0.0 : constVal_[r]);
                return std::isfinite(folded) ? PushConst(folded) : NO_OPERAND;
            }

            size_t TrySimplifyAddSub(Op_ op, size_t l, size_t r) const {
                if (op == Op_::ADD && IsZero(l))
                    return r;
                if ((op == Op_::ADD || op == Op_::SUB) && IsZero(r))
                    return l;
                return NO_OPERAND;
            }

            size_t TrySimplifyMul(size_t l, size_t r) {
                if (IsOne(l))
                    return r;
                if (IsOne(r))
                    return l;
                if (IsBoundedZeroPair(l, r) || IsBoundedZeroPair(r, l))
                    return PushConst(0.0);
                return NO_OPERAND;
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

            size_t TrySimplifyPow(size_t l, size_t r) {
                if (IsOne(r))
                    return l;
                if (isConst_[r] && constVal_[r] == 2.0)
                    return EmitNode(Op_::MUL, l, l, NO_OPERAND, isActive_[l], false);
                return NO_OPERAND;
            }

            size_t TrySimplifyAlgebraic(Op_ op, size_t l, size_t r) {
                if (op == Op_::ADD || op == Op_::SUB)
                    return TrySimplifyAddSub(op, l, r);
                if (op == Op_::MUL)
                    return TrySimplifyMul(l, r);
                if (op == Op_::DIV)
                    return TrySimplifyDiv(l, r);
                if (op == Op_::POW)
                    return TrySimplifyPow(l, r);
                return NO_OPERAND;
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
                if (const size_t reduced = TrySimplifyAlgebraic(node.op_, l, r); reduced != NO_OPERAND)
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

            size_t SimplifyLoopBody(size_t rawBodyId) {
                Admit(rawBodyId < raw_.loopBodies_.size(), "Invalid JIT loop body");
                if (bodyRemap_[rawBodyId] != NO_OPERAND)
                    return bodyRemap_[rawBodyId];
                const auto& rawBody = *raw_.loopBodies_[rawBodyId];
                LoopBody_ simplified{rawBody.invariants_, rawBody.carries_, rawBody.stepParams_, rawBody.stepNormals_,
                                     Simplify(rawBody.body_, rawBody.invariants_, false), rawBody.stepInputs_};
                const size_t outId = out_.loopBodies_.size();
                out_.loopBodies_.push_back(std::make_shared<const LoopBody_>(std::move(simplified)));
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
                const bool invActive = RemapSlotVector(rawCall.invariants_, i, &mapped.invariants_);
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
                const size_t slot = out_.Push({Op_::PARAM, node.left_, NO_OPERAND, 0.0}).slot_;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(false);
                isMarket_.push_back(true);
                isBoundedFinite_.push_back(false);
                return slot;
            }

            size_t SimplifyLookup2D(size_t i, const Node_& node) {
                Admit(node.left_ < i && node.right_ < i && node.third_ < raw_.tables_.size(), "Invalid JIT table lookup");
                const size_t x = remap_[node.left_];
                const size_t t = remap_[node.right_];
                const size_t slot = out_.Push({Op_::LOOKUP2D, x, t, 0.0, node.third_}).slot_;
                isConst_.push_back(false);
                constVal_.push_back(0.0);
                isActive_.push_back(true);
                isMarket_.push_back(false);
                isBoundedFinite_.push_back(false);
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
            explicit Simplifier_(const Graph_& raw, size_t marketInputs, bool hoistMarketDiv)
                : raw_(raw), marketInputs_(marketInputs == NO_OPERAND ? raw.active_ : marketInputs), hoistMarketDiv_(hoistMarketDiv),
                  out_{raw.active_, raw.normals_, raw.passiveParams_}, remap_(raw.Slots(), NO_OPERAND),
                  bodyRemap_(raw.loopBodies_.size(), NO_OPERAND), isConst_(raw.Inputs(), false), constVal_(raw.Inputs(), 0.0),
                  isActive_(raw.Inputs(), false), isMarket_(raw.Inputs(), false), isBoundedFinite_(raw.Inputs(), false),
                  degreeGuarded_(raw.Slots(), false) {
                const size_t rawSlots = raw_.Slots();
                Admit(rawSlots <= MAX_SLOTS, "Invalid JIT graph");
                ValidateOutputs(rawSlots);
                out_.tables_ = raw_.tables_;
                out_.nodes_.reserve(raw_.nodes_.size());
                constMap_.reserve(64);
                passiveCse_.reserve(raw_.nodes_.size() + 16);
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

        Graph_ Simplify(const Graph_& raw, size_t marketInputs, bool hoistMarketDiv) {
            return Simplifier_(raw, marketInputs, hoistMarketDiv).Run();
        }

        // Logical slots are stable cache keys. Only values read by reverse or by the caller survive the forward sweep.
        struct Primals_ {
            static constexpr std::uint8_t NO_REG = 255;
            static constexpr std::uint8_t FREG_BASE = 6;
            static constexpr std::uint8_t FREG_COUNT = 10;

            struct Use_ {
                bool active_ = false, varies_ = false, reverse_ = false, callerPinned_ = false;
            };
            std::vector<Use_> use_;
            std::vector<Slot_> address_, market_, path_, fusedMul_;
            std::vector<bool> fusedSkipped_;
            std::vector<std::uint8_t> freg_;
            size_t count_;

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

            void Bind(const Graph_& g, const Node_& node, size_t i) {
                if (node.op_ == Op_::CONSTANT || node.op_ == Op_::PARAM || BindLoopNode(g, node, i))
                    return;
                use_[i].varies_ = Varies(node.left_) || Varies(node.right_) || Varies(node.third_);
                use_[i].active_ = NodeActive(node);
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
                if (freg_[arg] != NO_REG)
                    freeRegs->push_back(freg_[arg]);
                else if (address_[arg] != NO_SLOT)
                    available->push_back(address_[arg]);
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

            void AssignPath(const Graph_& g, const Slots_& last, Slots_* available, std::vector<std::uint8_t>* freeRegs) {
                const auto first = g.Inputs();
                const auto end = g.Slots();
                for (size_t pos = 0; pos < path_.size(); ++pos) {
                    const auto i = path_[pos];
                    const auto& node = g.nodes_[i - first];
                    Release(g, node, i, first, last, available, freeRegs);
                    if (node.op_ == Op_::LOOP || PassesInYmm0(g, pos, i, last))
                        continue;
                    if (last[i] < end && !freeRegs->empty()) {
                        freg_[i] = freeRegs->back();
                        freeRegs->pop_back();
                        continue;
                    }
                    address_[i] = Allocate(available);
                }
            }

            void Assign(const Graph_& g, const Slots_& last) {
                Slots_ available;
                std::vector<std::uint8_t> freeRegs;
                freeRegs.reserve(FREG_COUNT);
                for (std::uint8_t r = FREG_COUNT; r > 0; --r)
                    freeRegs.push_back(r - 1);
                AssignMarket(g, last, &available, &freeRegs);
                AssignPath(g, last, &available, &freeRegs);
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

            Primals_(const Graph_& g, Guards_* guards, bool forceAllPath = false, bool forwardOnly = false, bool enableFma = false)
                : use_(g.Slots()), address_(g.Slots(), NO_SLOT), fusedMul_(g.Slots(), NO_SLOT), fusedSkipped_(g.Slots(), false),
                  freg_(g.Slots(), NO_REG), count_(g.Inputs()) {
                const size_t first = g.Inputs();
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
                for (size_t i = end; i-- > first;) {
                    const auto& node = g.nodes_[i - first];
                    if (!last[i] || node.op_ == Op_::CONSTANT || node.op_ == Op_::PARAM)
                        continue;
                    MarkOperands(g, node, i, &last, &useCount);
                    if (use_[i].reverse_)
                        PinReverse(g, i, node, pin);
                }
                if (enableFma)
                    PlanFmaFusion(g, useCount, forceAllPath, &last);
                Partition(g, last, forceAllPath, pin);
                Assign(g, last);
                guards->Visit([&](size_t& slot) { slot = address_[slot]; });
            }
        };

        class Code_ final : private Xbyak::CodeGenerator {
            struct LoopMode_ {
                bool active_ = false;
                size_t invariants_ = 0;
                size_t stepInputs_ = 0;
                size_t carries_ = 0;
                size_t stepParams_ = 0;
                size_t stepNormals_ = 0;
                size_t bodyInputs_ = 0;
                size_t bodyActive_ = 0;
                size_t tableOffset_ = 0;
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
                bool needsOuter_ = false;
                Guards_ guards_;
                Xbyak::Label fwdLabel_;
                Xbyak::Label revLabel_;
            };

            size_t primalPacks_ = 0, payoff_ = 0, activeInputs_ = 0;
            size_t passiveParams_ = 0, passiveOffset_ = 0;
            bool forwardOnly_ = false;
            bool fma_ = false;
            std::vector<size_t> outputs_;
            std::vector<size_t> outputSeeds_;
            Guards_ guards_;
            std::vector<Lookup2DRuntime_> lookupTables_;
            size_t outerTableOffset_ = 0;
            std::vector<size_t> bodyTableOffset_;
            size_t workspacePacks_ = 0;
            size_t loopFailOffset_ = NO_OPERAND;
            size_t loopDiscardOffset_ = NO_OPERAND;
            size_t loopInvOffset_ = 0;
            size_t loopAdjOffset_ = 0;
            std::vector<size_t> loopCarrySeedOffset_;
            std::vector<size_t> loopTapeOffset_;
            std::vector<CompiledBody_> compiledBodies_;
            std::vector<std::pair<std::vector<double>, Xbyak::Label>> stepParamPool_;
            std::vector<std::pair<std::vector<std::uint32_t>, Xbyak::Label>> stepU32Pool_;
            std::vector<size_t> callParamIndex_;
            std::vector<size_t> callStepInIndex_;
            LoopMode_ loopMode_;
            const std::vector<size_t>* loadedFwdInvs_ = nullptr;
            const std::vector<size_t>* activeRevInvs_ = nullptr;
            Xbyak::Label forwardSubLabel_;
            Xbyak::Label reverseSubLabel_;
            bool hasPrepare_ = false;
            size_t runOffset_ = 0;
            size_t batchOffset_ = 0;
            size_t forwardOffset_ = 0;
            size_t reverseOffset_ = 0;
            size_t forwardBatchOffset_ = 0;
            size_t forwardBatchSumOffset_ = 0;
            std::unordered_map<std::uint64_t, size_t> constIndex_;
            std::vector<std::pair<std::uint64_t, Xbyak::Label>> constPool_;

            struct Scratch_ {
                // YMM0..2 hold source and temporaries; YMM3..15 hold live adjoints (preserved across math stubs).
                static constexpr Slot_ REGISTERS = 13;
                std::vector<Slot_> addresses_, free_;
                Slot_ count_;

                Scratch_(const Graph_& g, size_t seed, bool accumulateInputs)
                    : addresses_(g.Slots(), NO_SLOT), count_(static_cast<Slot_>(g.active_ + 1)) {
                    if (accumulateInputs)
                        for (size_t i = 0; i < g.active_; ++i)
                            addresses_[i] = static_cast<Slot_>(REGISTERS + i);
                    addresses_[g.root_] = static_cast<Slot_>(REGISTERS + seed);
                    InitFree();
                }

                static Scratch_ Multi(const Graph_& g) {
                    Scratch_ s;
                    s.addresses_.assign(g.Slots(), NO_SLOT);
                    s.count_ = static_cast<Slot_>(g.active_ + g.OutputCount());
                    for (size_t i = 0; i < g.active_; ++i)
                        s.addresses_[i] = static_cast<Slot_>(REGISTERS + i);
                    s.InitFree();
                    return s;
                }

                Slot_ Allocate(Slot_ slot, size_t active) {
                    if (slot < active)
                        return REGISTERS + slot;
                    if (free_.empty())
                        return REGISTERS + count_++;
                    const auto location = free_.back();
                    free_.pop_back();
                    return location;
                }

            private:
                Scratch_() = default;

                void InitFree() {
                    free_.reserve(REGISTERS);
                    for (Slot_ i = REGISTERS; i; --i)
                        free_.push_back(i - 1);
                }
            };

            [[nodiscard]] bool IsBroadcastParam(Slot_ slot) const {
                return loopMode_.active_ && slot >= loopMode_.bodyActive_ && slot < loopMode_.bodyActive_ + loopMode_.stepParams_;
            }
            [[nodiscard]] bool IsNonMemPrimal(const Graph_& g, const Primals_& plan, Slot_ slot) const {
                return plan.IsInlineConst(g, slot) || IsBroadcastParam(slot);
            }
            [[nodiscard]] Xbyak::Address Address(size_t index) const { return ptr[rbx + index * sizeof(Pack_)]; }
            [[nodiscard]] Xbyak::Address NodePrimalAddress(size_t addr) const {
                if (loopMode_.active_)
                    return ptr[rbx + (loopMode_.carries_ + (addr - loopMode_.bodyInputs_)) * sizeof(Pack_)];
                return Address(addr);
            }
            [[nodiscard]] Xbyak::Address SlotAddress(size_t slot, const Graph_& g) const {
                if (slot >= g.active_ && slot < g.Inputs())
                    return ptr[r12 + (slot - g.active_) * sizeof(Pack_)];
                return Address(slot);
            }
            [[nodiscard]] Xbyak::Address LoopPrimalAddress(Slot_ slot, const Primals_& plan) const {
                const size_t invAndStep = loopMode_.invariants_ + loopMode_.stepInputs_;
                if (slot < invAndStep)
                    return ptr[r13 + slot * sizeof(Pack_)];
                if (slot < loopMode_.bodyActive_)
                    return ptr[rbx + (slot - invAndStep) * sizeof(Pack_)];
                if (slot < loopMode_.bodyInputs_)
                    return ptr[r12 + (slot - loopMode_.bodyActive_ - loopMode_.stepParams_) * sizeof(Pack_)];
                return NodePrimalAddress(plan.address_[slot]);
            }
            [[nodiscard]] Xbyak::Address PrimalAddress(Slot_ slot, const Graph_& g, const Primals_& plan, bool streamNormals) const {
                if (loopMode_.active_)
                    return LoopPrimalAddress(slot, plan);
                if (plan.IsDirectParam(g, slot))
                    return Address(passiveOffset_ + g.nodes_[slot - g.Inputs()].left_);
                if (streamNormals && slot >= g.active_ && slot < g.Inputs())
                    return ptr[r12 + (slot - g.active_) * sizeof(Pack_)];
                return Address(plan.address_[slot]);
            }
            [[nodiscard]] Xbyak::Address SeedAddress(size_t k) const {
                if (loopMode_.active_)
                    return ptr[rbp + (loopMode_.bodyActive_ + k) * sizeof(Pack_)];
                return Address(primalPacks_ + activeInputs_ + k);
            }
            static Xbyak::Ymm FReg(std::uint8_t idx) { return Xbyak::Ymm(Primals_::FREG_BASE + idx); }

            Xbyak::Label& ConstLabelBits(std::uint64_t bits) {
                const auto it = constIndex_.find(bits);
                if (it != constIndex_.end())
                    return constPool_[it->second].second;
                const size_t idx = constPool_.size();
                constIndex_.emplace(bits, idx);
                constPool_.emplace_back(bits, Xbyak::Label{});
                return constPool_.back().second;
            }

            Xbyak::Label& ConstLabel(double value) {
                std::uint64_t bits;
                std::memcpy(&bits, &value, sizeof(bits));
                return ConstLabelBits(bits);
            }

            void EmitConstPool() {
                if (constPool_.empty())
                    return;
                align(8);
                for (auto& [bits, label] : constPool_) {
                    L(label);
                    dq(bits);
                }
            }

            [[nodiscard]] bool InReg(Slot_ s, const Primals_& plan, size_t ymm0Node) const {
                return plan.freg_[s] != Primals_::NO_REG || s == ymm0Node;
            }

            [[nodiscard]] Xbyak::Ymm RegOf(Slot_ s, const Primals_& plan) const {
                return plan.freg_[s] != Primals_::NO_REG ? FReg(plan.freg_[s]) : ymm0;
            }

            void LoadOperandInto(const Xbyak::Ymm& dst, Slot_ s, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (plan.freg_[s] != Primals_::NO_REG) {
                    const auto src = FReg(plan.freg_[s]);
                    if (dst != src)
                        vmovapd(dst, src);
                } else if (s == ymm0Node) {
                    if (dst != ymm0)
                        vmovapd(dst, ymm0);
                } else if (plan.IsInlineConst(g, s)) {
                    vbroadcastsd(dst, ptr[rip + ConstLabel(g.nodes_[s - g.Inputs()].literal_)]);
                } else if (IsBroadcastParam(s)) {
                    vbroadcastsd(dst, ptr[r14 + (s - loopMode_.bodyActive_) * sizeof(double)]);
                } else {
                    vmovapd(dst, PrimalAddress(s, g, plan, streamNormals));
                }
            }

            Xbyak::Ymm EnsureReg(Slot_ s, const Xbyak::Ymm& fallback, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (InReg(s, plan, ymm0Node))
                    return RegOf(s, plan);
                LoadOperandInto(fallback, s, g, plan, ymm0Node, streamNormals);
                return fallback;
            }

            template <class Op2_> void EmitBinaryMemOrReg(Op_ op, const Xbyak::Ymm& dst, const Xbyak::Ymm& src1, const Op2_& src2) {
                if (IsCmpOp(op)) {
                    vcmppd(dst, src1, src2, CmpPredicate(op));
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

            template <class Op2_> void EmitArithBinaryMemOrReg(Op_ op, const Xbyak::Ymm& dst, const Xbyak::Ymm& src1, const Op2_& src2) {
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
                                   const Xbyak::Ymm& dst,
                                   const Graph_& g,
                                   const Primals_& plan,
                                   size_t ymm0Node,
                                   bool streamNormals) {
                const Xbyak::Ymm fb1 = (secondArg == ymm0Node && plan.freg_[secondArg] == Primals_::NO_REG) ? ymm1 : ymm0;
                const Xbyak::Ymm reg1 = EnsureReg(firstArg, fb1, g, plan, ymm0Node, streamNormals);
                if (InReg(secondArg, plan, ymm0Node)) {
                    EmitBinaryMemOrReg(op, dst, reg1, RegOf(secondArg, plan));
                } else if (!IsNonMemPrimal(g, plan, secondArg)) {
                    EmitBinaryMemOrReg(op, dst, reg1, PrimalAddress(secondArg, g, plan, streamNormals));
                } else {
                    const Xbyak::Ymm fb2 = (reg1 == ymm0) ? ymm1 : ymm0;
                    LoadOperandInto(fb2, secondArg, g, plan, ymm0Node, streamNormals);
                    EmitBinaryMemOrReg(op, dst, reg1, fb2);
                }
            }

            void ForwardStubUnary(
                const Node_& node, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals, bool toFReg, const Xbyak::Ymm& dst) {
                LoadOperandInto(ymm0, node.left_, g, plan, ymm0Node, streamNormals);
                mov(rax, FastMathAddress(node.op_));
                call(rax);
                if (toFReg)
                    vmovapd(dst, ymm0);
            }

            void ForwardStubBinary(
                const Node_& node, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals, bool toFReg, const Xbyak::Ymm& dst) {
                if (node.right_ == ymm0Node && plan.freg_[node.right_] == Primals_::NO_REG) {
                    vmovapd(ymm1, ymm0);
                    if (node.left_ != node.right_)
                        LoadOperandInto(ymm0, node.left_, g, plan, NO_OPERAND, streamNormals);
                } else {
                    LoadOperandInto(ymm0, node.left_, g, plan, ymm0Node, streamNormals);
                    LoadOperandInto(ymm1, node.right_, g, plan, NO_OPERAND, streamNormals);
                }
                mov(rax, FastMathAddress(node.op_));
                call(rax);
                if (toFReg)
                    vmovapd(dst, ymm0);
            }

            void ForwardSqrt(Slot_ arg, const Xbyak::Ymm& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (InReg(arg, plan, ymm0Node)) {
                    vsqrtpd(dst, RegOf(arg, plan));
                } else if (!IsNonMemPrimal(g, plan, arg)) {
                    vsqrtpd(dst, PrimalAddress(arg, g, plan, streamNormals));
                } else {
                    LoadOperandInto(ymm0, arg, g, plan, ymm0Node, streamNormals);
                    vsqrtpd(dst, ymm0);
                }
            }

            void
            ForwardInlineUnary(const Node_& node, const Xbyak::Ymm& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (node.op_ == Op_::SQRT) {
                    ForwardSqrt(node.left_, dst, g, plan, ymm0Node, streamNormals);
                    return;
                }
                const Xbyak::Ymm reg = EnsureReg(node.left_, ymm0, g, plan, ymm0Node, streamNormals);
                const Xbyak::Ymm tmp = reg == ymm1 ? ymm2 : ymm1;
                if (node.op_ == Op_::NEG) {
                    vbroadcastsd(tmp, ptr[rip + ConstLabelBits(0x8000000000000000ULL)]);
                    vxorpd(dst, reg, tmp);
                } else if (node.op_ == Op_::ABS) {
                    vbroadcastsd(tmp, ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                    vandpd(dst, reg, tmp);
                } else {
                    vpcmpeqq(tmp, tmp, tmp);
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

            void ForwardSelect(const Node_& node, const Xbyak::Ymm& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (UsesYmm0(node, plan, ymm0Node))
                    vmovapd(ymm3, ymm0);
                const auto loadSel = [&](Slot_ s, const Xbyak::Ymm& fb) -> Xbyak::Ymm {
                    if (plan.freg_[s] != Primals_::NO_REG)
                        return FReg(plan.freg_[s]);
                    if (s == ymm0Node)
                        return ymm3;
                    LoadOperandInto(fb, s, g, plan, NO_OPERAND, streamNormals);
                    return fb;
                };
                const Xbyak::Ymm falseReg = loadSel(node.third_, ymm0);
                const Xbyak::Ymm trueReg = loadSel(node.right_, ymm1);
                const Xbyak::Ymm condReg = loadSel(node.left_, ymm2);
                vblendvpd(dst, falseReg, trueReg, condReg);
            }

            void ForwardOrderedBinary(
                const Node_& node, const Xbyak::Ymm& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                Slot_ l = node.left_;
                Slot_ r = node.right_;
                if (IsCommutativeOp(node.op_) && !InReg(l, plan, ymm0Node) && InReg(r, plan, ymm0Node))
                    std::swap(l, r);
                ForwardBinaryPair(node.op_, l, r, dst, g, plan, ymm0Node, streamNormals);
            }

            enum class FmaKind_ : std::uint8_t { ADD, SUB, NMADD };

            template <class Op3_> void EmitFma213(FmaKind_ kind, const Xbyak::Ymm& dst, const Xbyak::Ymm& mul, const Op3_& addend) {
                if (kind == FmaKind_::ADD)
                    vfmadd213pd(dst, mul, addend);
                else if (kind == FmaKind_::SUB)
                    vfmsub213pd(dst, mul, addend);
                else
                    vfnmadd213pd(dst, mul, addend);
            }

            template <class Op2_> void EmitFma231(FmaKind_ kind, const Xbyak::Ymm& dst, const Xbyak::Ymm& factor1, const Op2_& factor2) {
                if (kind == FmaKind_::ADD)
                    vfmadd231pd(dst, factor1, factor2);
                else if (kind == FmaKind_::SUB)
                    vfmsub231pd(dst, factor1, factor2);
                else
                    vfnmadd231pd(dst, factor1, factor2);
            }

            Xbyak::Ymm LoadFmaReg(
                Slot_ s, const Xbyak::Ymm& fb, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (plan.freg_[s] != Primals_::NO_REG)
                    return FReg(plan.freg_[s]);
                if (s == ymm0Node)
                    return ymm3;
                LoadOperandInto(fb, s, g, plan, NO_OPERAND, streamNormals);
                return fb;
            }

            void EmitFmaAliased(FmaKind_ kind,
                                Slot_ otherMul,
                                Slot_ addend,
                                const Xbyak::Ymm& dst,
                                const Graph_& g,
                                const Primals_& plan,
                                size_t ymm0Node,
                                bool streamNormals) {
                const Xbyak::Ymm regMul = LoadFmaReg(otherMul, ymm1, g, plan, ymm0Node, streamNormals);
                if (!InReg(addend, plan, ymm0Node) && !IsNonMemPrimal(g, plan, addend)) {
                    EmitFma213(kind, dst, regMul, PrimalAddress(addend, g, plan, streamNormals));
                    return;
                }
                const Xbyak::Ymm regC = LoadFmaReg(addend, ymm2, g, plan, ymm0Node, streamNormals);
                EmitFma213(kind, dst, regMul, regC);
            }

            void StashYmm0IfNeeded(Slot_ a, Slot_ b, Slot_ c, const Primals_& plan, size_t ymm0Node) {
                if (ymm0Node == NO_OPERAND)
                    return;
                for (const Slot_ s : {a, b, c})
                    if (s == ymm0Node && plan.freg_[s] == Primals_::NO_REG) {
                        vmovapd(ymm3, ymm0);
                        return;
                    }
            }

            void EmitFmaUnaliased(FmaKind_ kind,
                                  Slot_ a,
                                  Slot_ b,
                                  Slot_ c,
                                  const Xbyak::Ymm& dst,
                                  const Graph_& g,
                                  const Primals_& plan,
                                  size_t ymm0Node,
                                  bool streamNormals) {
                const Xbyak::Ymm regC = LoadFmaReg(c, dst, g, plan, ymm0Node, streamNormals);
                if (regC != dst)
                    vmovapd(dst, regC);
                const Xbyak::Ymm regA = LoadFmaReg(a, ymm1, g, plan, ymm0Node, streamNormals);
                if (!InReg(b, plan, ymm0Node) && !IsNonMemPrimal(g, plan, b)) {
                    EmitFma231(kind, dst, regA, PrimalAddress(b, g, plan, streamNormals));
                    return;
                }
                const Xbyak::Ymm regB = LoadFmaReg(b, ymm2, g, plan, ymm0Node, streamNormals);
                EmitFma231(kind, dst, regA, regB);
            }

            void ForwardFma(size_t output,
                            const Node_& node,
                            const Xbyak::Ymm& dst,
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

            static std::vector<int> UsedForwardRegs(const Primals_& plan) {
                std::array<bool, Primals_::FREG_COUNT> used{};
                for (const std::uint8_t r : plan.freg_)
                    if (r != Primals_::NO_REG)
                        used[r] = true;
                std::vector<int> regs;
                for (int i = 0; i < Primals_::FREG_COUNT; ++i)
                    if (used[i])
                        regs.push_back(Primals_::FREG_BASE + i);
                return regs;
            }

            static std::vector<int> LiveReverseRegs(const Scratch_& scratch) {
                std::array<bool, Scratch_::REGISTERS> isFree{};
                for (const Slot_ r : scratch.free_)
                    if (r < Scratch_::REGISTERS)
                        isFree[r] = true;
                std::vector<int> regs;
                for (int i = 0; i < Scratch_::REGISTERS; ++i)
                    if (!isFree[i])
                        regs.push_back(3 + i);
                return regs;
            }

            void SaveYmmList(const std::vector<int>& regs, int baseOff) {
                for (size_t i = 0; i < regs.size(); ++i)
                    vmovupd(ptr[rsp + baseOff + static_cast<int>(i) * 32], Xbyak::Ymm(regs[i]));
            }

            void RestoreYmmList(const std::vector<int>& regs, int baseOff) {
                for (size_t i = 0; i < regs.size(); ++i)
                    vmovupd(Xbyak::Ymm(regs[i]), ptr[rsp + baseOff + static_cast<int>(i) * 32]);
            }

            void LoadOuterSpaceReg(const Xbyak::Reg64& dst, int loopStackOff) {
                if (loopMode_.active_)
                    mov(dst, ptr[rsp + loopStackOff]);
                else
                    mov(dst, rbx);
            }

            void LoadLookup2DInputs(const Node_& node, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                if (node.right_ == ymm0Node && plan.freg_[node.right_] == Primals_::NO_REG) {
                    vmovapd(ymm1, ymm0);
                    if (node.left_ != node.right_)
                        LoadOperandInto(ymm0, node.left_, g, plan, NO_OPERAND, streamNormals);
                    return;
                }
                LoadOperandInto(ymm0, node.left_, g, plan, ymm0Node, streamNormals);
                LoadOperandInto(ymm1, node.right_, g, plan, NO_OPERAND, streamNormals);
            }

            void EmitLookup2DForwardCall(
                std::uintptr_t rtAddr, std::uintptr_t fnAddr, const std::vector<int>& saveRegs, const Xbyak::Ymm& dst) {
                const int saveBytes = static_cast<int>(saveRegs.size()) * 32;
#ifdef _WIN32
                const int baseOff = 48;
                const int xOff = baseOff + saveBytes, tOff = xOff + 32, outOff = tOff + 32, frameBytes = outOff + 32;
                LoadOuterSpaceReg(rdx, 328);
                sub(rsp, frameBytes);
                SaveYmmList(saveRegs, baseOff);
                vmovupd(ptr[rsp + xOff], ymm0);
                vmovupd(ptr[rsp + tOff], ymm1);
                mov(rcx, rtAddr);
                lea(r8, ptr[rsp + xOff]);
                lea(r9, ptr[rsp + tOff]);
                lea(rax, ptr[rsp + outOff]);
                mov(ptr[rsp + 32], rax);
                mov(rax, fnAddr);
                vzeroupper();
                call(rax);
                RestoreYmmList(saveRegs, baseOff);
                vmovupd(dst, ptr[rsp + outOff]);
                add(rsp, frameBytes);
#else
                const int xOff = saveBytes, tOff = xOff + 32, outOff = tOff + 32, frameBytes = outOff + 32;
                LoadOuterSpaceReg(rsi, 328);
                sub(rsp, frameBytes);
                SaveYmmList(saveRegs, 0);
                vmovupd(ptr[rsp + xOff], ymm0);
                vmovupd(ptr[rsp + tOff], ymm1);
                mov(rdi, rtAddr);
                lea(rdx, ptr[rsp + xOff]);
                lea(rcx, ptr[rsp + tOff]);
                lea(r8, ptr[rsp + outOff]);
                mov(rax, fnAddr);
                call(rax);
                RestoreYmmList(saveRegs, 0);
                vmovupd(dst, ptr[rsp + outOff]);
                add(rsp, frameBytes);
#endif
            }

            void ForwardLookup2D(
                const Node_& node, const Xbyak::Ymm& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
                LoadLookup2DInputs(node, g, plan, ymm0Node, streamNormals);
                const size_t rtIdx = (loopMode_.active_ ? loopMode_.tableOffset_ : outerTableOffset_) + node.third_;
                EmitLookup2DForwardCall(reinterpret_cast<std::uintptr_t>(&lookupTables_[rtIdx]),
                                        reinterpret_cast<std::uintptr_t>(&EvalLookup2DForward), UsedForwardRegs(plan), dst);
            }

            bool TryForwardLeafOrSpecial(
                const Node_& node, const Xbyak::Ymm& dst, const Graph_& g, const Primals_& plan, size_t ymm0Node, bool streamNormals) {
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
                              const Xbyak::Ymm& dst,
                              const Graph_& g,
                              const Primals_& plan,
                              size_t ymm0Node,
                              bool streamNormals,
                              bool toFReg) {
                if (plan.fusedMul_[output] != NO_SLOT)
                    ForwardFma(output, node, dst, g, plan, ymm0Node, streamNormals);
                else if (TryForwardLeafOrSpecial(node, dst, g, plan, ymm0Node, streamNormals))
                    return;
                else if (IsStubUnaryOp(node.op_))
                    ForwardStubUnary(node, g, plan, ymm0Node, streamNormals, toFReg, dst);
                else if (IsStubBinaryOp(node.op_))
                    ForwardStubBinary(node, g, plan, ymm0Node, streamNormals, toFReg, dst);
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
                    LoadOperandInto(ymm0, static_cast<Slot_>(loopCall.invariants_[j]), g, plan, NO_OPERAND, streamNormals);
                    vmovapd(Address(loopInvOffset_ + j), ymm0);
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
                lea(rdi, ptr[rbx + loopTapeOffset_[callId] * sizeof(Pack_)]);
                if (cb.stepNormals_)
                    lea(rsi, streamNormals ? ptr[r12 + loopCall.normalOffset_ * sizeof(Pack_)]
                                           : ptr[rbx + (g.active_ + loopCall.normalOffset_) * sizeof(Pack_)]);
                else
                    xor_(esi, esi);
                lea(rdx, ptr[rbx + loopInvOffset_ * sizeof(Pack_)]);
                if (cb.stepParams_)
                    lea(rcx, ptr[rip + stepParamPool_[callParamIndex_[callId]].second]);
                else
                    xor_(ecx, ecx);
                mov(r8, loopCall.steps_);
                lea(r9, ptr[rbx + loopFailOffset_ * sizeof(Pack_)]);
                if (batchFail)
                    mov(r10, guardFlag);
                else
                    xor_(r10d, r10d);
                if (cb.needsOuter_)
                    mov(rax, rbx);
                if (cb.stepInputs_)
                    lea(r11, ptr[rip + stepU32Pool_[callStepInIndex_[callId]].second]);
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
                    LoadOperandInto(ymm0, static_cast<Slot_>(loopCall.initCarries_[k]), g, plan, NO_OPERAND, streamNormals);
                    vmovapd(Address(tapeOffset + k), ymm0);
                }
                BindLoopForwardArgs(callId, loopCall, cb, g, streamNormals, batchFail, guardFlag);
                call(cb.fwdLabel_);
                if (batchFail) {
                    test(eax, eax);
                    jnz(*batchFail, T_NEAR);
                }
            }

            void ForwardLoopOut(size_t output, const Node_& node, const Graph_& g, const Primals_& plan, size_t* ymm0Node) {
                const size_t callId = g.nodes_[node.left_ - g.Inputs()].right_;
                const auto& call = g.loopCalls_[callId];
                const auto& cb = compiledBodies_[call.bodyId_];
                const size_t finalOffset =
                    forwardOnly_ ? (loopTapeOffset_[callId] + node.right_) : (loopTapeOffset_[callId] + call.steps_ * cb.framePacks_ + node.right_);
                const bool toFReg = plan.freg_[output] != Primals_::NO_REG;
                const Xbyak::Ymm dst = toFReg ? FReg(plan.freg_[output]) : ymm0;
                vmovapd(dst, Address(finalOffset));
                if (plan.address_[output] != NO_SLOT)
                    vmovapd(NodePrimalAddress(plan.address_[output]), dst);
                *ymm0Node = dst == ymm0 ? output : NO_OPERAND;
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
                const Xbyak::Ymm dst = toFReg ? FReg(plan.freg_[output]) : ymm0;
                ForwardValue(output, node, dst, g, plan, *ymm0Node, streamNormals, toFReg);
                if (plan.address_[output] != NO_SLOT)
                    vmovapd(NodePrimalAddress(plan.address_[output]), dst);
                const bool keepsYmm0 = dst == ymm0 || IsStubUnaryOp(node.op_) || IsStubBinaryOp(node.op_);
                *ymm0Node = keepsYmm0 ? output : NO_OPERAND;
            }

            void LoadPrimal(const Xbyak::Ymm& dst, Slot_ slot, const Graph_& g, const Primals_& plan, bool streamNormals) {
                if (plan.IsInlineConst(g, slot))
                    vbroadcastsd(dst, ptr[rip + ConstLabel(g.nodes_[slot - g.Inputs()].literal_)]);
                else if (IsBroadcastParam(slot))
                    vbroadcastsd(dst, ptr[r14 + (slot - loopMode_.bodyActive_) * sizeof(double)]);
                else
                    vmovapd(dst, PrimalAddress(slot, g, plan, streamNormals));
            }

            Xbyak::Address AdjointSlot(Slot_ slot) const {
                if (loopMode_.active_)
                    return ptr[rbp + (slot - Scratch_::REGISTERS) * sizeof(Pack_)];
                return Address(primalPacks_ + slot - Scratch_::REGISTERS);
            }
            static Xbyak::Ymm Register(Slot_ slot) { return Xbyak::Ymm(3 + slot); }
            Xbyak::Ymm PartialRegister(bool accumulate, Slot_ address) const {
                return !accumulate && address < Scratch_::REGISTERS ? Register(address) : ymm1;
            }

            void CallReverseUnaryStub(Op_ op, const Xbyak::Ymm& input, const Xbyak::Ymm& result) {
                // Math stubs clobber only YMM0..YMM5; save YMM0 and live adjoints YMM3..YMM5 (128B keeps 16B alignment).
                sub(rsp, 128);
                vmovupd(ptr[rsp], ymm0);
                vmovupd(ptr[rsp + 32], ymm3);
                vmovupd(ptr[rsp + 64], ymm4);
                vmovupd(ptr[rsp + 96], ymm5);
                if (input != ymm0)
                    vmovapd(ymm0, input);
                mov(rax, FastMathAddress(op));
                call(rax);
                if (result != ymm0)
                    vmovapd(result, ymm0);
                vmovupd(ymm0, ptr[rsp]);
                vmovupd(ymm3, ptr[rsp + 32]);
                vmovupd(ymm4, ptr[rsp + 64]);
                vmovupd(ymm5, ptr[rsp + 96]);
                add(rsp, 128);
            }

            void EmitPowDerivFallback(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const Xbyak::Ymm& part) {
                // Frame (576B, 16B aligned): 32B shadow + 96B (val/base/exp) + 32B ymm0 + 416B ymm3..ymm15.
                sub(rsp, 576);
                vmovupd(ptr[rsp + 128], ymm0);
                for (int r = 3; r < 16; ++r)
                    vmovupd(ptr[rsp + 160 + (r - 3) * 32], Xbyak::Ymm(r));
                vmovapd(ymm0, NodePrimalAddress(plan.address_[output]));
                vmovupd(ptr[rsp + 32], ymm0);
                LoadPrimal(ymm0, node.left_, g, plan, streamNormals);
                vmovupd(ptr[rsp + 64], ymm0);
                LoadPrimal(ymm0, node.right_, g, plan, streamNormals);
                vmovupd(ptr[rsp + 96], ymm0);
#ifdef _WIN32
                lea(rcx, ptr[rsp + 32]);
                lea(rdx, ptr[rsp + 64]);
                lea(r8, ptr[rsp + 96]);
#else
                lea(rdi, ptr[rsp + 32]);
                lea(rsi, ptr[rsp + 64]);
                lea(rdx, ptr[rsp + 96]);
#endif
                mov(rax, PowDerivAddress(right));
                vzeroupper();
                call(rax);
                vmovupd(ymm2, ptr[rsp + 32]);
                vmovupd(ymm0, ptr[rsp + 128]);
                for (int r = 3; r < 16; ++r)
                    vmovupd(Xbyak::Ymm(r), ptr[rsp + 160 + (r - 3) * 32]);
                add(rsp, 576);
                vmulpd(part, ymm0, ymm2);
            }

            void StorePartial(Slot_ address, const Xbyak::Ymm& part, bool accumulate) {
                if (address >= Scratch_::REGISTERS) {
                    if (accumulate)
                        vaddpd(part, part, AdjointSlot(address));
                    vmovapd(AdjointSlot(address), part);
                } else if (accumulate) {
                    vaddpd(Register(address), Register(address), part);
                }
            }

            void StoreSubtracted(Slot_ address, const Xbyak::Ymm& magnitude, bool accumulate) {
                if (accumulate) {
                    if (address < Scratch_::REGISTERS) {
                        vsubpd(Register(address), Register(address), magnitude);
                    } else {
                        vmovapd(ymm2, AdjointSlot(address));
                        vsubpd(ymm2, ymm2, magnitude);
                        vmovapd(AdjointSlot(address), ymm2);
                    }
                    return;
                }
                vxorpd(ymm2, ymm2, ymm2);
                const auto dst = address < Scratch_::REGISTERS ? Register(address) : ymm1;
                vsubpd(dst, ymm2, magnitude);
                if (address >= Scratch_::REGISTERS)
                    vmovapd(AdjointSlot(address), ymm1);
            }

            template <class Op2_> void EmitFmaAccumulate(Slot_ address, const Xbyak::Ymm& factor1, const Op2_& factor2, bool subtract) {
                const FmaKind_ kind = subtract ? FmaKind_::NMADD : FmaKind_::ADD;
                if (address < Scratch_::REGISTERS) {
                    EmitFma231(kind, Register(address), factor1, factor2);
                    return;
                }
                vmovapd(ymm1, AdjointSlot(address));
                EmitFma231(kind, ymm1, factor1, factor2);
                vmovapd(AdjointSlot(address), ymm1);
            }

            void StoreDualDivLeft(Slot_ target, const Graph_& graph, Scratch_* scratch) {
                auto& addr = scratch->addresses_[target];
                const bool acc = addr != NO_SLOT;
                if (!acc)
                    addr = scratch->Allocate(target, graph.active_);
                if (addr < Scratch_::REGISTERS) {
                    if (acc)
                        vaddpd(Register(addr), Register(addr), ymm2);
                    else
                        vmovapd(Register(addr), ymm2);
                } else if (acc) {
                    vaddpd(ymm1, ymm2, AdjointSlot(addr));
                    vmovapd(AdjointSlot(addr), ymm1);
                } else {
                    vmovapd(AdjointSlot(addr), ymm2);
                }
            }

            void ReverseDualDiv(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                if (IsNonMemPrimal(graph, plan, node.right_)) {
                    LoadPrimal(ymm1, node.right_, graph, plan, streamNormals);
                    vdivpd(ymm2, ymm0, ymm1);
                } else {
                    vdivpd(ymm2, ymm0, PrimalAddress(node.right_, graph, plan, streamNormals));
                }
                StoreDualDivLeft(node.left_, graph, scratch);
                auto& addr = scratch->addresses_[node.right_];
                const bool acc = addr != NO_SLOT;
                if (!acc)
                    addr = scratch->Allocate(node.right_, graph.active_);
                if (fma_ && acc) {
                    EmitFmaAccumulate(addr, ymm2, NodePrimalAddress(plan.address_[output]), true);
                } else {
                    vmulpd(ymm1, ymm2, NodePrimalAddress(plan.address_[output]));
                    StoreSubtracted(addr, ymm1, acc);
                }
            }

            void ReverseDualExtremum(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                LoadPrimal(ymm2, node.left_, graph, plan, streamNormals);
                const int cmp = node.op_ == Op_::MAX ? _CMP_GE_OQ : _CMP_LE_OQ;
                if (IsNonMemPrimal(graph, plan, node.right_)) {
                    LoadPrimal(ymm1, node.right_, graph, plan, streamNormals);
                    vcmppd(ymm2, ymm2, ymm1, cmp);
                } else {
                    vcmppd(ymm2, ymm2, PrimalAddress(node.right_, graph, plan, streamNormals), cmp);
                }
                for (bool right : {false, true}) {
                    const auto target = right ? node.right_ : node.left_;
                    auto& addr = scratch->addresses_[target];
                    const bool acc = addr != NO_SLOT;
                    if (!acc)
                        addr = scratch->Allocate(target, graph.active_);
                    const auto part = PartialRegister(acc, addr);
                    if (right)
                        vandnpd(part, ymm2, ymm0);
                    else
                        vandpd(part, ymm0, ymm2);
                    StorePartial(addr, part, acc);
                }
            }

            void ReverseSelect(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                LoadPrimal(ymm2, node.left_, graph, plan, streamNormals);
                for (bool falseBranch : {false, true}) {
                    const auto target = falseBranch ? node.third_ : node.right_;
                    if (!plan.Active(target))
                        continue;
                    auto& addr = scratch->addresses_[target];
                    const bool acc = addr != NO_SLOT;
                    if (!acc)
                        addr = scratch->Allocate(target, graph.active_);
                    const auto part = PartialRegister(acc, addr);
                    if (falseBranch)
                        vandnpd(part, ymm2, ymm0);
                    else
                        vandpd(part, ymm0, ymm2);
                    StorePartial(addr, part, acc);
                }
            }

            void PartialMul(const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const Xbyak::Ymm& part) {
                const Slot_ other = right ? node.left_ : node.right_;
                if (IsNonMemPrimal(g, plan, other)) {
                    LoadPrimal(ymm2, other, g, plan, streamNormals);
                    vmulpd(part, ymm0, ymm2);
                } else {
                    vmulpd(part, ymm0, PrimalAddress(other, g, plan, streamNormals));
                }
            }

            void PartialDivBy(Slot_ denom, const Graph_& g, const Primals_& plan, bool streamNormals, const Xbyak::Ymm& part) {
                if (IsNonMemPrimal(g, plan, denom)) {
                    LoadPrimal(ymm2, denom, g, plan, streamNormals);
                    vdivpd(part, ymm0, ymm2);
                } else {
                    vdivpd(part, ymm0, PrimalAddress(denom, g, plan, streamNormals));
                }
            }

            void PartialDiv(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const Xbyak::Ymm& part) {
                if (right && Primals_::IsReciprocal(g, node)) {
                    vmulpd(ymm2, ymm0, NodePrimalAddress(plan.address_[output]));
                    vmulpd(ymm2, ymm2, NodePrimalAddress(plan.address_[output]));
                    vxorpd(part, part, part);
                    vsubpd(part, part, ymm2);
                    return;
                }
                PartialDivBy(node.right_, g, plan, streamNormals, part);
                if (right) {
                    vmulpd(part, part, NodePrimalAddress(plan.address_[output]));
                    vxorpd(ymm2, ymm2, ymm2);
                    vsubpd(part, ymm2, part);
                }
            }

            static int ExtremumCompareCode(Op_ op, bool right) {
                if (op == Op_::MAX)
                    return right ? _CMP_LT_OQ : _CMP_GE_OQ;
                return right ? _CMP_GT_OQ : _CMP_LE_OQ;
            }

            void PartialExtremum(const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const Xbyak::Ymm& part) {
                LoadPrimal(part, node.left_, g, plan, streamNormals);
                const int cmp = ExtremumCompareCode(node.op_, right);
                if (IsNonMemPrimal(g, plan, node.right_)) {
                    LoadPrimal(ymm2, node.right_, g, plan, streamNormals);
                    vcmppd(part, part, ymm2, cmp);
                } else {
                    vcmppd(part, part, PrimalAddress(node.right_, g, plan, streamNormals), cmp);
                }
                vandpd(part, ymm0, part);
            }

            void PartialPow(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const Xbyak::Ymm& part) {
                Xbyak::Label slow, done;
                LoadPrimal(ymm2, node.left_, g, plan, streamNormals);
                vxorpd(part, part, part);
                vcmppd(part, ymm2, part, _CMP_EQ_OQ);
                vmovmskpd(eax, part);
                test(eax, eax);
                jnz(slow, T_NEAR);
                if (right) {
                    CallReverseUnaryStub(Op_::LOG, ymm2, ymm2);
                    vmulpd(ymm2, ymm2, NodePrimalAddress(plan.address_[output]));
                    vmulpd(part, ymm0, ymm2);
                } else {
                    LoadPrimal(part, node.right_, g, plan, streamNormals);
                    vmulpd(part, part, NodePrimalAddress(plan.address_[output]));
                    vdivpd(part, part, ymm2);
                    vmulpd(part, ymm0, part);
                }
                jmp(done, T_NEAR);
                L(slow);
                EmitPowDerivFallback(output, node, g, plan, right, streamNormals, part);
                L(done);
            }

            void
            PartialSpecialUnary(size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool streamNormals, const Xbyak::Ymm& part) {
                if (node.op_ == Op_::SQRT) {
                    vbroadcastsd(ymm2, ptr[rip + ConstLabel(0.5)]);
                    vmulpd(ymm2, ymm0, ymm2);
                    vdivpd(part, ymm2, NodePrimalAddress(plan.address_[output]));
                    return;
                }
                if (node.op_ == Op_::ABS) {
                    LoadPrimal(ymm2, node.left_, g, plan, streamNormals);
                    vxorpd(part, part, part);
                    vcmppd(ymm2, ymm2, part, _CMP_GT_OQ);
                    vsubpd(part, part, ymm0);
                    vblendvpd(part, part, ymm0, ymm2);
                    return;
                }
                if (node.op_ == Op_::NCDF) {
                    LoadPrimal(ymm2, node.left_, g, plan, streamNormals);
                    CallReverseUnaryStub(Op_::NPDF, ymm2, ymm2);
                    vmulpd(part, ymm0, ymm2);
                    return;
                }
                if (node.op_ == Op_::NPDF) {
                    LoadPrimal(ymm2, node.left_, g, plan, streamNormals);
                    vmulpd(ymm2, ymm2, NodePrimalAddress(plan.address_[output]));
                    vmulpd(ymm2, ymm0, ymm2);
                    vxorpd(part, part, part);
                    vsubpd(part, part, ymm2);
                    return;
                }
                if (node.op_ == Op_::ERFC) {
                    LoadPrimal(ymm2, node.left_, g, plan, streamNormals);
                    vmulpd(ymm2, ymm2, ymm2);
                    vxorpd(part, part, part);
                    vsubpd(ymm2, part, ymm2);
                    CallReverseUnaryStub(Op_::EXP, ymm2, ymm2);
                    vbroadcastsd(part, ptr[rip + ConstLabel(NEG_TWO_OVER_SQRT_PI)]);
                    vmulpd(ymm2, ymm2, part);
                    vmulpd(part, ymm0, ymm2);
                    return;
                }
                throw Unsupported_{"Invalid JIT reverse operation"};
            }

            void PartialSub(bool right, const Xbyak::Ymm& part) {
                if (right) {
                    vxorpd(part, part, part);
                    vsubpd(part, part, ymm0);
                } else {
                    vmovapd(part, ymm0);
                }
            }

            void PartialNonlinear(
                size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const Xbyak::Ymm& part) {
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
            Partial(size_t output, const Node_& node, const Graph_& g, const Primals_& plan, bool right, bool streamNormals, const Xbyak::Ymm& part) {
                if (node.op_ == Op_::ADD) {
                    vmovapd(part, ymm0);
                    return;
                }
                if (node.op_ == Op_::SUB) {
                    PartialSub(right, part);
                    return;
                }
                if (node.op_ == Op_::EXP) {
                    vmulpd(part, ymm0, NodePrimalAddress(plan.address_[output]));
                    return;
                }
                PartialNonlinear(output, node, g, plan, right, streamNormals, part);
            }

            void AccumulateAdd(Slot_ address) {
                if (address < Scratch_::REGISTERS) {
                    vaddpd(Register(address), Register(address), ymm0);
                } else {
                    vaddpd(ymm1, ymm0, AdjointSlot(address));
                    vmovapd(AdjointSlot(address), ymm1);
                }
            }

            static bool IsAdditiveReverse(Op_ op, bool right) { return op == Op_::ADD || (op == Op_::SUB && !right); }

            bool TryFastReverseFmaSpecial(
                size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Slot_ address) {
                if (node.op_ == Op_::NCDF) {
                    LoadPrimal(ymm2, node.left_, graph, plan, streamNormals);
                    CallReverseUnaryStub(Op_::NPDF, ymm2, ymm2);
                    EmitFmaAccumulate(address, ymm0, ymm2, false);
                    return true;
                }
                if (node.op_ == Op_::NPDF) {
                    LoadPrimal(ymm2, node.left_, graph, plan, streamNormals);
                    vmulpd(ymm2, ymm2, NodePrimalAddress(plan.address_[output]));
                    EmitFmaAccumulate(address, ymm0, ymm2, true);
                    return true;
                }
                if (node.op_ == Op_::ERFC) {
                    LoadPrimal(ymm2, node.left_, graph, plan, streamNormals);
                    vmulpd(ymm2, ymm2, ymm2);
                    vxorpd(ymm1, ymm1, ymm1);
                    vsubpd(ymm2, ymm1, ymm2);
                    CallReverseUnaryStub(Op_::EXP, ymm2, ymm2);
                    vbroadcastsd(ymm1, ptr[rip + ConstLabel(NEG_TWO_OVER_SQRT_PI)]);
                    vmulpd(ymm2, ymm2, ymm1);
                    EmitFmaAccumulate(address, ymm0, ymm2, false);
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
                        LoadPrimal(ymm2, other, graph, plan, streamNormals);
                        EmitFmaAccumulate(address, ymm0, ymm2, false);
                    } else {
                        EmitFmaAccumulate(address, ymm0, PrimalAddress(other, graph, plan, streamNormals), false);
                    }
                    return true;
                }
                if (node.op_ == Op_::EXP) {
                    EmitFmaAccumulate(address, ymm0, NodePrimalAddress(plan.address_[output]), false);
                    return true;
                }
                if (node.op_ == Op_::DIV && right) {
                    if (Primals_::IsReciprocal(graph, node))
                        vmulpd(ymm2, ymm0, NodePrimalAddress(plan.address_[output]));
                    else
                        PartialDivBy(node.right_, graph, plan, streamNormals, ymm2);
                    EmitFmaAccumulate(address, ymm2, NodePrimalAddress(plan.address_[output]), true);
                    return true;
                }
                return TryFastReverseFmaSpecial(output, node, graph, plan, streamNormals, address);
            }

            bool TryFastReverseReciprocal(
                size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool right, Slot_ address, bool accumulate) {
                if (!right || !Primals_::IsReciprocal(graph, node))
                    return false;
                vmulpd(ymm1, ymm0, NodePrimalAddress(plan.address_[output]));
                vmulpd(ymm1, ymm1, NodePrimalAddress(plan.address_[output]));
                StoreSubtracted(address, ymm1, accumulate);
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
                    StoreSubtracted(address, ymm0, accumulate);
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
                vmovapd(ymm0, Address(srcPack));
                if (acc) {
                    AccumulateAdd(addr);
                } else if (addr < Scratch_::REGISTERS) {
                    vmovapd(Register(addr), ymm0);
                } else {
                    vmovapd(AdjointSlot(addr), ymm0);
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
                vxorpd(ymm1, ymm1, ymm1);
                if (!activeRevInvs_) {
                    for (size_t j = 0; j < loopCall.invariants_.size(); ++j) {
                        LoadPrimal(ymm0, static_cast<Slot_>(loopCall.invariants_[j]), graph, plan, streamNormals);
                        vmovapd(Address(loopInvOffset_ + j), ymm0);
                        vmovapd(Address(loopAdjOffset_ + j), ymm1);
                    }
                    activeRevInvs_ = &loopCall.invariants_;
                }
                for (size_t k = 0; k < cb.carries_; ++k) {
                    const size_t outSlot = loopCall.outSlots_[k];
                    const bool live = outSlot != NO_OPERAND && plan.use_[outSlot].reverse_;
                    if (live)
                        vmovapd(ymm0, Address(loopCarrySeedOffset_[callId] + k));
                    vmovapd(Address(loopAdjOffset_ + cb.bodyActive_ + k), live ? ymm0 : ymm1);
                }
            }

            size_t EmitStepOutAdjTable(const LoopCall_& loopCall, const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                std::vector<std::uint32_t> offsets;
                offsets.reserve(loopCall.stepInputs_.size());
                for (const size_t s : loopCall.stepInputs_) {
                    if (!plan.Active(static_cast<Slot_>(s))) {
                        offsets.push_back(static_cast<std::uint32_t>(loopDiscardOffset_ * sizeof(Pack_)));
                        continue;
                    }
                    if (s < graph.active_) {
                        const size_t packIdx = primalPacks_ + s;
                        Admit(packIdx * sizeof(Pack_) <= std::numeric_limits<std::uint32_t>::max(), "JIT step adjoint offset limit");
                        offsets.push_back(static_cast<std::uint32_t>(packIdx * sizeof(Pack_)));
                        continue;
                    }
                    FlushRevInvsIfContains(s, graph, plan, scratch);
                    auto& addr = scratch->addresses_[s];
                    if (addr == NO_SLOT) {
                        addr = Scratch_::REGISTERS + scratch->count_++;
                        vxorpd(ymm0, ymm0, ymm0);
                        vmovapd(AdjointSlot(addr), ymm0);
                    } else if (addr < Scratch_::REGISTERS) {
                        const Slot_ reg = addr;
                        addr = Scratch_::REGISTERS + scratch->count_++;
                        vmovapd(AdjointSlot(addr), Register(reg));
                        scratch->free_.push_back(reg);
                    }
                    const size_t packIdx = primalPacks_ + (addr - Scratch_::REGISTERS);
                    Admit(packIdx * sizeof(Pack_) <= std::numeric_limits<std::uint32_t>::max(), "JIT step adjoint offset limit");
                    offsets.push_back(static_cast<std::uint32_t>(packIdx * sizeof(Pack_)));
                }
                const size_t idx = stepU32Pool_.size();
                stepU32Pool_.emplace_back(std::move(offsets), Xbyak::Label{});
                return idx;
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
                    lea(rsi, streamNormals ? ptr[r12 + lastNorm * sizeof(Pack_)] : ptr[rbx + (graph.active_ + lastNorm) * sizeof(Pack_)]);
                } else {
                    xor_(esi, esi);
                }
                if (cb.stepParams_) {
                    lea(rcx, ptr[rip + stepParamPool_[callParamIndex_[callId]].second]);
                    if (last > 0)
                        add(rcx, static_cast<std::int32_t>(last * cb.stepParams_ * sizeof(double)));
                } else {
                    xor_(ecx, ecx);
                }
                if (cb.needsOuter_)
                    mov(r10, rbx);
                if (cb.stepInputs_) {
                    const size_t stepBytes = cb.stepInputs_ * sizeof(std::uint32_t);
                    Admit(last * stepBytes <= static_cast<size_t>(std::numeric_limits<std::int32_t>::max()), "JIT step table offset limit");
                    lea(r11, ptr[rip + stepU32Pool_[stepOutIdx].second]);
                    lea(rax, ptr[rip + stepU32Pool_[callStepInIndex_[callId]].second]);
                    if (last > 0) {
                        add(r11, static_cast<std::int32_t>(last * stepBytes));
                        add(rax, static_cast<std::int32_t>(last * stepBytes));
                    }
                }
            }

            void ReverseLoop(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                const size_t bodyId = node.left_;
                const size_t callId = node.right_;
                const auto& loopCall = graph.loopCalls_[callId];
                const auto& cb = compiledBodies_[bodyId];
                const size_t stepOutIdx = cb.stepInputs_ ? EmitStepOutAdjTable(loopCall, graph, plan, scratch) : NO_OPERAND;
                PrepareLoopReverseInputs(callId, loopCall, cb, graph, plan, streamNormals, scratch);
                const size_t last = loopCall.steps_ - 1;
                const size_t lastTape = loopTapeOffset_[callId] + last * cb.framePacks_;
                lea(rdi, ptr[rbx + lastTape * sizeof(Pack_)]);
                lea(rdx, ptr[rbx + loopInvOffset_ * sizeof(Pack_)]);
                mov(r8, loopCall.steps_);
                lea(r9, ptr[rbx + loopAdjOffset_ * sizeof(Pack_)]);
                BindLoopReverseStepArgs(callId, stepOutIdx, last, loopCall, cb, graph, streamNormals);
                call(cb.revLabel_);
                for (size_t k = 0; k < loopCall.initCarries_.size(); ++k)
                    AccumulateFromSlot(static_cast<Slot_>(loopCall.initCarries_[k]), loopAdjOffset_ + cb.bodyActive_ + k, graph, plan, scratch);
            }

            void ReverseLoopOut(const Node_& node, const Graph_& graph) {
                const size_t callId = graph.nodes_[node.left_ - graph.Inputs()].right_;
                vmovapd(Address(loopCarrySeedOffset_[callId] + node.right_), ymm0);
            }

            void EmitLookup2DReverseCall(std::uintptr_t rtAddr, std::uintptr_t fnAddr, const std::vector<int>& saveRegs) {
                const int saveBytes = static_cast<int>(saveRegs.size()) * 32;
#ifdef _WIN32
                const int baseOff = 48;
                const int xOff = baseOff + saveBytes, tOff = xOff + 32, adjOff = tOff + 32, outOff = adjOff + 32, frameBytes = outOff + 32;
                LoadOuterSpaceReg(rdx, 416);
                sub(rsp, frameBytes);
                SaveYmmList(saveRegs, baseOff);
                vmovupd(ptr[rsp + xOff], ymm1);
                vmovupd(ptr[rsp + tOff], ymm2);
                vmovupd(ptr[rsp + adjOff], ymm0);
                mov(rcx, rtAddr);
                lea(r8, ptr[rsp + xOff]);
                lea(r9, ptr[rsp + tOff]);
                lea(rax, ptr[rsp + adjOff]);
                mov(ptr[rsp + 32], rax);
                lea(rax, ptr[rsp + outOff]);
                mov(ptr[rsp + 40], rax);
                mov(rax, fnAddr);
                vzeroupper();
                call(rax);
                RestoreYmmList(saveRegs, baseOff);
                vmovupd(ymm1, ptr[rsp + outOff]);
                add(rsp, frameBytes);
#else
                const int xOff = saveBytes, tOff = xOff + 32, adjOff = tOff + 32, outOff = adjOff + 32, frameBytes = outOff + 32;
                LoadOuterSpaceReg(rsi, 416);
                sub(rsp, frameBytes);
                SaveYmmList(saveRegs, 0);
                vmovupd(ptr[rsp + xOff], ymm1);
                vmovupd(ptr[rsp + tOff], ymm2);
                vmovupd(ptr[rsp + adjOff], ymm0);
                mov(rdi, rtAddr);
                lea(rdx, ptr[rsp + xOff]);
                lea(rcx, ptr[rsp + tOff]);
                lea(r8, ptr[rsp + adjOff]);
                lea(r9, ptr[rsp + outOff]);
                mov(rax, fnAddr);
                call(rax);
                RestoreYmmList(saveRegs, 0);
                vmovupd(ymm1, ptr[rsp + outOff]);
                add(rsp, frameBytes);
#endif
            }

            void ReverseLookup2D(const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
                LoadPrimal(ymm1, node.left_, graph, plan, streamNormals);
                LoadPrimal(ymm2, node.right_, graph, plan, streamNormals);
                const size_t rtIdx = (loopMode_.active_ ? loopMode_.tableOffset_ : outerTableOffset_) + node.third_;
                EmitLookup2DReverseCall(reinterpret_cast<std::uintptr_t>(&lookupTables_[rtIdx]),
                                        reinterpret_cast<std::uintptr_t>(&EvalLookup2DReverse), LiveReverseRegs(*scratch));
                if (!plan.Active(node.left_))
                    return;
                auto& address = scratch->addresses_[node.left_];
                const bool accumulate = address != NO_SLOT;
                if (!accumulate)
                    address = scratch->Allocate(node.left_, graph.active_);
                StorePartial(address, ymm1, accumulate);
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

            void ReverseNode(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, bool streamNormals, Scratch_* scratch) {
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
                const auto source = scratch->addresses_[output];
                if (source < Scratch_::REGISTERS)
                    vmovapd(ymm0, Register(source));
                else
                    vmovapd(ymm0, AdjointSlot(source));
                if (output != graph.root_)
                    scratch->free_.push_back(source);
                ReverseNode(output, node, graph, plan, true, scratch);
            }

            void LoadMultiReverseSource(size_t i, const Graph_& graph, const std::vector<size_t>& seeds, Scratch_* scratch) {
                const Slot_ source = scratch->addresses_[i];
                if (source != NO_SLOT) {
                    if (source < Scratch_::REGISTERS)
                        vmovapd(ymm0, Register(source));
                    else
                        vmovapd(ymm0, AdjointSlot(source));
                    scratch->free_.push_back(source);
                    for (const size_t k : seeds)
                        vaddpd(ymm0, ymm0, SeedAddress(k));
                    return;
                }
                Admit(!seeds.empty(), "Unreachable reverse node");
                vmovapd(ymm0, SeedAddress(seeds[0]));
                for (size_t idx = 1; idx < seeds.size(); ++idx)
                    vaddpd(ymm0, ymm0, SeedAddress(seeds[idx]));
            }

            void EmitMultiReverse(const Graph_& graph, const Primals_& plan, bool streamNormals, size_t* maxAdjPacks = nullptr) {
                const size_t first = graph.Inputs();
                const size_t slots = graph.Slots();
                const size_t outCount = graph.OutputCount();
                std::vector<std::vector<size_t>> seedsAt(slots);
                for (size_t k = 0; k < outCount; ++k) {
                    const size_t s = graph.OutputAt(k);
                    seedsAt[s].push_back(k);
                    if (s < graph.active_) {
                        const auto adjSlot = AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + s));
                        vmovapd(ymm0, SeedAddress(k));
                        vaddpd(ymm0, ymm0, adjSlot);
                        vmovapd(adjSlot, ymm0);
                    }
                }
                activeRevInvs_ = nullptr;
                Scratch_ scratch = Scratch_::Multi(graph);
                for (size_t i = slots; i-- > first;) {
                    if (!plan.use_[i].reverse_)
                        continue;
                    const auto& node = graph.nodes_[i - first];
                    if (node.op_ == Op_::LOOP) {
                        ReverseLoop(node, graph, plan, streamNormals, &scratch);
                        continue;
                    }
                    FlushRevInvsIfContains(i, graph, plan, &scratch);
                    LoadMultiReverseSource(i, graph, seedsAt[i], &scratch);
                    ReverseNode(i, node, graph, plan, streamNormals, &scratch);
                }
                FlushActiveRevInvs(graph, plan, &scratch);
                if (maxAdjPacks)
                    *maxAdjPacks = std::max(*maxAdjPacks, static_cast<size_t>(scratch.count_));
                else
                    workspacePacks_ = std::max(workspacePacks_, primalPacks_ + scratch.count_);
            }

            void EmitBatchGuards(const Graph_& graph, const Primals_& plan, Xbyak::Label* batchFail) {
                vxorpd(ymm5, ymm5, ymm5);
                vbroadcastsd(ymm6, ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                vbroadcastsd(ymm7, ptr[rip + ConstLabelBits(0x7ff0000000000000ULL)]);
                if (!guards_.denominators_.empty() || !guards_.degrees_.empty())
                    vxorpd(ymm8, ymm8, ymm8);
                if (!guards_.degrees_.empty()) {
                    vbroadcastsd(ymm9, ptr[rip + ConstLabel(EPSILON)]);
                    vbroadcastsd(ymm10, ptr[rip + ConstLabel(1.0 - EPSILON)]);
                    vbroadcastsd(ymm11, ptr[rip + ConstLabel(1.0)]);
                    vpcmpeqq(ymm12, ymm12, ymm12);
                }
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    vandpd(ymm0, ymm6, PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vcmppd(ymm0, ymm0, ymm7, _CMP_NLT_UQ);
                    vorpd(ymm5, ymm5, ymm0);
                }
                for (const auto slot : guards_.spots_) {
                    vandpd(ymm0, ymm6, SlotAddress(slot, graph));
                    vcmppd(ymm0, ymm0, ymm7, _CMP_NLT_UQ);
                    vorpd(ymm5, ymm5, ymm0);
                }
                for (const auto slot : guards_.denominators_) {
                    vmovapd(ymm0, SlotAddress(slot, graph));
                    vandpd(ymm1, ymm6, ymm0);
                    vcmppd(ymm1, ymm1, ymm7, _CMP_NLT_UQ);
                    vcmppd(ymm2, ymm0, ymm8, _CMP_EQ_OQ);
                    vorpd(ymm1, ymm1, ymm2);
                    vorpd(ymm5, ymm5, ymm1);
                }
                for (const auto slot : guards_.degrees_) {
                    vmovapd(ymm0, SlotAddress(slot, graph));
                    vcmppd(ymm1, ymm0, ymm9, _CMP_GE_OQ);
                    vcmppd(ymm2, ymm0, ymm10, _CMP_LE_OQ);
                    vandpd(ymm1, ymm1, ymm2);
                    vcmppd(ymm2, ymm0, ymm8, _CMP_EQ_OQ);
                    vorpd(ymm1, ymm1, ymm2);
                    vcmppd(ymm2, ymm0, ymm11, _CMP_EQ_OQ);
                    vorpd(ymm1, ymm1, ymm2);
                    vandnpd(ymm1, ymm1, ymm12);
                    vorpd(ymm5, ymm5, ymm1);
                }
                vmovmskpd(eax, ymm5);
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
                        vmovapd(ymm1, ptr[arg1 + (primalPacks_ + raw.root_) * sizeof(Pack_)]);
                    vxorpd(ymm0, ymm0, ymm0);
                    lea(r8, ptr[arg1 + primalPacks_ * sizeof(Pack_)]);
                    mov(eax, static_cast<std::uint32_t>(graph.active_));
                    L(zeroLoop);
                    vmovapd(ptr[r8], ymm0);
                    add(r8, sizeof(Pack_));
                    dec(eax);
                    jnz(zeroLoop);
                    if (preserveSeed)
                        vmovapd(ptr[arg1 + (primalPacks_ + raw.root_) * sizeof(Pack_)], ymm1);
                }
#ifdef _WIN32
                lea(rdx, ptr[rcx + graph.active_ * sizeof(Pack_)]);
                mov(r8d, 1);
                xor_(r9d, r9d);
#else
                lea(rsi, ptr[rdi + graph.active_ * sizeof(Pack_)]);
                mov(edx, 1);
                xor_(ecx, ecx);
#endif
                jmp(*batchBody, T_NEAR);
            }

            void EmitTrivialRootSeed(const Graph_& raw, const Graph_& graph) {
                if (graph.root_ >= graph.active_)
                    return;
                if (raw.root_ >= graph.active_) {
                    vmovapd(ymm0, AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + raw.Seed())));
                    vaddpd(ymm0, ymm0, AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)));
                    vmovapd(AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)), ymm0);
                } else {
                    Xbyak::Label doneTrivial;
                    test(r15, r15);
                    jz(doneTrivial);
                    vmovapd(ymm0, AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.active_)));
                    vaddpd(ymm0, ymm0, AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)));
                    vmovapd(AdjointSlot(static_cast<Slot_>(Scratch_::REGISTERS + graph.root_)), ymm0);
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

            void EmitStepParamPool() {
                if (stepParamPool_.empty())
                    return;
                align(8);
                for (auto& [values, label] : stepParamPool_) {
                    L(label);
                    for (double v : values) {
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
                vxorpd(ymm0, ymm0, ymm0);
                vmovapd(Address(loopFailOffset_), ymm0);
                vmovapd(Address(loopFailOffset_ + 1), ymm0);
                vmovapd(Address(loopFailOffset_ + 2), ymm0);
            }

            void LoadLoopGuardValue(const Xbyak::Ymm& dst, size_t physSlot, const CompiledBody_& cb) {
                const size_t invAndStep = cb.invariants_ + cb.stepInputs_;
                if (physSlot < invAndStep)
                    vmovapd(dst, ptr[r13 + physSlot * sizeof(Pack_)]);
                else if (physSlot < cb.bodyActive_)
                    vmovapd(dst, ptr[rbx + (physSlot - invAndStep) * sizeof(Pack_)]);
                else if (physSlot < cb.bodyActive_ + cb.stepParams_)
                    vbroadcastsd(dst, ptr[r14 + (physSlot - cb.bodyActive_) * sizeof(double)]);
                else if (physSlot < cb.bodyInputs_)
                    vmovapd(dst, ptr[r12 + (physSlot - cb.bodyActive_ - cb.stepParams_) * sizeof(Pack_)]);
                else
                    vmovapd(dst, ptr[rbx + (cb.carries_ + (physSlot - cb.bodyInputs_)) * sizeof(Pack_)]);
            }

            void EmitLoopStepGuardChecks(const CompiledBody_& cb) {
                for (const auto slot : cb.guards_.spots_) {
                    LoadLoopGuardValue(ymm0, slot, cb);
                    vandpd(ymm0, ymm6, ymm0);
                    vcmppd(ymm0, ymm0, ymm7, _CMP_NLT_UQ);
                    vorpd(ymm5, ymm5, ymm0);
                }
                for (const auto slot : cb.guards_.denominators_) {
                    LoadLoopGuardValue(ymm0, slot, cb);
                    vandpd(ymm1, ymm6, ymm0);
                    vcmppd(ymm1, ymm1, ymm7, _CMP_NLT_UQ);
                    vcmppd(ymm2, ymm0, ymm8, _CMP_EQ_OQ);
                    vorpd(ymm1, ymm1, ymm2);
                    vorpd(ymm13, ymm13, ymm1);
                }
                for (const auto slot : cb.guards_.degrees_) {
                    LoadLoopGuardValue(ymm0, slot, cb);
                    vcmppd(ymm1, ymm0, ymm9, _CMP_GE_OQ);
                    vcmppd(ymm2, ymm0, ymm10, _CMP_LE_OQ);
                    vandpd(ymm1, ymm1, ymm2);
                    vcmppd(ymm2, ymm0, ymm8, _CMP_EQ_OQ);
                    vorpd(ymm1, ymm1, ymm2);
                    vcmppd(ymm2, ymm0, ymm11, _CMP_EQ_OQ);
                    vorpd(ymm1, ymm1, ymm2);
                    vandnpd(ymm1, ymm1, ymm12);
                    vorpd(ymm14, ymm14, ymm1);
                }
            }

            void EmitLoopStepGuards(const CompiledBody_& cb, Xbyak::Label* failRet) {
                vxorpd(ymm5, ymm5, ymm5);
                vxorpd(ymm13, ymm13, ymm13);
                vxorpd(ymm14, ymm14, ymm14);
                vbroadcastsd(ymm6, ptr[rip + ConstLabelBits(0x7fffffffffffffffULL)]);
                vbroadcastsd(ymm7, ptr[rip + ConstLabelBits(0x7ff0000000000000ULL)]);
                if (!cb.guards_.denominators_.empty() || !cb.guards_.degrees_.empty())
                    vxorpd(ymm8, ymm8, ymm8);
                if (!cb.guards_.degrees_.empty()) {
                    vbroadcastsd(ymm9, ptr[rip + ConstLabel(EPSILON)]);
                    vbroadcastsd(ymm10, ptr[rip + ConstLabel(1.0 - EPSILON)]);
                    vbroadcastsd(ymm11, ptr[rip + ConstLabel(1.0)]);
                    vpcmpeqq(ymm12, ymm12, ymm12);
                }
                EmitLoopStepGuardChecks(cb);
                Xbyak::Label clean;
                vorpd(ymm0, ymm5, ymm13);
                vorpd(ymm0, ymm0, ymm14);
                vmovmskpd(eax, ymm0);
                test(eax, eax);
                jz(clean, T_NEAR);
                vorpd(ymm5, ymm5, ptr[rbp]);
                vmovapd(ptr[rbp], ymm5);
                vorpd(ymm13, ymm13, ptr[rbp + sizeof(Pack_)]);
                vmovapd(ptr[rbp + sizeof(Pack_)], ymm13);
                vorpd(ymm14, ymm14, ptr[rbp + 2 * sizeof(Pack_)]);
                vmovapd(ptr[rbp + 2 * sizeof(Pack_)], ymm14);
                cmp(qword[rsp + 320], 0);
                jne(*failRet, T_NEAR);
                L(clean);
            }

            void EmitLoopForwardStep(const LoopBody_& lb, const Primals_& bPlan, const CompiledBody_& cb, Xbyak::Label* failRet) {
                const size_t bFirst = lb.body_.Inputs();
                size_t ymm0Node = NO_OPERAND;
                for (auto i : bPlan.path_)
                    Forward(i, lb.body_.nodes_[i - bFirst], lb.body_, bPlan, &ymm0Node, true);
                for (size_t k = 0; k < lb.carries_; ++k) {
                    LoadOperandInto(ymm0, static_cast<Slot_>(lb.body_.outputs_[k]), lb.body_, bPlan, NO_OPERAND, true);
                    vmovapd(ptr[rbx + (cb.framePacks_ + k) * sizeof(Pack_)], ymm0);
                }
                if (!cb.guards_.Empty())
                    EmitLoopStepGuards(cb, failRet);
                if (forwardOnly_) {
                    for (size_t k = 0; k < lb.carries_; ++k) {
                        vmovapd(ymm0, ptr[rbx + (cb.framePacks_ + k) * sizeof(Pack_)]);
                        vmovapd(ptr[rbx + k * sizeof(Pack_)], ymm0);
                    }
                } else {
                    add(rbx, static_cast<std::int32_t>(cb.framePacks_ * sizeof(Pack_)));
                }
                if (lb.stepNormals_)
                    add(r12, static_cast<std::int32_t>(lb.stepNormals_ * sizeof(Pack_)));
                if (lb.stepParams_)
                    add(r14, static_cast<std::int32_t>(lb.stepParams_ * sizeof(double)));
            }

            void EmitLoopForwardGather(size_t invariants, size_t stepInputs) {
                Xbyak::Label gatherLoop;
                mov(r8, ptr[rsp + 328]);
                mov(r9, ptr[rsp + 336]);
                lea(r10, ptr[r13 + invariants * sizeof(Pack_)]);
                mov(ecx, static_cast<std::uint32_t>(stepInputs));
                L(gatherLoop);
                mov(eax, dword[r9]);
                vmovapd(ymm0, ptr[r8 + rax]);
                vmovapd(ptr[r10], ymm0);
                add(r9, static_cast<std::int32_t>(sizeof(std::uint32_t)));
                add(r10, static_cast<std::int32_t>(sizeof(Pack_)));
                dec(ecx);
                jnz(gatherLoop);
                mov(ptr[rsp + 336], r9);
            }

            void EmitLoopForwardBody(const LoopBody_& lb, const Primals_& bPlan, CompiledBody_* cb) {
                Xbyak::Label fwdLoop, doneRet, failRet;
                const int stackBytes = cb->needsOuter_ ? 344 : 328;
                L(cb->fwdLabel_);
                push(rbx);
                push(rbp);
                push(r12);
                push(r13);
                push(r14);
                push(r15);
                sub(rsp, stackBytes);
                for (int r = 6; r < 16; ++r)
                    vmovupd(ptr[rsp + (r - 6) * 32], Xbyak::Ymm(r));
                mov(rbx, rdi);
                mov(r12, rsi);
                mov(r13, rdx);
                mov(r14, rcx);
                mov(r15, r8);
                mov(rbp, r9);
                mov(ptr[rsp + 320], r10);
                if (cb->needsOuter_)
                    mov(ptr[rsp + 328], rax);
                if (lb.stepInputs_)
                    mov(ptr[rsp + 336], r11);

                L(fwdLoop);
                if (lb.stepInputs_)
                    EmitLoopForwardGather(lb.invariants_, lb.stepInputs_);
                EmitLoopForwardStep(lb, bPlan, *cb, &failRet);
                dec(r15);
                jnz(fwdLoop, T_NEAR);
                xor_(eax, eax);

                L(doneRet);
                for (int r = 6; r < 16; ++r)
                    vmovupd(Xbyak::Ymm(r), ptr[rsp + (r - 6) * 32]);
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
                mov(r8, ptr[rsp + 416]);
                mov(r9, ptr[rsp + 432]);
                lea(r10, ptr[r13 + invariants * sizeof(Pack_)]);
                lea(r11, ptr[rbp + invariants * sizeof(Pack_)]);
                vxorpd(ymm1, ymm1, ymm1);
                mov(ecx, static_cast<std::uint32_t>(stepInputs));
                L(gatherLoop);
                mov(eax, dword[r9]);
                vmovapd(ymm0, ptr[r8 + rax]);
                vmovapd(ptr[r10], ymm0);
                vmovapd(ptr[r11], ymm1);
                add(r9, static_cast<std::int32_t>(sizeof(std::uint32_t)));
                add(r10, static_cast<std::int32_t>(sizeof(Pack_)));
                add(r11, static_cast<std::int32_t>(sizeof(Pack_)));
                dec(ecx);
                jnz(gatherLoop);
                sub(qword[rsp + 432], static_cast<std::int32_t>(stepInputs * sizeof(std::uint32_t)));
            }

            void EmitLoopReverseScatter(size_t invariants, size_t stepInputs) {
                Xbyak::Label scatterLoop;
                mov(r8, ptr[rsp + 416]);
                mov(r9, ptr[rsp + 424]);
                lea(r10, ptr[rbp + invariants * sizeof(Pack_)]);
                mov(ecx, static_cast<std::uint32_t>(stepInputs));
                L(scatterLoop);
                mov(eax, dword[r9]);
                vmovapd(ymm0, ptr[r10]);
                vaddpd(ymm0, ymm0, ptr[r8 + rax]);
                vmovapd(ptr[r8 + rax], ymm0);
                add(r9, static_cast<std::int32_t>(sizeof(std::uint32_t)));
                add(r10, static_cast<std::int32_t>(sizeof(Pack_)));
                dec(ecx);
                jnz(scatterLoop);
                sub(qword[rsp + 424], static_cast<std::int32_t>(stepInputs * sizeof(std::uint32_t)));
            }

            void EmitLoopReverseStep(const LoopBody_& lb, const Primals_& bPlan, CompiledBody_* cb) {
                const size_t carryBase = lb.invariants_ + lb.stepInputs_;
                const size_t seedBase = carryBase + lb.carries_;
                if (lb.stepInputs_)
                    EmitLoopReverseGather(lb.invariants_, lb.stepInputs_);
                vxorpd(ymm0, ymm0, ymm0);
                for (size_t k = 0; k < lb.carries_; ++k)
                    vmovapd(ptr[rbp + (carryBase + k) * sizeof(Pack_)], ymm0);
                EmitMultiReverse(lb.body_, bPlan, true, &cb->adjPacks_);
                if (lb.stepInputs_)
                    EmitLoopReverseScatter(lb.invariants_, lb.stepInputs_);
                for (size_t k = 0; k < lb.carries_; ++k) {
                    vmovapd(ymm0, ptr[rbp + (carryBase + k) * sizeof(Pack_)]);
                    vmovapd(ptr[rbp + (seedBase + k) * sizeof(Pack_)], ymm0);
                }
                sub(rbx, static_cast<std::int32_t>(cb->framePacks_ * sizeof(Pack_)));
                if (lb.stepNormals_)
                    sub(r12, static_cast<std::int32_t>(lb.stepNormals_ * sizeof(Pack_)));
                if (lb.stepParams_)
                    sub(r14, static_cast<std::int32_t>(lb.stepParams_ * sizeof(double)));
            }

            void EmitLoopReverseBody(const LoopBody_& lb, const Primals_& bPlan, CompiledBody_* cb) {
                Xbyak::Label revLoop;
                const int stackBytes = cb->needsOuter_ ? 440 : 424;
                L(cb->revLabel_);
                push(rbx);
                push(rbp);
                push(r12);
                push(r13);
                push(r14);
                push(r15);
                sub(rsp, stackBytes);
                for (int r = 3; r < 16; ++r)
                    vmovupd(ptr[rsp + (r - 3) * 32], Xbyak::Ymm(r));
                mov(rbx, rdi);
                mov(r12, rsi);
                mov(r13, rdx);
                mov(r14, rcx);
                mov(r15, r8);
                mov(rbp, r9);
                if (cb->needsOuter_)
                    mov(ptr[rsp + 416], r10);
                if (lb.stepInputs_) {
                    mov(ptr[rsp + 424], r11);
                    mov(ptr[rsp + 432], rax);
                }
                L(revLoop);
                EmitLoopReverseStep(lb, bPlan, cb);
                dec(r15);
                jnz(revLoop, T_NEAR);
                for (int r = 3; r < 16; ++r)
                    vmovupd(Xbyak::Ymm(r), ptr[rsp + (r - 3) * 32]);
                add(rsp, stackBytes);
                pop(r15);
                pop(r14);
                pop(r13);
                pop(r12);
                pop(rbp);
                pop(rbx);
                ret();
            }

            void InitLookupTables(const Graph_& graph) {
                size_t total = graph.tables_.size();
                for (const auto& lb : graph.loopBodies_)
                    total += lb->body_.tables_.size();
                lookupTables_.reserve(total);
                const auto pushTables = [&](const std::vector<Table2D_>& tables) {
                    for (const auto& t : tables) {
                        Admit(t.baseSlot_ + t.rows_ * t.cols_ <= graph.active_, "JIT table outside active inputs");
                        lookupTables_.push_back(Lookup2DRuntime_::Build(t));
                    }
                };
                outerTableOffset_ = 0;
                pushTables(graph.tables_);
                bodyTableOffset_.resize(graph.loopBodies_.size());
                for (size_t b = 0; b < graph.loopBodies_.size(); ++b) {
                    bodyTableOffset_[b] = lookupTables_.size();
                    pushTables(graph.loopBodies_[b]->body_.tables_);
                }
            }

            void EmitLoopBodies(const Graph_& graph) {
                compiledBodies_.resize(graph.loopBodies_.size());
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
                    cb.guards_ = lb.body_.guards_;
                    const Primals_ bPlan(lb.body_, &cb.guards_, true, forwardOnly_, fma_);
                    cb.framePacks_ = lb.carries_ + (bPlan.count_ - lb.body_.Inputs());
                    cb.adjPacks_ = forwardOnly_ ? 0 : (lb.body_.active_ + lb.carries_);
                    loopMode_ = {true,          lb.invariants_,    lb.stepInputs_,   lb.carries_,        lb.stepParams_,
                                 lb.stepNormals_, lb.body_.Inputs(), lb.body_.active_, bodyTableOffset_[b]};
                    EmitLoopForwardBody(lb, bPlan, &cb);
                    if (!forwardOnly_)
                        EmitLoopReverseBody(lb, bPlan, &cb);
                    loopMode_ = {};
                }
            }

            size_t PlanLoopWorkspace(const Graph_& graph, const Primals_& plan, size_t basePacks) {
                if (graph.loopCalls_.empty())
                    return basePacks;
                size_t maxInv = 0, maxAdj = 0;
                for (const auto& cb : compiledBodies_) {
                    maxInv = std::max(maxInv, cb.invariants_ + cb.stepInputs_);
                    maxAdj = std::max(maxAdj, cb.adjPacks_);
                }
                loopFailOffset_ = basePacks;
                loopDiscardOffset_ = loopFailOffset_ + 3;
                loopInvOffset_ = loopDiscardOffset_ + 1;
                loopAdjOffset_ = loopInvOffset_ + maxInv;
                size_t cursor = loopAdjOffset_ + maxAdj;
                const size_t nCalls = graph.loopCalls_.size();
                loopCarrySeedOffset_.resize(nCalls);
                loopTapeOffset_.resize(nCalls);
                callParamIndex_.assign(nCalls, NO_OPERAND);
                callStepInIndex_.assign(nCalls, NO_OPERAND);
                for (size_t c = 0; c < nCalls; ++c) {
                    const auto& call = graph.loopCalls_[c];
                    const auto& cb = compiledBodies_[call.bodyId_];
                    loopCarrySeedOffset_[c] = cursor;
                    if (!forwardOnly_)
                        cursor += cb.carries_;
                    loopTapeOffset_[c] = cursor;
                    const size_t tapePacks = forwardOnly_ ? (cb.framePacks_ + cb.carries_) : (call.steps_ * cb.framePacks_ + cb.carries_);
                    Admit(cursor + tapePacks <= (size_t{1} << 25), "JIT workspace offset limit");
                    cursor += tapePacks;
                    if (!call.stepParams_.empty()) {
                        callParamIndex_[c] = stepParamPool_.size();
                        stepParamPool_.emplace_back(call.stepParams_, Xbyak::Label{});
                    }
                    if (!call.stepInputs_.empty()) {
                        std::vector<std::uint32_t> offsets;
                        offsets.reserve(call.stepInputs_.size());
                        for (const size_t s : call.stepInputs_) {
                            const Slot_ addr = plan.address_[s];
                            Admit(addr != NO_SLOT && static_cast<size_t>(addr) * sizeof(Pack_) <= std::numeric_limits<std::uint32_t>::max(),
                                  "JIT step input offset limit");
                            offsets.push_back(static_cast<std::uint32_t>(static_cast<size_t>(addr) * sizeof(Pack_)));
                        }
                        callStepInIndex_[c] = stepU32Pool_.size();
                        stepU32Pool_.emplace_back(std::move(offsets), Xbyak::Label{});
                    }
                }
                return cursor;
            }

            void EmitPrepareEntry(const Graph_& graph, const Primals_& plan) {
                if (plan.market_.empty())
                    return;
                hasPrepare_ = true;
                const auto first = graph.Inputs();
                endbr64();
                push(rbx);
#ifdef _WIN32
                mov(rbx, rcx);
#else
                mov(rbx, rdi);
#endif
                size_t ymm0Node = NO_OPERAND;
                for (auto i : plan.market_)
                    Forward(i, graph.nodes_[i - first], graph, plan, &ymm0Node, false);
                vzeroupper();
                pop(rbx);
                ret();
            }

            static bool UseSharedLoopReverse(const Graph_& raw, const Graph_& graph) {
                return !graph.loopCalls_.empty() && (raw.IsMultiOutput() || graph.root_ >= graph.active_);
            }

            void EmitForwardPathSub(const Graph_& graph, const Primals_& plan) {
                if (graph.loopCalls_.empty())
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

            void EmitReversePathSub(const Graph_& raw, const Graph_& graph, const Primals_& plan) {
                if (!UseSharedLoopReverse(raw, graph))
                    return;
                L(reverseSubLabel_);
                // Caller holds rsp % 16 == 0; call + sub(rsp, 8) preserves 16-byte alignment.
                sub(rsp, 8);
                EmitMultiReverse(graph, plan, true);
                add(rsp, 8);
                ret();
            }

            void EmitForwardEntry(const Graph_& graph, Xbyak::Label* forwardBatchBody) {
                forwardOffset_ = getSize();
                endbr64();
#ifdef _WIN32
                lea(rdx, ptr[rcx + graph.active_ * sizeof(Pack_)]);
                mov(r8d, 1);
                xor_(r9d, r9d);
#else
                lea(rsi, ptr[rdi + graph.active_ * sizeof(Pack_)]);
                mov(edx, 1);
                xor_(ecx, ecx);
#endif
                jmp(*forwardBatchBody, T_NEAR);
            }

            void EmitReverseEntry(const Graph_& raw, const Graph_& graph, const Primals_& plan) {
                reverseOffset_ = getSize();
                endbr64();
                if (!UseSharedLoopReverse(raw, graph)) {
                    EmitSpacePrologue();
                    EmitMultiReverse(graph, plan, false);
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
                lea(r12, ptr[rbx + graph.active_ * sizeof(Pack_)]);
                call(reverseSubLabel_);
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
                if (!graph.loopCalls_.empty()) {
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
                    vmovapd(ymm0, PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vmovapd(ptr[r15 + k * sizeof(Pack_)], ymm0);
                }
                add(r15, static_cast<std::int32_t>(outCount * sizeof(Pack_)));
                L(skipStore);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * sizeof(Pack_)));
                inc(r14);
                cmp(r14, r13);
                jb(loop, T_NEAR);

                L(done);
                EmitEpilogue();
            }

            void EmitForwardBatchSumEntry(const Graph_& graph, const Primals_& plan) {
                forwardBatchSumOffset_ = getSize();
                endbr64();
                EmitBatchPrologue();
                Xbyak::Label loop, done, fail;
                xor_(r14d, r14d);
                test(r13, r13);
                jz(done, T_NEAR);

                L(loop);
                EmitBatchForward(graph, plan, &fail);
                EmitBatchGuards(graph, plan, &fail);
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    vmovapd(ymm0, ptr[r15 + k * sizeof(Pack_)]);
                    vaddpd(ymm0, ymm0, PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vmovapd(ptr[r15 + k * sizeof(Pack_)], ymm0);
                }
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * sizeof(Pack_)));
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
                    lea(r9, ptr[rbx + graph.active_ * sizeof(Pack_)]);
                    mov(ecx, static_cast<std::uint32_t>(graph.normals_));
                    L(copyNormals);
                    vmovapd(ymm0, ptr[r8]);
                    vmovapd(ptr[r9], ymm0);
                    add(r8, sizeof(Pack_));
                    add(r9, sizeof(Pack_));
                    dec(ecx);
                    jnz(copyNormals);
                }
                lea(rax, ptr[r14 + 1]);
                EmitEpilogue();
            }

            void EmitBatchForward(const Graph_& graph, const Primals_& plan, Xbyak::Label* batchFail) {
                if (!graph.loopCalls_.empty()) {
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
                if (UseSharedLoopReverse(raw, graph)) {
                    call(reverseSubLabel_);
                    return;
                }
                if (raw.IsMultiOutput()) {
                    EmitMultiReverse(graph, plan, true);
                    return;
                }
                const auto first = graph.Inputs();
                activeRevInvs_ = nullptr;
                Scratch_ scratch(graph, raw.Seed(), true);
                EmitTrivialRootSeed(raw, graph);
                for (size_t i = graph.Slots(); i-- > first;) {
                    if (!plan.use_[i].reverse_)
                        continue;
                    if (graph.nodes_[i - first].op_ != Op_::LOOP)
                        FlushRevInvsIfContains(i, graph, plan, &scratch);
                    ReverseSingle(i, graph.nodes_[i - first], graph, plan, &scratch);
                }
                FlushActiveRevInvs(graph, plan, &scratch);
                workspacePacks_ = std::max(workspacePacks_, primalPacks_ + scratch.count_);
            }

            void EmitPathAndReverse(const Graph_& raw, const Graph_& graph, const Primals_& plan, Xbyak::Label* batchFail) {
                EmitBatchForward(graph, plan, batchFail);
                Xbyak::Label skipGuards;
                test(r15, r15);
                jz(skipGuards, T_NEAR);
                EmitBatchGuards(graph, plan, batchFail);
                for (size_t k = 0; k < graph.OutputCount(); ++k) {
                    vmovapd(ymm0, ptr[r15 + k * sizeof(Pack_)]);
                    vaddpd(ymm0, ymm0, PrimalAddress(static_cast<Slot_>(graph.OutputAt(k)), graph, plan, true));
                    vmovapd(ptr[r15 + k * sizeof(Pack_)], ymm0);
                }
                L(skipGuards);
                EmitBatchReverse(raw, graph, plan);
            }

            void EmitFullAadEntries(const Graph_& raw, const Graph_& graph, const Primals_& plan) {
                EmitReversePathSub(raw, graph, plan);
                runOffset_ = getSize();
                Xbyak::Label batchBody, batchLoop, batchDone, batchFail;
                EmitSinglePackEntry(raw, graph, &batchBody);
                batchOffset_ = getSize();
                endbr64();
                L(batchBody);
                EmitBatchPrologue();
                xor_(r14d, r14d);
                test(r13, r13);
                jz(batchDone, T_NEAR);
                L(batchLoop);
                EmitPathAndReverse(raw, graph, plan, &batchFail);
                if (graph.normals_)
                    add(r12, static_cast<std::int32_t>(graph.normals_ * sizeof(Pack_)));
                inc(r14);
                cmp(r14, r13);
                jb(batchLoop, T_NEAR);
                L(batchDone);
                xor_(eax, eax);
                EmitEpilogue();
                L(batchFail);
                EmitBatchFailure(graph);
                EmitReverseEntry(raw, graph, plan);
            }

        public:
            explicit Code_(const Graph_& raw, bool forwardOnly = false)
                : CodeGenerator(4096, Xbyak::AutoGrow), forwardOnly_(forwardOnly), fma_(HasFma()) {
                const Graph_ graph = Simplify(raw);
                guards_ = graph.guards_;
                const auto slots = graph.Slots();
                Admit(slots <= MAX_SLOTS && graph.root_ < slots, "Invalid JIT graph");
                const Primals_ plan(graph, &guards_, false, forwardOnly_, fma_);
                activeInputs_ = graph.active_;
                passiveParams_ = graph.passiveParams_;
                passiveOffset_ = plan.count_;
                InitLookupTables(graph);
                EmitPrepareEntry(graph, plan);
                EmitLoopBodies(graph);
                primalPacks_ = PlanLoopWorkspace(graph, plan, plan.count_ + passiveParams_);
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
                workspacePacks_ = forwardOnly_ ? primalPacks_ : (primalPacks_ + activeInputs_ + outCount);

                EmitForwardPathSub(graph, plan);
                if (!forwardOnly_)
                    EmitFullAadEntries(raw, graph, plan);

                Xbyak::Label forwardBatchBody;
                EmitForwardEntry(graph, &forwardBatchBody);
                EmitForwardBatchEntry(graph, plan, &forwardBatchBody);
                EmitForwardBatchSumEntry(graph, plan);

                EmitConstPool();
                EmitStepParamPool();
                EmitStepU32Pool();
                readyRE();
            }

            [[nodiscard]] Kernel_ Kernel(const std::shared_ptr<const Code_>& owner, bool hit) const {
                const auto base = getCode<std::uint8_t*>();
                const auto prepare = hasPrepare_ ? getCode<Kernel_::Entry_>() : nullptr;
                const auto run = forwardOnly_ ? nullptr : reinterpret_cast<Kernel_::Entry_>(base + runOffset_);
                const auto forward = reinterpret_cast<Kernel_::Entry_>(base + forwardOffset_);
                const auto reverse = forwardOnly_ ? nullptr : reinterpret_cast<Kernel_::Entry_>(base + reverseOffset_);
                const auto runBatch = forwardOnly_ ? nullptr : reinterpret_cast<Kernel_::BatchEntry_>(base + batchOffset_);
                const auto forwardBatch = reinterpret_cast<Kernel_::ForwardBatchEntry_>(base + forwardBatchOffset_);
                const auto forwardBatchSum = reinterpret_cast<Kernel_::BatchEntry_>(base + forwardBatchSumOffset_);
                return {owner,
                        prepare,
                        run,
                        forward,
                        reverse,
                        runBatch,
                        forwardBatch,
                        forwardBatchSum,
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
                        passiveParams_,
                        passiveOffset_};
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
                for (double v : c.stepParams_) {
                    std::uint64_t bits;
                    std::memcpy(&bits, &v, sizeof(bits));
                    h = Mix64(h, bits);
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

        class KernelCache_ {
            static constexpr size_t CAPACITY = 64;
            struct Entry_ {
                std::uint64_t hash_;
                Graph_ graph_;
                std::shared_ptr<const Code_> code_;
            };
            std::mutex mutex_;
            std::list<Entry_> lru_;
            std::unordered_multimap<std::uint64_t, std::list<Entry_>::iterator> index_;

            std::shared_ptr<const Code_> FindLocked(std::uint64_t hash, const Graph_& graph) {
                const auto range = index_.equal_range(hash);
                for (auto it = range.first; it != range.second; ++it) {
                    if (it->second->graph_ == graph) {
                        lru_.splice(lru_.begin(), lru_, it->second);
                        return it->second->code_;
                    }
                }
                return {};
            }

            void EvictOldestLocked() {
                const auto victim = std::prev(lru_.end());
                const auto vrange = index_.equal_range(victim->hash_);
                for (auto vit = vrange.first; vit != vrange.second; ++vit) {
                    if (vit->second == victim) {
                        index_.erase(vit);
                        break;
                    }
                }
                lru_.pop_back();
            }

        public:
            Kernel_ GetOrCompile(const Graph_& graph, bool forwardOnly = false) {
                const std::uint64_t hash = HashGraph(graph);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (auto existing = FindLocked(hash, graph))
                        return existing->Kernel(existing, true);
                }
                std::shared_ptr<const Code_> compiled;
                try {
                    compiled = std::make_shared<Code_>(graph, forwardOnly);
                } catch (const Xbyak::Error&) {
                    throw Unsupported_{"Native code allocation or emission failed"};
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (auto existing = FindLocked(hash, graph))
                        return existing->Kernel(existing, true);
                    if (lru_.size() >= CAPACITY)
                        EvictOldestLocked();
                    lru_.push_front(Entry_{hash, graph, compiled});
                    index_.emplace(hash, lru_.begin());
                }
                return compiled->Kernel(compiled, false);
            }
        };
    } // namespace

    bool Available() { return HasAvx2(); }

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

    Kernel_ Compile(const Graph_& graph) {
        Admit(Available(), "AVX2 unavailable");
        static KernelCache_ cache;
        return cache.GetOrCompile(graph, false);
    }

    Kernel_ CompileForward(const Graph_& graph) {
        Admit(Available(), "AVX2 unavailable");
        static KernelCache_ forwardCache;
        return forwardCache.GetOrCompile(graph, true);
    }
#else
    bool Available() { return false; }
    void Kernel_::Validate(const Pack_*, size_t) const { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ Compile(const Graph_&) { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ CompileForward(const Graph_&) { throw Unsupported_{"Native JIT disabled"}; }
#endif
} // namespace Dal::AAD::Jit
