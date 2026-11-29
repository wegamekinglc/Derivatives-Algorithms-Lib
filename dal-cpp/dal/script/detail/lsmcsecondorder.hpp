#pragma once

#include <cmath>

#include <dal/math/aad/forwardoverreverse.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Script::Detail {
    inline bool ValidExerciseWidth(double width) { return std::isfinite(width) && 0.5 * width > 0.0 && std::isfinite(1.0 / width); }

    template <class T_> T_ QuinticRamp(const T_& t) { return t * t * t * (10.0 + t * (-15.0 + 6.0 * t)); }

    template <class T_> T_ C2PositivePart(const T_& x, double width) {
        using AAD::Value;
        if (Value(x) <= 0.0)
            return T_(0.0);
        if (Value(x) >= width)
            return x;
        const T_ t = x / width;
        return x * t * t * (6.0 + t * (-8.0 + 3.0 * t));
    }

    template <class T_> T_ C2ExerciseRamp(const T_& value, double lower, double upper, double width) {
        using AAD::Value;
        const double x = Value(value);
        if (x <= lower)
            return T_(0.0);
        if (x >= upper)
            return T_(1.0);
        if (x <= (lower + upper) * 0.5)
            return QuinticRamp(T_((value - lower) / width));
        return 1.0 - QuinticRamp(T_((upper - value) / width));
    }

    template <class T_> T_ C2ExerciseBlend(const T_& h, const T_& continuation, const T_& hold, double width) {
        using AAD::Value;
        const double payoff = Value(h);
        const double prediction = Value(continuation);
        REQUIRE(std::isfinite(payoff) && std::isfinite(prediction), "InvalidPayoff: non-finite exercise or continuation value");
        const double gap = payoff - prediction;
        const double halfWidth = 0.5 * width;
        if (payoff <= 0.0 || gap <= -halfWidth)
            return hold;
        if (payoff >= width && gap >= halfWidth)
            return h;
        const T_ positive = C2ExerciseRamp(h, 0.0, width, width);
        const T_ decision = gap >= halfWidth ? positive : positive * C2ExerciseRamp(T_(h - continuation), -halfWidth, halfWidth, width);
        return decision * h + (1.0 - decision) * hold;
    }
} // namespace Dal::Script::Detail
