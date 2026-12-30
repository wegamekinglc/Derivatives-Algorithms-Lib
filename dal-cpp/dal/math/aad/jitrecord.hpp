#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/specialfunctions.hpp>

namespace Dal::AAD::Jit {
    class RecordScope_;
    class RecordNumber_;

    class RecordBool_ {
        bool value_ = false;
        size_t slot_ = NO_OPERAND;
        const RecordScope_* scope_ = nullptr;

        friend class RecordScope_;
        friend class RecordNumber_;
        friend RecordBool_ operator!(const RecordBool_& a);
        friend RecordBool_ operator&&(const RecordBool_& a, const RecordBool_& b);
        friend RecordBool_ operator||(const RecordBool_& a, const RecordBool_& b);
        friend RecordNumber_ Select(const RecordBool_& cond, const RecordNumber_& ifTrue, const RecordNumber_& ifFalse);

    public:
        RecordBool_() = default;
        explicit RecordBool_(bool value, size_t slot = NO_OPERAND, const RecordScope_* scope = nullptr) : value_(value), slot_(slot), scope_(scope) {}

        [[nodiscard]] bool PrimalValue() const { return value_; }
        [[nodiscard]] size_t Slot() const { return slot_; }
        operator bool() const { return value_; }
    };

    class RecordNumber_ {
        double value_ = 0.0;
        size_t slot_ = NO_OPERAND;
        const RecordScope_* scope_ = nullptr;

        friend class RecordScope_;
        friend RecordNumber_ Select(const RecordBool_& cond, const RecordNumber_& ifTrue, const RecordNumber_& ifFalse);

    public:
        RecordNumber_() = default;
        RecordNumber_(double value) : value_(value) {}
        RecordNumber_(double value, size_t slot, const RecordScope_* scope) : value_(value), slot_(slot), scope_(scope) {}

        [[nodiscard]] double PrimalValue() const { return value_; }
        [[nodiscard]] size_t Slot() const { return slot_; }
        [[nodiscard]] const RecordScope_* Scope() const { return scope_; }

        RecordNumber_ operator+() const { return *this; }
        RecordNumber_ operator-() const;

        RecordNumber_& operator+=(const RecordNumber_& rhs);
        RecordNumber_& operator-=(const RecordNumber_& rhs);
        RecordNumber_& operator*=(const RecordNumber_& rhs);
        RecordNumber_& operator/=(const RecordNumber_& rhs);
    };

    // Thread-local RAII recorder that traces templated C++ computations into a Jit::Graph_.
    class RecordScope_ {
        enum class EntryKind_ : std::uint8_t { ACTIVE_INPUT, VARYING_INPUT, NODE };

        struct RawEntry_ {
            EntryKind_ kind_;
            Node_ node_;
        };

        struct RawLoopCall_ {
            size_t bodyId_ = 0;
            size_t steps_ = 0;
            size_t normalOffset_ = 0;
            std::vector<size_t> invariants_;
            std::vector<size_t> initCarries_;
            std::vector<double> stepParams_;
            std::vector<size_t> outSlots_;
            std::vector<size_t> stepInputs_;
        };

        RecordScope_* previous_;
        std::vector<RawEntry_> entries_;
        std::vector<size_t> activeRawSlots_;
        std::vector<size_t> varyingRawSlots_;
        std::vector<size_t> outputRawSlots_;
        Guards_ rawGuards_;
        std::vector<Table2D_> tables2D_;
        std::vector<std::shared_ptr<const LoopBody_>> loopBodies_;
        std::vector<RawLoopCall_> rawLoopCalls_;
        std::unordered_map<size_t, size_t> rawToActive_;
        std::unordered_map<size_t, size_t> rawToVarying_;
        std::unordered_map<std::uint64_t, size_t> constMap_;
        using Operations_ = std::unordered_map<std::uint64_t, size_t>;
        std::unique_ptr<Operations_> operations_;

        static RecordScope_*& ActiveSlot() {
            static thread_local RecordScope_* current = nullptr;
            return current;
        }

        size_t PushRaw(EntryKind_ kind, Node_ node) {
            Admit(entries_.size() < MAX_SLOTS, "JIT graph size limit");
            const size_t slot = entries_.size();
            entries_.push_back({kind, node});
            return slot;
        }

