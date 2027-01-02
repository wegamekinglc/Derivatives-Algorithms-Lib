#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace Dal::AAD::Jit {
    constexpr size_t NO_OPERAND = std::numeric_limits<size_t>::max();
    constexpr size_t MAX_SLOTS = 32768;
    enum class Isa_ : std::uint8_t { AUTO, AVX2, AVX512 };
    enum class EntryProfile_ : std::uint8_t { ALL, AAD_BATCH, FORWARD_BATCH, FORWARD_BATCH_SUM, FORWARD_ALL };

    struct alignas(32) Pack_ : std::array<double, 4> {};
    static_assert(sizeof(Pack_) == 32 && alignof(Pack_) == 32);

    struct alignas(64) Pack512_ : std::array<double, 8> {};
    static_assert(sizeof(Pack512_) == 64 && alignof(Pack512_) == 64);

    struct Unsupported_ {
        const char* reason_;
    };

    inline void Admit(bool supported, const char* reason) {
        if (!supported)
            throw Unsupported_{reason};
    }

    // Private opcodes encode the instructions consumed by the machine-code emitter.
    enum class Op_ : std::uint8_t {
        CONSTANT,
        ADD,
        SUB,
        MUL,
        DIV,
        NEG,
        MAX,
        MIN,
        EXP,
        LOG,
        SQRT,
        ABS,
        POW,
        NCDF,
        NPDF,
        ERFC,
        CMP_LT,
        CMP_LE,
        CMP_GT,
        CMP_GE,
        CMP_EQ,
        CMP_NE,
        MASK_AND,
        MASK_OR,
        MASK_NOT,
        SELECT,
        PARAM,
        LOOKUP2D,
        LOOP,
        LOOP_OUT
    };

    using Slot_ = std::uint16_t;
    constexpr Slot_ NO_SLOT = std::numeric_limits<Slot_>::max();
    static_assert(MAX_SLOTS < NO_SLOT);

    struct Node_ {
        Op_ op_;
        Slot_ left_, right_, third_;
        double literal_;

        Node_(Op_ op, size_t left, size_t right = NO_OPERAND, double literal = 0.0, size_t third = NO_OPERAND)
            : op_(op), left_(static_cast<Slot_>(left)), right_(static_cast<Slot_>(right)), third_(static_cast<Slot_>(third)), literal_(literal) {
            Admit((left < MAX_SLOTS || left == NO_OPERAND) && (right < MAX_SLOTS || right == NO_OPERAND) &&
                      (third < MAX_SLOTS || third == NO_OPERAND),
                  "JIT operand limit");
        }

        bool operator==(const Node_& other) const {
            return op_ == other.op_ && left_ == other.left_ && right_ == other.right_ && third_ == other.third_ &&
                   std::memcmp(&literal_, &other.literal_, sizeof(double)) == 0;
        }
    };
    static_assert(sizeof(Node_) == 16);

    struct Graph_;
    struct LoopBody_;

    inline bool SameDoubleBytes(const std::vector<double>& lhs, const std::vector<double>& rhs) {
        return lhs.size() == rhs.size() && (lhs.empty() || std::memcmp(lhs.data(), rhs.data(), lhs.size() * sizeof(double)) == 0);
    }

    struct LoopCall_ {
        size_t bodyId_ = 0;
        size_t steps_ = 0;
        size_t normalOffset_ = 0;
        std::vector<size_t> invariants_;
        std::vector<size_t> initCarries_;
        std::vector<double> stepParams_;
        std::vector<size_t> outSlots_;
        std::vector<size_t> stepInputs_;

        bool SameStructure(const LoopCall_& other, bool ignoreStepParamValues) const {
            return std::tie(bodyId_, steps_, normalOffset_, invariants_, initCarries_, outSlots_, stepInputs_) ==
                       std::tie(other.bodyId_, other.steps_, other.normalOffset_, other.invariants_, other.initCarries_, other.outSlots_,
                                other.stepInputs_) &&
                   (ignoreStepParamValues ? stepParams_.size() == other.stepParams_.size() : SameDoubleBytes(stepParams_, other.stepParams_));
        }

        bool operator==(const LoopCall_& other) const { return SameStructure(other, false); }
    };

    inline bool SameLoopCalls(const std::vector<LoopCall_>& lhs, const std::vector<LoopCall_>& rhs, bool ignoreStepParamValues) {
        if (lhs.size() != rhs.size())
            return false;
        for (size_t i = 0; i < lhs.size(); ++i)
            if (!lhs[i].SameStructure(rhs[i], ignoreStepParamValues))
                return false;
        return true;
    }

    struct Table2D_ {
        size_t baseSlot_ = 0;
        size_t rows_ = 0;
        size_t cols_ = 0;
        std::vector<double> xs_;
        std::vector<double> ts_;

        bool operator==(const Table2D_& other) const {
            return std::tie(baseSlot_, rows_, cols_) == std::tie(other.baseSlot_, other.rows_, other.cols_) && SameDoubleBytes(xs_, other.xs_) &&
                   SameDoubleBytes(ts_, other.ts_);
        }
    };

    struct Scalar_ {
        Graph_* graph_;
        size_t slot_;
    };

    struct Guards_ {
        std::vector<size_t> spots_, denominators_, degrees_;

        [[nodiscard]] bool Empty() const { return spots_.empty() && denominators_.empty() && degrees_.empty(); }

        template <class F_> void Visit(F_ fn) {
            for (auto* list : {&spots_, &denominators_, &degrees_})
                for (auto& slot : *list)
                    fn(slot);
        }

        bool operator==(const Guards_& other) const {
            return spots_ == other.spots_ && denominators_ == other.denominators_ && degrees_ == other.degrees_;
        }
    };

    bool SameLoopBodies(const std::vector<std::shared_ptr<const LoopBody_>>& lhs,
                        const std::vector<std::shared_ptr<const LoopBody_>>& rhs);

    struct Graph_ {
        size_t active_, normals_;
        size_t passiveParams_ = 0;
        size_t root_ = NO_OPERAND;
        std::vector<size_t> outputs_;
        std::vector<Node_> nodes_;
        Guards_ guards_;
        std::vector<Table2D_> tables_;
        std::vector<std::shared_ptr<const LoopBody_>> loopBodies_;
        std::vector<LoopCall_> loopCalls_;

        [[nodiscard]] size_t Inputs() const { return active_ + normals_; }
        [[nodiscard]] size_t Slots() const { return Inputs() + nodes_.size(); }
        [[nodiscard]] size_t Seed() const { return root_ < active_ ? root_ : active_; }
        [[nodiscard]] bool IsMultiOutput() const { return !outputs_.empty(); }
        [[nodiscard]] size_t OutputCount() const { return outputs_.empty() ? 1 : outputs_.size(); }
        [[nodiscard]] size_t OutputAt(size_t i) const { return outputs_.empty() ? root_ : outputs_[i]; }
        size_t AddOutput(size_t slot) {
            Admit(slot < Slots(), "Invalid JIT output");
            const size_t idx = outputs_.size();
            outputs_.push_back(slot);
            if (root_ == NO_OPERAND)
                root_ = slot;
            return idx;
        }
        Scalar_ Input(size_t i) {
            Admit(i < Inputs(), "Invalid JIT input");
            return {this, i};
        }
        Scalar_ Param() {
            const size_t idx = passiveParams_++;
            Admit(idx < MAX_SLOTS, "JIT passive parameter limit");
            return Push({Op_::PARAM, idx, NO_OPERAND, 0.0});
        }
        Scalar_ Push(Node_ node) {
            Admit(Slots() < MAX_SLOTS, "JIT graph size limit");
            const size_t output = Slots();
            nodes_.push_back(node);
            return {this, output};
        }
        size_t zero_ = NO_OPERAND, one_ = NO_OPERAND;
        // Repeated event dates often use the same strike, smoothing width and step.
        std::array<Slot_, 8> recent_{};
        size_t literals_ = 0;
        bool portfolio_ = false;
        bool checkpoint_ = false;
        bool preserveOutputRounding_ = false;
        bool runtimeStepParams_ = false;
        Scalar_ Literal(double x) {
            if (x == 1.0 || (x == 0.0 && !std::signbit(x))) {
                auto& slot = x == 1.0 ? one_ : zero_;
                if (slot == NO_OPERAND)
                    slot = Push({Op_::CONSTANT, NO_OPERAND, NO_OPERAND, x}).slot_;
                return {this, slot};
            }
            const auto count = std::min(recent_.size(), literals_);
            for (size_t i = 0; i < count; ++i) {
                const auto slot = recent_[i];
                if (std::memcmp(&x, &nodes_[slot - Inputs()].literal_, sizeof(x)) == 0)
                    return {this, slot};
            }
            const auto result = Push({Op_::CONSTANT, NO_OPERAND, NO_OPERAND, x});
            recent_[literals_++ % recent_.size()] = static_cast<Slot_>(result.slot_);
            return result;
        }
        bool operator==(const Graph_& other) const {
            return portfolio_ == other.portfolio_ && checkpoint_ == other.checkpoint_ &&
                   preserveOutputRounding_ == other.preserveOutputRounding_ && runtimeStepParams_ == other.runtimeStepParams_ &&
                   std::tie(active_, normals_, passiveParams_, root_, outputs_, nodes_, guards_, tables_) ==
                       std::tie(other.active_, other.normals_, other.passiveParams_, other.root_, other.outputs_, other.nodes_, other.guards_,
                                other.tables_) &&
                   SameLoopCalls(loopCalls_, other.loopCalls_, runtimeStepParams_) && SameLoopBodies(loopBodies_, other.loopBodies_);
        }
    };

    struct LoopBody_ {
        size_t invariants_ = 0;
        size_t carries_ = 0;
        size_t stepParams_ = 0;
        size_t stepNormals_ = 0;
        Graph_ body_;
        size_t stepInputs_ = 0;

        bool operator==(const LoopBody_& other) const {
            return invariants_ == other.invariants_ && carries_ == other.carries_ && stepParams_ == other.stepParams_ &&
                   stepNormals_ == other.stepNormals_ && stepInputs_ == other.stepInputs_ && body_ == other.body_;
        }
    };

    inline bool SameLoopBodies(const std::vector<std::shared_ptr<const LoopBody_>>& lhs,
                               const std::vector<std::shared_ptr<const LoopBody_>>& rhs) {
        if (lhs.size() != rhs.size())
            return false;
        for (size_t i = 0; i < lhs.size(); ++i)
            if (!(*lhs[i] == *rhs[i]))
                return false;
        return true;
    }

    inline void CheckStrictGrid(const std::vector<double>& grid, const char* reason) {
        for (size_t i = 1; i < grid.size(); ++i)
            Admit(grid[i] > grid[i - 1], reason);
    }

    inline size_t AddTable2D(Graph_* graph, Table2D_ table) {
        Admit(table.rows_ > 0 && table.cols_ > 0 && table.xs_.size() == table.rows_ && table.ts_.size() == table.cols_, "Invalid JIT table");
        CheckStrictGrid(table.xs_, "Invalid JIT table x grid");
        CheckStrictGrid(table.ts_, "Invalid JIT table t grid");
        for (size_t i = 0; i < graph->tables_.size(); ++i)
            if (graph->tables_[i] == table)
                return i;
        const size_t id = graph->tables_.size();
        Admit(id < MAX_SLOTS, "JIT table limit");
        graph->tables_.push_back(std::move(table));
        return id;
    }

    inline Scalar_ Lookup2D(Scalar_ x, Scalar_ t, size_t tableId) {
        Admit(x.graph_ == t.graph_ && tableId < x.graph_->tables_.size(), "Invalid JIT table lookup");
        return x.graph_->Push({Op_::LOOKUP2D, x.slot_, t.slot_, 0.0, tableId});
    }

    inline size_t AddLoopBody(Graph_* graph, LoopBody_ body) {
        Admit(body.carries_ > 0 && body.body_.active_ == body.invariants_ + body.stepInputs_ + body.carries_, "Invalid JIT loop body");
        Admit(body.body_.normals_ == body.stepParams_ + body.stepNormals_, "Invalid JIT loop inputs");
        Admit(body.body_.outputs_.size() == body.carries_ && body.body_.loopCalls_.empty(), "Invalid JIT loop outputs");
        for (size_t i = 0; i < graph->loopBodies_.size(); ++i)
            if (*graph->loopBodies_[i] == body)
                return i;
        const size_t id = graph->loopBodies_.size();
        Admit(id < MAX_SLOTS, "JIT loop body limit");
        graph->loopBodies_.push_back(std::make_shared<const LoopBody_>(std::move(body)));
        return id;
    }

    inline std::vector<Scalar_> AddLoop(Graph_* graph, LoopCall_ call) {
        Admit(call.bodyId_ < graph->loopBodies_.size() && call.steps_ > 0, "Invalid JIT loop call");
        const auto& body = *graph->loopBodies_[call.bodyId_];
        Admit(call.invariants_.size() == body.invariants_ && call.initCarries_.size() == body.carries_, "Invalid JIT loop arity");
        Admit(call.stepParams_.size() == call.steps_ * body.stepParams_, "Invalid JIT loop params");
        Admit(call.stepInputs_.size() == call.steps_ * body.stepInputs_, "Invalid JIT loop step inputs");
        Admit(call.normalOffset_ + call.steps_ * body.stepNormals_ <= graph->normals_, "Invalid JIT loop normals");
        const size_t callId = graph->loopCalls_.size();
        Admit(callId < MAX_SLOTS, "JIT loop call limit");
        const size_t loopSlot = graph->Push({Op_::LOOP, call.bodyId_, callId}).slot_;
        call.outSlots_.clear();
        call.outSlots_.reserve(body.carries_);
        std::vector<Scalar_> outs;
        outs.reserve(body.carries_);
        for (size_t k = 0; k < body.carries_; ++k) {
            const auto out = graph->Push({Op_::LOOP_OUT, loopSlot, k});
            call.outSlots_.push_back(out.slot_);
            outs.push_back(out);
        }
        graph->loopCalls_.push_back(std::move(call));
        return outs;
    }

    inline Scalar_ Unary(Op_ op, Scalar_ a) { return a.graph_->Push({op, a.slot_}); }
    inline Scalar_ Binary(Op_ op, Scalar_ a, Scalar_ b) {
        Admit(a.graph_ == b.graph_, "Mixed JIT graphs");
        return a.graph_->Push({op, a.slot_, b.slot_});
    }
    inline Scalar_ Ternary(Op_ op, Scalar_ a, Scalar_ b, Scalar_ c) {
        Admit(a.graph_ == b.graph_ && a.graph_ == c.graph_, "Mixed JIT graphs");
        return a.graph_->Push({op, a.slot_, b.slot_, 0.0, c.slot_});
    }
    inline Scalar_ operator-(Scalar_ a) { return Unary(Op_::NEG, a); }
    inline Scalar_ operator+(Scalar_ a, Scalar_ b) { return Binary(Op_::ADD, a, b); }
    inline Scalar_ operator-(Scalar_ a, Scalar_ b) { return Binary(Op_::SUB, a, b); }
    inline Scalar_ operator*(Scalar_ a, Scalar_ b) { return Binary(Op_::MUL, a, b); }
    inline Scalar_ operator/(Scalar_ a, Scalar_ b) { return Binary(Op_::DIV, a, b); }
    inline Scalar_ operator+(Scalar_ a, double b) { return a + a.graph_->Literal(b); }
    inline Scalar_ operator+(double a, Scalar_ b) { return b.graph_->Literal(a) + b; }
    inline Scalar_ operator-(Scalar_ a, double b) { return a - a.graph_->Literal(b); }
    inline Scalar_ operator-(double a, Scalar_ b) { return b.graph_->Literal(a) - b; }
    inline Scalar_ operator*(Scalar_ a, double b) { return a * a.graph_->Literal(b); }
    inline Scalar_ operator*(double a, Scalar_ b) { return b.graph_->Literal(a) * b; }
    inline Scalar_ operator/(Scalar_ a, double b) { return a / a.graph_->Literal(b); }
    inline Scalar_ operator/(double a, Scalar_ b) { return b.graph_->Literal(a) / b; }
    inline Scalar_ Exp(Scalar_ a) { return Unary(Op_::EXP, a); }
    inline Scalar_ Log(Scalar_ a) { return Unary(Op_::LOG, a); }
    inline Scalar_ Sqrt(Scalar_ a) { return Unary(Op_::SQRT, a); }
    inline Scalar_ Abs(Scalar_ a) { return Unary(Op_::ABS, a); }
    inline Scalar_ Ncdf(Scalar_ a) { return Unary(Op_::NCDF, a); }
    inline Scalar_ Npdf(Scalar_ a) { return Unary(Op_::NPDF, a); }
    inline Scalar_ Erfc(Scalar_ a) { return Unary(Op_::ERFC, a); }
    inline Scalar_ Pow(Scalar_ a, Scalar_ b) { return Binary(Op_::POW, a, b); }
    inline Scalar_ Max(Scalar_ a, Scalar_ b) { return Binary(Op_::MAX, a, b); }
    inline Scalar_ Min(Scalar_ a, Scalar_ b) { return Binary(Op_::MIN, a, b); }
    inline Scalar_ CmpLt(Scalar_ a, Scalar_ b) { return Binary(Op_::CMP_LT, a, b); }
    inline Scalar_ CmpLe(Scalar_ a, Scalar_ b) { return Binary(Op_::CMP_LE, a, b); }
    inline Scalar_ CmpGt(Scalar_ a, Scalar_ b) { return Binary(Op_::CMP_GT, a, b); }
    inline Scalar_ CmpGe(Scalar_ a, Scalar_ b) { return Binary(Op_::CMP_GE, a, b); }
    inline Scalar_ CmpEq(Scalar_ a, Scalar_ b) { return Binary(Op_::CMP_EQ, a, b); }
    inline Scalar_ CmpNe(Scalar_ a, Scalar_ b) { return Binary(Op_::CMP_NE, a, b); }
    inline Scalar_ MaskAnd(Scalar_ a, Scalar_ b) { return Binary(Op_::MASK_AND, a, b); }
    inline Scalar_ MaskOr(Scalar_ a, Scalar_ b) { return Binary(Op_::MASK_OR, a, b); }
    inline Scalar_ MaskNot(Scalar_ a) { return Unary(Op_::MASK_NOT, a); }
    inline Scalar_ Select(Scalar_ cond, Scalar_ ifTrue, Scalar_ ifFalse) { return Ternary(Op_::SELECT, cond, ifTrue, ifFalse); }

    struct Kernel_ {
        using Entry_ = void (*)(Pack_*);
        using BatchEntry_ = size_t (*)(Pack_*, const Pack_*, size_t, Pack_*);
        using ForwardBatchEntry_ = void (*)(Pack_*, const Pack_*, size_t, Pack_*);
        using Entry512_ = void (*)(Pack512_*);
        using BatchEntry512_ = size_t (*)(Pack512_*, const Pack512_*, size_t, Pack512_*);
        using ForwardBatchEntry512_ = void (*)(Pack512_*, const Pack512_*, size_t, Pack512_*);
        std::shared_ptr<const void> owner_;
        Entry_ prepare_, run_;
        Entry_ forward_, reverse_;
        BatchEntry_ runBatch_;
        ForwardBatchEntry_ forwardBatch_;
        BatchEntry_ forwardBatchSum_;
        size_t codeBytes_, workspacePacks_, primalPacks_, payoff_;
        size_t activeInputs_;
        std::vector<size_t> outputs_;
        std::vector<size_t> outputSeeds_;
        const Guards_* guards_;
        size_t loopFailOffset_ = NO_OPERAND;
        bool cacheHit_;
        Isa_ isa_ = Isa_::AVX2;
        size_t lanes_ = 4;
        size_t forwardSpills_ = 0;
        size_t reverseSpills_ = 0;
        const std::uint8_t* codeBegin_ = nullptr;
        Entry512_ prepare512_ = nullptr, run512_ = nullptr;
        Entry512_ forward512_ = nullptr, reverse512_ = nullptr;
        BatchEntry512_ runBatch512_ = nullptr;
        ForwardBatchEntry512_ forwardBatch512_ = nullptr;
        BatchEntry512_ forwardBatchSum512_ = nullptr;
        size_t passiveParams_ = 0;
        size_t passiveOffset_ = 0;
        size_t loopStepParamCount_ = 0;
        size_t loopStepParamOffset_ = 0;

        template <class PackT_> void BindPassiveParams(PackT_* space, const std::vector<double>& values) const {
            Admit(values.size() == passiveParams_, "Inconsistent JIT passive parameter count");
            for (size_t p = 0; p < passiveParams_; ++p)
                space[passiveOffset_ + p].fill(values[p]);
        }

        template <class PackT_> void BindLoopStepParams(PackT_* space, const std::vector<double>& values) const {
            Admit(values.size() == loopStepParamCount_, "Inconsistent JIT loop step parameter count");
            if (!values.empty())
                std::memcpy(space + loopStepParamOffset_, values.data(), values.size() * sizeof(double));
        }

        void Prepare(Pack_* space) const {
            if (prepare_)
                prepare_(space);
        }
        void Prepare(Pack512_* space) const {
            if (prepare512_)
                prepare512_(space);
        }
        void Forward(Pack_* space) const { forward_(space); }
        void Forward(Pack512_* space) const { forward512_(space); }
        void Reverse(Pack_* space) const { reverse_(space); }
        void Reverse(Pack512_* space) const { reverse512_(space); }
        void Run(Pack_* space) const { run_(space); }
        void Run(Pack512_* space) const { run512_(space); }
        size_t RunBatch(Pack_* space, const Pack_* normals, size_t packs, Pack_* outAcc) const {
            return runBatch_(space, normals, packs, outAcc);
        }
        size_t RunBatch(Pack512_* space, const Pack512_* normals, size_t packs, Pack512_* outAcc) const {
            return runBatch512_(space, normals, packs, outAcc);
        }
        void ForwardBatch(Pack_* space, const Pack_* normals, size_t packs, Pack_* outBuf) const {
            forwardBatch_(space, normals, packs, outBuf);
        }
        void ForwardBatch(Pack512_* space, const Pack512_* normals, size_t packs, Pack512_* outBuf) const {
            forwardBatch512_(space, normals, packs, outBuf);
        }
        size_t ForwardBatchSum(Pack_* space, const Pack_* normals, size_t packs, Pack_* outAcc) const {
            return forwardBatchSum_(space, normals, packs, outAcc);
        }
        size_t ForwardBatchSum(Pack512_* space, const Pack512_* normals, size_t packs, Pack512_* outAcc) const {
            return forwardBatchSum512_(space, normals, packs, outAcc);
        }
        template <class PackT_> void ClearAdjoints(PackT_* space) const {
            for (size_t i = 0; i < activeInputs_; ++i)
                space[primalPacks_ + i].fill(0.0);
        }
        template <class PackT_> void ClearSeeds(PackT_* space) const {
            for (const size_t s : outputSeeds_)
                space[s].fill(0.0);
        }
        void Validate(const Pack_* space, size_t lanes) const;
        void Validate(const Pack512_* space, size_t lanes) const;
    };

