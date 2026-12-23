#include <cmath>
#include <typeinfo>

#include <dal/platform/platform.hpp>
#include <dal/script/detail/autosmoothing.hpp>
#include <dal/script/node.hpp>
#include <dal/script/visitor/all.hpp>

namespace Dal::Script::Detail {
    namespace {
        struct ScalarDomain_ {
            bool discrete_ = false;
            bool binary_ = false;
            bool zero_ = false;
        };

        using Domains_ = Vector_<ScalarDomain_>;

        // Each concrete node inherits all visitor interfaces. Match the leaf type directly.
        template <class T_> const T_* As(const Node_& node) { return typeid(node) == typeid(T_) ? static_cast<const T_*>(&node) : nullptr; }

        ScalarDomain_ Domain(const Node_& node, const Domains_& vars) {
            if (const auto* variable = As<NodeVar_>(node))
                return vars[variable->index_];
            if (const auto* literal = As<NodeConst_>(node)) {
                const double x = literal->constVal_;
                return {true, x == 0.0 || x == 1.0, x == 0.0};
            }
            if (typeid(node) == typeid(NodeAdd_) || typeid(node) == typeid(NodeSub_) || typeid(node) == typeid(NodeMulti_)) {
                const auto lhs = Domain(*node.arguments_[0], vars);
                const auto rhs = Domain(*node.arguments_[1], vars);
                return {lhs.discrete_ && rhs.discrete_};
            }
            return {};
        }

        void UpdateDomain(const Node_& action, Domains_* state) {
            const auto& args = action.arguments_;
            if (typeid(action) == typeid(NodeAssign_))
                (*state)[Downcast<NodeVar_>(args[0])->index_] = Domain(*args[1], *state);
            else if (typeid(action) == typeid(NodePays_))
                (*state)[Downcast<NodeVar_>(args[0])->index_] = {};
        }

        bool SameValue(const Node_& a, const Node_& b, const Node_* boundary = nullptr);

        // The parser normalizes ordered comparisons to left - right > (or >=) zero.
        int OperandOrder(const Node_& a, const Node_& b, const Node_& gap) {
            const auto& left = *gap.arguments_[0];
            const auto& right = *gap.arguments_[1];
            if (SameValue(a, left) && SameValue(b, right))
                return 1;
            if (SameValue(a, right) && SameValue(b, left))
                return -1;
            return 0;
        }

        bool SameLeaf(const Node_& a, const Node_& b) {
            if (typeid(a) == typeid(NodeConst_))
                return static_cast<const NodeConst_&>(a).constVal_ == static_cast<const NodeConst_&>(b).constVal_;
            if (typeid(a) == typeid(NodeConstVar_))
                return static_cast<const NodeConstVar_&>(a).index_ == static_cast<const NodeConstVar_&>(b).index_;
            if (typeid(a) == typeid(NodeVar_))
                return static_cast<const NodeVar_&>(a).index_ == static_cast<const NodeVar_&>(b).index_;
            if (typeid(a) == typeid(NodeSpot_))
                return static_cast<const NodeSpot_&>(a).observationId_ == static_cast<const NodeSpot_&>(b).observationId_;
            if (typeid(a) == typeid(NodeFix_))
                return static_cast<const NodeFix_&>(a).observationId_ == static_cast<const NodeFix_&>(b).observationId_;
            return false;
        }

        bool SameValue(const Node_& a, const Node_& b, const Node_* boundary) {
            if (boundary && OperandOrder(a, b, *boundary))
                return true;
            if (typeid(a) != typeid(b) || a.arguments_.size() != b.arguments_.size())
                return false;
            if (a.arguments_.empty())
                return SameLeaf(a, b);
            for (size_t i = 0; i < a.arguments_.size(); ++i)
                if (!SameValue(*a.arguments_[i], *b.arguments_[i], boundary))
                    return false;
            return true;
        }

        bool IsLiteral(const Node_& node, double x) {
            const auto* value = As<NodeConst_>(node);
            return value && value->constVal_ == x;
        }

        int GapSign(const Node_& value, const Node_& gap) {
            return As<NodeSub_>(value) ? OperandOrder(*value.arguments_[0], *value.arguments_[1], gap) : 0;
        }

        bool UnitRatio(const Node_& value, const Node_& gap) {
            return As<NodeDiv_>(value) && OperandOrder(*value.arguments_[0], *value.arguments_[1], gap);
        }

        bool ZeroDifference(const Node_& value, const Node_& gap) {
            const auto& lhs = *value.arguments_[0];
            const auto& rhs = *value.arguments_[1];
            return OperandOrder(lhs, rhs, gap) || (IsLiteral(rhs, 1.0) && UnitRatio(lhs, gap)) || (IsLiteral(lhs, 1.0) && UnitRatio(rhs, gap));
        }

