#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

#include <dal/math/aad/detail/jit.hpp>

namespace Dal::AAD::Jit {
    namespace {
        constexpr double NEG_TWO_OVER_SQRT_PI = -1.12837916709551257390;

        bool IsDiscreteOp(Op_ op) {
            return (op >= Op_::CMP_LT && op <= Op_::CMP_NE) || op == Op_::MASK_AND || op == Op_::MASK_OR || op == Op_::MASK_NOT;
        }

        Graph_ MakeGraph(size_t active, size_t normals) {
            Graph_ graph{};
            graph.active_ = active;
            graph.normals_ = normals;
            return graph;
        }

        class TangentBuilder_ {
            const Graph_& src_;
            Graph_* dst_;
            size_t dirs_;
            std::vector<size_t> primal_;
            std::vector<std::vector<size_t>> tan_;
            std::vector<std::vector<size_t>> loopOuts_;

            [[nodiscard]] Scalar_ S(size_t slot) const { return {dst_, slot}; }
            [[nodiscard]] Scalar_ Zero() const { return dst_->Literal(0.0); }
            [[nodiscard]] Scalar_ ToScalar(size_t slot) const { return slot == NO_OPERAND ? Zero() : S(slot); }

            [[nodiscard]] bool IsLiteral(size_t srcSlot, double* out) const {
                if (srcSlot < src_.Inputs())
                    return false;
                const auto& node = src_.nodes_[srcSlot - src_.Inputs()];
                if (node.op_ != Op_::CONSTANT)
                    return false;
                *out = node.literal_;
                return true;
            }

            [[nodiscard]] size_t CopyPrimalNode(const Node_& n) const {
                if (n.op_ == Op_::CONSTANT)
                    return dst_->Literal(n.literal_).slot_;
                if (n.op_ == Op_::PARAM)
                    return dst_->Push({Op_::PARAM, n.left_, NO_OPERAND, 0.0}).slot_;
                const size_t l = n.left_ == NO_SLOT ? NO_OPERAND : primal_[n.left_];
                const size_t r = n.right_ == NO_SLOT ? NO_OPERAND : primal_[n.right_];
                const size_t t = n.third_ == NO_SLOT ? NO_OPERAND : primal_[n.third_];
                return dst_->Push(Node_{n.op_, l, r, n.literal_, t}).slot_;
            }

            [[nodiscard]] size_t DiffAddSub(Op_ op, size_t da, size_t db) const {
                if (da == NO_OPERAND && db == NO_OPERAND)
                    return NO_OPERAND;
                if (db == NO_OPERAND)
                    return da;
                if (da == NO_OPERAND)
                    return op == Op_::ADD ? db : (-S(db)).slot_;
                return (op == Op_::ADD ? (S(da) + S(db)) : (S(da) - S(db))).slot_;
            }

            [[nodiscard]] size_t DiffMul(size_t a, size_t b, size_t da, size_t db) const {
                if (da == NO_OPERAND && db == NO_OPERAND)
                    return NO_OPERAND;
                if (da == NO_OPERAND)
                    return (S(a) * S(db)).slot_;
                if (db == NO_OPERAND)
                    return (S(da) * S(b)).slot_;
                return (S(da) * S(b) + S(a) * S(db)).slot_;
            }

            [[nodiscard]] size_t DiffDiv(size_t b, size_t y, size_t da, size_t db) const {
                if (da == NO_OPERAND && db == NO_OPERAND)
                    return NO_OPERAND;
                if (db == NO_OPERAND)
                    return (S(da) / S(b)).slot_;
                if (da == NO_OPERAND)
                    return ((-S(y) * S(db)) / S(b)).slot_;
                return ((S(da) - S(y) * S(db)) / S(b)).slot_;
            }

            [[nodiscard]] size_t DiffPowConstExp(size_t a, double expVal, size_t da) const {
                if (expVal == 0.0)
                    return NO_OPERAND;
                if (expVal == 1.0)
                    return da;
                if (expVal == 2.0)
                    return ((2.0 * S(a)) * S(da)).slot_;
                return ((expVal * Pow(S(a), dst_->Literal(expVal - 1.0))) * S(da)).slot_;
            }

