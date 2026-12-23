//
// Created by wegam on 2022/11/11.
//

#pragma once

#include <memory>
#include <optional>
#include <variant>

#include <dal/script/lexer.hpp>
#include <dal/script/nodebase.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    class Index_;
} // namespace Dal

namespace Dal::Script {
    struct ExprNode_ : public Node_ {
        bool isConst_ = false;
        bool isLiteral_ = false;
        double constVal_ = 0.0;
    };

    struct ActNode_ : public Node_ {};

    //  Nodes that return a bool
    struct BoolNode_ : public Node_ {
        bool alwaysTrue_ = false;
        bool alwaysFalse_ = false;
    };

    //  All the concrete nodes

    //  VisitBinary expressions

    struct NodeAdd_ : public Visitable_<ExprNode_, NodeAdd_, VISITORS> {};
    struct NodeSub_ : public Visitable_<ExprNode_, NodeSub_, VISITORS> {};
    struct NodeMulti_ : public Visitable_<ExprNode_, NodeMulti_, VISITORS> {};
    struct NodeDiv_ : public Visitable_<ExprNode_, NodeDiv_, VISITORS> {};
    struct NodePow_ : public Visitable_<ExprNode_, NodePow_, VISITORS> {};
    struct NodeMax_ : public Visitable_<ExprNode_, NodeMax_, VISITORS> {
        ~NodeMax_() override;
    };
    struct NodeMin_ : public Visitable_<ExprNode_, NodeMin_, VISITORS> {
        ~NodeMin_() override;
    };

    //  Unary expressions
    struct NodeUPlus_ : public Visitable_<ExprNode_, NodeUPlus_, VISITORS> {};
    struct NodeUMinus_ : public Visitable_<ExprNode_, NodeUMinus_, VISITORS> {};

    struct NodeLog_ : public Visitable_<ExprNode_, NodeLog_, VISITORS> {};
    struct NodeSqrt_ : public Visitable_<ExprNode_, NodeSqrt_, VISITORS> {};
    struct NodeExp_ : public Visitable_<ExprNode_, NodeExp_, VISITORS> {};

    struct CompNode_ : public BoolNode_ {
        // Fuzzying stuff
        bool isDiscrete_ = false;
        bool exact_ = false;
        bool complementWeight_ = false;
        int weightIndex_ = -1;
        double eps_ = 0.0;
        // Discrete butterfly bounds
        double lb_ = 0.0;
        double rb_ = 0.0;
    };

    struct NodeEqual_ : public Visitable_<CompNode_, NodeEqual_, VISITORS> {};

    struct NodeSup_ : public Visitable_<CompNode_, NodeSup_, VISITORS> {};

    struct NodeSupEqual_ : public Visitable_<CompNode_, NodeSupEqual_, VISITORS> {};

    //  And/or/not

    struct NodeAnd_ : public Visitable_<BoolNode_, NodeAnd_, VISITORS> {};

    struct NodeOr_ : public Visitable_<BoolNode_, NodeOr_, VISITORS> {};

    struct NodeNot_ : public Visitable_<BoolNode_, NodeNot_, VISITORS> {};

    //  Market access
    struct NodeSpot_ : public Visitable_<ExprNode_, NodeSpot_, VISITORS> {
        std::optional<size_t> observationId_;
        SourceLocation_ source_;
    };

    struct NodeFix_ : public Visitable_<ExprNode_, NodeFix_, VISITORS> {
        IndexLiteral_ literal_;
        Handle_<Index_> index_;
        std::optional<Date_> fixingDate_;
        SourceLocation_ source_;
        std::optional<size_t> observationId_;

        NodeFix_(IndexLiteral_ literal, Handle_<Index_> index, std::optional<Date_> fixingDate, SourceLocation_ source)
            : literal_(std::move(literal)), index_(std::move(index)), fixingDate_(fixingDate), source_(source) {}

        [[nodiscard]] String_ PreparationError() const {
            return "PreparationRequired: FIX requires a prepared observation; index=" + literal_.raw_ + "; " + source_.Describe();
        }