        static size_t RemapOperand(Slot_ raw, const std::vector<size_t>& remap) { return raw == NO_SLOT ? NO_OPERAND : remap[raw]; }

        static void RemapGuardList(const std::vector<size_t>& src, const std::vector<size_t>& remap, std::vector<size_t>* dst) {
            dst->reserve(src.size());
            for (const size_t s : src)
                dst->push_back(remap[s]);
        }

    public:
        RecordScope_() : previous_(ActiveSlot()) { ActiveSlot() = this; }
        ~RecordScope_() { ActiveSlot() = previous_; }
        RecordScope_(const RecordScope_&) = delete;
        RecordScope_& operator=(const RecordScope_&) = delete;

        [[nodiscard]] static RecordScope_* Current() { return ActiveSlot(); }

        [[nodiscard]] size_t ActiveInputCount() const { return activeRawSlots_.size(); }
        [[nodiscard]] size_t VaryingInputCount() const { return varyingRawSlots_.size(); }
        [[nodiscard]] size_t OutputCount() const { return outputRawSlots_.size(); }

        void ShareOperations() { operations_ = std::make_unique<Operations_>(); }

        RecordNumber_ MarkInput(double value) {
            const size_t raw = PushRaw(EntryKind_::ACTIVE_INPUT, Node_{Op_::CONSTANT, NO_OPERAND});
            rawToActive_.emplace(raw, activeRawSlots_.size());
            activeRawSlots_.push_back(raw);
            return RecordNumber_(value, raw, this);
        }

        RecordNumber_ MarkInputNoDiff(double value) {
            const size_t raw = PushRaw(EntryKind_::VARYING_INPUT, Node_{Op_::CONSTANT, NO_OPERAND});
            rawToVarying_.emplace(raw, varyingRawSlots_.size());
            varyingRawSlots_.push_back(raw);
            return RecordNumber_(value, raw, this);
        }

        size_t Materialize(const RecordNumber_& x) {
            Admit(x.scope_ == nullptr || x.scope_ == this, "Mixed JIT recording scopes");
            if (x.slot_ != NO_OPERAND)
                return x.slot_;
            std::uint64_t bits;
            std::memcpy(&bits, &x.value_, sizeof(bits));
            const auto it = constMap_.find(bits);
            if (it != constMap_.end())
                return it->second;
            const size_t raw = PushRaw(EntryKind_::NODE, Node_{Op_::CONSTANT, NO_OPERAND, NO_OPERAND, x.value_});
            constMap_.emplace(bits, raw);
            return raw;
        }

        size_t PushOp(Op_ op, size_t left, size_t right = NO_OPERAND, size_t third = NO_OPERAND) {
            const Node_ node{op, left, right, 0.0, third};
            if (operations_) {
                // Only operation nodes have a fixed zero literal. Input identities and operand order are significant.
                const auto key = (static_cast<uint64_t>(op) << 48) | (uint64_t{node.left_} << 32) | (uint64_t{node.right_} << 16) | node.third_;
                const auto [it, inserted] = operations_->try_emplace(key, entries_.size());
                if (!inserted)
                    return it->second;
            }
            return PushRaw(EntryKind_::NODE, node);
        }

        size_t MarkOutput(const RecordNumber_& output) {
            const size_t idx = outputRawSlots_.size();
            outputRawSlots_.push_back(Materialize(output));
            return idx;
        }

        [[nodiscard]] size_t ActiveIndexOf(const RecordNumber_& x) const {
            if (x.scope_ != this || x.slot_ == NO_OPERAND)
                return NO_OPERAND;
            const auto it = rawToActive_.find(x.slot_);
            return it == rawToActive_.end() ? NO_OPERAND : it->second;
        }

        [[nodiscard]] size_t VaryingIndexOf(const RecordNumber_& x) const {
            if (x.scope_ != this || x.slot_ == NO_OPERAND)
                return NO_OPERAND;
            const auto it = rawToVarying_.find(x.slot_);
            return it == rawToVarying_.end() ? NO_OPERAND : it->second;
        }

