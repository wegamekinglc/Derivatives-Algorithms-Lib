#pragma once

#include <dal/math/aad/native.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/aad/sharedsecondorder.hpp>
#include <dal/math/aad/statistics.hpp>

#include "jitcurve.hpp"

namespace Dal::JitCases {
    constexpr std::array<std::string_view, 7> TASKS{"scalar", "vector4", "vector", "vector16", "curve", "second", "shared"};
    constexpr double FACTOR = 0.9999;
    constexpr double BIAS = 0.0002;

    inline size_t GradientWidth(std::string_view name) {
        if (name == "scalar")
            return 1;
        if (name == "vector4")
            return 4;
        if (name == "vector")
            return 8;
        return name == "vector16" ? 16 : 0;
    }

    inline void CheckGradient(const Vector_<>& output, size_t steps, size_t width) {
        const double power = std::pow(FACTOR, steps);
        const double dy = (1.0 - power) / (1.0 - FACTOR);
        const double dx = (steps + 1.0) * power + BIAS * (dy - steps * power / FACTOR) / (1.0 - FACTOR);
        REQUIRE(output.size() == 1 + 2 * width, "Wrong gradient width");
        REQUIRE(std::abs(output[0] - (FACTOR * power + BIAS * dy)) <= 1e-10, "Recurrence value mismatch");
        for (size_t i = 0; i < width; ++i) {
            const double seed = i + 1.0;
            REQUIRE(std::abs(output[2 * i + 1] / seed - dx) <= 1e-9 * dx, "Factor sensitivity mismatch");
            REQUIRE(std::abs(output[2 * i + 2] / seed - dy) <= 1e-9 * dy, "Bias sensitivity mismatch");
        }
    }

    inline Vector_<> Gradient(size_t size, size_t width) {
        const auto mode = AAD::SetNumResultsForAAD(width > 1, width);
        AAD::RecordingScope_ scope;
        AAD::Number_ x, y;
        scope.RegisterInput(x, FACTOR);
        scope.RegisterInput(y, BIAS);
        scope.StartRecording();
        AAD::Number_ z = x;
        for (size_t i = 0; i < size; ++i)
            z = z * x + y;
        scope.FinishRecording();
        Vector_<> result{AAD::Value(z)};
        scope.ClearAdjoints();
        for (size_t i = 0; i < width; ++i)
            AAD::NativeOperations_::SetSeed(z, i + 1.0, i);
        scope.Reverse();
        for (size_t i = 0; i < width; ++i) {
            result.push_back(AAD::NativeOperations_::ReadAdjoint(x, i));
            result.push_back(AAD::NativeOperations_::ReadAdjoint(y, i));
        }
        return result;
    }

    template <class T_> T_ Recurrence(const Vector_<T_>& x, size_t size) {
        T_ z = x[0];
        for (size_t i = 0; i < size; ++i)
            z = z * x[0] + x[1];
        return z;
    }

    template <class R_> Vector_<> Flatten(const R_& result, size_t* retainedBytes) {
        *retainedBytes = result.Execution().retainedTapeBytes_;
        Vector_<> output{result.Value(), result.Gradient()[0], result.Gradient()[1]};
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 2; ++j)
                output.push_back(result.HessianProducts()(i, j));
        return output;
    }

    inline Vector_<> Derivatives(std::string_view name, size_t size, size_t* retainedBytes) {
        if (const auto width = GradientWidth(name))
            return Gradient(size, width);
        Matrix_<> directions(2, 2, 0.0);
        directions(0, 0) = directions(1, 1) = 1.0;
        const auto fn = [&](const auto& x) { return Recurrence(x, size); };
        if (name == "second")
            return Flatten(AAD::EvaluateSecondOrder(fn, {0.9999, 0.0002}, directions), retainedBytes);
        REQUIRE(name == "shared", "Unknown derivative case");
        return Flatten(AAD::EvaluateSharedSecondOrder(fn, {0.9999, 0.0002}, directions), retainedBytes);
    }
} // namespace Dal::JitCases
