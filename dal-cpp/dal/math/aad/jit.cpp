#include <cmath>
#include <cstdint>

#ifdef DAL_AAD_JIT_X64
#include <immintrin.h>
#include <xbyak/xbyak.h>
#endif

#include <dal/math/aad/detail/jit.hpp>
#include <dal/platform/consts.hpp>

namespace Dal::AAD::Jit {
#ifdef DAL_AAD_JIT_X64
    namespace {
        // System V passes a YMM argument and result. Keep the AVX2 requirement local to packed helpers.
        template <bool LOG_> __attribute__((target("avx2"))) __m256d Unary(__m256d x) {
            Pack_ values;
            _mm256_storeu_pd(values.data(), x);
            for (auto& v : values)
                v = LOG_ ? std::log(v) : std::exp(v);
            return _mm256_loadu_pd(values.data());
        }

        __attribute__((target("avx2"))) __m256d NonFinite(__m256d value) {
            const auto magnitude = _mm256_andnot_pd(_mm256_set1_pd(-0.0), value);
            return _mm256_cmp_pd(magnitude, _mm256_set1_pd(std::numeric_limits<double>::infinity()), _CMP_NLT_UQ);
        }

        // Logical slots are stable cache keys. Only values read by reverse or by the caller survive the forward sweep.
        struct Primals_ {
            struct Use_ {
                bool active_ = false, varies_ = false, reverse_ = false;
            };
            std::vector<Use_> use_;
            std::vector<Slot_> address_, market_, path_;
            size_t count_;

            [[nodiscard]] bool Active(Slot_ slot) const { return slot != NO_SLOT && use_[slot].active_; }

            Primals_(const Graph_& g, Guards_* guards) : use_(g.Slots()), address_(g.Slots(), NO_SLOT), count_(g.Inputs()) {
                const size_t first = g.Inputs();
                const auto end = static_cast<Slot_>(g.Slots());
                std::vector<Slot_> last(end, 0);
                for (size_t i = 0; i < first; ++i) {
                    address_[i] = static_cast<Slot_>(i);
                    use_[i] = {i < g.active_, i >= g.active_};
                }
                // A path-dependent value can be passive, e.g. a correlated draw.
                for (size_t i = first; i < end; ++i) {
                    const auto& node = g.nodes_[i - first];
                    if (node.op_ == Op_::CONSTANT) {
                        Admit(node.left_ == NO_SLOT && node.right_ == NO_SLOT, "Invalid JIT constant");
                        continue;
                    }
                    const bool unary = node.op_ == Op_::LOG || node.op_ == Op_::EXP;
                    Admit(node.left_ < i && (unary ? node.right_ == NO_SLOT : node.right_ < i), "Invalid JIT operand");
                    use_[i].active_ = Active(node.left_) || Active(node.right_);
                    use_[i].varies_ = use_[node.left_].varies_ || (!unary && use_[node.right_].varies_);
                }
                const auto pin = [&](size_t slot) {
                    Admit(slot < end, "Invalid JIT output");
                    last[slot] = end;
                };
                pin(g.root_);
                guards->Visit(pin);
                use_[g.root_].reverse_ = use_[g.root_].active_;
                for (size_t i = end; i-- > first;) {
                    const auto& node = g.nodes_[i - first];
                    if (!last[i] || node.op_ == Op_::CONSTANT)
                        continue;
                    for (auto arg : {node.left_, node.right_}) {
                        if (arg == NO_SLOT)
                            continue;
                        if (!last[arg])
                            last[arg] = static_cast<Slot_>(i);
                        if (use_[i].reverse_ && Active(arg))
                            use_[arg].reverse_ = true;
                    }
                    if (!use_[i].reverse_)
                        continue;
                    switch (node.op_) {
                    case Op_::MUL:
                        if (Active(node.left_))
                            pin(node.right_);
                        if (Active(node.right_))
                            pin(node.left_);
                        break;
                    case Op_::DIV:
                        pin(node.right_);
                        if (Active(node.right_))
                            pin(i);
                        break;
                    case Op_::MIN:
                    case Op_::MAX:
                        pin(node.left_);
                        pin(node.right_);
                        break;
                    case Op_::LOG:
                        pin(node.left_);
                        break;
                    case Op_::EXP:
                        pin(i);
                        break;
                    default:
                        break;
                    }
                }

                // Separate values that depend only on the bound market from values that consume random draws.
                for (Slot_ i = static_cast<Slot_>(first); i < end; ++i) {
                    if (!last[i])
                        continue;
                    const auto& node = g.nodes_[i - first];
                    if (use_[i].varies_ || !g.normals_) {
                        path_.push_back(i);
                        if (g.normals_)
                            for (auto arg : {node.left_, node.right_})
                                if (arg != NO_SLOT && !use_[arg].varies_)
                                    pin(arg);
                    } else
                        market_.push_back(i);
                }

                std::vector<Slot_> free;
                std::array<Slot_, 128> pinned;
                pinned.fill(NO_SLOT);
                for (auto* order : {&market_, &path_}) {
                    size_t kept = 0;
                    for (size_t pos = 0; pos < order->size(); ++pos) {
                        const auto i = (*order)[pos];
                        const auto& node = g.nodes_[i - first];
                        // Both operands are in registers when the result is stored.
                        const auto release = [&](Slot_ arg) {
                            if (arg != NO_SLOT && arg >= first && last[arg] == i && address_[arg] != NO_SLOT)
                                free.push_back(address_[arg]);
                        };
                        release(node.left_);
                        if (node.right_ != node.left_)
                            release(node.right_);
                        // Only share permanent market values. Each logical node keeps its own ordered pullback.
                        if (order == &market_ && last[i] == end) {
                            auto& match = pinned[(31U * node.left_ + node.right_) % pinned.size()];
                            if (match != NO_SLOT && g.nodes_[match - first] == node) {
                                address_[i] = address_[match];
                                continue;
                            }
                            match = i;
                        }
                        (*order)[kept++] = i;
                        if (pos + 1 < order->size() && last[i] == (*order)[pos + 1])
                            continue; // The next instruction consumes ymm0 directly.
                        if (free.empty())
                            address_[i] = static_cast<Slot_>(count_++);
                        else {
                            address_[i] = free.back();
                            free.pop_back();
                        }
                    }
                    order->resize(kept);
                }
                guards->Visit([&](size_t& slot) { slot = address_[slot]; });
            }
        };

