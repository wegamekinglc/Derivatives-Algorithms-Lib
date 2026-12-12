//
// Created by wegam on 2022/10/2.
//

#include <algorithm>
#include <limits>

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/time/schedules.hpp>
#include <dal/time/date.hpp>
#include <dal/math/cell.hpp>
#include <dal/math/cellutils.hpp>
#include <dal/time/holidays.hpp>
#include <dal/time/dateincrement.hpp>
#include <dal/time/dateincrement_internal.hpp>

namespace Dal {
#include <dal/auto/MG_DateGeneration_enum.inc>
#include <dal/auto/MG_BizDayConvention_enum.inc>

    namespace {
        bool IsForward(const Date_& start, const Date_& maturity, DateGeneration_ method) {
            REQUIRE(start.IsValid() && maturity.IsValid() && start < maturity, "Schedule requires valid start and end dates with start before end");
            REQUIRE(method == DateGeneration_::Value_::Forward || method == DateGeneration_::Value_::Backward, "Unknown date generation rule");
            return method == DateGeneration_::Value_::Forward;
        }

        int MonthIndex(const Date_& date) { return 12 * Date::Year(date) + Date::Month(date) - 1; }

        bool IsMonthEnd(const Date_& date) { return Date::Day(date) == Date::DaysInMonth(Date::Year(date), Date::Month(date)); }

        struct MonthSchedule_ {
            Schedule_ dates_;
            size_t stubEnd_ = 0;
        };

        Schedule_ RegularRolls(const Date_& anchor, const Date_& limit, int tenorMonths, int rollDay, bool forward) {
            const int first = MonthIndex(anchor);
            const int span = std::abs(MonthIndex(limit) - first);
            Schedule_ dates;
            dates.reserve(span / tenorMonths + 2);
            dates.push_back(anchor);
            for (int offset = tenorMonths; offset <= span; offset += tenorMonths) {
                const int index = first + (forward ? offset : -offset);
                const int year = index / 12;
                const int month = index % 12 + 1;
                const int day = std::min<int>(rollDay, Date::DaysInMonth(year, month));
                // A roll beyond the limit may also be beyond the representable date range.
                if (offset == span && (forward ? day > Date::Day(limit) : day < Date::Day(limit)))
                    break;
                dates.emplace_back(year, month, day);
            }
            return dates;
        }

        MonthSchedule_ GenerateMonths(const Date_& start, const Date_& maturity, int tenorMonths, bool forward, bool preserveEom) {
            REQUIRE(tenorMonths > 0, "Schedule tenor must be positive");
            const auto anchor = forward ? start : maturity;
            const auto limit = forward ? maturity : start;
            const int rollDay = preserveEom && IsMonthEnd(anchor) ? 31 : Date::Day(anchor);
            MonthSchedule_ result{RegularRolls(anchor, limit, tenorMonths, rollDay, forward)};
            auto& dates = result.dates_;
            if (dates.back() != limit) {
                result.stubEnd_ = forward ? dates.size() : 1;
                dates.push_back(limit);
            }
            if (!forward)
                std::reverse(dates.begin(), dates.end());
            return result;
        }

        Schedule_ IncrementRolls(const Date_& anchor, const Date_& limit, const Date::Increment_& tenor, bool forward) {
            Schedule_ dates;
            dates.push_back(anchor);
            while (dates.back() != limit) {
                const auto last = dates.back();
                const auto next = forward ? tenor.FwdFrom(last) : tenor.BackFrom(last);
                REQUIRE(next.IsValid() && (forward ? next > last : next < last), "Schedule frequency must advance toward the end date");
                dates.push_back(forward ? std::min(next, limit) : std::max(next, limit));
            }
            return dates;
        }

        Schedule_ AdjustSchedule(Schedule_ dates, const Holidays_& holidays, BizDayConvention_ convention) {
            if (convention == BizDayConvention_::Value_::Unadjusted)
                return dates;
            for (auto& date : dates)
                date = Holidays::Adjust(holidays, date, convention);
            return Unique(dates);
        }

        Date_ ApplyLag(const Date_& date, int lag, const Holidays_& hols, bool forward) {
            if (lag == 0)
                return date;
            REQUIRE(lag != std::numeric_limits<int>::min(), "Schedule lag exceeds the supported range");
            const int steps = std::abs(lag);
            const bool moveForward = lag > 0 ? forward : !forward;
            return moveForward ? Date::NBusDays(steps, hols)->FwdFrom(date) : Date::NBusDays(steps, hols)->BackFrom(date);
        }
    } // namespace

