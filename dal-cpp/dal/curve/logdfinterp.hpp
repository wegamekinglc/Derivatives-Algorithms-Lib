#pragma once

#include <memory>
#include <type_traits>

#include <dal/curve/logdfscheme.hpp>
#include <dal/math/interp/interpweights.hpp>

namespace Dal {
    namespace Detail {
        class PreparedLogDfInterpolation_ {
            int firstCubicKnot_;
            Vector_<> upper_;
            Vector_<> curvature_;

        public:
            PreparedLogDfInterpolation_(const Vector_<>& yf, LogDfScheme_ scheme);
            void Update(const Vector_<>& yf, const Vector_<>& values);
            [[nodiscard]] double Evaluate(const Vector_<>& yf, const Vector_<>& values, double query) const;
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
