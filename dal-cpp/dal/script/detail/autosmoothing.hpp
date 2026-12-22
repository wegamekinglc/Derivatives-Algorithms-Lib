#pragma once

#include <dal/script/nodebase.hpp>

namespace Dal::Script::Detail {
    void PrepareAutoSmoothing(Vector_<Event_>* past, Vector_<Event_>* future, size_t variableCount, double width);
}
