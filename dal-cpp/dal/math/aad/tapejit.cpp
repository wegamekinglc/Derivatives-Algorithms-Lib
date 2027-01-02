#include <chrono>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/native.hpp>
#include <memory>

#ifdef DAL_AAD_JIT_X64
#include <cstring>
#include <dal/math/aad/sharedsecondorder.hpp>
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

namespace Dal::AAD {
    namespace {
        thread_local SweepStatistics_ statistics;
    }

    SweepStatistics_ SweepStatistics() { return statistics; }

    namespace Jit {
        void CountSweep(bool jit) { ++(jit ? statistics.jit_ : statistics.aadet_); }
        void CountCompile(size_t codeBytes, double compileSeconds) {
            statistics.codeBytes_ += codeBytes;
            statistics.compileSeconds_ += compileSeconds;
        }

#ifdef DAL_AAD_JIT_X64
        namespace {
            // Fixed kernels depend on the sweep shape, never on the length of a recording.
            constexpr size_t KERNEL_CAPACITY = 4096;

            // System V: rdi and rsi bound one contiguous node range. rdx is the adjoint width.
            class SweepCode_ final : private Xbyak::CodeGenerator {
                static constexpr auto LAYOUT = NativeOperations_::NodeLayout();
                Xbyak::Label next_, done_;

                static_assert(sizeof(TapeEdge_) == 16 && offsetof(TapeEdge_, derivative_) == 0 && offsetof(TapeEdge_, destination_) == 8 &&
                              offsetof(TapeEdge_, secondDerivative_) == 8);
                void LoadEdges() { mov(r8, ptr[rsi + LAYOUT.edges_]); }

                void WeightedProducts() {
                    vmulsd(xmm1, xmm0, ptr[rsi + LAYOUT.derivative_]);
                    vmulsd(xmm2, xmm0, ptr[rsi + LAYOUT.edges_]);
                }

                void Accumulate(const Xbyak::Xmm& contribution, const Xbyak::Address& destination) {
                    vaddsd(contribution, contribution, destination);
                    vmovsd(destination, contribution);
                }

                void TrailingUnit(Xbyak::Label& trailing) {
                    Xbyak::Label step;
                    // Forward only an unaliased predecessor within this sweep.
                    constexpr int stride = sizeof(TapNode_);
                    L(step);
                    sub(rsi, stride);
                    sub(r10, stride);
                    movsxd(rcx, dword[rsi + LAYOUT.count_]);
                    and_(rax, ~NodeDetail::TAG_MASK);
                    vmovq(r9, xmm1);
                    vmovapd(xmm0, xmm1);
                    mov(qword[r10], 0);
                    add(r9, r9);
                    jz(next_);
                    L(trailing);
                    WeightedProducts();
                    Accumulate(xmm1, ptr[r10 - stride]);
                    Accumulate(xmm2, ptr[r10 + rax]);
                    Accumulate(xmm0, ptr[r10 + rcx]);
                    // A later contribution may have changed the stored predecessor.
                    cmp(rax, -stride);
                    je(next_);
                    cmp(rcx, -stride);
                    je(next_);
                    cmp(rsi, rdi);
                    je(done_);
                    movsxd(rax, dword[rsi + static_cast<int>(LAYOUT.offset_) - stride]);
                    mov(r9d, eax);
                    and_(r9d, NodeDetail::TAG_MASK);
                    cmp(r9d, NodeDetail::UNIT_LAST);
                    je(step);
                    jmp(next_);
                }

                void InlineWeights() {
                    Xbyak::Label pair, weighted, trailing;
                    movsxd(rcx, ecx);
                    and_(rax, ~NodeDetail::TAG_MASK);
                    cmp(r9d, NodeDetail::UNIT_LAST);
                    je(trailing);
                    WeightedProducts();
                    cmp(r9d, NodeDetail::PAIR);
                    je(pair);
                    lea(r11, ptr[r10 - sizeof(TapNode_)]);
                    vaddsd(xmm3, xmm0, ptr[r10 + rcx]);
                    vmovsd(ptr[r10 + rcx], xmm3);
                    jmp(weighted);
                    L(pair);
                    lea(r11, ptr[r10 + rcx]);
                    L(weighted);
                    Accumulate(xmm1, ptr[r11]);
                    Accumulate(xmm2, ptr[r10 + rax]);
                    jmp(next_);
                    TrailingUnit(trailing);
                }

                void Scalar(bool multi) {
                    Xbyak::Label zero, packed;
                    if (multi)
                        mov(r10, ptr[rsi + LAYOUT.vector_]);
                    else
                        lea(r10, ptr[rsi + LAYOUT.scalar_]);
                    // Load the seed directly into the FP dependency chain.
                    vmovsd(xmm0, ptr[r10]);
                    mov(rax, ptr[r10]);
                    mov(qword[r10], 0);
                    add(rax, rax);
                    jz(multi ? next_ : zero);
                    if (!multi) {
                        Xbyak::Label stored, ordinary;
                        movsxd(rax, dword[rsi + LAYOUT.offset_]);
                        mov(r9d, eax);
                        and_(r9d, NodeDetail::TAG_MASK);
                        cmp(r9d, NodeDetail::SUM);
                        jne(ordinary);
                        mov(r11, ptr[rsi + LAYOUT.edges_]);
                        vmulsd(xmm1, xmm0, ptr[rsi + LAYOUT.derivative_]);
                        Accumulate(xmm0, ptr[r10 + rax - NodeDetail::SUM]);
                        Accumulate(xmm1, ptr[r11]);
                        jmp(next_);
                        L(ordinary);
                        test(rax, rax);
                        jz(stored);
                        test(al, 1);
                        jnz(packed);
                        vmulsd(xmm1, xmm0, ptr[rsi + LAYOUT.derivative_]);
                        vaddsd(xmm1, xmm1, ptr[r10 + rax]);
                        vmovsd(ptr[r10 + rax], xmm1);
                        dec(ecx);
                        jz(next_);
                        L(stored);
                    }
                    LoadEdges();
                    Xbyak::Label single, edge;
                    cmp(rcx, 1);
                    je(single);
                    // Issue both products before the ordered updates for aliased destinations.
                    mov(rax, ptr[r8 + 8]);
                    vmulsd(xmm1, xmm0, ptr[r8]);
                    mov(r11, ptr[r8 + 24]);
                    vmulsd(xmm2, xmm0, ptr[r8 + 16]);
                    vaddsd(xmm1, xmm1, ptr[rax]);
                    vmovsd(ptr[rax], xmm1);
                    vaddsd(xmm2, xmm2, ptr[r11]);
                    vmovsd(ptr[r11], xmm2);
                    cmp(rcx, 2);
                    je(next_);
                    // A multiply followed by an addition has three active inputs.
                    mov(rax, ptr[r8 + 40]);
                    vmulsd(xmm1, xmm0, ptr[r8 + 32]);
                    vaddsd(xmm1, xmm1, ptr[rax]);
                    vmovsd(ptr[rax], xmm1);
                    cmp(rcx, 3);
                    je(next_);
                    add(r8, 48);
                    sub(rcx, 3);
                    L(edge);
                    mov(rax, ptr[r8 + 8]);
                    vmulsd(xmm1, xmm0, ptr[r8]);
                    vaddsd(xmm1, xmm1, ptr[rax]);
                    vmovsd(ptr[rax], xmm1);
                    add(r8, 16);
                    dec(rcx);
                    jnz(edge);
                    jmp(next_);
                    L(single);
                    mov(rax, ptr[r8 + 8]);
                    vmulsd(xmm1, xmm0, ptr[r8]);
                    vaddsd(xmm1, xmm1, ptr[rax]);
                    vmovsd(ptr[rax], xmm1);
                    jmp(next_);
                    if (!multi) {
                        L(packed);
                        InlineWeights();
                        // Sparse Jacobian rows leave long runs of positive zero seeds.
                        // Negative zero still takes the ordinary clear path.
                        L(zero);
                        constexpr int stride = sizeof(TapNode_);
                        lea(r9, ptr[rsi - 4 * stride]);
                        cmp(r9, rdi);
                        jb(next_);
                        for (int i = 0; i < 4; ++i) {
                            cmp(qword[rsi + static_cast<int>(LAYOUT.scalar_) - stride], 0);
                            jne(next_);
                            sub(rsi, stride);
                        }
                        jmp(zero);
                    }
                }

