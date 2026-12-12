# Dates, Calendars, and Schedules

This note describes the date machinery in `dal-cpp/dal/time/`: the `Date_`
value type, holiday centers and business-day adjustment, date increments,
schedule generation, and day-count bases.

## Dates

`Date_` (`dal-cpp/dal/time/date.hpp`) is a value type wrapping a `uint16_t`
serial day count. The supported range is 1970-01-01 through 2149-06-05 (Excel
serials 25569 through 91103); `Date::Minimum()` and `Date::Maximum()` return
those bounds. Construction from year, month, and day checks the calendar fields
and throws `Exception_` for a date outside the supported range. A
default-constructed `Date_` is invalid (`IsValid()` returns false), as is the
result of `Date::FromExcel` for a serial outside the range. Comparisons and
`operator-` (a day difference) work directly on the serial. `AddDays`, `++`,
and `--` shift by whole days and throw when the result would leave the
supported range.

Free functions in `namespace Dal::Date` cover component access (`Year`,
`Month`, `Day`, `DayOfWeek`), month arithmetic (`AddMonths` with optional
end-of-month preservation, `EndOfMonth`), and Excel interop: `FromExcel` /
`ToExcel` convert to and from the Excel 1900 date system.
`Dal::NumericValueOf` exposes the Excel serial as a `double` for storage and
interpolation coordinates. `Date::FromString`
(`dal-cpp/dal/time/dateutils.cpp`) recognizes `mm/dd/yyyy` (two-digit years
map to 20xx) and `yyyy-mm-dd`; `Date::IsDateString` predicts whether a string
matches one of those formats.

`DateTime_` (`dal-cpp/dal/time/datetime.hpp`) pairs a `Date_` with a binary64
day fraction. Native comparison and fixing lookup preserve that fraction exactly.
The fraction must lie in `[0, 1)`; negative and non-finite values throw.
The hour/minute/second constructor requires hour in `[0, 24)` and minute and
second in `[0, 60)`. Millisecond offsets from `Date::Minimum()` must be
nonnegative and stay within the supported date range. Addition accepts only
finite positive day increments and preserves the original value if the result
would leave that range.

`DateTime::TimeString` and `ToString` display whole seconds using
`min(86399, round(86400 * fraction))`, with half seconds rounded upward. The
date stays fixed, including at `Date::Maximum()`; the last displayed time is
`23:59:59`. This uses the computed binary64 product without an epsilon, so a
fraction just below a half-second boundary still rounds downward.

`Hour` and `Minute` return the time of the last completed minute. Minute
number $m$ starts at the binary64 value of $m/1440$. For example, constructing
00:13:00 and reading the minutes returns 13. The immediately preceding
representable fraction still belongs to 00:12, even if its display rounds to
00:13:00. `MSec` truncates the product of the fraction and 86,400,000 to
whole milliseconds. None of these conversions modifies the stored fraction.

JSON archives encode every DateTime value, including values in Cell arrays and
matrices, as `{"~datetime":"dal.datetime/1","date":"2026-02-14","fraction":0.5}`.
The date must be a supported `YYYY-MM-DD`; the finite fraction is in `[0,1)`.
Round-trip decimal formatting preserves every binary64 fraction, including
subnormal values; both signs of zero write as `0`. Version, keys and types are
checked strictly. Invalid values raise `ARCHIVE_DATETIME_INVALID` with the field,
expected value and actual input description.

