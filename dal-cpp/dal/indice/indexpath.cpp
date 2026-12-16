//
// Created by wegam on 2023/6/4.
//

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/indice/indexpath.hpp>
#include <dal/utilities/exceptions.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Dal {

    namespace {
        void ValidateWindow(const DateTime_& from, const DateTime_& to, double step) {
            REQUIRE(from.IsValid() && to.IsValid() && from < to, "Historical monitoring needs a nonempty date range");
            REQUIRE(std::isfinite(step) && step > 0.0, "Monitoring interval must be finite and positive");
        }

        // Anchor offsets at the first observation and preserve the exact time for whole-day steps.
        bool Advance(const DateTime_& from, const DateTime_& to, double offset, DateTime_* current) {
            const int days = to.Date() - from.Date();
            if (offset >= days + 1)
                return false;
            int whole = static_cast<int>(offset);
            double fraction = from.Frac() + (offset - whole);
            if (fraction >= 1.0) {
                ++whole;
                fraction -= 1.0;
            }
            if (whole > days || (whole == days && fraction >= to.Frac()))
                return false;
            const DateTime_ next(from.Date().AddDays(whole), fraction);
            REQUIRE(*current < next, "Monitoring interval does not advance the fixing time");
            *current = next;
            return true;
        }

        template <class Visit_>
        void VisitFixings(const std::map<DateTime_, double>& fixings, const DateTime_& from, const DateTime_& to, double step, const Visit_& visit) {
            ValidateWindow(from, to, step);
            auto fixing = fixings.lower_bound(from);
            auto current = from;
            for (size_t i = 1;; ++i) {
                REQUIRE(fixing != fixings.end() && fixing->first == current, "No fixing exists for " + DateTime::ToString(current));
                REQUIRE(std::isfinite(fixing->second), "Nonfinite historical fixing at " + DateTime::ToString(current));
                visit(fixing->second);

                if (!Advance(from, to, i * step, &current))
                    return;
                ++fixing;
                if (fixing != fixings.end() && fixing->first < current)
                    fixing = fixings.lower_bound(current);
            }
        }

        double InRange(double fixed, const std::pair<double, double>& range, double width) {
            if (fixed >= range.first && fixed <= range.second)
                return 1.0;
            if (fixed >= range.first - width && fixed < range.first)
                return 1.0 - (range.first - fixed) / width;
            if (fixed <= range.second + width && fixed > range.second)
                return 1.0 - (fixed - range.second) / width;
            return 0.0;
        }
    } // namespace

    double IndexPath_::Extremum(bool, const DateTime_&, const DateTime_&, double, const std::pair<double, double>&) const {
        THROW("This index path does not provide an extremum");
    }

    double IndexPathHistorical_::Expectation(const DateTime_& t, const std::pair<double, double>& lh) const {
        auto pfix = fixings_.find(t);
        REQUIRE(pfix != fixings_.end(), "No fixing exists for " + DateTime::ToString(t));
        return std::max(lh.first, std::min(lh.second, pfix->second));
    }

    double IndexPathHistorical_::FixInRangeProb(const DateTime_& fixingTime,
                                                const std::pair<double, double>& range,
                                                double ramp_width) const {
        const auto pfix = fixings_.lower_bound(fixingTime);
        REQUIRE(pfix != fixings_.end() && pfix->first == fixingTime, "No fixing exists for " + DateTime::ToString(fixingTime));
        return InRange(pfix->second, range, ramp_width);
    }

    double IndexPathHistorical_::AllInRangeProb(const DateTime_& from,
                                                const DateTime_& to,
                                                const std::pair<double, double>& range,
                                                double monitoring_interval,
                                                double ramp_sigma) const {
        double prob = 1.0;
        VisitFixings(fixings_, from, to, monitoring_interval, [&](double fixed) { prob *= InRange(fixed, range, ramp_sigma); });
        return prob;
    }

    double IndexPathHistorical_::Extremum(bool maximum,
                                          const DateTime_& from,
                                          const DateTime_& to,
                                          double monitoring_interval,
                                          const std::pair<double, double>& collar) const {
        REQUIRE(collar.first <= collar.second, "Invalid extremum collar");
        double result = maximum ? std::numeric_limits<double>::lowest() : std::numeric_limits<double>::max();
        VisitFixings(fixings_, from, to, monitoring_interval, [&](double fixed) {
            result = maximum ? std::max(result, fixed) : std::min(result, fixed);
        });
        return std::clamp(result, collar.first, collar.second);
    }

} // namespace Dal
