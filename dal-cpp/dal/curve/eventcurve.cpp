#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <set>

#include <dal/curve/eventcurve.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        Vector_<Date_> EventKnots(const Date_& horizon, const Vector_<ForwardLevel_>& levels, const Vector_<ForwardTurn_>& turns) {
            REQUIRE(!levels.empty(), "Expected an initial forward level");
            REQUIRE(horizon.IsValid(), "Expected a valid forward curve horizon");
            std::set<Date_> dates{horizon};
            Date_ previous;
            for (const auto& level : levels) {
                REQUIRE(level.effective_.IsValid() && previous < level.effective_ && level.effective_ < horizon,
                        "Expected increasing forward dates before the horizon at " + level.id_);
                previous = level.effective_;
                dates.insert(level.effective_);
            }
            for (const auto& turn : turns) {
                REQUIRE(levels.front().effective_ <= turn.start_ && turn.start_ < turn.end_ && turn.end_ <= horizon,
                        "Expected a nonempty turn within the curve horizon at " + turn.id_);
                dates.insert(turn.start_);
                dates.insert(turn.end_);
            }
            return Vector_<Date_>(dates.begin(), dates.end());
        }

        Vector_<String_> EventIds(const Vector_<ForwardLevel_>& levels, const Vector_<ForwardTurn_>& turns) {
            std::set<String_> ids;
            Vector_<String_> result;
            result.reserve(levels.size() + turns.size());
            const auto add = [&](const String_& id) {
                REQUIRE(id.find_first_not_of(" \t\n\r\v\f") != String_::npos, "Expected a nonblank forward parameter identifier");
                REQUIRE(ids.insert(id).second, "Duplicate forward parameter " + id);
                result.push_back(id);
            };
            for (const auto& level : levels)
                add(level.id_);
            for (const auto& turn : turns)
                add(turn.id_);
            return result;
        }
    } // namespace

    PreparedEventCurve_::PreparedEventCurve_(const Date_& horizon, const Vector_<ForwardLevel_>& levels, const Vector_<ForwardTurn_>& turns)
        : parameterIds_(EventIds(levels, turns)), knotDates_(EventKnots(horizon, levels, turns)) {
        levels_.reserve(knotDates_.size());
        turns_.reserve(turns.size());
        size_t level = 0;
        for (const auto& date : knotDates_) {
            if (level + 1 < levels.size() && levels[level + 1].effective_ == date)
                ++level;
            levels_.push_back(level);
        }
        const auto index = [&](const Date_& date) {
            return static_cast<size_t>(std::lower_bound(knotDates_.begin(), knotDates_.end(), date) - knotDates_.begin());
        };
        for (const auto& turn : turns)
            turns_.push_back({index(turn.start_), index(turn.end_)});
    }

    Vector_<> PreparedEventCurve_::IntegralWeights(const Date_& from, const Date_& to) const {
        REQUIRE(knotDates_.front() <= from && from <= to && to <= knotDates_.back(), "Expected an ordered interval within the event curve");
        const auto overlap = [&](size_t begin, size_t end) { return std::max(0, std::min(to, knotDates_[end]) - std::max(from, knotDates_[begin])); };
        Vector_<> weights(parameterIds_.size(), 0.);
        for (size_t i = 1; i < knotDates_.size(); ++i)
            weights[levels_[i - 1]] += overlap(i - 1, i);
        size_t input = weights.size() - turns_.size();
        for (const auto& turn : turns_)
            weights[input++] = overlap(turn.begin_, turn.end_);
        for (auto& w : weights)
            w /= DAYS_PER_YEAR;
        return weights;
    }

    template <class T_> Vector_<T_> PreparedEventCurve_::Forwards(const Vector_<T_>& parameters) const {
        REQUIRE(parameters.size() == parameterIds_.size(), "Expected one rate per forward level and turn");
        for (size_t i = 0; i < parameters.size(); ++i)
            REQUIRE(std::isfinite(AAD::Value(parameters[i])), "Expected a finite rate for " + parameterIds_[i]);
        Vector_<T_> result;
        result.reserve(levels_.size());
        for (const auto level : levels_)
            result.push_back(parameters[level]);
        // Add only to covered knots so expiring a turn restores the underlying level exactly.
        size_t input = parameters.size() - turns_.size();
        for (const auto& turn : turns_) {
            for (size_t i = turn.begin_; i < turn.end_; ++i)
                result[i] += parameters[input];
            ++input;
        }
        for (const auto& rate : result)
            REQUIRE(std::isfinite(AAD::Value(rate)), "Combined forward rate must be finite");
        return result;
    }

    template <class T_>
    Handle_<Tape::DiscountCurve_<T_>> PreparedEventCurve_::Build(const String_& name,
                                                                 const String_& ccy,
                                                                 const Vector_<T_>& parameters,
                                                                 const Handle_<Tape::DiscountCurve_<T_>>& base) const {
        REQUIRE(!base || base->ccy_ == Ccy_(ccy), "Expected a base curve in " + ccy);
        using Curve_ = Tape::DiscountPWC_<T_, Tape::DiscountCurve_<T_>>;
        return Handle_<Tape::DiscountCurve_<T_>>(std::make_shared<Curve_>(name, ccy, knotDates_, Forwards(parameters), base));
    }

    template Vector_<> PreparedEventCurve_::Forwards(const Vector_<>&) const;
    template Vector_<AAD::Number_> PreparedEventCurve_::Forwards(const Vector_<AAD::Number_>&) const;
    template Handle_<DiscountCurve_>
    PreparedEventCurve_::Build(const String_&, const String_&, const Vector_<>&, const Handle_<DiscountCurve_>&) const;
    template Handle_<Tape::DiscountCurve_<AAD::Number_>> PreparedEventCurve_::Build(const String_&,
                                                                                    const String_&,
                                                                                    const Vector_<AAD::Number_>&,
                                                                                    const Handle_<Tape::DiscountCurve_<AAD::Number_>>&) const;
} // namespace Dal