        size_t AddLoopBody(LoopBody_ body) {
            Admit(body.carries_ > 0 && body.body_.active_ == body.invariants_ + body.stepInputs_ + body.carries_, "Invalid JIT loop body");
            Admit(body.body_.normals_ == body.stepParams_ + body.stepNormals_, "Invalid JIT loop inputs");
            Admit(body.body_.outputs_.size() == body.carries_ && body.body_.loopCalls_.empty(), "Invalid JIT loop outputs");
            for (size_t i = 0; i < loopBodies_.size(); ++i)
                if (*loopBodies_[i] == body)
                    return i;
            const size_t id = loopBodies_.size();
            Admit(id < MAX_SLOTS, "JIT loop body limit");
            loopBodies_.push_back(std::make_shared<const LoopBody_>(std::move(body)));
            return id;
        }

        std::vector<RecordNumber_> RecordLoop(size_t bodyId,
                                              size_t steps,
                                              size_t normalOffset,
                                              const std::vector<RecordNumber_>& invariants,
                                              const std::vector<RecordNumber_>& initCarries,
                                              std::vector<double> stepParams,
                                              const std::vector<double>& outPrimals,
                                              const std::vector<RecordNumber_>& stepInputs = {}) {
            Admit(bodyId < loopBodies_.size() && steps > 0, "Invalid JIT loop call");
            const auto& body = *loopBodies_[bodyId];
            Admit(invariants.size() == body.invariants_ && initCarries.size() == body.carries_ && outPrimals.size() == body.carries_,
                  "Invalid JIT loop arity");
            Admit(stepParams.size() == steps * body.stepParams_, "Invalid JIT loop params");
            Admit(stepInputs.size() == steps * body.stepInputs_, "Invalid JIT loop step inputs");
            Admit(normalOffset + steps * body.stepNormals_ <= varyingRawSlots_.size(), "Invalid JIT loop normals");
            RawLoopCall_ call;
            call.bodyId_ = bodyId;
            call.steps_ = steps;
            call.normalOffset_ = normalOffset;
            call.stepParams_ = std::move(stepParams);
            call.invariants_.reserve(invariants.size());
            for (const auto& inv : invariants)
                call.invariants_.push_back(Materialize(inv));
            call.initCarries_.reserve(initCarries.size());
            for (const auto& carry : initCarries)
                call.initCarries_.push_back(Materialize(carry));
            call.stepInputs_.reserve(stepInputs.size());
            for (const auto& in : stepInputs)
                call.stepInputs_.push_back(Materialize(in));
            const size_t callId = rawLoopCalls_.size();
            Admit(callId < MAX_SLOTS, "JIT loop call limit");
            const size_t loopRaw = PushRaw(EntryKind_::NODE, Node_{Op_::LOOP, bodyId, callId});
            call.outSlots_.reserve(body.carries_);
            std::vector<RecordNumber_> outs;
            outs.reserve(body.carries_);
            for (size_t k = 0; k < body.carries_; ++k) {
                const size_t outRaw = PushRaw(EntryKind_::NODE, Node_{Op_::LOOP_OUT, loopRaw, k});
                call.outSlots_.push_back(outRaw);
                outs.emplace_back(outPrimals[k], outRaw, this);
            }
            rawLoopCalls_.push_back(std::move(call));
            return outs;
        }

        template <class Access_>
        [[nodiscard]] bool TryContiguousActiveBase(size_t count, const Access_& at, size_t* baseSlot) const {
            if (count == 0)
                return false;
            const size_t base = ActiveIndexOf(at(0));
            if (base == NO_OPERAND)
                return false;
            for (size_t i = 1; i < count; ++i)
                if (ActiveIndexOf(at(i)) != base + i)
                    return false;
            *baseSlot = base;
            return true;
        }

        size_t AddTable2D(Table2D_ table) {
            Admit(table.rows_ > 0 && table.cols_ > 0 && table.xs_.size() == table.rows_ && table.ts_.size() == table.cols_, "Invalid JIT table");
            CheckStrictGrid(table.xs_, "Invalid JIT table x grid");
            CheckStrictGrid(table.ts_, "Invalid JIT table t grid");
            for (size_t i = 0; i < tables2D_.size(); ++i)
                if (tables2D_[i] == table)
                    return i;
            const size_t id = tables2D_.size();
            Admit(id < MAX_SLOTS, "JIT 2D table limit");
            tables2D_.push_back(std::move(table));
            return id;
        }

