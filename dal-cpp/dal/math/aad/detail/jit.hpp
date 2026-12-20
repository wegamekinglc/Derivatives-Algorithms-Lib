#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace Dal::AAD::Jit {
    constexpr size_t NO_OPERAND = std::numeric_limits<size_t>::max();
    constexpr size_t MAX_SLOTS = 8192;
    struct alignas(32) Pack_ : std::array<double, 4> {};
    static_assert(sizeof(Pack_) == 32 && alignof(Pack_) == 32);

    struct Unsupported_ {
        const char* reason_;
    };

    inline void Admit(bool supported, const char* reason) {
        if (!supported)
            throw Unsupported_{reason};
    }

    // Private opcodes encode the instructions consumed by the machine-code emitter.
    enum class Op_ : std::uint8_t { CONSTANT, ADD, SUB, MUL, DIV, MAX, MIN, EXP, LOG };

    using Slot_ = std::uint16_t;
    constexpr Slot_ NO_SLOT = std::numeric_limits<Slot_>::max();
    static_assert(MAX_SLOTS < NO_SLOT);

    struct Node_ {
        Op_ op_;
        Slot_ left_, right_;
        double literal_;

        Node_(Op_ op, size_t left, size_t right = NO_OPERAND, double literal = 0.0)
            : op_(op), left_(static_cast<Slot_>(left)), right_(static_cast<Slot_>(right)), literal_(literal) {
            Admit((left < MAX_SLOTS || left == NO_OPERAND) && (right < MAX_SLOTS || right == NO_OPERAND), "JIT operand limit");
        }

        bool operator==(const Node_& other) const {
            return op_ == other.op_ && left_ == other.left_ && right_ == other.right_ && std::memcmp(&literal_, &other.literal_, sizeof(double)) == 0;
        }
    };

    struct Graph_;
    struct Scalar_ {
        Graph_* graph_;
        size_t slot_;
    };

    struct Guards_ {
        std::vector<size_t> spots_, denominators_, degrees_;

        template <class F_> void Visit(F_ fn) {
            for (auto* list : {&spots_, &denominators_, &degrees_})
                for (auto& slot : *list)
                    fn(slot);
        }

        bool operator==(const Guards_& other) const {
            return spots_ == other.spots_ && denominators_ == other.denominators_ && degrees_ == other.degrees_;
        }
    };

    struct Graph_ {
        size_t active_, normals_;
        size_t root_ = NO_OPERAND;
        std::vector<Node_> nodes_;
        Guards_ guards_;

        [[nodiscard]] size_t Inputs() const { return active_ + normals_; }
        [[nodiscard]] size_t Slots() const { return Inputs() + nodes_.size(); }
        [[nodiscard]] size_t Seed() const { return root_ < active_ ? root_ : active_; }
        Scalar_ Input(size_t i) {
            Admit(i < Inputs(), "Invalid JIT input");
            return {this, i};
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
            return active_ == other.active_ && normals_ == other.normals_ && root_ == other.root_ && nodes_ == other.nodes_ &&
                   guards_ == other.guards_;
        }
    };

    inline Scalar_ Binary(Op_ op, Scalar_ a, Scalar_ b) {
        Admit(a.graph_ == b.graph_, "Mixed JIT graphs");
        return a.graph_->Push({op, a.slot_, b.slot_});
    }
    inline Scalar_ operator+(Scalar_ a, Scalar_ b) { return Binary(Op_::ADD, a, b); }
    inline Scalar_ operator-(Scalar_ a, Scalar_ b) { return Binary(Op_::SUB, a, b); }
    inline Scalar_ operator*(Scalar_ a, Scalar_ b) { return Binary(Op_::MUL, a, b); }
    inline Scalar_ operator/(Scalar_ a, Scalar_ b) { return Binary(Op_::DIV, a, b); }
    inline Scalar_ operator+(Scalar_ a, double b) { return a + a.graph_->Literal(b); }
    inline Scalar_ operator-(Scalar_ a, double b) { return a - a.graph_->Literal(b); }
    inline Scalar_ operator-(double a, Scalar_ b) { return b.graph_->Literal(a) - b; }
    inline Scalar_ operator*(Scalar_ a, double b) { return a * a.graph_->Literal(b); }
    inline Scalar_ operator/(Scalar_ a, double b) { return a / a.graph_->Literal(b); }
    inline Scalar_ Exp(Scalar_ a) { return a.graph_->Push({Op_::EXP, a.slot_}); }
    inline Scalar_ Log(Scalar_ a) { return a.graph_->Push({Op_::LOG, a.slot_}); }
    inline Scalar_ Max(Scalar_ a, Scalar_ b) { return Binary(Op_::MAX, a, b); }
    inline Scalar_ Min(Scalar_ a, Scalar_ b) { return Binary(Op_::MIN, a, b); }

    struct Kernel_ {
        using Entry_ = void (*)(Pack_*);
        using BatchEntry_ = size_t (*)(Pack_*, const Pack_*, size_t, Pack_*);
        std::shared_ptr<const void> owner_;
        Entry_ prepare_, run_;
        BatchEntry_ runBatch_;
        size_t codeBytes_, workspacePacks_, primalPacks_, payoff_;
        const Guards_* guards_;
        bool cacheHit_;

        void Prepare(Pack_* space) const {
            if (prepare_)
                prepare_(space);
        }
        void Validate(const Pack_* space, size_t lanes) const;
    };

#ifdef DAL_AAD_JIT_X64
    [[nodiscard]] std::uintptr_t UnaryAddress(Op_ op);
#endif
    [[nodiscard]] bool Available();
    [[nodiscard]] Kernel_ Compile(const Graph_& graph);
} // namespace Dal::AAD::Jit
