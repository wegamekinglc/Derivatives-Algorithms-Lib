#include <type_traits>
#include <typeinfo>

#include <dal/platform/platform.hpp>
#include <dal/script/detail/eventtemplate.hpp>
#include <dal/script/detail/nodearena.hpp>
#include <dal/script/visitor/all.hpp>

namespace Dal::Script::Detail {
    namespace {
        SourceLocation_ Rebind(SourceLocation_ source, const SourceOrigin_* origin) {
            source.row_ = origin ? origin->row_ : 0;
            source.eventDate_ = origin ? std::optional<Date_>(origin->eventDate_) : std::nullopt;
            return source;
        }

        auto Constructor(const NodeConst_& node) {
            return [value = node.constVal_](const SourceOrigin_*) { return MakeNode<NodeConst_>(value); };
        }

        auto Constructor(const NodeVar_& node) {
            return [name = node.name_](const SourceOrigin_*) { return MakeNode<NodeVar_>(name); };
        }

        auto Constructor(const NodeConstVar_& node) {
            return [name = node.name_, value = node.constVal_](const SourceOrigin_*) { return MakeNode<NodeConstVar_>(name, value); };
        }

        auto Constructor(const NodeIf_& node) {
            return [firstElse = node.firstElse_](const SourceOrigin_*) {
                auto result = MakeNode<NodeIf_>();
                result->firstElse_ = firstElse;
                return result;
            };
        }

        auto Constructor(const NodeVectorEntry_& node) {
            return [name = node.name_, entry = node.entry_, source = node.source_](const SourceOrigin_* origin) {
                return MakeNode<NodeVectorEntry_>(name, entry, Rebind(source, origin));
            };
        }

        auto Constructor(const NodeVectorReduce_& node) {
            return [name = node.name_, kind = node.kind_, source = node.source_](const SourceOrigin_* origin) {
                return MakeNode<NodeVectorReduce_>(name, kind, Rebind(source, origin));
            };
        }

        auto Constructor(const NodeVectorAppend_& node) {
            return [name = node.name_, source = node.source_](const SourceOrigin_* origin) {
                return MakeNode<NodeVectorAppend_>(name, Rebind(source, origin));
            };
        }

        auto Constructor(const NodeExercise_& node) {
            return [eps = node.eps_, source = node.source_](const SourceOrigin_* origin) {
                auto result = MakeNode<NodeExercise_>();
                result->source_ = Rebind(source, origin);
                result->eps_ = eps;
                return result;
            };
        }

        template <class T_> auto Constructor(const T_& node) {
            if constexpr (std::is_base_of_v<CompNode_, T_>) {
                return [eps = node.eps_](const SourceOrigin_*) {
                    auto result = MakeNode<T_>();
                    result->eps_ = eps;
                    return result;
                };
            } else if constexpr (std::is_same_v<T_, NodeSpot_> || std::is_same_v<T_, NodeAssign_> || std::is_same_v<T_, NodePays_>) {
                return [source = node.source_](const SourceOrigin_* origin) {
                    auto result = MakeNode<T_>();
                    result->source_ = Rebind(source, origin);
                    return result;
                };
            } else {
                return [](const SourceOrigin_*) { return MakeNode<T_>(); };
            }
        }
    } // namespace

    template <class T_> bool EventTemplate_::Record(const Node_& node) {
        if (typeid(node) != typeid(T_))
            return false;
        const auto& typed = static_cast<const T_&>(node);
        if constexpr (std::is_same_v<T_, NodePays_>) {
            if (typed.paymentDate_)
                return false;
            hasPays_ = true;
        }
        if constexpr (std::is_same_v<T_, NodeExercise_>)
            hasExercise_ = true;
        steps_.push_back({Constructor(typed), node.arguments_.size()});
        bytes_ += NodeArena_::Storage(sizeof(T_));
        return true;
    }

    bool EventTemplate_::Append(const Node_& node) {
        // FIX resolution, payment lags and FOR budgets need the normal parser path.
        constexpr size_t MAX_NODES = 128;
        if (steps_.size() >= MAX_NODES)
            return false;
        const bool supported =
            RecordOneOf<NodeVar_, NodeConst_, NodeSpot_, NodeConstVar_, NodeAssign_, NodePays_, NodeIf_, NodeSub_, NodeAdd_, NodeMulti_, NodeDiv_,
                        NodePow_, NodeMax_, NodeMin_, NodeUPlus_, NodeUMinus_, NodeLog_, NodeSqrt_, NodeExp_, NodeEqual_, NodeSup_, NodeSupEqual_,
                        NodeAnd_, NodeOr_, NodeNot_, NodeExercise_, NodeVectorAssign_, NodeVectorEntry_, NodeVectorAppend_, NodeVectorReduce_>(node);
        if (!supported)
            return false;
        for (const auto& child : node.arguments_)
            if (!Append(*child))
                return false;
        return true;
    }

    std::shared_ptr<const EventTemplate_> EventTemplate_::Compile(const Event_& event, const SourceLocation_& last) {
        if (event.empty())
            return {};
        auto result = std::make_shared<EventTemplate_>();
        result->steps_.reserve(8);
        for (const auto& statement : event)
            if (!result->Append(*statement))
                return {};
        result->last_ = last;
        result->statements_ = event.size();
        return result;
    }

    Expression_ EventTemplate_::Instantiate(size_t* next, const SourceOrigin_* origin) const {
        const auto& step = steps_[(*next)++];
        auto result = step.make_(origin);
        if (step.arity_) {
            result->arguments_.Resize(step.arity_);
            for (auto& argument : result->arguments_)
                argument = Instantiate(next, origin);
        }
        return result;
    }

    Event_ EventTemplate_::Instantiate(const SourceOrigin_* origin) const {
        NodeArena_ arena(bytes_);
        Event_ result;
        result.reserve(statements_);
        size_t next = 0;
        for (size_t i = 0; i < statements_; ++i)
            result.push_back(Instantiate(&next, origin));
        return result;
    }

    SourceLocation_ EventTemplate_::LastStatement(const SourceOrigin_* origin) const { return Rebind(last_, origin); }
} // namespace Dal::Script::Detail