        RecordNumber_ RecordLookup2D(const RecordNumber_& x,
                                     double t,
                                     size_t baseSlot,
                                     size_t rows,
                                     size_t cols,
                                     std::vector<double> xs,
                                     std::vector<double> ts,
                                     double primalValue) {
            const size_t tid = AddTable2D({baseSlot, rows, cols, std::move(xs), std::move(ts)});
            const size_t xRaw = Materialize(x);
            const size_t tRaw = Materialize(RecordNumber_(t));
            return RecordNumber_(primalValue, PushOp(Op_::LOOKUP2D, xRaw, tRaw, tid), this);
        }

        void AddSpotGuard(const RecordNumber_& x) { rawGuards_.spots_.push_back(Materialize(x)); }
        void AddDenominatorGuard(const RecordNumber_& x) { rawGuards_.denominators_.push_back(Materialize(x)); }
        void AddDegreeGuard(const RecordNumber_& x) { rawGuards_.degrees_.push_back(Materialize(x)); }

        [[nodiscard]] Graph_ BuildGraph() const {
            Admit(!outputRawSlots_.empty(), "JIT recording has no outputs");
            Graph_ graph{activeRawSlots_.size(), varyingRawSlots_.size()};
            std::vector<size_t> remap(entries_.size(), NO_OPERAND);
            for (size_t i = 0; i < activeRawSlots_.size(); ++i)
                remap[activeRawSlots_[i]] = i;
            for (size_t j = 0; j < varyingRawSlots_.size(); ++j)
                remap[varyingRawSlots_[j]] = graph.active_ + j;
            graph.tables_ = tables2D_;
            graph.loopBodies_ = loopBodies_;
            graph.nodes_.reserve(entries_.size() - graph.Inputs());
            for (size_t r = 0; r < entries_.size(); ++r) {
                if (entries_[r].kind_ != EntryKind_::NODE)
                    continue;
                const auto& n = entries_[r].node_;
                if (n.op_ == Op_::LOOP) {
                    remap[r] = graph.Push(Node_{Op_::LOOP, n.left_, n.right_}).slot_;
                    continue;
                }
                if (n.op_ == Op_::LOOP_OUT) {
                    remap[r] = graph.Push(Node_{Op_::LOOP_OUT, remap[n.left_], n.right_}).slot_;
                    continue;
                }
                const size_t l = RemapOperand(n.left_, remap);
                const size_t ri = RemapOperand(n.right_, remap);
                const size_t t = n.op_ == Op_::LOOKUP2D ? static_cast<size_t>(n.third_) : RemapOperand(n.third_, remap);
                remap[r] = graph.Push(Node_{n.op_, l, ri, n.literal_, t}).slot_;
            }
            graph.loopCalls_.reserve(rawLoopCalls_.size());
            for (const auto& rc : rawLoopCalls_) {
                LoopCall_ lc;
                lc.bodyId_ = rc.bodyId_;
                lc.steps_ = rc.steps_;
                lc.normalOffset_ = rc.normalOffset_;
                lc.stepParams_ = rc.stepParams_;
                lc.invariants_.reserve(rc.invariants_.size());
                for (const size_t s : rc.invariants_)
                    lc.invariants_.push_back(remap[s]);
                lc.initCarries_.reserve(rc.initCarries_.size());
                for (const size_t s : rc.initCarries_)
                    lc.initCarries_.push_back(remap[s]);
                lc.outSlots_.reserve(rc.outSlots_.size());
                for (const size_t s : rc.outSlots_)
                    lc.outSlots_.push_back(remap[s]);
                lc.stepInputs_.reserve(rc.stepInputs_.size());
                for (const size_t s : rc.stepInputs_)
                    lc.stepInputs_.push_back(remap[s]);
                graph.loopCalls_.push_back(std::move(lc));
            }
            for (const size_t rawOut : outputRawSlots_)
                graph.AddOutput(remap[rawOut]);
            RemapGuardList(rawGuards_.spots_, remap, &graph.guards_.spots_);
            RemapGuardList(rawGuards_.denominators_, remap, &graph.guards_.denominators_);
            RemapGuardList(rawGuards_.degrees_, remap, &graph.guards_.degrees_);
            return graph;
        }