        bool Vanishes(const Node_& value, const Node_& gap) {
            if (typeid(value) == typeid(NodeSub_))
                return ZeroDifference(value, gap);
            if (typeid(value) == typeid(NodeMulti_))
                return Vanishes(*value.arguments_[0], gap) || Vanishes(*value.arguments_[1], gap);
            if (typeid(value) == typeid(NodeUMinus_) || typeid(value) == typeid(NodeUPlus_))
                return Vanishes(*value.arguments_[0], gap);
            return IsLiteral(value, 0.0);
        }

        bool SameTarget(const Node_& a, const Node_& b) {
            if (typeid(a) != typeid(b) || !SameValue(*a.arguments_[0], *b.arguments_[0]))
                return false;
            if (const auto* pay = As<NodePays_>(a))
                return pay->discountId_ == static_cast<const NodePays_&>(b).discountId_;
            return true;
        }

        bool FoldPayment(CompNode_* comparison, Node_* action, const Node_& no) {
            if (!As<NodePays_>(*action) || !IsLiteral(no, 0.0))
                return false;
            auto& amount = action->arguments_[1];
            if (!As<NodeConst_>(*amount))
                return false;
            // A fixed cash amount times the stored weight needs no second branch.
            auto& operands = comparison->arguments_[0]->arguments_;
            auto weight = std::move(operands[As<NodeVar_>(*operands[0]) ? 0 : 1]);
            if (comparison->complementWeight_) {
                auto one = MakeBaseNode<NodeConst_>(1.0);
                weight = MakeBaseBinary<NodeSub_>(one, weight);
            }
            amount = IsLiteral(*amount, 1.0) ? std::move(weight) : MakeBaseBinary<NodeMulti_>(weight, amount);
            return true;
        }

        int ExtremumSign(const Node_& yes, const Node_& no, const Node_& gap) {
            if (IsLiteral(no, 0.0)) {
                if (const int sign = GapSign(yes, gap))
                    return sign;
            } else if (IsLiteral(yes, 0.0)) {
                if (const int sign = GapSign(no, gap))
                    return -sign;
            }
            return OperandOrder(yes, no, gap);
        }

        bool SingleTarget(const NodeIf_& branch, const Domains_& vars) {
            const auto& args = branch.arguments_;
            if (branch.LastTrueIndex() != 1 || (branch.HasElse() && args.size() != 3))
                return false;
            const auto& action = *args[1];
            const bool assign = typeid(action) == typeid(NodeAssign_);
            if (!assign && typeid(action) != typeid(NodePays_))
                return false;
            if (branch.HasElse())
                return SameTarget(action, *args[2]);
            return !assign || vars[Downcast<NodeVar_>(action.arguments_[0])->index_].zero_;
        }

        bool FoldExtremum(CompNode_* comparison, ExprTree_* yes, ExprTree_* no) {
            const auto& gap = *comparison->arguments_[0];
            const int sign = ExtremumSign(**yes, **no, gap);
            if (!sign) {
                comparison->exact_ = SameValue(**yes, **no, &gap) || (Vanishes(**yes, gap) && Vanishes(**no, gap));
                return false;
            }
            // Preserve the native MAX/MIN tie rule and second-order treatment of kinks.
            if (IsLiteral(**yes, 0.0))
                std::swap(*yes, *no);
            *yes = sign > 0 ? MakeBaseBinary<NodeMax_>(*yes, *no) : MakeBaseBinary<NodeMin_>(*yes, *no);
            return true;
        }

        bool SimplifyBranch(Statement_* statement, CompNode_* comparison, const Domains_& vars) {
            auto& branch = static_cast<NodeIf_&>(**statement);
            if (!SingleTarget(branch, vars))
                return false;
            auto& args = branch.arguments_;
            auto zero = branch.HasElse() ? nullptr : MakeBaseNode<NodeConst_>(0.0);
            auto& no = branch.HasElse() ? args[2]->arguments_[1] : zero;
            const bool folded = comparison->weightIndex_ >= 0 ? FoldPayment(comparison, args[1].get(), *no)
                                                              : FoldExtremum(comparison, &args[1]->arguments_[1], &no);
            if (!folded)
                return false;
            auto replacement = std::move(args[1]);
            *statement = std::move(replacement);
            return true;
        }

        bool CompareFlag(const CompNode_& comparison, double difference, bool reversed) {
            const double gap = reversed ? -difference : difference;
            if (typeid(comparison) == typeid(NodeEqual_))
                return gap == 0.0;
            return typeid(comparison) == typeid(NodeSup_) ? gap > 0.0 : gap >= 0.0;
        }

