#include <algorithm>

#include <dal/platform/strict.hpp>

#include <dal/curve/logdfinterp.hpp>

namespace Dal {
    namespace {
        double EvaluateLinear(const Vector_<>& yf, const Vector_<>& values, double query) {
            const auto knot = std::lower_bound(yf.begin(), yf.end(), query);
            if (knot == yf.end()) {
                const double excess = Detail::SecantExcess(yf, query);
                return -excess * values[yf.size() - 2] + (1.0 + excess) * values.back();
            }
            if (*knot == query)
                return 0.0 + values[knot - yf.begin()];
            if (knot == yf.begin())
                return values.front();
            const int right = static_cast<int>(knot - yf.begin());
            const int left = right - 1;
            const double width = yf[right] - yf[left];
            const double b = (query - yf[left]) / width;
            const double a = 1.0 - b;
            return a * values[left] + b * values[right];
        }
    } // namespace

    LogDfInterpolation_::LogDfInterpolation_(const Vector_<>& yf, LogDfScheme_ scheme)
        : yf_(yf), linear_(yf), firstCubicKnot_(Detail::FirstCubicKnot(yf, scheme)) {
        if (firstCubicKnot_ == 0)
            cubic_ = std::make_unique<Interp::NaturalCubicWeightGeometry_>(yf_);
        else if (firstCubicKnot_ > 0)
            cubic_ = std::make_unique<Interp::NaturalCubicWeightGeometry_>(Vector_<>(yf_.begin() + firstCubicKnot_, yf_.end()));
    }

    Interp::InterpWeights_ LogDfInterpolation_::SecantExtrapolation(double yf) const {
        const int n = static_cast<int>(yf_.size());
        const double excess = Detail::SecantExcess(yf_, yf);
        return {{n - 2, -excess}, {n - 1, 1.0 + excess}};
    }

    double LogDfInterpolation_::EvaluateDouble(const Vector_<>& values, double yf) const {
        if (cubic_ && yf <= yf_.back() && (firstCubicKnot_ == 0 || yf > yf_[firstCubicKnot_]))
            return cubic_->Evaluate(values, yf, firstCubicKnot_);
        return EvaluateLinear(yf_, values, yf);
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