        [[noreturn]] void RequirePreparation() const { THROW2(PreparationError(), ScriptError_); }
    };

    //  First node (pre-order) satisfying predicate, else nullptr
    template <class P_> const Node_* FindNode(const Node_& node, const P_& predicate) {
        if (predicate(node))
            return &node;
        for (const auto& argument : node.arguments_)
            if (const Node_* found = FindNode(*argument, predicate))
                return found;
        return nullptr;
    }

    inline const NodeFix_* FindUnpreparedFixing(const Node_& node) {
        return dynamic_cast<const NodeFix_*>(FindNode(node, [](const Node_& visited) { return dynamic_cast<const NodeFix_*>(&visited) != nullptr; }));
    }

    inline const CompNode_* FindFirstComparison(const Node_& node) {
        return dynamic_cast<const CompNode_*>(FindNode(node, [](const Node_& visited) { return dynamic_cast<const CompNode_*>(&visited) != nullptr; }));
    }

    //  Const
    struct NodeConst_ : public Visitable_<ExprNode_, NodeConst_, VISITORS> {
        explicit NodeConst_(double val) {
            ExprNode_::isConst_ = true;
            ExprNode_::isLiteral_ = true;
            ExprNode_::constVal_ = val;
        }
    };

    struct NodeTrue_ : public Visitable_<BoolNode_, NodeTrue_, VISITORS> {
        NodeTrue_() { BoolNode_::alwaysTrue_ = true; }
    };

    struct NodeFalse_ : public Visitable_<BoolNode_, NodeFalse_, VISITORS> {
        NodeFalse_() { alwaysFalse_ = true; }
    };

    //  Variable
    struct NodeVar_ : public Visitable_<ExprNode_, NodeVar_, VISITORS> {
        explicit NodeVar_(String_ name) : name_(std::move(name)), index_(-1) {
            ExprNode_::isConst_ = true;
            ExprNode_::constVal_ = 0.0;
        }

        const String_ name_;
        int index_;
    };

    struct NodeConstVar_ : public Visitable_<ExprNode_, NodeConstVar_, VISITORS> {
        explicit NodeConstVar_(String_ name, double val) : name_(std::move(name)), index_(-1) {
            //  NOT isConst_: the node must stay live so the compiled stream
            //  reads state.constVariables_[index_] (AAD const-var greeks,
            //  ConstVarVals() mutation seam). constVal_ still carries the
            //  parsed value for VarIndexer_ and DomainProcessor_.
            ExprNode_::constVal_ = val;
        }

        const String_ name_;
        int index_;
    };

    struct NodeVectorEntry_ : public Visitable_<ExprNode_, NodeVectorEntry_, VISITORS> {
        NodeVectorEntry_(String_ name, size_t entry, SourceLocation_ source) : name_(std::move(name)), entry_(entry), source_(source) {}

        const String_ name_;
        const size_t entry_;
        const SourceLocation_ source_;
        int index_ = -1;
    };

    struct NodeVectorReduce_ : public Visitable_<ExprNode_, NodeVectorReduce_, VISITORS> {
        // Hand-written, not Machinist: the compiled evaluator stores the value as an integer bytecode operand
        enum class Kind_ { Sum, Average, Minimum, Maximum };

        NodeVectorReduce_(String_ name, Kind_ kind, SourceLocation_ source) : name_(std::move(name)), kind_(kind), source_(source) {}

        const String_ name_;
        const Kind_ kind_;
        const SourceLocation_ source_;
        int index_ = -1;
    };

    //  Assign, Pays

    struct NodeAssign_ : public Visitable_<ActNode_, NodeAssign_, VISITORS> {
        SourceLocation_ source_;
    };

    struct NodeVectorAssign_ : public Visitable_<ActNode_, NodeVectorAssign_, VISITORS> {};

    struct NodeVectorAppend_ : public Visitable_<ActNode_, NodeVectorAppend_, VISITORS> {
        NodeVectorAppend_(String_ name, SourceLocation_ source) : name_(std::move(name)), source_(source) {}

