#pragma once

#include <dal/script/settings.hpp>

namespace Dal::Script::Detail {
    inline bool IsHistorical(const Date_& fixingDate, const Date_& evaluationDate, const ScriptValuationSettings_& settings) {
        return fixingDate < evaluationDate ||
               (fixingDate == evaluationDate && settings.todayFixingPolicy_ == TodayFixingPolicy_::Value_::REQUIREHISTORICAL);
    }
} // namespace Dal::Script::Detail