The reader also accepts legacy date/time strings and typed datetime Excel
serials, including integer midnight values. Numeric Cells remain numeric.
Compatibility runs from new readers to old archives; old readers cannot read
the new time objects. Precision already lost in a legacy file cannot be
recovered. Fixings archives reject duplicate times with
`ARCHIVE_FIXINGS_DUPLICATE_TIME` at the second key and reject unequal key/value
lengths. Historical fingerprint domains retain their frozen legacy time bytes;
their time precision does not increase with the archive protocol. Live
quote-risk state uses the separately versioned `/3` and `/4` exact date/fraction
encoding; historical `/1` and `/2` records cannot be used as live sources. See
[quote-risk state migration](../public-api.md#exact-quote-risk-state-and-historical-migration).

## Holiday centers and business days

Holiday data lives in process-wide named centers
(`dal-cpp/dal/time/holidaydata.hpp`). Each `HolidayCenterData_` holds a center
name, a sorted holiday list, and a sorted work-weekend list (weekend days
that count as business days). `Holidays::AddCenter` registers a center;
`Calendars_::Init` (`dal-cpp/dal/time/calendars/init.cpp`) registers the
built-in centers — `CN.SSE`, `CN.IB` (which adds work weekends), and `TARGET`
(computed over 2000-2100) — when `RegisterAll_::Init` runs at library
initialization. The bundled Chinese calendars include 2027. For that year
`CN.SSE` and `CN.IB` use the weekday closures listed in the State Council notice.
The five `CN.IB` make-up weekends follow the same notice and are marked provisional
in the [calendar data](../../dal-cpp/dal/time/calendars/china.hpp).

A `Holidays_` object (`dal-cpp/dal/time/holidays.hpp`) is built from a
space-separated list of center names and unions their calendars; the empty
string selects no holidays (`Holidays::None()`). A date is a business day
when it is a listed work weekend, or a weekday that is not a holiday in any
constituent center (`Holidays::IsBusinessDay`). `Holidays::NextBus` and
`PrevBus` roll a date to the nearest business day, and `Holidays::Adjust`
applies a `BizDayConvention_` — `Unadjusted`, `Following`,
`ModifiedFollowing`, or `Preceding`.

`CountBusDays_` counts business days in a range. Multi-center combinations
are merged once into a cached combined center; counting then handles full
weeks arithmetically and scans only the partial week at the end of the range.

## Date increments

`Date::Increment_` (`dal-cpp/dal/time/dateincrement.hpp`) is the step
interface: `FwdFrom` and `BackFrom` move a date forward or backward.
`Date::ParseIncrement` builds increments from strings:

- tenor steps such as `3M`, `10Y`, or `2W`, with step sizes from the
  `DateStepSize_` enumeration (`Y`, `M`, `W`, `BD`, `CD`);
- an optional holiday suffix after `;` (for example `5BD;CN.IB`) that rolls
  the stepped date to a business day on those calendars;
- special-day names (`IMM`, `IMM1`, `CDS`, `EOM`) that step to the next or
  previous quarterly or monthly IMM date, CDS standard maturity, or month
  end; and
- `&`-joined compounds that apply each sub-increment in sequence.

`IMM` and `CDS` roll strictly after or before the input date to March, June,
September or December: the third Wednesday for IMM, the twentieth for CDS.
An input already on the target day advances to the next or previous quarter.
`IMM1` applies the same strict rule to the third Wednesday of every month.
Forward `EOM` selects the end of the current month, including the input date
when it is already month-end. Backward `EOM` selects the previous month-end.

`Date::NBusDays` and `Date::ToIMM` are factory shortcuts for business-day
steps and IMM rolls. `IsLiborTenor` / `IsSwapTenor` classify tenor strings: a
tenor containing `Y` (or `y`) is a swap tenor; anything else is a Libor
tenor.

## Schedules and day counts

A `Schedule_` is a `Vector_<Date_>` (`dal-cpp/dal/time/schedules.hpp`).
`DateGenerate` lays out an unadjusted strip at a fixed tenor, forward from
the start or backward from the maturity (`DateGeneration_`), and
`MakeSchedule` applies holiday adjustment on top. `MakeSchedulePeriods`
returns `SchedulePeriod_` records carrying unadjusted and accrual dates,
fixing and payment dates with independent lags and calendars, a stub flag,
and a `DayBasis::Context_` for coupon-aware day counts.

Both endpoints must be valid and the start must precede the maturity.
Month and year schedules use the original start as the forward anchor and
the original maturity as the backward anchor. For example, a forward 1M
schedule from 2025-01-30 to 2025-04-30 rolls on February 28, March 30 and
April 30. A short month clips only that month's date. With `preserveEom`
enabled on the period-length overloads, a month-end anchor selects month-end
throughout. Other anchors keep their original day.

The endpoint opposite the anchor may cut a period short. Only this final
forward interval or first backward interval is a stub. A calendar-clipped
regular roll retains the full tenor for its day-count context. Stubs use
`CouponMonths` for that context, even when a few days round up to one month.

For increment handles the anchor rule applies to plain month and year steps.
Other increments, including composites and steps with a holiday center, apply
successively. Each step must move strictly toward the opposite endpoint.
For example, `0M` cannot be a frequency and a repeated `EOM` step that stalls
at month-end raises an error. For a monthly month-end schedule starting at
month-end, use a 1M period with `preserveEom` enabled.

Day-count contexts share one contiguous storage block per schedule. Each period
holds an owning alias to its context, so copying a period or context handle
preserves its lifetime after the schedule is destroyed. Retaining even one
period's context retains that schedule's complete context block.

`DayBasis_` (`dal-cpp/dal/time/daybasis.hpp`) is the extensible day-count
enumeration — `ACT_365F`, `ACT_365L`, `ACT_360`, `ACT_ACT`, `BOND` (30/360
Bond Basis), and `THIRTY_360_US` (30/360 US). Calling a basis with start and
end dates, plus an optional coupon context, returns the year fraction used for
accrual.

- `ACT_ACT` follows ISDA: each calendar year's share of the period is divided
  by that year's length. A reversed period returns the negated forward value.
- `ACT_365L` requires a `DayBasis::Context_`. With annual coupons
  (`couponMonths_ == 12`) the denominator is 366 when a 29 February falls in
  (accrual start, nominal end], and 365 otherwise. For other coupon frequencies
  the denominator is 366 when the nominal end falls in a leap year.
- `BOND` (also `30_360`, `30/360`, and `BOND_BASIS`) is the 30/360 Bond Basis,
  also called ISDA 30/360, as QuantLib's `Thirty360::BondBasis`. A start on the
  31st counts as the 30th, and an end on the 31st counts as the 30th when the
  start day, after that rule, is the 30th.
- `THIRTY_360_US` (also `30_360_US` and `30U/360`) is 30/360 US, as QuantLib's
  `Thirty360::USA`. If the start is the last day of February, it counts as the
  30th; if the end is also the last day of February, the end counts as the 30th
  too. An end on the 31st counts as the 30th when the start day, after the
  February rule, is the 30th or 31st. A start on the 31st counts as the 30th.

## Examples

No dedicated example program exercises the date machinery in isolation; the
snippet below is drawn from the public headers in `dal-cpp/dal/time/` and shows
the typical call sequence. Every symbol matches the current signatures in
`date.hpp`, `dateincrement.hpp`, `holidays.hpp`, `daybasis.hpp`,
`datetime.hpp`, and `schedules.hpp`.

```cpp
// Inline snippet drawn from the public headers in dal-cpp/dal/time/.
#include <dal/platform/platform.hpp>
#include <dal/platform/initall.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/date.hpp>
#include <dal/time/dateincrement.hpp>
#include <dal/time/datetime.hpp>
#include <dal/time/daybasis.hpp>
#include <dal/time/holidays.hpp>
#include <dal/time/schedules.hpp>

using namespace Dal;

// Inside main, initialize the process-wide calendars before using TARGET.
RegisterAll_::Init();

// Date_ wraps a serial day count; a default-constructed Date_ fails IsValid().
const Date_ today(2026, 4, 30);
Global::Dates_::SetEvaluationDate(today);
const int excelSerial = Date::ToExcel(today);
const Date_ unadjustedStart = Date::AddMonths(today, 2);   // two-month start date

// Holidays_ unions named centers; the empty string means no holidays. The
// free functions in namespace Holidays roll and adjust against a calendar.
const Holidays_ target("TARGET");
const Date_ start = Holidays::Adjust(target, unadjustedStart, BizDayConvention_("ModifiedFollowing"));
const bool isBizDay = Holidays::IsBusinessDay(target, start);

// Date::Increment_ is the step interface; ParseIncrement covers tenors ('3M',
// '10Y', '2W'), business-day counts with a calendar suffix ('5BD;CN.IB'), and
// special-day names ('IMM', 'EOM'). operator+ applies FwdFrom.
const Handle_<Date::Increment_> tenor = Date::ParseIncrement("3M");
const Date_ maturity                   = start + *tenor;

// DateTime_ pairs a Date_ with a sub-day fraction; the (hour, minute) ctor is
// used for fixing timestamps.
const DateTime_ fixingTime(start, 11, 0);

// Schedule generation and year fractions. MakeSchedule lays out an adjusted
// strip; a DayBasis_ called as a functor returns the accrual fraction.
const Schedule_ dates  = MakeSchedule(today, maturity, PeriodLength_("3M"), target);
const DayBasis_ act365("ACT_365F");
const double yearFrac = act365(dates[0], dates[1], nullptr);
```

The build-tree test binary holds the executable spec for these types — for
example `./build/Release-linux/dal-cpp/dal_cpp_tests --gtest_filter=DateTest.*`
covers construction, comparison, and month arithmetic, and `--gtest_filter=...`
also has dedicated suites for `DateIncrementTest`, `DateTimeTest`,
`DayBasisTest`, `ChinaCalendarTest`, and `HolidayDataTest`.
