#pragma once

#include <functional>
#include <memory>

#include <dal/script/node.hpp>

namespace Dal::Script::Detail {
    // A pre-order sequence of constructors. It owns only parse-time values, never a caller's nodes.
    class EventTemplate_ {
        struct Step_ {
            std::function<Expression_(const SourceOrigin_*)> make_;
            size_t arity_;
        };
        Vector_<Step_> steps_;
        size_t statements_ = 0;
        size_t bytes_ = 0;
        SourceLocation_ last_;

        template <class T_> bool Record(const Node_& node);
        template <class... T_> bool RecordOneOf(const Node_& node) { return (Record<T_>(node) || ...); }
        bool Append(const Node_& node);
        void Instantiate(size_t* next, const SourceOrigin_* origin, size_t count, Vector_<Expression_>* output) const;

    public:
        static std::shared_ptr<const EventTemplate_> Compile(const Event_& event, const SourceLocation_& last);
        Event_ Instantiate(const SourceOrigin_* origin) const;
        SourceLocation_ LastStatement(const SourceOrigin_* origin) const;
        bool hasPays_ = false;
        bool hasExercise_ = false;
    };
} // namespace Dal::Script::Detail
