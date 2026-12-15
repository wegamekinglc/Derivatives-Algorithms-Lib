#pragma once

#include <memory>
#include <type_traits>

#include <dal/curve/logdfscheme.hpp>
#include <dal/math/interp/interpweights.hpp>
#include <dal/utilities/algorithms.hpp>

namespace Dal {
    namespace Detail {
        template <class T_> class PreparedLogDfInterpolation_ {
            int firstCubicKnot_;
            Vector_<> upper_;
            Vector_<T_> curvature_;

            static int FirstCubicKnot(const Vector_<>& yf, LogDfScheme_ scheme) {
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

            static double SecantExcess(const Vector_<>& yf, double query) {
                return (query - yf.back()) / (yf.back() - yf[yf.size() - 2]);
            }

            [[nodiscard]] T_ EvaluateSegment(const Vector_<>& yf, const Vector_<T_>& values, double query) const {
                const auto knot = std::lower_bound(yf.begin(), yf.end(), query);
                if (knot == yf.end()) {
                    const double excess = SecantExcess(yf, query);
                    return T_(-excess) * values[yf.size() - 2] + T_(1.0 + excess) * values.back();
                }
                if (*knot == query)
                    return T_(0.0) + values[knot - yf.begin()];
                if (knot == yf.begin() && firstCubicKnot_ != 0)
                    return values.front();
                const int right = std::max(1, static_cast<int>(knot - yf.begin()));
                const int left = right - 1;
                const double width = yf[right] - yf[left];
                const double b = (query - yf[left]) / width;
                const double a = 1.0 - b;
                T_ linear = T_(a) * values[left] + T_(b) * values[right];
                if (firstCubicKnot_ < 0 || left < firstCubicKnot_)
                    return linear;
                const int i = left - firstCubicKnot_;
                const T_ weightedCurvature = T_(1.0 + a) * curvature_[i] + T_(1.0 + b) * curvature_[i + 1];
                return linear - weightedCurvature * (a * b * width * width / 6.0);
            }

        public:
            PreparedLogDfInterpolation_(const Vector_<>& yf, LogDfScheme_ scheme) : firstCubicKnot_(FirstCubicKnot(yf, scheme)) {
                if (firstCubicKnot_ < 0)
                    return;
                const int count = static_cast<int>(yf.size()) - firstCubicKnot_;
                upper_.Resize(count);
                curvature_.Resize(count);
                for (auto& curvature : curvature_)
                    curvature = T_(0.0);
                for (int i = 1; i < count - 1; ++i) {
                    const int j = firstCubicKnot_ + i;
                    const double left = yf[j] - yf[j - 1];
                    const double right = yf[j + 1] - yf[j];
                    upper_[i] = right / (2.0 * (left + right) - left * upper_[i - 1]);
                }
            }

            void Update(const Vector_<>& yf, const Vector_<T_>& values) {
                if (firstCubicKnot_ < 0)
                    return;
                REQUIRE(yf.size() == values.size() && yf.size() == firstCubicKnot_ + curvature_.size(),
                        "Cubic update requires one value per knot");
                const int count = static_cast<int>(curvature_.size());
                for (int i = 1; i < count - 1; ++i) {
                    const int j = firstCubicKnot_ + i;
                    const double left = yf[j] - yf[j - 1];
                    const double right = yf[j + 1] - yf[j];
                    const T_ change = (values[j + 1] - values[j]) / right - (values[j] - values[j - 1]) / left;
                    curvature_[i] = (T_(6.0) * change - left * curvature_[i - 1]) / (2.0 * (left + right) - left * upper_[i - 1]);
                }
                for (int i = count - 2; i > 0; --i)
                    curvature_[i] -= upper_[i] * curvature_[i + 1];
            }

            [[nodiscard]] T_ Evaluate(const Vector_<>& yf, const Vector_<T_>& values, double query) const {
                ASSERT(yf.size() >= 2 && yf.size() == values.size(), "Log-DF query requires one value per knot");
                ASSERT(firstCubicKnot_ < 0 || yf.size() == firstCubicKnot_ + curvature_.size(), "Cubic query grid size mismatch");
                return EvaluateSegment(yf, values, query);
            }
        };
    } // namespace Detail

    class LogDfInterpolation_ {
        Vector_<> yf_;
        Interp::LinearWeightGeometry_ linear_;
        std::unique_ptr<Interp::NaturalCubicWeightGeometry_> cubic_;
        int firstCubicKnot_;

        [[nodiscard]] Interp::InterpWeights_ SecantExtrapolation(double yf) const;
        [[nodiscard]] double EvaluateDouble(const Vector_<>& values, double yf) const;

    public:
        LogDfInterpolation_(const Vector_<>& yf, LogDfScheme_ scheme);
        [[nodiscard]] Interp::InterpWeights_ WeightsAt(double yf) const;

        template <class T_> T_ Evaluate(const Vector_<T_>& values, double yf) const {
            REQUIRE(values.size() == yf_.size(), "LogDfInterpolation_: ordinate count must equal year-fraction count");
            if constexpr (std::is_same_v<T_, double>)
                return EvaluateDouble(values, yf);
            else
                return Interp::ApplyInterpWeights(values, WeightsAt(yf));
        }
    };
} // namespace Dal