        [[nodiscard]] Kernel_ Compile() const { return Jit::Compile(BuildGraph()); }
        [[nodiscard]] Kernel_ CompileWide() const { return Jit::CompileWide(BuildGraph()); }
    };

    namespace Detail {
        inline RecordScope_* RequireActiveScope(const RecordScope_* a, const RecordScope_* b = nullptr, const RecordScope_* c = nullptr) {
            RecordScope_* scope = RecordScope_::Current();
            Admit(scope != nullptr, "No active JIT RecordScope_");
            Admit((a == nullptr || a == scope) && (b == nullptr || b == scope) && (c == nullptr || c == scope), "Mixed JIT recording scopes");
            return scope;
        }

        inline RecordNumber_ RecordUnary(Op_ op, const RecordNumber_& a, double primal) {
            if (a.Slot() == NO_OPERAND)
                return RecordNumber_(primal);
            RecordScope_* scope = RequireActiveScope(a.Scope());
            return RecordNumber_(primal, scope->PushOp(op, a.Slot()), scope);
        }

        inline RecordNumber_ RecordBinary(Op_ op, const RecordNumber_& a, const RecordNumber_& b, double primal) {
            if (a.Slot() == NO_OPERAND && b.Slot() == NO_OPERAND)
                return RecordNumber_(primal);
            RecordScope_* scope = RequireActiveScope(a.Scope(), b.Scope());
            const size_t l = scope->Materialize(a);
            const size_t r = scope->Materialize(b);
            return RecordNumber_(primal, scope->PushOp(op, l, r), scope);
        }

        inline RecordBool_ RecordCompare(Op_ op, const RecordNumber_& a, const RecordNumber_& b, bool primal) {
            if (a.Slot() == NO_OPERAND && b.Slot() == NO_OPERAND)
                return RecordBool_(primal);
            RecordScope_* scope = RequireActiveScope(a.Scope(), b.Scope());
            const size_t l = scope->Materialize(a);
            const size_t r = scope->Materialize(b);
            return RecordBool_(primal, scope->PushOp(op, l, r), scope);
        }
    } // namespace Detail

    inline RecordNumber_ RecordNumber_::operator-() const { return Detail::RecordUnary(Op_::NEG, *this, -value_); }

    inline RecordNumber_ operator+(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordBinary(Op_::ADD, a, b, a.PrimalValue() + b.PrimalValue());
    }
    inline RecordNumber_ operator+(const RecordNumber_& a, double b) { return a + RecordNumber_(b); }
    inline RecordNumber_ operator+(double a, const RecordNumber_& b) { return RecordNumber_(a) + b; }

    inline RecordNumber_ operator-(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordBinary(Op_::SUB, a, b, a.PrimalValue() - b.PrimalValue());
    }
    inline RecordNumber_ operator-(const RecordNumber_& a, double b) { return a - RecordNumber_(b); }
    inline RecordNumber_ operator-(double a, const RecordNumber_& b) { return RecordNumber_(a) - b; }

    inline RecordNumber_ operator*(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordBinary(Op_::MUL, a, b, a.PrimalValue() * b.PrimalValue());
    }
    inline RecordNumber_ operator*(const RecordNumber_& a, double b) { return a * RecordNumber_(b); }
    inline RecordNumber_ operator*(double a, const RecordNumber_& b) { return RecordNumber_(a) * b; }

    inline RecordNumber_ operator/(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordBinary(Op_::DIV, a, b, a.PrimalValue() / b.PrimalValue());
    }
    inline RecordNumber_ operator/(const RecordNumber_& a, double b) { return a / RecordNumber_(b); }
    inline RecordNumber_ operator/(double a, const RecordNumber_& b) { return RecordNumber_(a) / b; }

    inline RecordNumber_& RecordNumber_::operator+=(const RecordNumber_& rhs) {
        *this = *this + rhs;
        return *this;
    }
    inline RecordNumber_& RecordNumber_::operator-=(const RecordNumber_& rhs) {
        *this = *this - rhs;
        return *this;
    }
    inline RecordNumber_& RecordNumber_::operator*=(const RecordNumber_& rhs) {
        *this = *this * rhs;
        return *this;
    }
    inline RecordNumber_& RecordNumber_::operator/=(const RecordNumber_& rhs) {
        *this = *this / rhs;
        return *this;
    }