            [[nodiscard]] size_t DiffPow(const Node_& n, size_t a, size_t b, size_t y, size_t da, size_t db) const {
                if (da == NO_OPERAND && db == NO_OPERAND)
                    return NO_OPERAND;
                double expLit = 0.0;
                if (db == NO_OPERAND && IsLiteral(n.right_, &expLit))
                    return DiffPowConstExp(a, expLit, da);
                if (db == NO_OPERAND)
                    return ((S(y) * S(b) / S(a)) * S(da)).slot_;
                if (da == NO_OPERAND)
                    return ((S(y) * Log(S(a))) * S(db)).slot_;
                return (S(y) * ((S(b) / S(a)) * S(da) + Log(S(a)) * S(db))).slot_;
            }

            [[nodiscard]] size_t DiffSpecialUnary(Op_ op, size_t a, size_t y, size_t da) const {
                if (op == Op_::NCDF)
                    return (Npdf(S(a)) * S(da)).slot_;
                if (op == Op_::NPDF)
                    return ((-S(a) * S(y)) * S(da)).slot_;
                if (op == Op_::ERFC)
                    return ((NEG_TWO_OVER_SQRT_PI * Exp(-(S(a) * S(a)))) * S(da)).slot_;
                throw Unsupported_{"Unsupported tangent unary opcode"};
            }

            [[nodiscard]] size_t DiffUnaryMath(Op_ op, size_t a, size_t y, size_t da) const {
                if (da == NO_OPERAND)
                    return NO_OPERAND;
                if (op == Op_::NEG)
                    return (-S(da)).slot_;
                if (op == Op_::EXP)
                    return (S(y) * S(da)).slot_;
                if (op == Op_::LOG)
                    return (S(da) / S(a)).slot_;
                if (op == Op_::SQRT)
                    return ((0.5 * S(da)) / S(y)).slot_;
                if (op == Op_::ABS)
                    return Select(CmpGe(S(a), Zero()), S(da), -S(da)).slot_;
                return DiffSpecialUnary(op, a, y, da);
            }

            [[nodiscard]] size_t DiffBinaryMath(const Node_& n, size_t a, size_t b, size_t y, size_t da, size_t db) const {
                if (n.op_ == Op_::ADD || n.op_ == Op_::SUB)
                    return DiffAddSub(n.op_, da, db);
                if (n.op_ == Op_::MUL)
                    return DiffMul(a, b, da, db);
                if (n.op_ == Op_::DIV)
                    return DiffDiv(b, y, da, db);
                if (n.op_ == Op_::POW)
                    return DiffPow(n, a, b, y, da, db);
                throw Unsupported_{"Unsupported tangent binary opcode"};
            }

            [[nodiscard]] size_t DiffSelectOrExtremum(const Node_& n, size_t dir) const {
                const size_t a = primal_[n.left_];
                if (n.op_ == Op_::SELECT) {
                    const size_t dt = tan_[dir][n.right_];
                    const size_t df = tan_[dir][n.third_];
                    return (dt == NO_OPERAND && df == NO_OPERAND) ? NO_OPERAND : Select(S(a), ToScalar(dt), ToScalar(df)).slot_;
                }
                const size_t da = tan_[dir][n.left_];
                const size_t db = tan_[dir][n.right_];
                if (da == NO_OPERAND && db == NO_OPERAND)
                    return NO_OPERAND;
                const auto cond = n.op_ == Op_::MAX ? CmpGt(S(a), S(primal_[n.right_])) : CmpLt(S(a), S(primal_[n.right_]));
                return Select(cond, ToScalar(da), ToScalar(db)).slot_;
            }

            [[nodiscard]] size_t DiffNode(const Node_& n, size_t y, size_t dir) const {
                if (n.op_ == Op_::CONSTANT || n.op_ == Op_::PARAM || IsDiscreteOp(n.op_))
                    return NO_OPERAND;
                if (n.op_ == Op_::SELECT || n.op_ == Op_::MAX || n.op_ == Op_::MIN)
                    return DiffSelectOrExtremum(n, dir);
                if (n.right_ == NO_SLOT)
                    return DiffUnaryMath(n.op_, primal_[n.left_], y, tan_[dir][n.left_]);
                return DiffBinaryMath(n, primal_[n.left_], primal_[n.right_], y, tan_[dir][n.left_], tan_[dir][n.right_]);
            }