                // r11 holds the sole nonzero lane. Only positive zeroes may be left untouched.
                void Sparse(size_t width) {
                    Xbyak::Label scan, skip, dense, edge, selected;
                    if (width) {
                        Xbyak::Label general;
                        mov(rax, ptr[r10]);
                        add(rax, rax);
                        jz(general);
                        cmp(qword[r10 + 8], 0);
                        jne(dense);
                        // Common single-seed case. Test the remaining lanes four at a time.
                        vmovupd(xmm1, ptr[r10 + 16]);
                        for (size_t i = 4; i < width; i += 4)
                            vpor(ymm1, ymm1, ptr[r10 + i * 8]);
                        vptest(ymm1, ymm1);
                        jnz(dense);
                        xor_(r11d, r11d);
                        jmp(selected);
                        L(general);
                    }
                    xor_(eax, eax);
                    mov(r11, rdx);
                    L(scan);
                    cmp(qword[r10 + rax * 8], 0);
                    je(skip);
                    cmp(r11, rdx);
                    jne(dense);
                    mov(r11, rax);
                    L(skip);
                    inc(rax);
                    cmp(rax, rdx);
                    jb(scan);
                    cmp(r11, rdx);
                    je(next_);
                    mov(rax, ptr[r10 + r11 * 8]);
                    add(rax, rax);
                    jz(dense);
                    L(selected);
                    vmovsd(xmm0, ptr[r10 + r11 * 8]);
                    mov(qword[r10 + r11 * 8], 0);
                    LoadEdges();
                    L(edge);
                    mov(rax, ptr[r8 + 8]);
                    vmulsd(xmm1, xmm0, ptr[r8]);
                    vaddsd(xmm1, xmm1, ptr[rax + r11 * 8]);
                    vmovsd(ptr[rax + r11 * 8], xmm1);
                    add(r8, 16);
                    dec(rcx);
                    jnz(edge);
                    jmp(next_);
                    L(dense);
                }

                void CheckFinite(size_t offset, Xbyak::Label& exceptional) {
                    mov(r11, ptr[r8 + offset]);
                    add(r11, r11);
                    shr(r11, 53);
                    cmp(r11, 2047);
                    je(exceptional);
                }

                void VectorGroups(size_t width, bool unit, bool carry = false) {
                    for (size_t i = 0; i + 4 <= width; i += 4) {
                        const auto seed = Xbyak::Ymm(static_cast<int>(3 + i / 4));
                        if (!unit) {
                            if (width <= 16)
                                vmulpd(ymm1, ymm0, seed);
                            else
                                vmulpd(ymm1, ymm0, ptr[r10 + i * 8]);
                        }
                        vaddpd(ymm1, unit ? seed : ymm1, ptr[rax + i * 8]);
                        vmovupd(ptr[rax + i * 8], ymm1);
                        if (carry)
                            vmovapd(i ? ymm6 : ymm5, ymm1);
                    }
                }

                void FixedEdge(size_t width, size_t index = 0) {
                    mov(rax, ptr[r8 + 8 + index * 16]);
                    vbroadcastsd(ymm0, ptr[r8 + index * 16]);
                    VectorGroups(width, false);
                    size_t i = width - width % 4;
                    if (i + 2 <= width) {
                        vmulpd(xmm1, xmm0, ptr[r10 + i * 8]);
                        vaddpd(xmm1, xmm1, ptr[rax + i * 8]);
                        vmovupd(ptr[rax + i * 8], xmm1);
                        i += 2;
                    }
                    if (i < width) {
                        vmulsd(xmm1, xmm0, ptr[r10 + i * 8]);
                        vaddsd(xmm1, xmm1, ptr[rax + i * 8]);
                        vmovsd(ptr[rax + i * 8], xmm1);
                    }
                }

                void VariableEdge(bool skipZero, size_t offset = 0) {
                    Xbyak::Label loop, skip;
                    vmovsd(xmm0, ptr[r8 + offset]);
                    xor_(r11d, r11d);
                    L(loop);
                    vmovsd(xmm1, ptr[r10 + r11 * 8]);
                    if (skipZero) {
                        vpsllq(xmm2, xmm1, 1);
                        vptest(xmm2, xmm2);
                        jz(skip);
                    }
                    vmulsd(xmm1, xmm0, xmm1);
                    vaddsd(xmm1, xmm1, ptr[rax + r11 * 8]);
                    vmovsd(ptr[rax + r11 * 8], xmm1);
                    L(skip);
                    inc(r11);
                    cmp(r11, rdx);
                    jb(loop);
                }

                void PackedVector(size_t width, Xbyak::Label& clear, Xbyak::Label& seeds) {
                    Xbyak::Label regular, exceptional[2], resume[2];
                    // Only packed vector nodes have a displacement in a multi-result recording.
                    movsxd(r9, dword[rsi + LAYOUT.offset_]);
                    test(r9, r9);
                    jz(regular);
                    movsxd(rcx, ecx);
                    for (size_t i = 0; i < 2; ++i) {
                        if (i == 0)
                            mov(rax, ptr[rsi + LAYOUT.vector_ - sizeof(TapNode_)]);
                        else
                            mov(rax, ptr[rsi + r9 + LAYOUT.vector_ - NodeDetail::VECTOR_UNIT_LAST]);
                        CheckFinite(i * 8, exceptional[i]);
                        vbroadcastsd(ymm0, ptr[r8 + i * 8]);
                        VectorGroups(width, false, width == 8 && i == 0);
                        L(resume[i]);
                    }
                    mov(rax, ptr[rsi + rcx + LAYOUT.vector_]);
                    VectorGroups(width, true);
                    if (width == 8) {
                        // Forward the two accumulated groups only within this range and only if later updates did not alias them.
                        constexpr int stride = sizeof(TapNode_);
                        cmp(rsi, rdi);
                        je(clear);
                        cmp(r9, NodeDetail::VECTOR_UNIT_LAST - stride);
                        je(clear);
                        cmp(rcx, -stride);
                        je(clear);
                        vxorpd(ymm0, ymm0, ymm0);
                        vmovupd(ptr[r10], ymm0);
                        vmovupd(ptr[r10 + 32], ymm0);
                        sub(rsi, stride);
                        mov(ecx, dword[rsi + LAYOUT.count_]);
                        test(ecx, ecx);
                        jz(next_);
                        mov(r10, ptr[rsi + LAYOUT.vector_]);
                        vmovapd(ymm3, ymm5);
                        vmovapd(ymm4, ymm6);
                        jmp(seeds);
                    } else
                        jmp(clear);
                    for (size_t i = 0; i < 2; ++i) {
                        L(exceptional[i]);
                        VariableEdge(true, i * 8);
                        if (width == 8 && i == 0) {
                            vmovupd(ymm5, ptr[rax]);
                            vmovupd(ymm6, ptr[rax + 32]);
                        }
                        jmp(resume[i]);
                    }
                    L(regular);
                }

                void LoadSeeds(size_t width, Xbyak::Label& clear, Xbyak::Label& seeds) {
                    Xbyak::Label check, scan, active;
                    mov(r10, ptr[rsi + LAYOUT.vector_]);
                    if (!width || width >= 32) {
                        cmp(rdx, 32);
                        jb(check);
                        Sparse(width);
                    }
                    L(check);
                    if (width == 8) {
                        // Reuse the two source registers for the sweep. Ignore both signs of zero.
                        vmovupd(ymm3, ptr[r10]);
                        vmovupd(ymm4, ptr[r10 + 32]);
                        L(seeds);
                        vpor(ymm0, ymm3, ymm4);
                        vpsllq(ymm0, ymm0, 1);
                        vptest(ymm0, ymm0);
                        jz(clear);
                    } else {
                        xor_(eax, eax);
                        L(scan);
                        mov(r11, ptr[r10 + rax * 8]);
                        add(r11, r11);
                        jnz(active);
                        inc(rax);
                        cmp(rax, rdx);
                        jb(scan);
                        jmp(clear);
                        L(active);
                    }
                }

                void TryFixedEdges(size_t width, Xbyak::Label& clear, Xbyak::Label& seeds, Xbyak::Label& edge) {
                    if (width != 8)
                        for (size_t i = 0; i + 4 <= width; i += 4)
                            vmovupd(Xbyak::Ymm(static_cast<int>(3 + i / 4)), ptr[r10 + i * 8]);
                    if (NodeDetail::PackedWidth(width))
                        PackedVector(width, clear, seeds);
                    cmp(rcx, 3);
                    jne(edge);
                    for (size_t i = 0; i < 3; ++i)
                        CheckFinite(i * 16, edge);
                    for (size_t i = 0; i < 3; ++i)
                        FixedEdge(width, i);
                    jmp(clear);
                }

