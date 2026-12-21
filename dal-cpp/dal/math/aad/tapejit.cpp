#include <chrono>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/native.hpp>
#include <memory>

#ifdef DAL_AAD_JIT_X64
#include <dal/math/aad/sharedsecondorder.hpp>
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

            template <class Code_, class Fn_, auto... Args_> Fn_ Build() {
                static const auto code = []() -> std::unique_ptr<Xbyak::CodeArray> {
                    const auto start = std::chrono::steady_clock::now();
                    try {
                        auto result = std::make_unique<Xbyak::CodeArray>(KERNEL_CAPACITY, Xbyak::DontSetProtectRWE);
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
            template <bool Multi_, size_t Width_> Sweep_ Kernel() { return Build<SweepCode_, Sweep_, Multi_, Width_>(); }
        } // namespace

        Dual_ ResolveDual() { return CaptureEngine().jit_ && JitAvailable() ? Build<DualCode_, Dual_>() : nullptr; }

        Visit_ ResolveVisit(bool shared) {
            if (!CaptureEngine().jit_ || !JitAvailable())
                return nullptr;
            return shared ? Build<VisitCode_, Visit_, true>() : Build<VisitCode_, Visit_, false>();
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
#endif
    } // namespace Jit
} // namespace Dal::AAD