        class Code_ final : private Xbyak::CodeGenerator {
            size_t primalPacks_, payoff_;
            Guards_ guards_;
            size_t workspacePacks_ = 0, runOffset_ = 0;

            struct Scratch_ {
                // The reverse sweep has no calls. YMM0..2 hold the source and arithmetic temporaries.
                static constexpr Slot_ REGISTERS = 13;
                std::vector<Slot_> addresses_, free_;
                Slot_ count_;
                explicit Scratch_(const Graph_& g) : addresses_(g.Slots(), NO_SLOT), count_(static_cast<Slot_>(g.active_ + 1)) {
                    addresses_[g.root_] = static_cast<Slot_>(REGISTERS + g.Seed());
                    free_.reserve(REGISTERS);
                    for (Slot_ i = REGISTERS; i; --i)
                        free_.push_back(i - 1);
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
            };

            [[nodiscard]] Xbyak::Address Address(size_t index) const { return ptr[rbx + index * sizeof(Pack_)]; }

            void Forward(size_t output, const Node_& node, const Primals_& plan, size_t previous) {
                if (node.op_ == Op_::CONSTANT) {
                    uint64_t bits;
                    std::memcpy(&bits, &node.literal_, sizeof(bits));
                    mov(rax, bits);
                    vmovq(xmm0, rax);
                    vbroadcastsd(ymm0, xmm0);
                } else {
                    if (node.right_ == previous)
                        vmovapd(ymm1, ymm0);
                    if (node.left_ != previous)
                        vmovupd(ymm0, Address(plan.address_[node.left_]));
                    if (node.op_ == Op_::LOG || node.op_ == Op_::EXP) {
                        mov(rax, reinterpret_cast<uintptr_t>(node.op_ == Op_::EXP ? &Unary<false> : &Unary<true>));
                        call(rax);
                    } else {
                        if (node.right_ != previous)
                            vmovupd(ymm1, Address(plan.address_[node.right_]));
                        switch (node.op_) {
                        case Op_::ADD:
                            vaddpd(ymm0, ymm0, ymm1);
                            break;
                        case Op_::SUB:
                            vsubpd(ymm0, ymm0, ymm1);
                            break;
                        case Op_::MUL:
                            vmulpd(ymm0, ymm0, ymm1);
                            break;
                        case Op_::DIV:
                            vdivpd(ymm0, ymm0, ymm1);
                            break;
                        // Script extrema select the left operand on ties.
                        case Op_::MAX:
                            vmaxpd(ymm0, ymm1, ymm0);
                            break;
                        case Op_::MIN:
                            vminpd(ymm0, ymm1, ymm0);
                            break;
                        default:
                            throw Unsupported_{"Unsupported JIT operation"};
                        }
                    }
                }
                if (plan.address_[output] != NO_SLOT)
                    vmovupd(Address(plan.address_[output]), ymm0);
            }