                void Vector(size_t width) {
                    Xbyak::Label edge, exceptional, advance, clear, zero, seeds;
                    LoadSeeds(width, clear, seeds);
                    LoadEdges();
                    if (width >= 4 && width <= 16)
                        TryFixedEdges(width, clear, seeds, edge);
                    L(edge);
                    // A nonfinite derivative must never contaminate an unseeded output.
                    CheckFinite(0, exceptional);
                    if (width)
                        FixedEdge(width);
                    else {
                        mov(rax, ptr[r8 + 8]);
                        VariableEdge(false);
                    }
                    jmp(advance);
                    L(exceptional);
                    mov(rax, ptr[r8 + 8]);
                    VariableEdge(true);
                    L(advance);
                    add(r8, 16);
                    dec(rcx);
                    jnz(edge);
                    L(clear);
                    if (width) {
                        vxorpd(ymm0, ymm0, ymm0);
                        size_t i = 0;
                        for (; i + 4 <= width; i += 4)
                            vmovupd(ptr[r10 + i * 8], ymm0);
                        for (; i < width; ++i)
                            mov(qword[r10 + i * 8], 0);
                    } else {
                        mov(rax, rdx);
                        L(zero);
                        dec(rax);
                        mov(qword[r10 + rax * 8], 0);
                        jnz(zero);
                    }
                    jmp(next_);
                }

                void EmitPrologue() {
#ifdef _WIN32
                    push(rdi);
                    push(rsi);
                    sub(rsp, 24);
                    vmovdqu(ptr[rsp], xmm6);
                    mov(rdi, rcx);
                    mov(rsi, rdx);
                    mov(rdx, r8);
#endif
                }

                void EmitEpilogue() {
#ifdef _WIN32
                    vmovdqu(xmm6, ptr[rsp]);
                    add(rsp, 24);
                    pop(rsi);
                    pop(rdi);
#endif
                    vzeroupper();
                    ret();
                }

            public:
                SweepCode_(void* buffer, bool multi, size_t width) : CodeGenerator(KERNEL_CAPACITY, buffer) {
                    setDefaultJmpNEAR(true);
                    endbr64();
                    EmitPrologue();
                    L(next_);
                    cmp(rsi, rdi);
                    je(done_);
                    sub(rsi, sizeof(TapNode_));
                    mov(ecx, dword[rsi + LAYOUT.count_]);
                    test(ecx, ecx);
                    jz(next_);
                    if (!multi || width == 1)
                        Scalar(multi);
                    else
                        Vector(width);
                    L(done_);
                    EmitEpilogue();
                    readyRE();
                }

                using CodeGenerator::getSize;
            };

            class DualCode_ final : private Xbyak::CodeGenerator {
                void EmitPrologue() {
#ifdef _WIN32
                    push(rdi);
                    push(rsi);
                    mov(rax, rcx);
#else
                    mov(rax, rdi);
#endif
                    mov(rdi, ptr[rax + offsetof(DualArgs_, statements_)]);
                    mov(rsi, ptr[rax + offsetof(DualArgs_, remaining_)]);
                    mov(rdx, ptr[rax + offsetof(DualArgs_, weights_)]);
                    mov(rcx, ptr[rax + offsetof(DualArgs_, targets_)]);
                    mov(r8, ptr[rax + offsetof(DualArgs_, adjoints_)]);
                    mov(r9, ptr[rax + offsetof(DualArgs_, outputs_)]);
                }

                void EmitEpilogue() {
#ifdef _WIN32
                    pop(rsi);
                    pop(rdi);
#endif
                    vzeroupper();
                    ret();
                }

            public:
                explicit DualCode_(void* buffer) : CodeGenerator(KERNEL_CAPACITY, buffer) {
                    using namespace SecondOrderDetail;
                    static_assert(sizeof(Statement_) == 4 && offsetof(Statement_, end_) == 0);
                    static_assert(sizeof(Weight_<double>) == 16 && offsetof(Weight_<double>, tangent_) == 8);
                    Xbyak::Label row, next, edge, first, checked, done;
                    setDefaultJmpNEAR(true);
                    endbr64();
                    EmitPrologue();
                    // rdi row ends, rsi row, rdx weights, rcx targets, r8 dual adjoints, r9 output cursor.
                    test(rsi, rsi);
                    jz(done);
                    mov(rax, 0x7fffffffffffffffULL);
                    vmovq(xmm4, rax);
                    vunpcklpd(xmm4, xmm4, xmm4);
                    mov(rax, 0x41b0000000000000ULL); // 2^28, above which sums need the checked helper
                    vmovq(xmm5, rax);
                    vunpcklpd(xmm5, xmm5, xmm5);
                    L(row);
                    sub(r9, 16);
                    vmovupd(xmm0, ptr[r9]);
                    mov(r11d, dword[rdi + rsi * 4 - 4]);
                    vpsllq(xmm1, xmm0, 1);
                    vptest(xmm1, xmm1);
                    jz(next);
                    xor_(r10d, r10d);
                    cmp(rsi, 1);
                    je(first);
                    mov(r10d, dword[rdi + rsi * 4 - 8]);
                    L(first);
                    // One cursor in double units addresses both the weights and the 32-bit targets.
                    add(r10, r10);
                    add(r11, r11);
                    L(edge);
                    mov(eax, dword[rcx + r10 * 2]);
                    shl(rax, 4);
                    vmovddup(xmm1, ptr[rdx + r10 * 8]);
                    vmulpd(xmm1, xmm0, xmm1);
                    vmulsd(xmm2, xmm0, ptr[rdx + r10 * 8 + 8]);
                    vaddpd(xmm1, xmm1, ptr[r8 + rax]);
                    vunpckhpd(xmm3, xmm1, xmm1);
                    vaddsd(xmm3, xmm3, xmm2);
                    vunpcklpd(xmm3, xmm1, xmm3);
                    vandpd(xmm1, xmm1, xmm4);
                    vandpd(xmm2, xmm3, xmm4);
                    vmaxpd(xmm1, xmm1, xmm2);
                    vcmppd(xmm1, xmm5, xmm1, 1);
                    vptest(xmm1, xmm1);
                    jnz(checked);
                    vmovupd(ptr[r8 + rax], xmm3);
                    add(r10, 2);
                    cmp(r10, r11);
                    jb(edge);
                    L(next);
                    dec(rsi);
                    jnz(row);
                    L(done);
                    xor_(eax, eax);
                    EmitEpilogue();
                    L(checked);
                    // Resume at the uncommitted edge without repeating any contribution.
                    mov(rax, rsi);
                    shl(rax, 32);
                    shr(r10, 1);
                    or_(rax, r10);
                    EmitEpilogue();
                    readyRE();
                }
                using CodeGenerator::getSize;
            };

            // The compensated and extended-precision operators stay in C++. Compile the
            // reverse traversal and dispatch unary, binary and fused nodes directly.
            class VisitCode_ final : private Xbyak::CodeGenerator {
                void EmitPrologue() {
                    push(rbx);
                    push(r12);
                    push(r13);
                    push(r14);
                    push(r15);
#ifdef _WIN32
                    sub(rsp, 32);
                    mov(r12, rcx);
                    mov(r13, rdx);
                    mov(r14, r8);
                    mov(r15, r9);
#else
                    mov(r12, rdi);
                    mov(r13, rsi);
                    mov(r14, rdx);
                    mov(r15, rcx);
#endif
                }

                void EmitEpilogue() {
#ifdef _WIN32
                    add(rsp, 32);
#endif
                    pop(r15);
                    pop(r14);
                    pop(r13);
                    pop(r12);
                    pop(rbx);
                    ret();
                }

            public:
                VisitCode_(void* buffer, bool shared) : CodeGenerator(KERNEL_CAPACITY, buffer) {
                    using Node = SharedSecondOrderDetail::Node_;
                    Xbyak::Label loop, exit, apply, binary;
                    setDefaultJmpNEAR(true);
                    endbr64();
                    EmitPrologue();
                    if (shared)
                        imul(rbx, r13, sizeof(Node));
                    L(loop);
                    test(r13, r13);
                    jz(exit);
#ifdef _WIN32
                    mov(rcx, r14);
                    mov(rdx, r13);
#else
                    mov(rdi, r14);
                    mov(rsi, r13);
#endif
                    mov(rax, ptr[r15]);
                    if (shared) {
                        sub(rbx, sizeof(Node));
                        cmp(dword[r12 + rbx + offsetof(Node, left_)], 0);
                        jne(binary);
                        mov(rax, ptr[r15 + 16]);
                        jmp(apply);
                        L(binary);
                        cmp(dword[r12 + rbx + offsetof(Node, right_)], 0);
                        cmovne(rax, ptr[r15 + 8]);
                    }
                    L(apply);
                    call(rax);
                    test(al, al);
                    jz(exit);
                    dec(r13);
                    jmp(loop);
                    L(exit);
                    EmitEpilogue();
                    readyRE();
                }
                using CodeGenerator::getSize;
            };