    int CouponMonths(const Date_& start, const Date_& maturity) {
        int months = MonthIndex(maturity) - MonthIndex(start);
        if (Date::Day(maturity) < Date::Day(start) && !(IsMonthEnd(start) && IsMonthEnd(maturity)))
            --months;
        return std::max(months, 1);
    }

    Schedule_ DateGenerate(const Date_& start,
                           const Date_& maturity,
                           const Handle_<Date::Increment_>& tenor, DateGeneration_ method) {
        const bool forward = IsForward(start, maturity, method);
        REQUIRE(tenor, "Schedule requires a frequency");
        const auto step = Date::FixedScheduleStep(*tenor);
        if (step.months_ > 0)
            return GenerateMonths(start, maturity, step.months_, forward, false).dates_;
        const auto anchor = forward ? start : maturity;
        const auto limit = forward ? maturity : start;
        Schedule_ dates;
        if (step.days_ > 0) {
            const int span = maturity - start;
            dates.reserve(span / step.days_ + 2);
            for (int offset = 0; offset < span; offset += step.days_)
                dates.push_back(anchor.AddDays(forward ? offset : -offset));
            dates.push_back(limit);
        } else
            dates = IncrementRolls(anchor, limit, *tenor, forward);
        if (!forward)
            std::reverse(dates.begin(), dates.end());
        return dates;
    }

    Schedule_ MakeSchedule(const Date_& start,
                           const Cell_& maturity,
                           const Holidays_& hols,
                           const Handle_<Date::Increment_>& tenor,
                           DateGeneration_ method,
                           BizDayConvention_ convention) {
        REQUIRE(Cell::TypeCheck_<Date_>()(maturity), "currently `end` must be a date");
        return AdjustSchedule(DateGenerate(start, Cell::ToDate(maturity), tenor, method), hols, convention);
    }

    Schedule_ MakeSchedule(const Date_& start,
                           const Date_& maturity,
                           const PeriodLength_& tenor,
                           const Holidays_& hols,
                           DateGeneration_ method,
                           BizDayConvention_ convention,
                           bool preserveEom) {
        const bool forward = IsForward(start, maturity, method);
        return AdjustSchedule(GenerateMonths(start, maturity, tenor.Months(), forward, preserveEom).dates_, hols, convention);
    }

    Vector_<SchedulePeriod_> MakeSchedulePeriods(const Date_& start,
                                                 const Date_& maturity,
                                                 const PeriodLength_& tenor,
                                                 const Holidays_& accrualHolidays,
                                                 int fixingLag,
                                                 const Holidays_& fixingHolidays,
                                                 int paymentLag,
                                                 const Holidays_& paymentHolidays,
                                                 DateGeneration_ method,
                                                 BizDayConvention_ accrualConvention,
                                                 BizDayConvention_ paymentConvention,
                                                 bool preserveEom) {
        const int tenorMonths = tenor.Months();
        const auto schedule = GenerateMonths(start, maturity, tenorMonths, IsForward(start, maturity, method), preserveEom);
        const auto& unadjusted = schedule.dates_;
        REQUIRE(unadjusted.size() >= 2, "Schedule periods require at least one accrual interval");

        Vector_<SchedulePeriod_> retVal;
        retVal.reserve(unadjusted.size() - 1);
        const auto contexts = std::make_shared<std::vector<DayBasis::Context_>>();
        contexts->reserve(unadjusted.size() - 1);
        for (size_t i = 1; i < unadjusted.size(); ++i) {
            SchedulePeriod_ period;
            period.unadjustedStart_ = unadjusted[i - 1];
            period.unadjustedEnd_ = unadjusted[i];
            period.accrualStart_ = Holidays::Adjust(accrualHolidays, period.unadjustedStart_, accrualConvention);
            period.accrualEnd_ = Holidays::Adjust(accrualHolidays, period.unadjustedEnd_, accrualConvention);
            period.fixingDate_ = ApplyLag(period.accrualStart_, fixingLag, fixingHolidays, false);
            period.paymentDate_ = Holidays::Adjust(paymentHolidays,
                                                   ApplyLag(period.accrualEnd_, paymentLag, paymentHolidays, true),
                                                   paymentConvention);
            period.isStub_ = i == schedule.stubEnd_;
            const int couponMonths = period.isStub_ ? CouponMonths(period.unadjustedStart_, period.unadjustedEnd_) : tenorMonths;
            contexts->emplace_back(i + 1 == unadjusted.size(), period.unadjustedStart_, period.unadjustedEnd_, couponMonths);
            period.dayCountContext_ = Handle_<DayBasis::Context_>(std::shared_ptr<const DayBasis::Context_>(contexts, &contexts->back()));
            retVal.push_back(period);
        }
        return retVal;
    }
} // namespace Dal