            void CollectLoopInvariants(const LoopCall_& call,
                                       const LoopBody_& lb,
                                       std::vector<size_t>* callInvs,
                                       std::vector<std::vector<size_t>>* invTanSlot) const {
                callInvs->reserve(lb.invariants_ * (1 + dirs_));
                for (const size_t inv : call.invariants_)
                    callInvs->push_back(primal_[inv]);
                invTanSlot->assign(dirs_, std::vector<size_t>(lb.invariants_, NO_OPERAND));
                for (size_t d = 0; d < dirs_; ++d) {
                    for (size_t j = 0; j < lb.invariants_; ++j) {
                        const size_t ts = tan_[d][call.invariants_[j]];
                        if (ts != NO_OPERAND) {
                            (*invTanSlot)[d][j] = callInvs->size();
                            callInvs->push_back(ts);
                        }
                    }
                }
            }

            [[nodiscard]] LoopBody_ BuildTangentLoopBody(const LoopBody_& lb,
                                                         size_t nInv,
                                                         const std::vector<std::vector<size_t>>& invTanSlot) const {
                const size_t nCar = lb.carries_ * (1 + dirs_);
                Graph_ bodyGraph = MakeGraph(nInv + nCar, lb.stepParams_ + lb.stepNormals_);
                TangentBuilder_ sub(lb.body_, &bodyGraph, dirs_);
                sub.SeedLoopBodyInputs(lb, nInv, invTanSlot);
                sub.EmitAllNodes();
                sub.CopyGuards();
                for (size_t k = 0; k < lb.carries_; ++k)
                    bodyGraph.AddOutput(sub.primal_[lb.body_.outputs_[k]]);
                for (size_t d = 0; d < dirs_; ++d)
                    for (size_t k = 0; k < lb.carries_; ++k)
                        bodyGraph.AddOutput(sub.ToScalar(sub.tan_[d][lb.body_.outputs_[k]]).slot_);
                return {nInv, nCar, lb.stepParams_, lb.stepNormals_, std::move(bodyGraph)};
            }

            void EmitLoopCall(const Node_& n) {
                const auto& call = src_.loopCalls_[n.right_];
                const auto& lb = *src_.loopBodies_[call.bodyId_];
                Admit(lb.stepInputs_ == 0 && call.stepInputs_.empty() && lb.body_.tables_.empty(), "Unsupported tangent loop features");
                std::vector<size_t> callInvs;
                std::vector<std::vector<size_t>> invTanSlot;
                CollectLoopInvariants(call, lb, &callInvs, &invTanSlot);
                const size_t bodyId = AddLoopBody(dst_, BuildTangentLoopBody(lb, callInvs.size(), invTanSlot));

                std::vector<size_t> initCarries;
                initCarries.reserve(lb.carries_ * (1 + dirs_));
                for (const size_t c : call.initCarries_)
                    initCarries.push_back(primal_[c]);
                for (size_t d = 0; d < dirs_; ++d)
                    for (const size_t c : call.initCarries_)
                        initCarries.push_back(ToScalar(tan_[d][c]).slot_);

                const auto outs = AddLoop(
                    dst_, {bodyId, call.steps_, call.normalOffset_, std::move(callInvs), std::move(initCarries), call.stepParams_, {}});
                auto& dstSlots = loopOuts_[n.right_];
                dstSlots.reserve(outs.size());
                for (const auto& s : outs)
                    dstSlots.push_back(s.slot_);
            }

            void EmitLoopOut(size_t srcSlot, const Node_& n) {
                const size_t callId = src_.nodes_[n.left_ - src_.Inputs()].right_;
                const size_t nCar = src_.loopBodies_[src_.loopCalls_[callId].bodyId_]->carries_;
                const auto& outs = loopOuts_[callId];
                primal_[srcSlot] = outs[n.right_];
                for (size_t d = 0; d < dirs_; ++d)
                    tan_[d][srcSlot] = outs[(1 + d) * nCar + n.right_];
            }