#ifdef DAL_AAD_JIT_X64
    [[nodiscard]] std::uintptr_t UnaryAddress(Op_ op);
    [[nodiscard]] std::uintptr_t BinaryAddress(Op_ op);
    [[nodiscard]] std::uintptr_t PowDerivAddress(bool right);
    [[nodiscard]] std::uintptr_t UnaryAddress8(Op_ op);
    [[nodiscard]] std::uintptr_t BinaryAddress8(Op_ op);
    [[nodiscard]] std::uintptr_t PowDerivAddress8(bool right);
#endif
    struct CacheStats_ {
        size_t entries_ = 0;
        size_t codeBytes_ = 0;
        size_t maxEntries_ = 0;
        size_t maxCodeBytes_ = 0;
        size_t hits_ = 0;
        size_t misses_ = 0;
        size_t evictions_ = 0;
    };

    struct ExecutionStats_ {
        size_t hits_ = 0;
        size_t fallbacks_ = 0;
        size_t compilations_ = 0;
        double totalCompileSeconds_ = 0.0;
        std::map<std::string, size_t> fallbacksByReason_;
    };

    inline std::vector<double> CollectLoopStepParams(const Graph_& graph) {
        std::vector<double> out;
        if (!graph.runtimeStepParams_)
            return out;
        size_t total = 0;
        for (const auto& c : graph.loopCalls_)
            total += c.stepParams_.size();
        out.reserve(total);
        for (const auto& c : graph.loopCalls_)
            out.insert(out.end(), c.stepParams_.begin(), c.stepParams_.end());
        return out;
    }

    [[nodiscard]] bool Available();
    [[nodiscard]] bool Avx512Available();
    [[nodiscard]] Isa_ ActiveIsa();
    [[nodiscard]] CacheStats_ KernelCacheStats();
    void ConfigureKernelCache(size_t maxEntries, size_t maxCodeBytes);
    void ClearKernelCache(bool resetStats = true);
    void RecordExecutionHit();
    void RecordExecutionFallback(const char* reason);
    [[nodiscard]] ExecutionStats_ KernelExecutionStats();
    void ResetKernelExecutionStats();
    [[nodiscard]] Kernel_ Compile(const Graph_& graph);
    [[nodiscard]] Kernel_ Compile(const Graph_& graph, Isa_ isa, bool requireRuntimeSupport = true);
    [[nodiscard]] Kernel_ Compile(const Graph_& graph, Isa_ isa, bool requireRuntimeSupport, EntryProfile_ profile);
    [[nodiscard]] Kernel_ CompileWide(const Graph_& graph);
    [[nodiscard]] Kernel_ CompileWide(const Graph_& graph, EntryProfile_ profile);
    [[nodiscard]] Kernel_ CompileAdaptive(const Graph_& graph, size_t paths, bool forwardOnly);
    [[nodiscard]] Kernel_ CompileAdaptive(const Graph_& graph, size_t paths, EntryProfile_ profile);
    [[nodiscard]] Kernel_ CompileForward(const Graph_& graph);
    [[nodiscard]] Kernel_ CompileForwardWide(const Graph_& graph);
    [[nodiscard]] Graph_ BuildTangentGraph(const Graph_& primal, const std::vector<size_t>& tangentInputs);
} // namespace Dal::AAD::Jit
