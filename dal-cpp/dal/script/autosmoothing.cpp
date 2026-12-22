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

        bool SameValue(const Node_& a, const Node_& b, const Node_* boundary = nullptr) {
            if (boundary) {
                const auto& left = *boundary->arguments_[0];
                const auto& right = *boundary->arguments_[1];
                if ((SameValue(a, left) && SameValue(b, right)) || (SameValue(a, right) && SameValue(b, left)))
                    return true;
            }
            if (typeid(a) != typeid(b))
                return false;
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
            if (a.arguments_.empty() || a.arguments_.size() != b.arguments_.size())
                return false;
            for (size_t i = 0; i < a.arguments_.size(); ++i)
                if (!SameValue(*a.arguments_[i], *b.arguments_[i], boundary))
                    return false;
            return true;
        }

        bool IsLiteral(const Node_& node, double x) {
            const auto* value = As<NodeConst_>(node);
            return value && value->constVal_ == x;
        }

        // The parser normalizes ordered comparisons to left - right > (or >=) zero.
        int GapSign(const Node_& value, const Node_& gap) {
            if (SameValue(value, gap))
                return 1;
            if (typeid(value) == typeid(NodeSub_) && SameValue(*value.arguments_[0], *gap.arguments_[1]) &&
                SameValue(*value.arguments_[1], *gap.arguments_[0]))
                return -1;
            return 0;
        }

        bool UnitRatio(const Node_& value, const Node_& gap) {
            if (typeid(value) != typeid(NodeDiv_))
                return false;
            const auto& a = *value.arguments_[0];
            const auto& b = *value.arguments_[1];
            return (SameValue(a, *gap.arguments_[0]) && SameValue(b, *gap.arguments_[1])) ||
                   (SameValue(a, *gap.arguments_[1]) && SameValue(b, *gap.arguments_[0]));
        }

        bool Vanishes(const Node_& value, const Node_& gap) {
            if (IsLiteral(value, 0.0) || GapSign(value, gap))
                return true;
            if (typeid(value) == typeid(NodeSub_)) {
                const auto& lhs = *value.arguments_[0];
                const auto& rhs = *value.arguments_[1];
                return (IsLiteral(rhs, 1.0) && UnitRatio(lhs, gap)) || (IsLiteral(lhs, 1.0) && UnitRatio(rhs, gap));
            }
            if (typeid(value) == typeid(NodeMulti_))
                return Vanishes(*value.arguments_[0], gap) || Vanishes(*value.arguments_[1], gap);
            if (typeid(value) == typeid(NodeUMinus_) || typeid(value) == typeid(NodeUPlus_))
                return Vanishes(*value.arguments_[0], gap);
            return false;
        }

        bool SameTarget(const Node_& a, const Node_& b) {
            if (typeid(a) != typeid(b) || !SameValue(*a.arguments_[0], *b.arguments_[0]))
                return false;
            if (const auto* pay = As<NodePays_>(a))
                return pay->discountId_ == static_cast<const NodePays_&>(b).discountId_;
            return true;
        }

        ExprTree_ FixedPayment(CompNode_* comparison, ExprTree_* amount) {
            // A fixed cash amount times the stored weight needs no second branch.
            auto& operands = comparison->arguments_[0]->arguments_;
            auto weight = std::move(operands[As<NodeVar_>(*operands[0]) ? 0 : 1]);
            if (comparison->complementWeight_) {
                auto one = MakeBaseNode<NodeConst_>(1.0);
                weight = MakeBaseBinary<NodeSub_>(one, weight);
            }
            if (IsLiteral(**amount, 1.0))
                return weight;
            return MakeBaseBinary<NodeMulti_>(weight, *amount);
        }

        int ExtremumSign(const Node_& yes, const Node_& no, const Node_& gap) {
            if (IsLiteral(no, 0.0)) {
                if (const int sign = GapSign(yes, gap))
                    return sign;
            } else if (IsLiteral(yes, 0.0)) {
                if (const int sign = GapSign(no, gap))
                    return -sign;
            }
            const auto& left = *gap.arguments_[0];
            const auto& right = *gap.arguments_[1];
            if (SameValue(yes, left) && SameValue(no, right))
                return 1;
            if (SameValue(yes, right) && SameValue(no, left))
                return -1;
            return 0;
        }

        bool SimplifyBranch(Statement_* statement, CompNode_* comparison, const Domains_& vars) {
            auto& branch = static_cast<NodeIf_&>(**statement);
            auto& args = branch.arguments_;
            if (branch.LastTrueIndex() != 1 || (branch.HasElse() && args.size() != 3))
                return false;
            auto& action = *args[1];
            const bool assign = typeid(action) == typeid(NodeAssign_);
            if (!assign && typeid(action) != typeid(NodePays_))
                return false;
            if (branch.HasElse()) {
                if (!SameTarget(action, *args[2]))
                    return false;
            } else if (assign && !vars[Downcast<NodeVar_>(action.arguments_[0])->index_].zero_)
                return false;

            auto& yes = action.arguments_[1];
            auto zero = branch.HasElse() ? nullptr : MakeBaseNode<NodeConst_>(0.0);
            auto& no = branch.HasElse() ? args[2]->arguments_[1] : zero;
            if (comparison->weightIndex_ >= 0) {
                if (assign || !As<NodeConst_>(*yes) || !IsLiteral(*no, 0.0))
                    return false;
                yes = FixedPayment(comparison, &yes);
            } else {
                const auto& gap = *comparison->arguments_[0];
                const int sign = ExtremumSign(*yes, *no, gap);
                if (!sign) {
                    comparison->exact_ = SameValue(*yes, *no, &gap) || (Vanishes(*yes, gap) && Vanishes(*no, gap));
                    return false;
                }
                // Preserve the native MAX/MIN tie rule and second-order treatment of kinks.
                if (IsLiteral(*yes, 0.0))
                    std::swap(yes, no);
                yes = sign > 0 ? MakeBaseBinary<NodeMax_>(yes, no) : MakeBaseBinary<NodeMin_>(yes, no);
            }
            auto replacement = std::move(args[1]);
            *statement = std::move(replacement);
            return true;
        }

        bool ProjectFlag(CompNode_* comparison, const Domains_& vars) {
            const auto& args = comparison->arguments_[0]->arguments_;
            const bool reversed = As<NodeConst_>(*args[0]);
            const auto* flag = As<NodeVar_>(*args[reversed ? 1 : 0]);
            const auto* literal = As<NodeConst_>(*args[reversed ? 0 : 1]);
            if (!flag || !literal || !vars[flag->index_].binary_)
                return false;
            const auto truth = [&](double x) {
                const double gap = reversed ? literal->constVal_ - x : x - literal->constVal_;
                return typeid(*comparison) == typeid(NodeEqual_) ? gap == 0.0 : typeid(*comparison) == typeid(NodeSup_) ? gap > 0.0 : gap >= 0.0;
            };
            if (truth(0.0) == truth(1.0)) {
                // Even an intermediate weight of 0.5 cannot make a binary flag equal 0.5.
                comparison->arguments_[0] = MakeBaseNode<NodeConst_>(truth(0.0) ? 1.0 : -1.0);
                comparison->exact_ = true;
                return true;
            }
            comparison->weightIndex_ = flag->index_;
            comparison->complementWeight_ = truth(0.0);
            return true;
        }

        CompNode_* Classify(Node_* condition, const Domains_& vars, double width) {
            const auto& kind = typeid(*condition);
            if (kind != typeid(NodeEqual_) && kind != typeid(NodeSup_) && kind != typeid(NodeSupEqual_)) {
                for (auto& arg : condition->arguments_)
                    Classify(arg.get(), vars, width);
                return nullptr;
            }
            auto* comparison = static_cast<CompNode_*>(condition);
            if (comparison->eps_ >= 0.0)
                return nullptr;
            if (ProjectFlag(comparison, vars))
                return comparison->weightIndex_ >= 0 ? comparison : nullptr;
            const auto& args = comparison->arguments_[0]->arguments_;
            if (kind == typeid(NodeEqual_) || (Domain(*args[0], vars).discrete_ && Domain(*args[1], vars).discrete_)) {
                comparison->exact_ = true;
                return nullptr;
            }
            // Freeze the relative band in the units of a directly quoted threshold.
            for (const auto& arg : args) {
                const auto& operand = *arg;
                if (typeid(operand) == typeid(NodeConst_) || typeid(operand) == typeid(NodeConstVar_)) {
                    const double scaled = std::abs(static_cast<const ExprNode_&>(operand).constVal_) * width;
                    if (scaled > 0.0 && std::isfinite(scaled))
                        comparison->eps_ = scaled;
                    break;
                }
            }
            return comparison;
        }

        void Analyze(Statement_* statement, Domains_* state, double width, bool future) {
            auto& vars = *state;
            const auto* branch = As<NodeIf_>(**statement);
            if (branch && future) {
                auto* comparison = Classify(branch->arguments_[0].get(), vars, width);
                if (comparison && SimplifyBranch(statement, comparison, vars))
                    branch = nullptr;
            }
            auto& node = **statement;
            auto& args = node.arguments_;
            if (branch) {
                auto yes = vars;
                for (size_t i = 1; i <= branch->LastTrueIndex(); ++i)
                    Analyze(&args[i], &yes, width, future);
                for (size_t i = branch->LastTrueIndex() + 1; i < args.size(); ++i)
                    Analyze(&args[i], state, width, future);
                for (size_t i = 0; i < vars.size(); ++i)
                    vars[i] = {yes[i].discrete_ && vars[i].discrete_, yes[i].binary_ && vars[i].binary_, yes[i].zero_ && vars[i].zero_};
            } else if (typeid(node) == typeid(NodeCollect_)) {
                for (auto& arg : args)
                    Analyze(&arg, state, width, future);
            } else if (typeid(node) == typeid(NodeAssign_) || typeid(node) == typeid(NodePays_)) {
                vars[Downcast<NodeVar_>(args[0])->index_] = typeid(node) == typeid(NodeAssign_) ? Domain(*args[1], vars) : ScalarDomain_{};
            }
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
