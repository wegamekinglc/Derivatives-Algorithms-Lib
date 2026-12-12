//
// Created by wegam on 2024/8/11.
//

#include <set>

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/script/event/schedule.hpp>
#include <dal/time/dateutils.hpp>
#include <dal/time/schedules.hpp>
#include <dal/time/dateincrement.hpp>
#include <dal/time/holidays.hpp>
#include <dal/math/cell.hpp>

namespace Dal {
    Vector_<std::tuple<Date_, Date_, Date_>> ParseSchedule(const Vector_<String_>& tokens) try {
        Date_ start;
        Date_ end;
        Handle_<Date::Increment_> tenor;
        Holidays_ holidays("");
        BizDayConvention_ convention("Unadjusted");
        bool fixAtEnd = true;
        std::set<String_> seen;
        for (size_t i = 0; i < tokens.size();) {
            const auto& field = tokens[i++];
            REQUIRE2(seen.insert(field).second, "Duplicate schedule field " + field, ScriptError_);
            REQUIRE2(tokens.size() - i >= 2 && tokens[i] == ":", "Expected colon and value for schedule field " + field, ScriptError_);
            ++i;
            if (field == "START" || field == "END") {
                REQUIRE2(tokens.size() - i >= 5, "Incomplete schedule date for " + field, ScriptError_);
                const auto date = Date::FromString(tokens[i] + tokens[i + 1] + tokens[i + 2] + tokens[i + 3] + tokens[i + 4]);
                if (field == "START")
                    start = date;
                else
                    end = date;
                i += 5;
                continue;
            }
            const auto& value = tokens[i++];
            if (field == "FREQ")
                tenor = Date::ParseIncrement(value);
            else if (field == "CALENDAR")
                holidays = Holidays_(value);
            else if (field == "BIZRULE")
                convention = BizDayConvention_(value);
            else if (field == "FIXING") {
                REQUIRE2(value == "BEGIN" || value == "END", "Schedule FIXING must be BEGIN or END", ScriptError_);
                fixAtEnd = value == "END";
            } else
                THROW2("Unknown schedule field " + field, ScriptError_);
        }

        REQUIRE2(start.IsValid() && end.IsValid() && tenor, "Schedule requires START, END and FREQ", ScriptError_);
        const auto schedule = MakeSchedule(start, Cell_(end), holidays, tenor, DateGeneration_("Forward"), convention);
        REQUIRE2(schedule.size() >= 2, "Schedule requires at least one adjusted interval", ScriptError_);
        Vector_<std::tuple<Date_, Date_, Date_>> result;
        result.reserve(schedule.size() - 1);
        for (size_t k = 1; k < schedule.size(); ++k)
            result.emplace_back(schedule[k - 1], schedule[k], schedule[fixAtEnd ? k : k - 1]);
        return result;
    } catch (const ScriptError_&) {
        throw;
    } catch (const Exception_& error) {
        THROW2(error.what(), ScriptError_);
    } catch (const std::out_of_range&) {
        THROW2("Schedule value is out of range", ScriptError_);
    }
} // namespace Dal
