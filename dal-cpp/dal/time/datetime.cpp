//
// Created by Cheng Li on 2018/2/4.
//

#include <cstdio>
#include <limits>

#include <dal/platform/strict.hpp>
#include <dal/time/datetime.hpp>
#include <dal/storage/legacyidentity_internal.hpp>
#include <dal/utilities/algorithms.hpp>

namespace Dal {

    namespace {
        int CompletedMinutes(double frac) {
            // Compare against the stored minute boundary to distinguish adjacent binary64 fractions.
            const int nearest = static_cast<int>(std::round(1440 * frac));
            return frac < nearest / 1440.0 ? nearest - 1 : nearest;
        }

        String_ FormatHMS(int h, int m, int s) {
            constexpr int MAX_INT_WIDTH = std::numeric_limits<int>::digits10 + 2; // One extra digit and a sign.
            char buffer[3 * MAX_INT_WIDTH + sizeof("::")];
            std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d", h, m, s);
            return String_(buffer);
        }
    } // namespace

    DateTime_::DateTime_(const Date_& date, double frac) : date_(date), frac_(frac) {
        REQUIRE(frac_ >= 0.0 && frac_ < 1.0, "DateTime fraction must be in [0, 1)");
    }

    DateTime_::DateTime_(const Date_& date, int h, int m, int s) : date_(date) {
        REQUIRE(h >= 0 && h < 24 && m >= 0 && m < 60 && s >= 0 && s < 60, "DateTime requires hour in [0, 24), minute and second in [0, 60)");
        const auto secs = 60 * (60 * h + m) + s;
        frac_ = secs / 86400.;
    }

    DateTime_::DateTime_(long long msec) {
        REQUIRE(msec >= 0, "DateTime milliseconds must be nonnegative");
        const auto whole = msec / 86400000;
        REQUIRE(whole <= Date::Maximum() - Date::Minimum(), "DateTime milliseconds exceed the supported date range");
        frac_ = static_cast<double>(msec - 86400000 * whole) / 86400000.;
        date_ = Date::Minimum().AddDays(static_cast<int>(whole));
    }

    DateTime_& DateTime_::operator+=(double frac) {
        REQUIRE(IsValid(), "DateTime addition requires a valid date and fraction");
        REQUIRE(std::isfinite(frac) && frac > 0.0, "DateTime increment must be finite and positive");
        const double total = frac_ + frac;
        REQUIRE(total < static_cast<double>(Date::Maximum() - date_) + 1.0, "DateTime increment exceeds the supported date range");
        const auto days = static_cast<int>(std::floor(total));
        const auto date = date_.AddDays(days);
        date_ = date;
        frac_ = total - days;
        return *this;
    }

    DateTime_ DateTime_::operator+(double frac) {
        DateTime_ new_dt(date_, frac_);
        new_dt += frac;
        return new_dt;
    }

    double operator-(const DateTime_& lhs, const DateTime_& rhs) {
        return lhs.Date() - rhs.Date() + lhs.Frac() - rhs.Frac();
    }

    bool operator<(const DateTime_& lhs, const DateTime_& rhs) {
        return lhs.Date() < rhs.Date() || (lhs.Date() == rhs.Date() && lhs.Frac() < rhs.Frac());
    }

    namespace DateTime {
        int Hour(const DateTime_& dt) { return CompletedMinutes(dt.Frac()) / 60; }

        int Minute(const DateTime_& dt) { return CompletedMinutes(dt.Frac()) % 60; }

        String_ TimeString(const DateTime_& dt) {
            const int seconds = std::min(86399, static_cast<int>(std::round(86400 * dt.Frac())));
            return FormatHMS(seconds / 3600, seconds / 60 % 60, seconds % 60);
        }

        DateTime_ Minimum() { return DateTime_(Date::Minimum(), 0.); }

        long long MSec(const DateTime_& dt) {
            long long days = dt.Date() - Date::Minimum();
            return 86400000 * days + static_cast<long long>(dt.Frac() * 86400000);
        }
    } // namespace DateTime

    String_ LegacyIdentity::DateTimeString(const DateTime_& value) {
        const int h = static_cast<int>(24 * value.Frac());
        const int m = static_cast<int>(1440 * value.Frac()) % 60;
        const int s = static_cast<int>(86400 * value.Frac()) % 60;
        return Date::ToString(value.Date()) + " " + FormatHMS(h, m, s);
    }
} // namespace Dal
