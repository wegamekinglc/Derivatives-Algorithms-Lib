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
            bool inLoopBody_ = false;
            std::vector<size_t> bodyTableInvBase_;
            std::vector<std::vector<std::vector<size_t>>> bodyTableInvTan_;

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
                const size_t t = n.op_ == Op_::LOOKUP2D ? n.third_ : (n.third_ == NO_SLOT ? NO_OPERAND : primal_[n.third_]);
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

            [[nodiscard]] Scalar_ ClampUnit(Scalar_ u) const { return Min(dst_->Literal(1.0), Max(Zero(), u)); }

            [[nodiscard]] std::vector<std::pair<size_t, Scalar_>> LookupLiteralTimeWeights(const Table2D_& tbl, double tLit) const {
                const size_t cols = tbl.cols_;
                if (tLit <= tbl.ts_.front())
                    return {{0U, dst_->Literal(1.0)}};
                if (tLit >= tbl.ts_.back())
                    return {{cols - 1, dst_->Literal(1.0)}};
                size_t lo = 0;
                while (lo + 1 < cols && tbl.ts_[lo + 1] <= tLit)
                    ++lo;
                const double w = (tLit - tbl.ts_[lo]) / (tbl.ts_[lo + 1] - tbl.ts_[lo]);
                return {{lo, dst_->Literal(1.0 - w)}, {lo + 1, dst_->Literal(w)}};
            }

            [[nodiscard]] std::vector<std::pair<size_t, Scalar_>> LookupTimeWeights(const Table2D_& tbl, size_t srcT, size_t dstT) const {
                const size_t cols = tbl.cols_;
                if (cols == 1)
                    return {{0U, dst_->Literal(1.0)}};
                double tLit = 0.0;
                if (IsLiteral(srcT, &tLit))
                    return LookupLiteralTimeWeights(tbl, tLit);
                const Scalar_ tVal = S(dstT);
                std::vector<Scalar_> seg(cols - 1, Zero());
                for (size_t c = 0; c + 1 < cols; ++c)
                    seg[c] = ClampUnit((tVal - tbl.ts_[c]) / (tbl.ts_[c + 1] - tbl.ts_[c]));
                std::vector<std::pair<size_t, Scalar_>> out;
                out.reserve(cols);
                out.emplace_back(0U, dst_->Literal(1.0) - seg[0]);
                for (size_t c = 1; c + 1 < cols; ++c)
                    out.emplace_back(c, seg[c - 1] - seg[c]);
                out.emplace_back(cols - 1, seg[cols - 2]);
                return out;
            }

            [[nodiscard]] size_t TableKnotPrimalSlot(size_t tid, size_t idx) const {
                if (inLoopBody_)
                    return bodyTableInvBase_[tid] + idx;
                return primal_[src_.tables_[tid].baseSlot_ + idx];
            }

            [[nodiscard]] size_t TableKnotTanSlot(size_t tid, size_t dir, size_t idx) const {
                if (inLoopBody_)
                    return bodyTableInvTan_[tid][dir][idx];
                return tan_[dir][src_.tables_[tid].baseSlot_ + idx];
            }

            [[nodiscard]] Scalar_ EvalTableRowPrimal(
                size_t tid, size_t row, size_t cols, const std::vector<std::pair<size_t, Scalar_>>& wt) const {
                Scalar_ acc = S(TableKnotPrimalSlot(tid, row * cols + wt[0].first)) * wt[0].second;
                for (size_t k = 1; k < wt.size(); ++k)
                    acc = acc + S(TableKnotPrimalSlot(tid, row * cols + wt[k].first)) * wt[k].second;
                return acc;
            }

            [[nodiscard]] size_t DiffLookup2DCoord(
                const Table2D_& tbl, size_t tid, size_t dstX, size_t dx, const std::vector<std::pair<size_t, Scalar_>>& wt) const {
                if (dx == NO_OPERAND || tbl.rows_ <= 1)
                    return NO_OPERAND;
                const Scalar_ xS = S(dstX);
                std::vector<Scalar_> rowVals;
                rowVals.reserve(tbl.rows_);
                for (size_t r = 0; r < tbl.rows_; ++r)
                    rowVals.push_back(EvalTableRowPrimal(tid, r, tbl.cols_, wt));
                Scalar_ slope = Zero();
                for (size_t r = 0; r + 1 < tbl.rows_; ++r) {
                    const Scalar_ cellSlope = (rowVals[r + 1] - rowVals[r]) / (tbl.xs_[r + 1] - tbl.xs_[r]);
                    const Scalar_ inCell = MaskAnd(CmpGt(xS, dst_->Literal(tbl.xs_[r])), CmpLt(xS, dst_->Literal(tbl.xs_[r + 1])));
                    slope = slope + Select(inCell, cellSlope, Zero());
                }
                return (slope * S(dx)).slot_;
            }

            [[nodiscard]] Scalar_ RowHatWeight(const Table2D_& tbl, Scalar_ xS, size_t r) const {
                if (tbl.rows_ == 1)
                    return dst_->Literal(1.0);
                if (r == 0)
                    return dst_->Literal(1.0) - ClampUnit((xS - tbl.xs_[0]) / (tbl.xs_[1] - tbl.xs_[0]));
                if (r + 1 == tbl.rows_)
                    return ClampUnit((xS - tbl.xs_[r - 1]) / (tbl.xs_[r] - tbl.xs_[r - 1]));
                const Scalar_ up = ClampUnit((xS - tbl.xs_[r - 1]) / (tbl.xs_[r] - tbl.xs_[r - 1]));
                const Scalar_ dn = ClampUnit((xS - tbl.xs_[r]) / (tbl.xs_[r + 1] - tbl.xs_[r]));
                return up - dn;
            }

            [[nodiscard]] size_t DiffLookup2DValues(const Table2D_& tbl,
                                                    size_t tid,
                                                    size_t dstX,
                                                    size_t dir,
                                                    const std::vector<std::pair<size_t, Scalar_>>& wt) const {
                const Scalar_ xS = S(dstX);
                size_t acc = NO_OPERAND;
                for (size_t r = 0; r < tbl.rows_; ++r) {
                    size_t rowTan = NO_OPERAND;
                    for (const auto& [col, w] : wt) {
                        const size_t dv = TableKnotTanSlot(tid, dir, r * tbl.cols_ + col);
                        if (dv != NO_OPERAND)
                            rowTan = DiffAddSub(Op_::ADD, rowTan, (S(dv) * w).slot_);
                    }
                    if (rowTan != NO_OPERAND)
                        acc = DiffAddSub(Op_::ADD, acc, (S(rowTan) * RowHatWeight(tbl, xS, r)).slot_);
                }
                return acc;
            }

            [[nodiscard]] size_t DiffLookup2D(const Node_& n, size_t dir) const {
                Admit(tan_[dir][n.right_] == NO_OPERAND, "Unsupported active time in tangent Lookup2D");
                const size_t tid = n.third_;
                const auto& tbl = src_.tables_[tid];
                double tLit = 0.0;
                Admit(IsLiteral(n.right_, &tLit) || tbl.rows_ * tbl.cols_ <= 64, "Unsupported wide dynamic tangent Lookup2D");
                const auto wt = LookupTimeWeights(tbl, n.right_, primal_[n.right_]);
                const size_t coord = DiffLookup2DCoord(tbl, tid, primal_[n.left_], tan_[dir][n.left_], wt);
                const size_t vals = DiffLookup2DValues(tbl, tid, primal_[n.left_], dir, wt);
                return DiffAddSub(Op_::ADD, coord, vals);
            }

            static bool IsSelectOrExtremumOp(Op_ op) { return op == Op_::SELECT || op == Op_::MAX || op == Op_::MIN; }

            [[nodiscard]] size_t DiffNode(const Node_& n, size_t y, size_t dir) const {
                if (n.op_ == Op_::CONSTANT || n.op_ == Op_::PARAM || IsDiscreteOp(n.op_))
                    return NO_OPERAND;
                if (n.op_ == Op_::LOOKUP2D)
                    return DiffLookup2D(n, dir);
                if (IsSelectOrExtremumOp(n.op_))
                    return DiffSelectOrExtremum(n, dir);
                if (n.right_ == NO_SLOT)
                    return DiffUnaryMath(n.op_, primal_[n.left_], y, tan_[dir][n.left_]);
                return DiffBinaryMath(n, primal_[n.left_], primal_[n.right_], y, tan_[dir][n.left_], tan_[dir][n.right_]);
            }

            void CollectLoopInvariants(const LoopCall_& call,
                                       const LoopBody_& lb,
                                       std::vector<size_t>* callInvs,
                                       std::vector<std::vector<size_t>>* invTanSlot,
                                       std::vector<size_t>* tableInvBase,
                                       std::vector<std::vector<std::vector<size_t>>>* tableInvTan) const {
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
                CollectLoopTableInvariants(lb, callInvs, tableInvBase, tableInvTan);
            }

            void CollectLoopTableInvariants(const LoopBody_& lb,
                                            std::vector<size_t>* callInvs,
                                            std::vector<size_t>* tableInvBase,
                                            std::vector<std::vector<std::vector<size_t>>>* tableInvTan) const {
                const size_t nTables = lb.body_.tables_.size();
                tableInvBase->assign(nTables, NO_OPERAND);
                tableInvTan->assign(nTables, {});
                for (size_t tid = 0; tid < nTables; ++tid) {
                    const auto& tbl = lb.body_.tables_[tid];
                    const size_t count = tbl.rows_ * tbl.cols_;
                    Admit(count <= 64, "Unsupported wide loop tangent Lookup2D");
                    (*tableInvBase)[tid] = callInvs->size();
                    for (size_t idx = 0; idx < count; ++idx)
                        callInvs->push_back(primal_[tbl.baseSlot_ + idx]);
                    (*tableInvTan)[tid].assign(dirs_, std::vector<size_t>(count, NO_OPERAND));
                    for (size_t d = 0; d < dirs_; ++d) {
                        for (size_t idx = 0; idx < count; ++idx) {
                            const size_t ts = tan_[d][tbl.baseSlot_ + idx];
                            if (ts != NO_OPERAND) {
                                (*tableInvTan)[tid][d][idx] = callInvs->size();
                                callInvs->push_back(ts);
                            }
                        }
                    }
                }
            }

            [[nodiscard]] bool AnyStepInputHasTangent(const LoopCall_& call, size_t orig, size_t d, size_t j) const {
                for (size_t s = 0; s < call.steps_; ++s)
                    if (tan_[d][call.stepInputs_[s * orig + j]] != NO_OPERAND)
                        return true;
                return false;
            }

            void CollectLoopStepInputs(const LoopCall_& call,
                                       const LoopBody_& lb,
                                       std::vector<size_t>* callStepIns,
                                       std::vector<std::vector<size_t>>* stepTanSlot,
                                       size_t* newStepInCount) const {
                const size_t orig = lb.stepInputs_;
                *newStepInCount = orig;
                stepTanSlot->assign(dirs_, std::vector<size_t>(orig, NO_OPERAND));
                if (orig == 0)
                    return;
                std::vector<std::pair<size_t, size_t>> activePairs;
                for (size_t d = 0; d < dirs_; ++d) {
                    for (size_t j = 0; j < orig; ++j) {
                        if (AnyStepInputHasTangent(call, orig, d, j)) {
                            (*stepTanSlot)[d][j] = (*newStepInCount)++;
                            activePairs.emplace_back(d, j);
                        }
                    }
                }
                callStepIns->reserve(call.steps_ * (*newStepInCount));
                for (size_t s = 0; s < call.steps_; ++s) {
                    for (size_t j = 0; j < orig; ++j)
                        callStepIns->push_back(primal_[call.stepInputs_[s * orig + j]]);
                    for (const auto& [d, j] : activePairs)
                        callStepIns->push_back(ToScalar(tan_[d][call.stepInputs_[s * orig + j]]).slot_);
                }
            }

            [[nodiscard]] LoopBody_ BuildTangentLoopBody(const LoopBody_& lb,
                                                         size_t nInv,
                                                         size_t nStepIn,
                                                         const std::vector<std::vector<size_t>>& invTanSlot,
                                                         const std::vector<std::vector<size_t>>& stepTanSlot,
                                                         std::vector<size_t> tableInvBase,
                                                         std::vector<std::vector<std::vector<size_t>>> tableInvTan) const {
                const size_t nCar = lb.carries_ * (1 + dirs_);
                Graph_ bodyGraph = MakeGraph(nInv + nStepIn + nCar, lb.stepParams_ + lb.stepNormals_);
                bodyGraph.tables_ = lb.body_.tables_;
                TangentBuilder_ sub(lb.body_, &bodyGraph, dirs_, true, std::move(tableInvBase), std::move(tableInvTan));
                sub.SeedLoopBodyInputs(lb, nInv, nStepIn, invTanSlot, stepTanSlot);
                sub.EmitAllNodes();
                sub.CopyGuards();
                for (size_t k = 0; k < lb.carries_; ++k)
                    bodyGraph.AddOutput(sub.primal_[lb.body_.outputs_[k]]);
                for (size_t d = 0; d < dirs_; ++d)
                    for (size_t k = 0; k < lb.carries_; ++k)
                        bodyGraph.AddOutput(sub.ToScalar(sub.tan_[d][lb.body_.outputs_[k]]).slot_);
                return {nInv, nCar, lb.stepParams_, lb.stepNormals_, std::move(bodyGraph), nStepIn};
            }

            void EmitLoopCall(const Node_& n) {
                const auto& call = src_.loopCalls_[n.right_];
                const auto& lb = *src_.loopBodies_[call.bodyId_];
                std::vector<size_t> callInvs, callStepIns, tableInvBase;
                std::vector<std::vector<size_t>> invTanSlot, stepTanSlot;
                std::vector<std::vector<std::vector<size_t>>> tableInvTan;
                size_t nStepIn = 0;
                CollectLoopInvariants(call, lb, &callInvs, &invTanSlot, &tableInvBase, &tableInvTan);
                CollectLoopStepInputs(call, lb, &callStepIns, &stepTanSlot, &nStepIn);
                const size_t bodyId = AddLoopBody(
                    dst_, BuildTangentLoopBody(lb, callInvs.size(), nStepIn, invTanSlot, stepTanSlot,
                                               std::move(tableInvBase), std::move(tableInvTan)));

                std::vector<size_t> initCarries;
                initCarries.reserve(lb.carries_ * (1 + dirs_));
                for (const size_t c : call.initCarries_)
                    initCarries.push_back(primal_[c]);
                for (size_t d = 0; d < dirs_; ++d)
                    for (const size_t c : call.initCarries_)
                        initCarries.push_back(ToScalar(tan_[d][c]).slot_);

                const auto outs = AddLoop(dst_, {bodyId, call.steps_, call.normalOffset_, std::move(callInvs), std::move(initCarries),
                                                 call.stepParams_, {}, std::move(callStepIns)});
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
            TangentBuilder_(const Graph_& src,
                            Graph_* dst,
                            size_t dirs,
                            bool inLoopBody = false,
                            std::vector<size_t> bodyTableInvBase = {},
                            std::vector<std::vector<std::vector<size_t>>> bodyTableInvTan = {})
                : src_(src),
                  dst_(dst),
                  dirs_(dirs),
                  primal_(src.Slots(), NO_OPERAND),
                  tan_(dirs, std::vector<size_t>(src.Slots(), NO_OPERAND)),
                  loopOuts_(src.loopCalls_.size()),
                  inLoopBody_(inLoopBody),
                  bodyTableInvBase_(std::move(bodyTableInvBase)),
                  bodyTableInvTan_(std::move(bodyTableInvTan)) {}

            void SeedTopInputs(const std::vector<size_t>& tangentInputs) {
                for (size_t i = 0; i < src_.Inputs(); ++i)
                    primal_[i] = i;
                const size_t oneSlot = dst_->Literal(1.0).slot_;
                for (size_t d = 0; d < dirs_; ++d)
                    tan_[d][tangentInputs[d]] = oneSlot;
            }

            void SeedLoopCarriesAndVars(const LoopBody_& lb, size_t oldCarryBase, size_t newCarryBase) {
                for (size_t k = 0; k < lb.carries_; ++k) {
                    primal_[oldCarryBase + k] = newCarryBase + k;
                    for (size_t d = 0; d < dirs_; ++d)
                        tan_[d][oldCarryBase + k] = newCarryBase + (1 + d) * lb.carries_ + k;
                }
                const size_t oldVarBase = lb.body_.active_;
                const size_t newVarBase = dst_->active_;
                for (size_t m = 0; m < lb.body_.normals_; ++m)
                    primal_[oldVarBase + m] = newVarBase + m;
            }

            void SeedLoopBodyInputs(const LoopBody_& lb,
                                    size_t newInvCount,
                                    size_t newStepInCount,
                                    const std::vector<std::vector<size_t>>& invTanSlot,
                                    const std::vector<std::vector<size_t>>& stepTanSlot) {
                for (size_t j = 0; j < lb.invariants_; ++j) {
                    primal_[j] = j;
                    for (size_t d = 0; d < dirs_; ++d)
                        tan_[d][j] = invTanSlot[d][j];
                }
                for (size_t j = 0; j < lb.stepInputs_; ++j) {
                    const size_t srcSlot = lb.invariants_ + j;
                    primal_[srcSlot] = newInvCount + j;
                    for (size_t d = 0; d < dirs_; ++d)
                        tan_[d][srcSlot] = stepTanSlot[d][j] == NO_OPERAND ? NO_OPERAND : (newInvCount + stepTanSlot[d][j]);
                }
                SeedLoopCarriesAndVars(lb, lb.invariants_ + lb.stepInputs_, newInvCount + newStepInCount);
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
        const size_t root = primal.OutputAt(0);
        Admit(root < primal.Slots(), "Invalid primal output");
        for (const size_t col : tangentInputs)
            Admit(col < primal.active_, "Invalid tangent input index");

        Graph_ out = MakeGraph(primal.active_, primal.normals_);
        out.passiveParams_ = primal.passiveParams_;
        out.tables_ = primal.tables_;
        TangentBuilder_ builder(primal, &out, tangentInputs.size());
        builder.SeedTopInputs(tangentInputs);
        builder.EmitAllNodes();
        builder.CopyGuards();
        builder.MarkOutputs(root);
        return out;
    }
} // namespace Dal::AAD::Jit