            bool HasAvx2AndFma() {
#ifdef _MSC_VER
                static const bool supported = [] {
                    int info[4];
                    __cpuid(info, 1);
                    if ((info[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6 || (info[2] & 0x1000) == 0)
                        return false;
                    __cpuidex(info, 7, 0);
                    return (info[1] & 0x20) != 0;
                }();
                return supported;
#else
                static const bool supported = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
                return supported;
#endif
            }

            template <size_t L_> class SharedCodeBase_ : protected Xbyak::CodeGenerator {
            protected:
                using Node = SharedSecondOrderDetail::Node_;
                static constexpr size_t STRIDE = L_ * sizeof(double);
                static constexpr int FULL_MASK = (1 << L_) - 1;
                static constexpr int R_ZERO = 12;
                static constexpr int R_ABS = 13;
                static constexpr int R_SIGN = 14;
                static constexpr int R_2P28 = 15;
                static constexpr int STACK_SCRATCH = 256;
#ifdef _WIN32
                static constexpr int STACK_FRAME = 424;
#else
                static constexpr int STACK_FRAME = 264;
#endif
                static constexpr std::uint8_t CMP_EQ_OQ = 0;
                static constexpr std::uint8_t CMP_LT_OQ = 1;
                static constexpr std::uint8_t CMP_LE_OQ = 2;
                static constexpr std::uint8_t CMP_NEQ_UQ = 4;
                static constexpr std::uint8_t CMP_GT_OQ = 14;
                Xbyak::Label cAbs_, cSign_, c2p28_, c2p48_, c2m24_, cOne_, cNegTwo_;
                Xbyak::Label accumGradLabel_, accumDotOnlyLabel_, accumProdLabel_;

                static_assert(sizeof(Node) == 32 && offsetof(Node, left_) == 0 && offsetof(Node, right_) == 4 && offsetof(Node, dl_) == 8 &&
                              offsetof(Node, rightWeightOrCurvature_) == 16 && offsetof(Node, dlr_) == 24);

            public:
                SharedCodeBase_(void* buffer, size_t capacity, bool forward) : CodeGenerator(capacity, buffer) {
                    setDefaultJmpNEAR(true);
                    if (forward)
                        EmitForward();
                    else
                        EmitReverse();
                }
                using CodeGenerator::getSize;

            private:

                static auto Reg(int idx) {
                    if constexpr (L_ == 3)
                        return Xbyak::Ymm(idx);
                    else
                        return Xbyak::Xmm(idx);
                }

                Xbyak::Address ConstVec(const Xbyak::Label& label) const {
                    if constexpr (L_ == 3)
                        return yword[rip + label];
                    else
                        return xword[rip + label];
                }

                void ScaleSlot(const Xbyak::Reg64& reg) {
                    if constexpr (L_ == 1) {
                        shl(reg, 3);
                    } else if constexpr (L_ == 2) {
                        shl(reg, 4);
                    } else {
                        lea(reg, ptr[reg + reg * 2]);
                        shl(reg, 3);
                    }
                }

                void BroadcastMem(int dst, const Xbyak::Address& addr) {
                    if constexpr (L_ == 1)
                        vmovsd(Xbyak::Xmm(dst), addr);
                    else if constexpr (L_ == 2)
                        vmovddup(Xbyak::Xmm(dst), addr);
                    else
                        vbroadcastsd(Xbyak::Ymm(dst), addr);
                }

                void LoadLanes(int dst, const Xbyak::Reg64& base, const Xbyak::Reg64& off, int tmp) {
                    if constexpr (L_ == 1) {
                        vmovsd(Xbyak::Xmm(dst), ptr[base + off]);
                    } else if constexpr (L_ == 2) {
                        vmovupd(Xbyak::Xmm(dst), ptr[base + off]);
                    } else {
                        vmovupd(Xbyak::Xmm(dst), ptr[base + off]);
                        vmovsd(Xbyak::Xmm(tmp), ptr[base + off + 16]);
                        vinsertf128(Xbyak::Ymm(dst), Xbyak::Ymm(dst), Xbyak::Xmm(tmp), 1);
                    }
                }

                void StoreLanes(const Xbyak::Reg64& base, const Xbyak::Reg64& off, int src, int tmp) {
                    if constexpr (L_ == 1) {
                        vmovsd(ptr[base + off], Xbyak::Xmm(src));
                    } else if constexpr (L_ == 2) {
                        vmovupd(ptr[base + off], Xbyak::Xmm(src));
                    } else {
                        vmovupd(ptr[base + off], Xbyak::Xmm(src));
                        vextractf128(Xbyak::Xmm(tmp), Xbyak::Ymm(src), 1);
                        vmovsd(ptr[base + off + 16], Xbyak::Xmm(tmp));
                    }
                }

                void EmitPrologue() {
                    endbr64();
                    push(rbx);
                    push(rbp);
#ifdef _WIN32
                    push(rdi);
                    push(rsi);
#endif
                    push(r12);
                    push(r13);
                    push(r14);
                    push(r15);
                    sub(rsp, STACK_FRAME);
#ifdef _WIN32
                    for (int r = 6; r < 16; ++r)
                        vmovdqu(ptr[rsp + STACK_SCRATCH + (r - 6) * 16], Xbyak::Xmm(r));
                    mov(rbp, rcx);
#else
                    mov(rbp, rdi);
#endif
                    vxorpd(Reg(R_ZERO), Reg(R_ZERO), Reg(R_ZERO));
                    vmovapd(Reg(R_ABS), ConstVec(cAbs_));
                    vmovapd(Reg(R_SIGN), ConstVec(cSign_));
                    vmovapd(Reg(R_2P28), ConstVec(c2p28_));
                }

                void EmitEpilogue() {
#ifdef _WIN32
                    for (int r = 6; r < 16; ++r)
                        vmovdqu(Xbyak::Xmm(r), ptr[rsp + STACK_SCRATCH + (r - 6) * 16]);
#endif
                    vzeroupper();
                    add(rsp, STACK_FRAME);
                    pop(r15);
                    pop(r14);
                    pop(r13);
                    pop(r12);
#ifdef _WIN32
                    pop(rsi);
                    pop(rdi);
#endif
                    pop(rbp);
                    pop(rbx);
                    ret();
                }

                void EmitConstQuad(Xbyak::Label& label, std::uint64_t bits) {
                    align(32);
                    L(label);
                    for (int i = 0; i < 4; ++i)
                        dq(bits);
                }

                void EmitConstDouble(Xbyak::Label& label, double value) {
                    std::uint64_t bits = 0;
                    std::memcpy(&bits, &value, sizeof(bits));
                    EmitConstQuad(label, bits);
                }

                void EmitConstPool() {
                    EmitConstQuad(cAbs_, 0x7fffffffffffffffULL);
                    EmitConstQuad(cSign_, 0x8000000000000000ULL);
                    EmitConstDouble(c2p28_, 0x1p28);
                    EmitConstDouble(c2p48_, 0x1p48);
                    EmitConstDouble(c2m24_, 0x1p-24);
                    EmitConstDouble(cOne_, 1.0);
                    EmitConstDouble(cNegTwo_, -2.0);
                }

                void EmitNormalize(int h, int l, int t0) {
                    vaddpd(Reg(t0), Reg(h), Reg(l));
                    vsubpd(Reg(h), Reg(h), Reg(t0));
                    vaddpd(Reg(l), Reg(h), Reg(l));
                    vmovapd(Reg(h), Reg(t0));
                }

                void EmitNormalizeReverse(int h, int l, int t0, int t1, int t2) {
                    vandpd(Reg(t0), Reg(h), Reg(R_ABS));
                    vandpd(Reg(t1), Reg(l), Reg(R_ABS));
                    vcmppd(Reg(t2), Reg(t0), Reg(t1), CMP_LT_OQ);
                    vblendvpd(Reg(t0), Reg(h), Reg(l), Reg(t2));
                    vblendvpd(Reg(t1), Reg(l), Reg(h), Reg(t2));
                    vaddpd(Reg(h), Reg(t0), Reg(t1));
                    vsubpd(Reg(t0), Reg(t0), Reg(h));
                    vaddpd(Reg(l), Reg(t0), Reg(t1));
                }

                void EmitMulScalarTwofold(int w, int th, int tl, int outH, int outL, bool norm, int t0) {
                    vmulpd(Reg(outH), Reg(w), Reg(th));
                    vmovapd(Reg(outL), Reg(w));
                    vfmsub213pd(Reg(outL), Reg(th), Reg(outH));
                    vfmadd231pd(Reg(outL), Reg(w), Reg(tl));
                    if (norm)
                        EmitNormalize(outH, outL, t0);
                }

                void EmitMulTwofoldTwofold(int lh, int ll, int rh, int rl, int outH, int outL) {
                    vmulpd(Reg(outH), Reg(lh), Reg(rh));
                    vmovapd(Reg(outL), Reg(lh));
                    vfmsub213pd(Reg(outL), Reg(rh), Reg(outH));
                    vfmadd231pd(Reg(outL), Reg(lh), Reg(rl));
                    vfmadd231pd(Reg(outL), Reg(ll), Reg(rh));
                    vfmadd231pd(Reg(outL), Reg(ll), Reg(rl));
                }

                void EmitUnsafeSumCheck(int a, int b, int sum, int maskStackOff, int t0, int t1, int t2, Xbyak::Label& retry) {
                    Xbyak::Label ok;
                    vandpd(Reg(t0), Reg(sum), Reg(R_ABS));
                    vcmppd(Reg(t1), Reg(R_2P28), Reg(t0), CMP_LT_OQ);
                    if (maskStackOff >= 0) {
                        vmovupd(Reg(t2), ptr[rsp + maskStackOff]);
                        vandpd(Reg(t1), Reg(t1), Reg(t2));
                    }
                    vmovmskpd(eax, Reg(t1));
                    test(eax, eax);
                    jz(ok);
                    // Slow check: |sum| > 0x1p48 || (sum == a && |b| > 0x1p-24) || (sum == b && |a| > 0x1p-24)
                    vcmppd(Reg(t2), Reg(t0), ConstVec(c2p48_), CMP_GT_OQ);
                    vandpd(Reg(t2), Reg(t2), Reg(t1));
                    vmovmskpd(eax, Reg(t2));
                    test(eax, eax);
                    jnz(retry);
                    vcmppd(Reg(t0), Reg(sum), Reg(a), CMP_EQ_OQ);
                    vandpd(Reg(t0), Reg(t0), Reg(t1));
                    vandpd(Reg(t2), Reg(b), Reg(R_ABS));
                    vcmppd(Reg(t2), Reg(t2), ConstVec(c2m24_), CMP_GT_OQ);
                    vandpd(Reg(t0), Reg(t0), Reg(t2));
                    vmovmskpd(eax, Reg(t0));
                    test(eax, eax);
                    jnz(retry);
                    vcmppd(Reg(t0), Reg(sum), Reg(b), CMP_EQ_OQ);
                    vandpd(Reg(t0), Reg(t0), Reg(t1));
                    vandpd(Reg(t2), Reg(a), Reg(R_ABS));
                    vcmppd(Reg(t2), Reg(t2), ConstVec(c2m24_), CMP_GT_OQ);
                    vandpd(Reg(t0), Reg(t0), Reg(t2));
                    vmovmskpd(eax, Reg(t0));
                    test(eax, eax);
                    jnz(retry);
                    L(ok);
                }

                void EmitTwoSum(int ah, int al, int bh, int bl, int outH, int outL, int t0, int t1, int maskStackOff, Xbyak::Label& retry) {
                    vaddpd(Reg(outH), Reg(ah), Reg(bh));
                    EmitUnsafeSumCheck(ah, bh, outH, maskStackOff, t0, t1, outL, retry);
                    vsubpd(Reg(t0), Reg(outH), Reg(ah));
                    vsubpd(Reg(t1), Reg(outH), Reg(t0));
                    vsubpd(Reg(t1), Reg(ah), Reg(t1));
                    vsubpd(Reg(outL), Reg(bh), Reg(t0));
                    vaddpd(Reg(t1), Reg(t1), Reg(outL));
                    vaddpd(Reg(outL), Reg(al), Reg(bl));
                    vaddpd(Reg(outL), Reg(t1), Reg(outL));
                }

                void EmitSumTangents(int ah, int al, int bh, int bl, int outH, int outL, int t0, int t1, int t2, Xbyak::Label& retry) {
                    EmitTwoSum(ah, al, bh, bl, outH, outL, t0, t1, -1, retry);
                    vcmppd(Reg(t0), Reg(outL), Reg(R_ZERO), CMP_NEQ_UQ);
                    vandpd(Reg(t1), Reg(outH), Reg(R_ABS));
                    vandpd(Reg(t2), Reg(outL), Reg(R_ABS));
                    vcmppd(Reg(t1), Reg(t1), Reg(t2), CMP_LE_OQ);
                    vandpd(Reg(t0), Reg(t0), Reg(t1));
                    vmovmskpd(eax, Reg(t0));
                    test(eax, eax);
                    jnz(retry);
                    EmitNormalize(outH, outL, t0);
                }

                void EmitFwdSubtractProduct(Xbyak::Label& next, Xbyak::Label& retry) {
                    mov(eax, dword[rbx + 24]);
                    ScaleSlot(rax);
                    LoadLanes(0, r12, rax, 10);
                    LoadLanes(1, r13, rax, 10);
                    BroadcastMem(2, ptr[rbx + 8]);
                    EmitMulScalarTwofold(2, 0, 1, 3, 4, true, 10);
                    mov(eax, dword[rbx + 28]);
                    ScaleSlot(rax);
                    LoadLanes(0, r12, rax, 10);
                    LoadLanes(1, r13, rax, 10);
                    BroadcastMem(2, ptr[rbx + 16]);
                    EmitMulScalarTwofold(2, 0, 1, 5, 6, true, 10);
                    EmitSumTangents(3, 4, 5, 6, 7, 8, 9, 10, 11, retry);
                    vxorpd(Reg(7), Reg(7), Reg(R_SIGN));
                    vxorpd(Reg(8), Reg(8), Reg(R_SIGN));
                    mov(eax, dword[rbx + 4]);
                    ScaleSlot(rax);
                    LoadLanes(0, r12, rax, 10);
                    LoadLanes(1, r13, rax, 10);
                    EmitSumTangents(0, 1, 7, 8, 3, 4, 9, 10, 11, retry);
                    StoreLanes(r12, r15, 3, 10);
                    StoreLanes(r13, r15, 4, 10);
                    jmp(next);
                }

                void EmitFwdLinearBinary(Xbyak::Label& next, Xbyak::Label& retry) {
                    Xbyak::Label noNeg;
                    ScaleSlot(rcx);
                    ScaleSlot(rdx);
                    LoadLanes(0, r12, rcx, 10);
                    LoadLanes(1, r13, rcx, 10);
                    LoadLanes(2, r12, rdx, 10);
                    LoadLanes(3, r13, rdx, 10);
                    vmovsd(xmm4, ptr[rbx + 16]);
                    vucomisd(xmm4, xmm12);
                    jae(noNeg);
                    vxorpd(Reg(2), Reg(2), Reg(R_SIGN));
                    vxorpd(Reg(3), Reg(3), Reg(R_SIGN));
                    L(noNeg);
                    EmitSumTangents(0, 1, 2, 3, 5, 6, 9, 10, 11, retry);
                    StoreLanes(r12, r15, 5, 10);
                    StoreLanes(r13, r15, 6, 10);
                    jmp(next);
                }

                void EmitFwdCurvedBinary(Xbyak::Label& next, Xbyak::Label& retry) {
                    ScaleSlot(rcx);
                    ScaleSlot(rdx);
                    LoadLanes(0, r12, rcx, 10);
                    LoadLanes(1, r13, rcx, 10);
                    BroadcastMem(2, ptr[rbx + 8]);
                    EmitMulScalarTwofold(2, 0, 1, 3, 4, true, 10);
                    LoadLanes(0, r12, rdx, 10);
                    LoadLanes(1, r13, rdx, 10);
                    BroadcastMem(2, ptr[rbx + 16]);
                    EmitMulScalarTwofold(2, 0, 1, 5, 6, true, 10);
                    EmitSumTangents(3, 4, 5, 6, 7, 8, 9, 10, 11, retry);
                    StoreLanes(r12, r15, 7, 10);
                    StoreLanes(r13, r15, 8, 10);
                    jmp(next);
                }

                void EmitForward() {
                    Xbyak::Label loop, subProd, binary, linear, next, done, retry;
                    EmitPrologue();
                    mov(rbx, ptr[rbp + offsetof(SharedSweepArgs_, nodes_)]);
                    mov(r14, ptr[rbp + offsetof(SharedSweepArgs_, size_)]);
                    mov(r12, ptr[rbp + offsetof(SharedSweepArgs_, tangHigh_)]);
                    mov(r13, ptr[rbp + offsetof(SharedSweepArgs_, tangLow_)]);
                    mov(r15, ptr[rbp + offsetof(SharedSweepArgs_, inputs_)]);
                    add(r15, 1);
                    ScaleSlot(r15);
                    test(r14, r14);
                    jz(done);

                    L(loop);
                    mov(ecx, dword[rbx + 0]);
                    test(ecx, ecx);
                    jz(subProd);
                    mov(edx, dword[rbx + 4]);
                    test(edx, edx);
                    jnz(binary);
                    ScaleSlot(rcx);
                    LoadLanes(0, r12, rcx, 10);
                    LoadLanes(1, r13, rcx, 10);
                    BroadcastMem(2, ptr[rbx + 8]);
                    EmitMulScalarTwofold(2, 0, 1, 3, 4, true, 10);
                    StoreLanes(r12, r15, 3, 10);
                    StoreLanes(r13, r15, 4, 10);
                    jmp(next);

                    L(binary);
                    mov(rax, ptr[rbx + 24]);
                    add(rax, rax);
                    jz(linear);
                    EmitFwdCurvedBinary(next, retry);

                    L(linear);
                    EmitFwdLinearBinary(next, retry);

                    L(subProd);
                    EmitFwdSubtractProduct(next, retry);

                    L(next);
                    add(rbx, sizeof(Node));
                    add(r15, static_cast<std::int32_t>(STRIDE));
                    dec(r14);
                    jnz(loop);

                    L(done);
                    xor_(eax, eax);
                    EmitEpilogue();

                    L(retry);
                    mov(eax, 1);
                    EmitEpilogue();

                    EmitConstPool();
                    readyRE();
                }

                // Scalar TwoSum + NormalizeReverse into gradient[rcx] with weight=xmm6, bar={xmm4, xmm5}.
                void EmitAccumGradSub() {
                    Xbyak::Label ok, checkB, retrySub;
                    L(accumGradLabel_);
                    shl(rcx, 3);
                    mov(r10, ptr[rbp + offsetof(SharedSweepArgs_, gradHigh_)]);
                    mov(r11, ptr[rbp + offsetof(SharedSweepArgs_, gradLow_)]);
                    vmovsd(xmm7, ptr[r10 + rcx]);
                    vmovsd(xmm8, ptr[r11 + rcx]);
                    vmulsd(xmm0, xmm6, xmm4);
                    vmovsd(xmm1, xmm6, xmm6);
                    vfmsub213sd(xmm1, xmm4, xmm0);
                    vfmadd231sd(xmm1, xmm6, xmm5);
                    vaddsd(xmm9, xmm7, xmm0);
                    vandpd(xmm10, xmm9, xmm13);
                    vucomisd(xmm10, xmm15);
                    jbe(ok);
                    vucomisd(xmm10, ptr[rip + c2p48_]);
                    ja(retrySub);
                    vucomisd(xmm9, xmm7);
                    jne(checkB);
                    jp(checkB);
                    vandpd(xmm10, xmm0, xmm13);
                    vucomisd(xmm10, ptr[rip + c2m24_]);
                    ja(retrySub);
                    L(checkB);
                    vucomisd(xmm9, xmm0);
                    jne(ok);
                    jp(ok);
                    vandpd(xmm10, xmm7, xmm13);
                    vucomisd(xmm10, ptr[rip + c2m24_]);
                    ja(retrySub);
                    L(ok);
                    vsubsd(xmm10, xmm9, xmm7);
                    vsubsd(xmm11, xmm9, xmm10);
                    vsubsd(xmm11, xmm7, xmm11);
                    vsubsd(xmm10, xmm0, xmm10);
                    vaddsd(xmm11, xmm11, xmm10);
                    vaddsd(xmm10, xmm8, xmm1);
                    vaddsd(xmm10, xmm11, xmm10);
                    vandpd(xmm7, xmm9, xmm13);
                    vandpd(xmm8, xmm10, xmm13);
                    vcmpsd(xmm11, xmm7, xmm8, CMP_LT_OQ);
                    vblendvpd(xmm7, xmm9, xmm10, xmm11);
                    vblendvpd(xmm8, xmm10, xmm9, xmm11);
                    vaddsd(xmm9, xmm7, xmm8);
                    vsubsd(xmm7, xmm7, xmm9);
                    vaddsd(xmm10, xmm7, xmm8);
                    vmovsd(ptr[r10 + rcx], xmm9);
                    vmovsd(ptr[r11 + rcx], xmm10);
                    xor_(eax, eax);
                    ret();
                    L(retrySub);
                    mov(eax, 1);
                    ret();
                }

                // Adds dot={R0, R1} into product[rcx] on lanes where dot.high_ != 0. Preserves R0..R3.
                void EmitAccumDotOnlySub() {
                    Xbyak::Label partial, doneSub, retrySub;
                    L(accumDotOnlyLabel_);
                    vcmppd(Reg(7), Reg(0), Reg(R_ZERO), CMP_NEQ_UQ);
                    vmovmskpd(eax, Reg(7));
                    test(eax, eax);
                    jz(doneSub);
                    cmp(eax, FULL_MASK);
                    jne(partial);
                    LoadLanes(10, r14, rcx, 9);
                    LoadLanes(11, r15, rcx, 9);
                    EmitTwoSum(10, 11, 0, 1, 4, 5, 6, 7, -1, retrySub);
                    EmitNormalizeReverse(4, 5, 6, 7, 8);
                    StoreLanes(r14, rcx, 4, 6);
                    StoreLanes(r15, rcx, 5, 6);
                    xor_(eax, eax);
                    ret();

                    L(partial);
                    vmovupd(ptr[rsp + 8], Reg(7));
                    LoadLanes(10, r14, rcx, 9);
                    LoadLanes(11, r15, rcx, 9);
                    vmovupd(ptr[rsp + 40], Reg(10));
                    vmovupd(ptr[rsp + 72], Reg(11));
                    vandpd(Reg(8), Reg(0), Reg(7));
                    vandpd(Reg(9), Reg(1), Reg(7));
                    EmitTwoSum(10, 11, 8, 9, 4, 5, 6, 7, 8, retrySub);
                    EmitNormalizeReverse(4, 5, 6, 7, 8);
                    vmovupd(Reg(7), ptr[rsp + 8]);
                    vmovupd(Reg(8), ptr[rsp + 40]);
                    vblendvpd(Reg(4), Reg(8), Reg(4), Reg(7));
                    vmovupd(Reg(9), ptr[rsp + 72]);
                    vblendvpd(Reg(5), Reg(9), Reg(5), Reg(7));
                    StoreLanes(r14, rcx, 4, 6);
                    StoreLanes(r15, rcx, 5, 6);
                    L(doneSub);
                    xor_(eax, eax);
                    ret();
                    L(retrySub);
                    mov(eax, 1);
                    ret();
                }

                // Full Accumulate(product, rcx, weight=R4, dot={R0,R1}, bar={R2,R3}, local={R5,R6}). Preserves R0..R3.
                void EmitAccumProdSub() {
                    Xbyak::Label checkFastPropOnly, checkFastCurvOnly, slowMasked, skipSaveLocal, skipProp, skipCurv, doneSub, retrySub;
                    L(accumProdLabel_);
                    vcmppd(Reg(7), Reg(4), Reg(R_ZERO), CMP_NEQ_UQ);
                    vcmppd(Reg(8), Reg(0), Reg(R_ZERO), CMP_NEQ_UQ);
                    vandpd(Reg(7), Reg(7), Reg(8));
                    vmovmskpd(r10d, Reg(7));
                    vcmppd(Reg(8), Reg(2), Reg(R_ZERO), CMP_NEQ_UQ);
                    vcmppd(Reg(9), Reg(5), Reg(R_ZERO), CMP_NEQ_UQ);
                    vcmppd(Reg(10), Reg(6), Reg(R_ZERO), CMP_NEQ_UQ);
                    vorpd(Reg(9), Reg(9), Reg(10));
                    vandpd(Reg(8), Reg(8), Reg(9));
                    vmovmskpd(r11d, Reg(8));
                    mov(eax, r10d);
                    or_(eax, r11d);
                    jz(doneSub);

                    // Fast paths when every active lane takes the same branch: avoid mask spills and blends.
                    cmp(r10d, FULL_MASK);
                    jne(checkFastCurvOnly);
                    cmp(r11d, FULL_MASK);
                    jne(checkFastPropOnly);
                    vmovupd(ptr[rsp + 104], Reg(5));
                    vmovupd(ptr[rsp + 136], Reg(6));
                    LoadLanes(10, r14, rcx, 9);
                    LoadLanes(11, r15, rcx, 9);
                    EmitMulScalarTwofold(4, 0, 1, 5, 6, false, 9);
                    EmitTwoSum(10, 11, 5, 6, 4, 7, 8, 9, -1, retrySub);
                    vmovupd(Reg(5), ptr[rsp + 104]);
                    vmovupd(Reg(6), ptr[rsp + 136]);
                    EmitMulTwofoldTwofold(2, 3, 5, 6, 8, 9);
                    EmitTwoSum(4, 7, 8, 9, 10, 11, 5, 6, -1, retrySub);
                    EmitNormalizeReverse(10, 11, 4, 5, 6);
                    StoreLanes(r14, rcx, 10, 5);
                    StoreLanes(r15, rcx, 11, 5);
                    xor_(eax, eax);
                    ret();

                    L(checkFastPropOnly);
                    test(r11d, r11d);
                    jnz(slowMasked);
                    LoadLanes(10, r14, rcx, 9);
                    LoadLanes(11, r15, rcx, 9);
                    EmitMulScalarTwofold(4, 0, 1, 5, 6, false, 9);
                    EmitTwoSum(10, 11, 5, 6, 4, 7, 8, 9, -1, retrySub);
                    EmitNormalizeReverse(4, 7, 5, 6, 8);
                    StoreLanes(r14, rcx, 4, 6);
                    StoreLanes(r15, rcx, 7, 6);
                    xor_(eax, eax);
                    ret();

                    L(checkFastCurvOnly);
                    test(r10d, r10d);
                    jnz(slowMasked);
                    cmp(r11d, FULL_MASK);
                    jne(slowMasked);
                    LoadLanes(10, r14, rcx, 9);
                    LoadLanes(11, r15, rcx, 9);
                    EmitMulTwofoldTwofold(2, 3, 5, 6, 8, 9);
                    EmitTwoSum(10, 11, 8, 9, 4, 5, 6, 7, -1, retrySub);
                    EmitNormalizeReverse(4, 5, 6, 7, 8);
                    StoreLanes(r14, rcx, 4, 6);
                    StoreLanes(r15, rcx, 5, 6);
                    xor_(eax, eax);
                    ret();

                    L(slowMasked);
                    vorpd(Reg(9), Reg(7), Reg(8));
                    vmovupd(ptr[rsp + 8], Reg(7));
                    vmovupd(ptr[rsp + 40], Reg(8));
                    vmovupd(ptr[rsp + 72], Reg(9));
                    test(r11d, r11d);
                    jz(skipSaveLocal);
                    vmovupd(ptr[rsp + 104], Reg(5));
                    vmovupd(ptr[rsp + 136], Reg(6));
                    L(skipSaveLocal);
                    LoadLanes(10, r14, rcx, 9);
                    LoadLanes(11, r15, rcx, 9);
                    vmovupd(ptr[rsp + 168], Reg(10));
                    vmovupd(ptr[rsp + 200], Reg(11));

                    test(r10d, r10d);
                    jz(skipProp);
                    vandpd(Reg(4), Reg(4), Reg(7));
                    EmitMulScalarTwofold(4, 0, 1, 5, 6, false, 9);
                    EmitTwoSum(10, 11, 5, 6, 4, 7, 8, 9, 8, retrySub);
                    vmovupd(Reg(8), ptr[rsp + 8]);
                    vblendvpd(Reg(10), Reg(10), Reg(4), Reg(8));
                    vblendvpd(Reg(11), Reg(11), Reg(7), Reg(8));
                    L(skipProp);

                    test(r11d, r11d);
                    jz(skipCurv);
                    vmovupd(Reg(7), ptr[rsp + 40]);
                    vandpd(Reg(4), Reg(2), Reg(7));
                    vandpd(Reg(7), Reg(3), Reg(7));
                    vmovupd(Reg(5), ptr[rsp + 104]);
                    vmovupd(Reg(6), ptr[rsp + 136]);
                    EmitMulTwofoldTwofold(4, 7, 5, 6, 8, 9);
                    EmitTwoSum(10, 11, 8, 9, 4, 5, 6, 7, 40, retrySub);
                    vmovupd(Reg(6), ptr[rsp + 40]);
                    vblendvpd(Reg(10), Reg(10), Reg(4), Reg(6));
                    vblendvpd(Reg(11), Reg(11), Reg(5), Reg(6));
                    L(skipCurv);

                    EmitNormalizeReverse(10, 11, 4, 5, 6);
                    vmovupd(Reg(4), ptr[rsp + 72]);
                    vmovupd(Reg(5), ptr[rsp + 168]);
                    vblendvpd(Reg(10), Reg(5), Reg(10), Reg(4));
                    vmovupd(Reg(6), ptr[rsp + 200]);
                    vblendvpd(Reg(11), Reg(6), Reg(11), Reg(4));
                    StoreLanes(r14, rcx, 10, 5);
                    StoreLanes(r15, rcx, 11, 5);
                    L(doneSub);
                    xor_(eax, eax);
                    ret();
                    L(retrySub);
                    mov(eax, 1);
                    ret();
                }

                void CallChecked(const Xbyak::Label& subLabel, Xbyak::Label& retry) {
                    call(subLabel);
                    test(eax, eax);
                    jnz(retry);
                }

                void EmitUnaryBody(Xbyak::Label& next, Xbyak::Label& retry) {
                    LoadLanes(0, r14, r9, 10);
                    LoadLanes(1, r15, r9, 10);
                    ScaleSlot(rsi);
                    LoadLanes(7, r12, rsi, 10);
                    LoadLanes(8, r13, rsi, 10);
                    BroadcastMem(4, ptr[rbx + 16]);
                    EmitMulScalarTwofold(4, 7, 8, 5, 6, false, 10);
                    BroadcastMem(4, ptr[rbx + 8]);
                    mov(rcx, rsi);
                    CallChecked(accumProdLabel_, retry);
                    jmp(next);
                }

                void EmitBinaryLinear(Xbyak::Label& next, Xbyak::Label& retry) {
                    Xbyak::Label posRight;
                    mov(rcx, rsi);
                    CallChecked(accumDotOnlyLabel_, retry);
                    vmovsd(xmm4, ptr[rbx + 16]);
                    vucomisd(xmm4, xmm12);
                    jae(posRight);
                    vxorpd(Reg(0), Reg(0), Reg(R_SIGN));
                    vxorpd(Reg(1), Reg(1), Reg(R_SIGN));
                    L(posRight);
                    mov(rcx, rdi);
                    CallChecked(accumDotOnlyLabel_, retry);
                    jmp(next);
                }

                void EmitBinaryCurved(Xbyak::Label& next, Xbyak::Label& retry) {
                    Xbyak::Label noDrr;
                    LoadLanes(7, r12, rdi, 10);
                    LoadLanes(8, r13, rdi, 10);
                    BroadcastMem(4, ptr[rbx + 24]);
                    EmitMulScalarTwofold(4, 7, 8, 5, 6, false, 10);
                    BroadcastMem(4, ptr[rbx + 8]);
                    mov(rcx, rsi);
                    CallChecked(accumProdLabel_, retry);

                    LoadLanes(7, r12, rsi, 10);
                    LoadLanes(8, r13, rsi, 10);
                    BroadcastMem(4, ptr[rbx + 24]);
                    EmitMulScalarTwofold(4, 7, 8, 5, 6, false, 10);

                    vmovsd(xmm4, ptr[rbx + 24]);
                    vucomisd(xmm4, xmm12);
                    jae(noDrr);
                    vmovsd(xmm4, ptr[rbx + 16]);
                    vmulsd(xmm4, xmm4, ptr[rbx + 8]);
                    vmulsd(xmm4, xmm4, ptr[rip + cNegTwo_]);
                    vmovq(rax, xmm4);
                    add(rax, rax);
                    jz(noDrr);
                    if constexpr (L_ == 2)
                        vmovddup(xmm4, xmm4);
                    else if constexpr (L_ == 3)
                        vbroadcastsd(Reg(4), xmm4);
                    LoadLanes(7, r12, rdi, 10);
                    LoadLanes(8, r13, rdi, 10);
                    EmitMulScalarTwofold(4, 7, 8, 9, 10, false, 11);
                    EmitTwoSum(5, 6, 9, 10, 7, 8, 4, 11, -1, retry);
                    EmitNormalizeReverse(7, 8, 4, 9, 11);
                    vmovapd(Reg(5), Reg(7));
                    vmovapd(Reg(6), Reg(8));
                    L(noDrr);
                    BroadcastMem(4, ptr[rbx + 16]);
                    mov(rcx, rdi);
                    CallChecked(accumProdLabel_, retry);
                    jmp(next);
                }

                void EmitSubtractProductBody(Xbyak::Label& next, Xbyak::Label& retry) {
                    Xbyak::Label skipGrad;
                    mov(edi, dword[rbx + 4]);
                    cmp(qword[rbp + offsetof(SharedSweepArgs_, makeGradient_)], 0);
                    jz(skipGrad);
                    vmovsd(xmm4, xmm2, xmm2);
                    vmovsd(xmm5, xmm3, xmm3);
                    vmovsd(xmm6, ptr[rip + cOne_]);
                    mov(rcx, rdi);
                    CallChecked(accumGradLabel_, retry);
                    vxorpd(xmm4, xmm2, xmm14);
                    vxorpd(xmm5, xmm3, xmm14);
                    mov(ecx, dword[rbx + 24]);
                    vmovsd(xmm6, ptr[rbx + 8]);
                    CallChecked(accumGradLabel_, retry);
                    mov(ecx, dword[rbx + 28]);
                    vmovsd(xmm6, ptr[rbx + 16]);
                    CallChecked(accumGradLabel_, retry);
                    L(skipGrad);

                    LoadLanes(0, r14, r9, 10);
                    LoadLanes(1, r15, r9, 10);
                    ScaleSlot(rdi);
                    mov(rcx, rdi);
                    CallChecked(accumDotOnlyLabel_, retry);
                    vxorpd(Reg(0), Reg(0), Reg(R_SIGN));
                    vxorpd(Reg(1), Reg(1), Reg(R_SIGN));
                    vxorpd(Reg(2), Reg(2), Reg(R_SIGN));
                    vxorpd(Reg(3), Reg(3), Reg(R_SIGN));

                    mov(esi, dword[rbx + 24]);
                    mov(edi, dword[rbx + 28]);
                    ScaleSlot(rsi);
                    ScaleSlot(rdi);
                    LoadLanes(5, r12, rdi, 10);
                    LoadLanes(6, r13, rdi, 10);
                    BroadcastMem(4, ptr[rbx + 8]);
                    mov(rcx, rsi);
                    CallChecked(accumProdLabel_, retry);

                    LoadLanes(5, r12, rsi, 10);
                    LoadLanes(6, r13, rsi, 10);
                    BroadcastMem(4, ptr[rbx + 16]);
                    mov(rcx, rdi);
                    CallChecked(accumProdLabel_, retry);
                    jmp(next);
                }

                void EmitReverse() {
                    Xbyak::Label loop, skipGradLeft, skipGradRight, unary, linear, subProd, next, done, retry;
                    EmitPrologue();
                    mov(rax, ptr[rbp + offsetof(SharedSweepArgs_, size_)]);
                    test(rax, rax);
                    jz(done);
                    mov(r8, ptr[rbp + offsetof(SharedSweepArgs_, inputs_)]);
                    add(r8, rax);
                    mov(r9, r8);
                    shl(r8, 3);
                    ScaleSlot(r9);
                    shl(rax, 5);
                    mov(rbx, ptr[rbp + offsetof(SharedSweepArgs_, nodes_)]);
                    add(rbx, rax);
                    mov(r12, ptr[rbp + offsetof(SharedSweepArgs_, tangHigh_)]);
                    mov(r13, ptr[rbp + offsetof(SharedSweepArgs_, tangLow_)]);
                    mov(r14, ptr[rbp + offsetof(SharedSweepArgs_, prodHigh_)]);
                    mov(r15, ptr[rbp + offsetof(SharedSweepArgs_, prodLow_)]);

                    L(loop);
                    cmp(rbx, ptr[rbp + offsetof(SharedSweepArgs_, nodes_)]);
                    je(done);
                    sub(rbx, sizeof(Node));
                    mov(rax, ptr[rbp + offsetof(SharedSweepArgs_, gradHigh_)]);
                    mov(rdx, ptr[rbp + offsetof(SharedSweepArgs_, gradLow_)]);
                    BroadcastMem(2, ptr[rax + r8]);
                    BroadcastMem(3, ptr[rdx + r8]);
                    mov(esi, dword[rbx + 0]);
                    test(esi, esi);
                    jz(subProd);
                    mov(edi, dword[rbx + 4]);
                    cmp(qword[rbp + offsetof(SharedSweepArgs_, makeGradient_)], 0);
                    jz(skipGradLeft);
                    vmovsd(xmm4, xmm2, xmm2);
                    vmovsd(xmm5, xmm3, xmm3);
                    vmovsd(xmm6, ptr[rbx + 8]);
                    mov(rcx, rsi);
                    CallChecked(accumGradLabel_, retry);
                    L(skipGradLeft);
                    test(edi, edi);
                    jz(unary);
                    cmp(qword[rbp + offsetof(SharedSweepArgs_, makeGradient_)], 0);
                    jz(skipGradRight);
                    vmovsd(xmm4, xmm2, xmm2);
                    vmovsd(xmm5, xmm3, xmm3);
                    vmovsd(xmm6, ptr[rbx + 16]);
                    mov(rcx, rdi);
                    CallChecked(accumGradLabel_, retry);
                    L(skipGradRight);
                    LoadLanes(0, r14, r9, 10);
                    LoadLanes(1, r15, r9, 10);
                    ScaleSlot(rsi);
                    ScaleSlot(rdi);
                    mov(rax, ptr[rbx + 24]);
                    add(rax, rax);
                    jz(linear);
                    EmitBinaryCurved(next, retry);

                    L(linear);
                    EmitBinaryLinear(next, retry);

                    L(unary);
                    EmitUnaryBody(next, retry);

                    L(subProd);
                    EmitSubtractProductBody(next, retry);

                    L(next);
                    sub(r8, 8);
                    sub(r9, static_cast<std::int32_t>(STRIDE));
                    jmp(loop);

                    L(done);
                    xor_(eax, eax);
                    EmitEpilogue();

                    L(retry);
                    mov(eax, 1);
                    EmitEpilogue();

                    EmitAccumGradSub();
                    EmitAccumDotOnlySub();
                    EmitAccumProdSub();
                    EmitConstPool();
                    readyRE();
                }
            };

            constexpr size_t SHARED_KERNEL_CAPACITY = 12288;

            template <class Code_, class Fn_, size_t Capacity_ = KERNEL_CAPACITY, auto... Args_> Fn_ Build() {
                static const auto code = []() -> std::unique_ptr<Xbyak::CodeArray> {
                    const auto start = std::chrono::steady_clock::now();
                    try {
                        auto result = std::make_unique<Xbyak::CodeArray>(Capacity_, Xbyak::DontSetProtectRWE);
                        const auto bytes = Code_(result->getCode<void*>(), Args_...).getSize();
                        // The temporary assembler validates labels. Only the owner seals and retains the buffer.
                        result->setProtectModeRE();
                        statistics.compileSeconds_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                        statistics.codeBytes_ += bytes;
                        return result;
                    } catch (const Xbyak::Error&) {
                        return {};
                    }
                }();
                return code ? code->template getCode<Fn_>() : nullptr;
            }
            template <bool Multi_, size_t Width_> Sweep_ Kernel() { return Build<SweepCode_, Sweep_, KERNEL_CAPACITY, Multi_, Width_>(); }
            template <size_t Lanes_> SharedSweep_ SharedForwardKernel() {
                return Build<SharedCodeBase_<Lanes_>, SharedSweep_, SHARED_KERNEL_CAPACITY, SHARED_KERNEL_CAPACITY, true>();
            }
            template <size_t Lanes_> SharedSweep_ SharedReverseKernel() {
                return Build<SharedCodeBase_<Lanes_>, SharedSweep_, SHARED_KERNEL_CAPACITY, SHARED_KERNEL_CAPACITY, false>();
            }
        } // namespace

        Dual_ ResolveDual() { return CaptureEngine().jit_ && JitAvailable() ? Build<DualCode_, Dual_>() : nullptr; }

        Visit_ ResolveVisit(bool shared) {
            if (!CaptureEngine().jit_ || !JitAvailable())
                return nullptr;
            return shared ? Build<VisitCode_, Visit_, KERNEL_CAPACITY, true>() : Build<VisitCode_, Visit_, KERNEL_CAPACITY, false>();
        }

        SharedSweep_ ResolveSharedForward(size_t lanes) {
            if (!CaptureEngine().jit_ || !JitAvailable() || !HasAvx2AndFma())
                return nullptr;
            switch (lanes) {
            case 1:
                return SharedForwardKernel<1>();
            case 2:
                return SharedForwardKernel<2>();
            case 3:
                return SharedForwardKernel<3>();
            default:
                return nullptr;
            }
        }

        SharedSweep_ ResolveSharedReverse(size_t lanes) {
            if (!CaptureEngine().jit_ || !JitAvailable() || !HasAvx2AndFma())
                return nullptr;
            switch (lanes) {
            case 1:
                return SharedReverseKernel<1>();
            case 2:
                return SharedReverseKernel<2>();
            case 3:
                return SharedReverseKernel<3>();
            default:
                return nullptr;
            }
        }

        static Sweep_ NarrowSweep(size_t width) {
            switch (width) {
            case 1:
                return Kernel<true, 1>();
            case 2:
                return Kernel<true, 2>();
            case 3:
                return Kernel<true, 3>();
            case 4:
                return Kernel<true, 4>();
            default:
                return nullptr;
            }
        }

        static Sweep_ WideSweep(size_t width) {
            switch (width) {
            case 8:
                return Kernel<true, 8>();
            case 10:
                return Kernel<true, 10>();
            case 16:
                return Kernel<true, 16>();
            case 32:
                return Kernel<true, 32>();
            case 64:
                return Kernel<true, 64>();
            default:
                return Kernel<true, 0>();
            }
        }

        Sweep_ ResolveSweep(bool multi, size_t width) {
            if (!CaptureEngine().jit_ || !JitAvailable())
                return nullptr;
            if (!multi)
                return Kernel<false, 1>();
            return width <= 4 ? NarrowSweep(width) : WideSweep(width);
        }
#else
        Sweep_ ResolveSweep(bool, size_t) { return nullptr; }
        Dual_ ResolveDual() { return nullptr; }
        Visit_ ResolveVisit(bool) { return nullptr; }
        SharedSweep_ ResolveSharedForward(size_t) { return nullptr; }
        SharedSweep_ ResolveSharedReverse(size_t) { return nullptr; }
#endif
    } // namespace Jit
} // namespace Dal::AAD