            void Reverse(size_t output, const Node_& node, const Graph_& graph, const Primals_& plan, Scratch_* scratch) {
                const auto primal = [&](size_t slot) { return Address(plan.address_[slot]); };
                const auto adjoint = [&](Slot_ slot) { return Address(primalPacks_ + slot - Scratch_::REGISTERS); };
                const auto reg = [](Slot_ slot) { return Xbyak::Ymm(3 + slot); };
                const auto source = scratch->addresses_[output];
                if (source < Scratch_::REGISTERS)
                    vmovapd(ymm0, reg(source));
                else
                    vmovupd(ymm0, adjoint(source));
                if (output != graph.root_)
                    scratch->free_.push_back(source);
                for (bool right : {false, true}) {
                    const auto target = right ? node.right_ : node.left_;
                    if (!plan.Active(target))
                        continue;
                    auto& address = scratch->addresses_[target];
                    const bool accumulate = address != NO_SLOT;
                    if (!accumulate)
                        address = scratch->Allocate(target, graph.active_);
                    const auto part = !accumulate && address < Scratch_::REGISTERS ? reg(address) : ymm1;
                    switch (node.op_) {
                    case Op_::MUL:
                        vmulpd(part, ymm0, primal(right ? node.left_ : node.right_));
                        break;
                    case Op_::DIV:
                    case Op_::LOG:
                        vdivpd(part, ymm0, primal(node.op_ == Op_::DIV ? node.right_ : node.left_));
                        if (right) {
                            vmulpd(part, part, primal(output));
                            vxorpd(ymm2, ymm2, ymm2);
                            vsubpd(part, ymm2, part);
                        }
                        break;
                    case Op_::MIN:
                    case Op_::MAX:
                        vmovupd(part, primal(node.left_));
                        if (node.op_ == Op_::MAX)
                            vcmppd(part, part, primal(node.right_), right ? _CMP_LT_OQ : _CMP_GE_OQ);
                        else
                            vcmppd(part, part, primal(node.right_), right ? _CMP_GT_OQ : _CMP_LE_OQ);
                        vandpd(part, ymm0, part);
                        break;
                    case Op_::EXP:
                        vmulpd(part, ymm0, primal(output));
                        break;
                    case Op_::SUB:
                        if (right) {
                            vxorpd(part, part, part);
                            vsubpd(part, part, ymm0);
                            break;
                        }
                        [[fallthrough]];
                    case Op_::ADD:
                        vmovapd(part, ymm0);
                        break;
                    default:
                        throw Unsupported_{"Invalid JIT reverse operation"};
                    }
                    if (address >= Scratch_::REGISTERS) {
                        if (accumulate)
                            vaddpd(part, part, adjoint(address));
                        vmovupd(adjoint(address), part);
                    } else if (accumulate)
                        vaddpd(reg(address), part, reg(address));
                }
            }

        public:
            explicit Code_(const Graph_& graph) : CodeGenerator(4096, Xbyak::AutoGrow), guards_(graph.guards_) {
                const auto slots = graph.Slots();
                Admit(slots <= MAX_SLOTS && graph.root_ < slots, "Invalid JIT graph");
                const Primals_ plan(graph, &guards_);
                primalPacks_ = plan.count_;
                payoff_ = plan.address_[graph.root_];
                const auto first = graph.Inputs();
                const auto emit = [&](const std::vector<Slot_>& order) {
                    endbr64();
                    push(rbx);
                    mov(rbx, rdi);
                    size_t previous = NO_OPERAND;
                    for (auto i : order) {
                        Forward(i, graph.nodes_[i - first], plan, previous);
                        previous = i;
                    }
                };
                if (!plan.market_.empty()) {
                    emit(plan.market_);
                    vzeroupper();
                    pop(rbx);
                    ret();
                    runOffset_ = getSize();
                }
                emit(plan.path_);
                Scratch_ scratch(graph);
                for (size_t i = slots; i-- > first;) {
                    const auto& node = graph.nodes_[i - first];
                    if (plan.use_[i].reverse_)
                        Reverse(i, node, graph, plan, &scratch);
                }
                workspacePacks_ = primalPacks_ + scratch.count_;
                vzeroupper();
                pop(rbx);
                ret();
                readyRE();
            }

