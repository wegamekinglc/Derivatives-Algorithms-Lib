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
    namespace {
        struct ScheduleFields_ {
            Date_ start_, end_;
            Handle_<Date::Increment_> tenor_;
            Holidays_ holidays_{""};
            BizDayConvention_ convention_{"Unadjusted"};
            bool fixAtEnd_ = true;

            void SetOption(const String_& field, const String_& value) {
                if (field == "FREQ")
                    tenor_ = Date::ParseIncrement(value);
                else if (field == "CALENDAR")
                    holidays_ = Holidays_(value);
                else if (field == "BIZRULE")
                    convention_ = BizDayConvention_(value);
                else if (field == "FIXING") {
                    REQUIRE2(value == "BEGIN" || value == "END", "Schedule FIXING must be BEGIN or END", ScriptError_);
                    fixAtEnd_ = value == "END";
                } else
                    THROW2("Unknown schedule field " + field, ScriptError_);
            }
        };

        ScheduleFields_ ReadScheduleFields(const Vector_<String_>& tokens) {
            ScheduleFields_ fields;
            std::set<String_> seen;
            for (size_t i = 0; i < tokens.size();) {
                const auto& field = tokens[i++];
                REQUIRE2(seen.insert(field).second, "Duplicate schedule field " + field, ScriptError_);
                REQUIRE2(tokens.size() - i >= 2 && tokens[i] == ":", "Expected colon and value for schedule field " + field, ScriptError_);
                ++i;
                if (field == "START" || field == "END") {
                    REQUIRE2(tokens.size() - i >= 5, "Incomplete schedule date for " + field, ScriptError_);
                    auto& date = field == "START" ? fields.start_ : fields.end_;
                    date = Date::FromString(tokens[i] + tokens[i + 1] + tokens[i + 2] + tokens[i + 3] + tokens[i + 4]);
                    i += 5;
                } else
                    fields.SetOption(field, tokens[i++]);
            }
            return fields;
        }
    } // namespace

    Vector_<std::tuple<Date_, Date_, Date_>> ParseSchedule(const Vector_<String_>& tokens) try {
        const auto fields = ReadScheduleFields(tokens);
        REQUIRE2(fields.start_.IsValid() && fields.end_.IsValid() && fields.tenor_, "Schedule requires START, END and FREQ", ScriptError_);
        const auto schedule =
            MakeSchedule(fields.start_, Cell_(fields.end_), fields.holidays_, fields.tenor_, DateGeneration_("Forward"), fields.convention_);
        REQUIRE2(schedule.size() >= 2, "Schedule requires at least one adjusted interval", ScriptError_);
        Vector_<std::tuple<Date_, Date_, Date_>> result;
        result.reserve(schedule.size() - 1);
        for (size_t k = 1; k < schedule.size(); ++k)
            result.emplace_back(schedule[k - 1], schedule[k], schedule[fields.fixAtEnd_ ? k : k - 1]);
        return result;
    } catch (const ScriptError_&) {
        throw;
    } catch (const Exception_& error) {
        THROW2(error.what(), ScriptError_);
    } catch (const std::out_of_range&) {
        THROW2("Schedule value is out of range", ScriptError_);
    }
} // namespace Dal
