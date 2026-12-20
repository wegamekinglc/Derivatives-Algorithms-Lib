#pragma once

#include <chrono>
#include <cstring>
#include <immintrin.h>
#include <xbyak/xbyak.h>

#include "../primalreplay/replaygraph.hpp"
#include "workload.hpp"

namespace Dal::JitStudy {
    class Jit_ : private Xbyak::CodeGenerator {
        using Op_ = ReplayStudy::Op_;
        using Node_ = ReplayStudy::Node_;
        using Operand_ = ReplayStudy::Operand_;
        using Pack_ = std::array<double, 4>;
        using Kernel_ = void (*)(Pack_*);
        static constexpr size_t LITERAL = std::numeric_limits<size_t>::max();

        size_t steps_;
        size_t root_;
        size_t slots_;
        double emitNs_;
        std::vector<std::vector<Pack_>> workspaces_;

        // Keep the same scalar libm exponential as the two tape implementations.
        template <bool LOG_> static __m256d Unary(__m256d input) {
            Pack_ values;
            _mm256_storeu_pd(values.data(), input);
            for (auto& value : values)
                value = LOG_ ? std::log(value) : std::exp(value);
            return _mm256_loadu_pd(values.data());
        }

        [[nodiscard]] Xbyak::Address Slot(size_t index) const { return ptr[rbx + index * sizeof(Pack_)]; }

        void Load(const Xbyak::Ymm& reg, const Operand_& operand) {
            if (operand.slot_ == LITERAL) {
                uint64_t bits;
                std::memcpy(&bits, &operand.literal_, sizeof(bits));
                mov(rax, bits);
                vmovq(Xbyak::Xmm(reg.getIdx()), rax);
                vbroadcastsd(reg, Xbyak::Xmm(reg.getIdx()));
            } else {
                vmovupd(reg, Slot(operand.slot_));
            }
        }

        void Binary(Op_ op) {
            switch (op) {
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
            case Op_::SCRIPT_MAX:
                vmaxpd(ymm0, ymm1, ymm0);
                break;
            case Op_::SCRIPT_MIN:
                vminpd(ymm0, ymm1, ymm0);
                break;
            default:
                throw std::logic_error("Unsupported operation in the recorded payoff");
            }
        }

        void Forward(size_t output, const Node_& node) {
            Load(ymm0, node.left_);
            switch (node.op_) {
            case Op_::LEAF:
                break;
            case Op_::EXP:
            case Op_::LOG:
                mov(rax, reinterpret_cast<uintptr_t>(node.op_ == Op_::EXP ? &Unary<false> : &Unary<true>));
                call(rax);
                break;
            case Op_::MAX:
                if (node.right_.slot_ != LITERAL || node.right_.literal_ != 0.0)
                    throw std::logic_error("Only the positive part is supported");
                Load(ymm1, node.right_);
                vmaxpd(ymm0, ymm0, ymm1);
                break;
            default:
                Load(ymm1, node.right_);
                Binary(node.op_);
            }
            vmovupd(Slot(output), ymm0);
        }

        void Extremum(const Node_& node, bool right) {
            // DAL script extrema select the left argument on ties.
            Load(ymm1, node.left_);
            Load(ymm2, node.right_);
            if (node.op_ == Op_::SCRIPT_MAX)
                vcmppd(ymm1, ymm1, ymm2, right ? _CMP_LT_OQ : _CMP_GE_OQ);
            else
                vcmppd(ymm1, ymm1, ymm2, right ? _CMP_GT_OQ : _CMP_LE_OQ);
            vandpd(ymm1, ymm0, ymm1);
        }

        void Quotient(size_t output, const Node_& node, bool right) {
            Load(ymm1, node.op_ == Op_::DIV ? node.right_ : node.left_);
            vdivpd(ymm1, ymm0, ymm1);
            if (right) {
                vmulpd(ymm1, ymm1, Slot(output));
                vxorpd(ymm2, ymm2, ymm2);
                vsubpd(ymm1, ymm2, ymm1);
            }
        }

        void SimplePartial(size_t output, const Node_& node, bool right) {
            if (node.op_ == Op_::EXP) {
                vmulpd(ymm1, ymm0, Slot(output));
            } else if (node.op_ == Op_::MAX) {
                vxorpd(ymm1, ymm1, ymm1);
                vcmppd(ymm1, ymm1, Slot(output), _CMP_LT_OQ);
                vandpd(ymm1, ymm0, ymm1);
            } else if (node.op_ == Op_::SUB && right) {
                vxorpd(ymm1, ymm1, ymm1);
                vsubpd(ymm1, ymm1, ymm0);
            } else {
                vmovapd(ymm1, ymm0);
            }
        }

        void Partial(size_t output, const Node_& node, bool right) {
            if (node.op_ == Op_::MUL) {
                Load(ymm1, right ? node.left_ : node.right_);
                vmulpd(ymm1, ymm0, ymm1);
            } else if (node.op_ == Op_::DIV || node.op_ == Op_::LOG)
                Quotient(output, node, right);
            else if (node.op_ == Op_::SCRIPT_MAX || node.op_ == Op_::SCRIPT_MIN)
                Extremum(node, right);
            else
                SimplePartial(output, node, right);
        }