            [[nodiscard]] Kernel_ Kernel(const std::shared_ptr<const Code_>& owner, bool hit) const {
                const auto run = reinterpret_cast<Kernel_::Entry_>(getCode() + runOffset_);
                return {owner, runOffset_ ? getCode<Kernel_::Entry_>() : nullptr, run, getSize(), workspacePacks_, primalPacks_, payoff_, &guards_,
                        hit};
            }
        };
    } // namespace

    bool Available() { return __builtin_cpu_supports("avx2"); }

    __attribute__((target("avx2"))) void Kernel_::Validate(const Pack_* space, size_t lanes) const {
        const auto zero = _mm256_setzero_pd();
        auto spots = zero, divisions = zero;
        auto valid = _mm256_castsi256_pd(_mm256_set1_epi64x(-1));
        for (const auto slot : guards_->spots_)
            spots = _mm256_or_pd(spots, NonFinite(_mm256_loadu_pd(space[slot].data())));
        for (const auto slot : guards_->denominators_) {
            const auto value = _mm256_loadu_pd(space[slot].data());
            const auto bad = _mm256_or_pd(NonFinite(value), _mm256_cmp_pd(value, zero, _CMP_EQ_OQ));
            divisions = _mm256_or_pd(divisions, bad);
        }
        for (const auto slot : guards_->degrees_) {
            const auto value = _mm256_loadu_pd(space[slot].data());
            const auto lower = _mm256_cmp_pd(value, _mm256_set1_pd(EPSILON), _CMP_GE_OQ);
            const auto upper = _mm256_cmp_pd(value, _mm256_set1_pd(1.0 - EPSILON), _CMP_LE_OQ);
            const auto atZero = _mm256_cmp_pd(value, zero, _CMP_EQ_OQ);
            const auto atOne = _mm256_cmp_pd(value, _mm256_set1_pd(1.0), _CMP_EQ_OQ);
            valid = _mm256_and_pd(valid, _mm256_or_pd(_mm256_or_pd(atZero, atOne), _mm256_and_pd(lower, upper)));
        }
        const auto payoff = NonFinite(_mm256_loadu_pd(space[payoff_].data()));
        const auto invalid = _mm256_or_pd(payoff, _mm256_or_pd(spots, divisions));
        const unsigned failed = (~_mm256_movemask_pd(valid) | _mm256_movemask_pd(invalid)) & ((1U << lanes) - 1);
        if (failed) {
            // Preserve lane order and the first failing check within that lane.
            const unsigned first = failed & -failed;
            Admit(!(first & _mm256_movemask_pd(spots)), "Non-finite model path");
            Admit(!(first & _mm256_movemask_pd(divisions)), "Invalid division");
            Admit(first & _mm256_movemask_pd(valid), "Branch near smoothing boundary");
            throw Unsupported_{"Non-finite JIT payoff"};
        }
    }

    Kernel_ Compile(const Graph_& graph) {
        Admit(Available(), "AVX2 unavailable");
        struct Cache_ {
            Graph_ graph_;
            std::shared_ptr<const Code_> code_;
        };
        static thread_local Cache_ cache{};
        const bool hit = cache.code_ && graph == cache.graph_;
        if (!hit) {
            try {
                cache = Cache_{graph, std::make_shared<Code_>(graph)};
            } catch (const Xbyak::Error&) {
                throw Unsupported_{"Native code allocation or emission failed"};
            }
        }
        return cache.code_->Kernel(cache.code_, hit);
    }
#else
    bool Available() { return false; }
    void Kernel_::Validate(const Pack_*, size_t) const { throw Unsupported_{"Native JIT disabled"}; }
    Kernel_ Compile(const Graph_&) { throw Unsupported_{"Native JIT disabled"}; }
#endif
} // namespace Dal::AAD::Jit