        const String_ name_;
        const SourceLocation_ source_;
        int index_ = -1;
    };

    //  Optional delayed payment (`var PAYS expr ON date`): the amount settles on paymentDate_
    //  instead of the event date, valued through the event sample's discount factor slot
    //  discountId_. Preparation clears both for past events and same-date payments, so a set
    //  paymentDate_ without discountId_ marks an unprepared delayed payment.
    struct NodePays_ : public Visitable_<ActNode_, NodePays_, VISITORS> {
        std::optional<Date_> paymentDate_;
        std::optional<size_t> discountId_;
        SourceLocation_ source_;
    };

    //  Exercise: early exercise of the whole contract. arguments_[0] is the exercise value,
    //  the optional arguments_[1] is the condition restricting exercisable paths. The fuzzy
    //  metadata mirrors CompNode_: eps_ carries the condition's ;eps option (-1 falls back
    //  to the simulation smoothing width) and serves both condition and decision smoothing.
    struct NodeExercise_ : public Visitable_<ActNode_, NodeExercise_, VISITORS> {
        double eps_ = -1.0;
        SourceLocation_ source_;
    };

    //  If
    struct NodeIf_ : public Visitable_<ActNode_, NodeIf_, VISITORS> {
        // -1 means no else branch; prefer HasElse() over testing firstElse_ == -1
        int firstElse_ = -1;
        //  For fuzzy eval: indices of variables affected in statements, including nested
        Vector_<size_t> affectedVars_;
        Vector_<size_t> affectedVectors_;
        //  Always true/false as per domain processor
        bool alwaysTrue_ = false;
        bool alwaysFalse_ = false;

        [[nodiscard]] bool HasElse() const { return firstElse_ != -1; }
        [[nodiscard]] size_t LastTrueIndex() const { return HasElse() ? static_cast<size_t>(firstElse_) - 1 : arguments_.size() - 1; }
    };

    //  Collection of statements
    struct NodeCollect_ : public Visitable_<ActNode_, NodeCollect_, VISITORS> {};

    //  Utilities

    //  Downcast Node_ to concrete type, crashes if used on another Node_ type

    template <class Concrete_> FORCE_INLINE const Concrete_* Downcast(const std::unique_ptr<Node_>& node) {
        return static_cast<const Concrete_*>(node.get());
    }

    template <class Concrete_> FORCE_INLINE Concrete_* Downcast(std::unique_ptr<Node_>& node) { return static_cast<Concrete_*>(node.get()); }

    //  Factories

    //  Make concrete node
    template <typename ConcreteNode_, typename... Args> std::unique_ptr<ConcreteNode_> MakeNode(Args&&... args) {
        return std::unique_ptr<ConcreteNode_>(new ConcreteNode_(std::forward<Args>(args)...));
    }

    //  Same but return as pointer on base
    template <typename ConcreteNode_, typename... Args> std::unique_ptr<Node_> MakeBaseNode(Args&&... args) {
        return std::unique_ptr<Node_>(new ConcreteNode_(std::forward<Args>(args)...));
    }

    template <class NodeType_> void SetBinaryArgs(NodeType_& top, ExprTree_& lhs, ExprTree_& rhs) {
        top.arguments_.Resize(2);
        top.arguments_[0] = std::move(lhs);
        top.arguments_[1] = std::move(rhs);
    }

    //  Build binary concrete, and set its arguments_ to lhs and rhs
    template <class NodeType_> std::unique_ptr<NodeType_> MakeBinary(ExprTree_& lhs, ExprTree_& rhs) {
        auto top = MakeNode<NodeType_>();
        SetBinaryArgs(*top, lhs, rhs);
        return top;
    }

    //  Same but return as pointer on base
    template <class ConcreteNode_> ExprTree_ MakeBaseBinary(ExprTree_& lhs, ExprTree_& rhs) {
        auto top = MakeBaseNode<ConcreteNode_>();
        SetBinaryArgs(*top, lhs, rhs);
        return top;
    }
} // namespace Dal::Script
