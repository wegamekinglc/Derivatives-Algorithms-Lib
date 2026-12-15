#include <algorithm>

#include <dal/platform/strict.hpp>

#include <dal/curve/logdfinterp.hpp>
#include <dal/utilities/algorithms.hpp>

namespace Dal {
    namespace {
        int FirstCubicKnot(const Vector_<>& yf, LogDfScheme_ scheme) {
            REQUIRE(yf.size() >= 2, "LogDfInterpolation_: need at least 2 abscissae");
            REQUIRE(IsMonotonic(yf), "LogDfInterpolation_: abscissae must be strictly increasing");
            switch (scheme.Switch()) {
            case LogDfScheme_::Value_::LOG_LINEAR:
                return -1;
            case LogDfScheme_::Value_::LOG_CUBIC_NATURAL:
                REQUIRE(yf.size() >= 3, "LogDfInterpolation_: natural cubic requires at least 3 abscissae");
                return 0;
            case LogDfScheme_::Value_::MIXED:
                REQUIRE(yf.size() >= 4, "LogDfInterpolation_: mixed interpolation requires at least 4 abscissae");
                return std::max(1, static_cast<int>(yf.size()) - 5);
            default:
                THROW(String_("LogDfInterpolation_: unknown scheme: ") + scheme.String());
            }
        }

        double SecantExcess(const Vector_<>& yf, double query) {
            return (query - yf.back()) / (yf.back() - yf[yf.size() - 2]);
        }

        double EvaluateSegment(const Vector_<>& yf, const Vector_<>& values, double query, int firstCubicKnot, const Vector_<>& curvature) {
            const auto knot = std::lower_bound(yf.begin(), yf.end(), query);
            if (knot == yf.end()) {
                const double excess = SecantExcess(yf, query);
                return -excess * values[yf.size() - 2] + (1.0 + excess) * values.back();
            }
            if (*knot == query)
                return 0.0 + values[knot - yf.begin()];
            if (knot == yf.begin() && firstCubicKnot != 0)
                return values.front();
            const int right = std::max(1, static_cast<int>(knot - yf.begin()));
            const int left = right - 1;
            const double width = yf[right] - yf[left];
            const double b = (query - yf[left]) / width;
            const double a = 1.0 - b;
            const double linear = a * values[left] + b * values[right];
            if (firstCubicKnot < 0 || left < firstCubicKnot)
                return linear;
            const int i = left - firstCubicKnot;
            return linear - a * b * ((1.0 + a) * curvature[i] + (1.0 + b) * curvature[i + 1]) * Square(width) / 6.0;
        }
    } // namespace

    LogDfInterpolation_::LogDfInterpolation_(const Vector_<>& yf, LogDfScheme_ scheme)
        : yf_(yf), linear_(yf), firstCubicKnot_(FirstCubicKnot(yf, scheme)) {
        if (firstCubicKnot_ == 0)
            cubic_ = std::make_unique<Interp::NaturalCubicWeightGeometry_>(yf_);
        else if (firstCubicKnot_ > 0)
            cubic_ = std::make_unique<Interp::NaturalCubicWeightGeometry_>(Vector_<>(yf_.begin() + firstCubicKnot_, yf_.end()));
    }

    Interp::InterpWeights_ LogDfInterpolation_::SecantExtrapolation(double yf) const {
        const int n = static_cast<int>(yf_.size());
        const double excess = SecantExcess(yf_, yf);
        return {{n - 2, -excess}, {n - 1, 1.0 + excess}};
    }

    double LogDfInterpolation_::EvaluateDouble(const Vector_<>& values, double yf) const {
        if (cubic_ && yf <= yf_.back() && (firstCubicKnot_ == 0 || yf > yf_[firstCubicKnot_]))
            return cubic_->Evaluate(values, yf, firstCubicKnot_);
        return EvaluateSegment(yf_, values, yf, -1, {});
    }

    Interp::InterpWeights_ LogDfInterpolation_::WeightsAt(double yf) const {
        if (yf > yf_.back())
            return SecantExtrapolation(yf);
        if (!cubic_ || (firstCubicKnot_ > 0 && yf <= yf_[firstCubicKnot_]))
            return linear_.At(yf);
        auto result = cubic_->At(yf);
        if (firstCubicKnot_ > 0)
            for (auto& item : result)
                item.first += firstCubicKnot_;
        return result;
    }
} // namespace Dal