        bool ProjectFlag(CompNode_* comparison, const Domains_& vars) {
            const auto& args = comparison->arguments_[0]->arguments_;
            const size_t index = As<NodeConst_>(*args[0]) ? 1 : 0;
            const auto* flag = As<NodeVar_>(*args[index]);
            const auto* literal = As<NodeConst_>(*args[1 - index]);
            if (!flag || !literal || !vars[flag->index_].binary_)
                return false;
            const double k = literal->constVal_;
            const bool atZero = CompareFlag(*comparison, -k, index == 1);
            const bool atOne = CompareFlag(*comparison, 1.0 - k, index == 1);
            if (atZero == atOne) {
                // Even an intermediate weight of 0.5 cannot make a binary flag equal 0.5.
                comparison->arguments_[0] = MakeBaseNode<NodeConst_>(atZero ? 1.0 : -1.0);
                comparison->exact_ = true;
                return true;
            }
            comparison->weightIndex_ = flag->index_;
            comparison->complementWeight_ = atZero;
            return true;
        }

        void ScaleWidth(CompNode_* comparison, double width) {
            // Freeze the relative band in the units of a directly quoted threshold.
            for (const auto& arg : comparison->arguments_[0]->arguments_) {
                const auto& operand = *arg;
                if (typeid(operand) == typeid(NodeConst_) || typeid(operand) == typeid(NodeConstVar_)) {
                    const double scaled = std::abs(static_cast<const ExprNode_&>(operand).constVal_) * width;
                    if (scaled > 0.0 && std::isfinite(scaled))
                        comparison->eps_ = scaled;
                    break;
                }
            }
        }

        CompNode_* ClassifyComparison(CompNode_* comparison, const Domains_& vars, double width) {
            if (comparison->eps_ >= 0.0)
                return nullptr;
            if (ProjectFlag(comparison, vars))
                return comparison->weightIndex_ >= 0 ? comparison : nullptr;
            const auto& args = comparison->arguments_[0]->arguments_;
            if (As<NodeEqual_>(*comparison) || (Domain(*args[0], vars).discrete_ && Domain(*args[1], vars).discrete_)) {
                comparison->exact_ = true;
                return nullptr;
            }
            ScaleWidth(comparison, width);
            return comparison;
        }

        CompNode_* Classify(Node_* condition, const Domains_& vars, double width) {
            const auto& kind = typeid(*condition);
            if (kind == typeid(NodeEqual_) || kind == typeid(NodeSup_) || kind == typeid(NodeSupEqual_))
                return ClassifyComparison(static_cast<CompNode_*>(condition), vars, width);
            for (auto& arg : condition->arguments_)
                Classify(arg.get(), vars, width);
            return nullptr;
        }

        void Analyze(Statement_* statement, Domains_* state, double width, bool future);

        void AnalyzeBranches(NodeIf_* branch, Domains_* state, double width, bool future) {
            auto& args = branch->arguments_;
            auto& vars = *state;
            auto yes = vars;
            for (size_t i = 1; i <= branch->LastTrueIndex(); ++i)
                Analyze(&args[i], &yes, width, future);
            for (size_t i = branch->LastTrueIndex() + 1; i < args.size(); ++i)
                Analyze(&args[i], state, width, future);
            for (size_t i = 0; i < vars.size(); ++i)
                vars[i] = {yes[i].discrete_ && vars[i].discrete_, yes[i].binary_ && vars[i].binary_, yes[i].zero_ && vars[i].zero_};
        }

        void Analyze(Statement_* statement, Domains_* state, double width, bool future) {
            if (typeid(**statement) == typeid(NodeIf_)) {
                auto* branch = Downcast<NodeIf_>(*statement);
                auto* comparison = future ? Classify(branch->arguments_[0].get(), *state, width) : nullptr;
                if (!comparison || !SimplifyBranch(statement, comparison, *state))
                    return AnalyzeBranches(branch, state, width, future);
            }
            auto& node = **statement;
            if (typeid(node) == typeid(NodeCollect_)) {
                for (auto& arg : node.arguments_)
                    Analyze(&arg, state, width, future);
            } else
                UpdateDomain(node, state);
        }
    } // namespace

    void PrepareAutoSmoothing(Vector_<Event_>* past, Vector_<Event_>* future, size_t variableCount, double width) {
        Domains_ vars(variableCount, ScalarDomain_{true, true, true});
        for (auto& event : *past)
            for (auto& statement : event)
                Analyze(&statement, &vars, width, false);
        for (auto& event : *future)
            for (auto& statement : event)
                Analyze(&statement, &vars, width, true);
    }
} // namespace Dal::Script::Detail