        void Reverse(size_t output, const Node_& node, std::vector<bool>* written) {
            vmovupd(ymm0, Slot(slots_ + output));
            for (bool right : {false, true}) {
                const size_t target = (right ? node.right_ : node.left_).slot_;
                if (target == LITERAL || (target >= MARKET.size() && target < MARKET.size() + steps_))
                    continue;
                const auto destination = Slot(slots_ + target);
                Partial(output, node, right);
                // The first contribution overwrites the previous batch's adjoint.
                if ((*written)[target])
                    vaddpd(ymm1, ymm1, destination);
                vmovupd(destination, ymm1);
                (*written)[target] = true;
            }
        }

        void Compile(const std::vector<Node_>& nodes) {
            slots_ = nodes.size();
            // System V AMD64 passes the workspace in rdi. Preserve it across libm calls.
            endbr64();
            push(rbx);
            mov(rbx, rdi);
            const size_t first = MARKET.size() + steps_;
            for (size_t i = first; i < slots_; ++i)
                Forward(i, nodes[i]);
            std::vector<bool> written(slots_);
            written[root_] = true;
            for (size_t i = slots_; i-- > first;) {
                if (written[i] && nodes[i].op_ != Op_::LEAF)
                    Reverse(i, nodes[i], &written);
            }
            vzeroupper();
            pop(rbx);
            ret();
            readyRE();
        }

    public:
        explicit Jit_(size_t steps, size_t workers = 1)
            : Jit_(steps, workers, [](const auto& inputs, const auto& normals) {
                  return Payoff(Prepare(inputs, normals.size()), normals.data(), normals.size());
              }) {}

        template <class F_> Jit_(size_t steps, size_t workers, const F_& record) : CodeGenerator(4096, Xbyak::AutoGrow), steps_(CheckSteps(steps)) {
            if (workers == 0 || workers > 256)
                throw std::invalid_argument("Expected 1 to 256 JIT workspaces");
            ReplayStudy::Graph_ graph;
            std::vector<double> frame(MARKET.begin(), MARKET.end());
            frame.resize(MARKET.size() + steps_);
            std::array<ReplayStudy::Scalar_, 4> inputs;
            std::vector<ReplayStudy::Scalar_> normals(steps_);
            for (size_t i = 0; i < inputs.size(); ++i)
                inputs[i] = ReplayStudy::Leaf(&graph, &frame, frame[i], i);
            for (size_t i = 0; i < steps_; ++i)
                normals[i] = ReplayStudy::Leaf(&graph, &frame, 0.0, inputs.size() + i);
            root_ = record(inputs, normals).slot_;
            const auto start = std::chrono::steady_clock::now();
            Compile(graph.Nodes());
            emitNs_ = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
            workspaces_.resize(workers);
            for (auto& workspace : workspaces_) {
                workspace.resize(2 * slots_);
                workspace[slots_ + root_].fill(1.0);
            }
        }

        [[nodiscard]] double EmitNs() const { return emitNs_; }

        // Each in-flight call owns one distinct workspace index.
        Result_ Evaluate(const Inputs_& inputs, const std::vector<double>& shocks, size_t worker = 0) {
            return EvaluateBatches(inputs, Paths(steps_, shocks), worker, [&](size_t p, size_t lanes, Pack_* packs) {
                for (size_t step = 0; step < steps_; ++step)
                    for (size_t lane = 0; lane < 4; ++lane)
                        packs[step][lane] = shocks[(p + (lane < lanes ? lane : 0)) * steps_ + step];
            });
        }

        template <class F_> Result_ EvaluateBatches(const Inputs_& inputs, size_t count, size_t worker, const F_& fill) {
            auto& workspace = workspaces_.at(worker);
            if (!count)
                throw std::invalid_argument("Expected nonempty JIT batch");
            for (size_t i = 0; i < inputs.size(); ++i)
                workspace[i].fill(inputs[i]);
            const auto run = getCode<Kernel_>();
            Result_ sum{};
            for (size_t p = 0; p < count; p += 4) {
                const size_t lanes = std::min<size_t>(4, count - p);
                fill(p, lanes, workspace.data() + inputs.size());
                run(workspace.data());
                for (size_t lane = 0; lane < lanes; ++lane) {
                    sum[0] += workspace[root_][lane];
                    for (size_t i = 0; i < inputs.size(); ++i)
                        sum[1 + i] += workspace[slots_ + i][lane];
                }
            }
            return Mean(sum, count);
        }

        [[nodiscard]] Memory_ Memory() const {
            Memory_ memory{getSize(), maxSize_, getSize()};
            for (const auto& workspace : workspaces_) {
                memory.used_ += workspace.size() * sizeof(Pack_);
                memory.reserved_ += workspace.capacity() * sizeof(Pack_);
            }
            return memory;
        }
    };
} // namespace Dal::JitStudy