    inline RecordBool_ operator<(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordCompare(Op_::CMP_LT, a, b, a.PrimalValue() < b.PrimalValue());
    }
    inline RecordBool_ operator<(const RecordNumber_& a, double b) { return a < RecordNumber_(b); }
    inline RecordBool_ operator<(double a, const RecordNumber_& b) { return RecordNumber_(a) < b; }

    inline RecordBool_ operator<=(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordCompare(Op_::CMP_LE, a, b, a.PrimalValue() <= b.PrimalValue());
    }
    inline RecordBool_ operator<=(const RecordNumber_& a, double b) { return a <= RecordNumber_(b); }
    inline RecordBool_ operator<=(double a, const RecordNumber_& b) { return RecordNumber_(a) <= b; }

    inline RecordBool_ operator>(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordCompare(Op_::CMP_GT, a, b, a.PrimalValue() > b.PrimalValue());
    }
    inline RecordBool_ operator>(const RecordNumber_& a, double b) { return a > RecordNumber_(b); }
    inline RecordBool_ operator>(double a, const RecordNumber_& b) { return RecordNumber_(a) > b; }

    inline RecordBool_ operator>=(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordCompare(Op_::CMP_GE, a, b, a.PrimalValue() >= b.PrimalValue());
    }
    inline RecordBool_ operator>=(const RecordNumber_& a, double b) { return a >= RecordNumber_(b); }
    inline RecordBool_ operator>=(double a, const RecordNumber_& b) { return RecordNumber_(a) >= b; }

    inline RecordBool_ operator==(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordCompare(Op_::CMP_EQ, a, b, a.PrimalValue() == b.PrimalValue());
    }
    inline RecordBool_ operator==(const RecordNumber_& a, double b) { return a == RecordNumber_(b); }
    inline RecordBool_ operator==(double a, const RecordNumber_& b) { return RecordNumber_(a) == b; }

    inline RecordBool_ operator!=(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordCompare(Op_::CMP_NE, a, b, a.PrimalValue() != b.PrimalValue());
    }
    inline RecordBool_ operator!=(const RecordNumber_& a, double b) { return a != RecordNumber_(b); }
    inline RecordBool_ operator!=(double a, const RecordNumber_& b) { return RecordNumber_(a) != b; }

    inline RecordBool_ operator!(const RecordBool_& a) {
        if (a.slot_ == NO_OPERAND)
            return RecordBool_(!a.value_);
        RecordScope_* scope = Detail::RequireActiveScope(a.scope_);
        return RecordBool_(!a.value_, scope->PushOp(Op_::MASK_NOT, a.slot_), scope);
    }

    inline RecordBool_ operator&&(const RecordBool_& a, const RecordBool_& b) {
        if (a.slot_ == NO_OPERAND)
            return a.value_ ? b : RecordBool_(false);
        if (b.slot_ == NO_OPERAND)
            return b.value_ ? a : RecordBool_(false);
        RecordScope_* scope = Detail::RequireActiveScope(a.scope_, b.scope_);
        return RecordBool_(a.value_ && b.value_, scope->PushOp(Op_::MASK_AND, a.slot_, b.slot_), scope);
    }

    inline RecordBool_ operator||(const RecordBool_& a, const RecordBool_& b) {
        if (a.slot_ == NO_OPERAND)
            return a.value_ ? RecordBool_(true) : b;
        if (b.slot_ == NO_OPERAND)
            return b.value_ ? RecordBool_(true) : a;
        RecordScope_* scope = Detail::RequireActiveScope(a.scope_, b.scope_);
        return RecordBool_(a.value_ || b.value_, scope->PushOp(Op_::MASK_OR, a.slot_, b.slot_), scope);
    }

    inline RecordNumber_ Select(const RecordBool_& cond, const RecordNumber_& ifTrue, const RecordNumber_& ifFalse) {
        if (cond.slot_ == NO_OPERAND)
            return cond.value_ ? ifTrue : ifFalse;
        RecordScope_* scope = Detail::RequireActiveScope(cond.scope_, ifTrue.scope_, ifFalse.scope_);
        const size_t t = scope->Materialize(ifTrue);
        const size_t f = scope->Materialize(ifFalse);
        const double primal = cond.value_ ? ifTrue.value_ : ifFalse.value_;
        return RecordNumber_(primal, scope->PushOp(Op_::SELECT, cond.slot_, t, f), scope);
    }