        public:
            TangentBuilder_(const Graph_& src, Graph_* dst, size_t dirs)
                : src_(src),
                  dst_(dst),
                  dirs_(dirs),
                  primal_(src.Slots(), NO_OPERAND),
                  tan_(dirs, std::vector<size_t>(src.Slots(), NO_OPERAND)),
                  loopOuts_(src.loopCalls_.size()) {}

            void SeedTopInputs(const std::vector<size_t>& tangentInputs) {
                for (size_t i = 0; i < src_.Inputs(); ++i)
                    primal_[i] = i;
                const size_t oneSlot = dst_->Literal(1.0).slot_;
                for (size_t d = 0; d < dirs_; ++d)
                    tan_[d][tangentInputs[d]] = oneSlot;
            }

            void SeedLoopBodyInputs(const LoopBody_& lb, size_t newInvCount, const std::vector<std::vector<size_t>>& invTanSlot) {
                for (size_t j = 0; j < lb.invariants_; ++j) {
                    primal_[j] = j;
                    for (size_t d = 0; d < dirs_; ++d)
                        tan_[d][j] = invTanSlot[d][j];
                }
                for (size_t k = 0; k < lb.carries_; ++k) {
                    primal_[lb.invariants_ + k] = newInvCount + k;
                    for (size_t d = 0; d < dirs_; ++d)
                        tan_[d][lb.invariants_ + k] = newInvCount + (1 + d) * lb.carries_ + k;
                }
                const size_t oldVarBase = lb.body_.active_;
                const size_t newVarBase = dst_->active_;
                for (size_t m = 0; m < lb.body_.normals_; ++m)
                    primal_[oldVarBase + m] = newVarBase + m;
            }

            void EmitAllNodes() {
                const size_t base = src_.Inputs();
                for (size_t i = 0; i < src_.nodes_.size(); ++i) {
                    const size_t slot = base + i;
                    const auto& n = src_.nodes_[i];
                    if (n.op_ == Op_::LOOP) {
                        EmitLoopCall(n);
                        continue;
                    }
                    if (n.op_ == Op_::LOOP_OUT) {
                        EmitLoopOut(slot, n);
                        continue;
                    }
                    const size_t y = CopyPrimalNode(n);
                    primal_[slot] = y;
                    for (size_t d = 0; d < dirs_; ++d)
                        tan_[d][slot] = DiffNode(n, y, d);
                }
            }

            void CopyGuards() const {
                for (const size_t s : src_.guards_.spots_)
                    dst_->guards_.spots_.push_back(primal_[s]);
                for (const size_t s : src_.guards_.denominators_)
                    dst_->guards_.denominators_.push_back(primal_[s]);
                for (const size_t s : src_.guards_.degrees_)
                    dst_->guards_.degrees_.push_back(primal_[s]);
            }

            void MarkOutputs(size_t srcRoot) const {
                dst_->AddOutput(primal_[srcRoot]);
                for (size_t d = 0; d < dirs_; ++d)
                    dst_->AddOutput(ToScalar(tan_[d][srcRoot]).slot_);
            }
        };
    } // namespace

    Graph_ BuildTangentGraph(const Graph_& primal, const std::vector<size_t>& tangentInputs) {
        Admit(!tangentInputs.empty(), "Empty tangent direction list");
        Admit(primal.OutputCount() == 1, "Tangent graph requires single-output primal");
        Admit(primal.tables_.empty(), "Unsupported tangent 2D lookup table");
        const size_t root = primal.OutputAt(0);
        Admit(root < primal.Slots(), "Invalid primal output");
        for (const size_t col : tangentInputs)
            Admit(col < primal.active_, "Invalid tangent input index");

        Graph_ out = MakeGraph(primal.active_, primal.normals_);
        out.passiveParams_ = primal.passiveParams_;
        TangentBuilder_ builder(primal, &out, tangentInputs.size());
        builder.SeedTopInputs(tangentInputs);
        builder.EmitAllNodes();
        builder.CopyGuards();
        builder.MarkOutputs(root);
        return out;
    }
} // namespace Dal::AAD::Jit
