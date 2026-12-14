//
// Created by wegam on 2022/9/11.
//

#pragma once

#include <type_traits>

#include <dal/math/operators.hpp>
#include <dal/math/distribution/black.hpp>

namespace Dal::AAD {

    template <class T_>
    T_ BlackScholes(const T_& spot, const T_& strike, const T_& vol, const T_& mat) {
        T_ std = vol * Dal::sqrt(mat);
        return Distribution::BlackOpt(spot, std, strike, OptionType_("CALL"));
    }

    double BlackScholesIVol(double spot, double strike, double prem, double mat);

    //  Merton, templated
    template <class T_>
    T_ Merton(const T_& spot,
              const T_& strike,
              const T_& vol,
              const T_& mat,
              const T_& intens,
              const T_& meanJmp,
              const T_& stdJmp) {
        const T_ varJmp = stdJmp * stdJmp;
        const T_ mv2 = meanJmp + 0.5 * varJmp;
        const T_ comp = intens * (Dal::exp(mv2) - 1);
        const T_ var = vol * vol;
        const T_ intensT = intens * mat;
        const double lambda = Value(intensT);
        REQUIRE(std::isfinite(lambda) && lambda >= 0.0 && lambda <= 700.0,
                "Merton jump intensity and maturity product must be finite and within [0, 700]");
        const double cutoff = std::max(10.0, std::ceil(lambda + 10.0 * std::sqrt(lambda) + 20.0));
        REQUIRE(std::isfinite(cutoff) && cutoff <= 4096.0, "Merton jump sum exceeds its supported term limit");
        const size_t cut = static_cast<size_t>(cutoff);
        T_ prob = Dal::exp(-intensT);
        T_ result = 0.0;
        for (size_t n = 0; n < cut; ++n) {
            if constexpr (std::is_same_v<T_, double>) {
                if (prob == 0.0)
                    break;
            }
            const T_ s = spot * Dal::exp(n * mv2 - comp * mat);
            const T_ v = Dal::sqrt(var + n * varJmp / mat);
            result += prob * BlackScholes<T_>(s, strike, v, mat);
            if (n + 1 < cut)
                prob *= intensT / static_cast<double>(n + 1);
        }
        return result;
    }

    template <class T_>
    T_ Bachelier(const T_& spot, const T_& strike, const T_& vol, const T_& mat) {
        T_ std = vol * Dal::sqrt(mat);
        return Distribution::BachelierOpt(spot, std, strike, OptionType_("CALL"));
    }

    double BachelierIVol(double spot, double strike, double prem, double mat);
} // namespace Dal::AAD