    inline RecordNumber_ Select(bool cond, const RecordNumber_& ifTrue, const RecordNumber_& ifFalse) { return cond ? ifTrue : ifFalse; }

    inline double Value(const RecordNumber_& x) { return x.PrimalValue(); }

    inline RecordNumber_ exp(const RecordNumber_& x) { return Detail::RecordUnary(Op_::EXP, x, std::exp(x.PrimalValue())); }
    inline RecordNumber_ log(const RecordNumber_& x) { return Detail::RecordUnary(Op_::LOG, x, std::log(x.PrimalValue())); }
    inline RecordNumber_ sqrt(const RecordNumber_& x) { return Detail::RecordUnary(Op_::SQRT, x, std::sqrt(x.PrimalValue())); }
    inline RecordNumber_ abs(const RecordNumber_& x) { return Detail::RecordUnary(Op_::ABS, x, std::abs(x.PrimalValue())); }
    inline RecordNumber_ fabs(const RecordNumber_& x) { return Detail::RecordUnary(Op_::ABS, x, std::fabs(x.PrimalValue())); }
    inline RecordNumber_ NCDF(const RecordNumber_& x) { return Detail::RecordUnary(Op_::NCDF, x, Dal::NCDF(x.PrimalValue())); }
    inline RecordNumber_ NPDF(const RecordNumber_& x) { return Detail::RecordUnary(Op_::NPDF, x, Dal::NPDF(x.PrimalValue())); }
    inline RecordNumber_ erfc(const RecordNumber_& x) { return Detail::RecordUnary(Op_::ERFC, x, std::erfc(x.PrimalValue())); }

    inline RecordNumber_ pow(const RecordNumber_& base, const RecordNumber_& exponent) {
        return Detail::RecordBinary(Op_::POW, base, exponent, std::pow(base.PrimalValue(), exponent.PrimalValue()));
    }
    inline RecordNumber_ pow(const RecordNumber_& base, double exponent) { return pow(base, RecordNumber_(exponent)); }
    inline RecordNumber_ pow(double base, const RecordNumber_& exponent) { return pow(RecordNumber_(base), exponent); }

    inline RecordNumber_ max(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordBinary(Op_::MAX, a, b, b.PrimalValue() > a.PrimalValue() ? b.PrimalValue() : a.PrimalValue());
    }
    inline RecordNumber_ max(const RecordNumber_& a, double b) { return max(a, RecordNumber_(b)); }
    inline RecordNumber_ max(double a, const RecordNumber_& b) { return max(RecordNumber_(a), b); }

    inline RecordNumber_ min(const RecordNumber_& a, const RecordNumber_& b) {
        return Detail::RecordBinary(Op_::MIN, a, b, b.PrimalValue() < a.PrimalValue() ? b.PrimalValue() : a.PrimalValue());
    }
    inline RecordNumber_ min(const RecordNumber_& a, double b) { return min(a, RecordNumber_(b)); }
    inline RecordNumber_ min(double a, const RecordNumber_& b) { return min(RecordNumber_(a), b); }
} // namespace Dal::AAD::Jit

namespace Dal::AAD {
    using Jit::abs;
    using Jit::erfc;
    using Jit::exp;
    using Jit::fabs;
    using Jit::log;
    using Jit::max;
    using Jit::min;
    using Jit::NCDF;
    using Jit::NPDF;
    using Jit::pow;
    using Jit::sqrt;
    using Jit::Value;
} // namespace Dal::AAD

namespace Dal {
    using AAD::Jit::abs;
    using AAD::Jit::erfc;
    using AAD::Jit::exp;
    using AAD::Jit::fabs;
    using AAD::Jit::log;
    using AAD::Jit::max;
    using AAD::Jit::min;
    using AAD::Jit::NCDF;
    using AAD::Jit::NPDF;
    using AAD::Jit::pow;
    using AAD::Jit::sqrt;
    using AAD::Jit::Value;
} // namespace Dal
