#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <random>
#include <stdexcept>
#include <vector>

namespace Dal::JitStudy {
    using Inputs_ = std::array<double, 4>;
    using Result_ = std::array<double, 5>;
    constexpr Inputs_ MARKET{100.0, 0.20, 0.03, 0.01};

    struct Memory_ {
        size_t used_, reserved_, code_;
    };

    inline size_t CheckSteps(size_t steps) {
        if (steps == 0 || steps > 252)
            throw std::invalid_argument("Expected 1 to 252 fixing dates");
        return steps;
    }

    inline size_t Paths(size_t steps, const std::vector<double>& shocks) {
        if (shocks.empty() || shocks.size() % steps != 0)
            throw std::invalid_argument("Expected complete nonempty paths");
        return shocks.size() / steps;
    }

    inline std::vector<std::vector<double>> NormalBatches(size_t paths, size_t steps, size_t workers) {
        if (workers == 0 || paths == 0 || paths % workers != 0)
            throw std::invalid_argument("Expected equally sized, nonempty worker batches");
        std::mt19937_64 generator(2701);
        std::normal_distribution<double> normal;
        std::vector<std::vector<double>> result(workers);
        for (auto& batch : result) {
            batch.resize(paths / workers * steps);
            for (auto& z : batch)
                z = normal(generator);
        }
        return result;
    }

    inline std::vector<double> Normals(size_t paths, size_t steps) {
        auto batches = NormalBatches(paths, steps, 1);
        return std::move(batches.front());
    }

    template <class T_> struct Model_ {
        T_ spot_, drift_, diffusion_, discount_;
    };

    template <class T_> Model_<T_> Prepare(const std::array<T_, 4>& x, size_t steps) {
        using std::exp;
        const double dt = 1.0 / steps;
        return {x[0], (x[2] - x[3] - 0.5 * x[1] * x[1]) * dt, x[1] * std::sqrt(dt), exp(x[2] * -1.0)};
    }

    template <class T_, class Z_> T_ Payoff(const Model_<T_>& model, const Z_* z, size_t steps) {
        using std::exp;
        using std::max;
        T_ spot = model.spot_ * exp(model.drift_ + model.diffusion_ * z[0]);
        T_ sum = spot;
        for (size_t i = 1; i < steps; ++i) {
            spot = spot * exp(model.drift_ + model.diffusion_ * z[i]);
            sum = sum + spot;
        }
        const T_ intrinsic = sum * (1.0 / steps) - 100.0;
        return model.discount_ * max(intrinsic, 0.0);
    }

    inline Result_ Mean(Result_ result, size_t paths) {
        for (auto& value : result)
            value /= paths;
        return result;
    }
} // namespace Dal::JitStudy
