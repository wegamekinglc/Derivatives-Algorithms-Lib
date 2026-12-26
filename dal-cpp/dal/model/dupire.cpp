//
// Created by wegam on 2022/12/4.
//

#include <limits>

#include <dal/model/dupire.hpp>
#include <dal/platform/platform.hpp>

namespace Dal {
    namespace {
        double EvalBilinearExact(const Matrix_<>& grid, const AAD::Detail::DupireAxisBracket_& rb, const AAD::Detail::DupireAxisBracket_& cb) {
            const double lo = cb.lo_ == cb.hi_ ? grid(rb.lo_, cb.lo_) : grid(rb.lo_, cb.lo_) + cb.w_ * (grid(rb.lo_, cb.hi_) - grid(rb.lo_, cb.lo_));
            if (rb.lo_ == rb.hi_)
                return lo;
            const double hi = cb.lo_ == cb.hi_ ? grid(rb.hi_, cb.lo_) : grid(rb.hi_, cb.lo_) + cb.w_ * (grid(rb.hi_, cb.hi_) - grid(rb.hi_, cb.lo_));
            return lo + (hi - lo) * rb.w_;
        }

        double ExactCallAt(double forward, double discount, double strike, double sigma, double sqrtT) {
            return discount * Distribution::BlackOpt<double>(forward, sigma * sqrtT, strike, OptionType_("CALL"));
        }

        std::array<double, 5> ValidateStencilVols(const AAD::Detail::DupireExactStencil_& s, const Matrix_<>& spreads) {
            const std::array<double, 5> sigmas{s.baseVols_[0] + EvalBilinearExact(spreads, s.rb0_, s.cb0_),
                                               s.baseVols_[1] + EvalBilinearExact(spreads, s.rb0_, s.cb1_),
                                               s.baseVols_[2] + EvalBilinearExact(spreads, s.rb0_, s.cb2_),
                                               s.baseVols_[3] + EvalBilinearExact(spreads, s.rbM_, s.cb0_),
                                               s.baseVols_[4] + EvalBilinearExact(spreads, s.rbP_, s.cb0_)};
            for (double sigma : sigmas)
                REQUIRE(std::isfinite(sigma) && sigma > 0.0, "InvalidDupireQuote: bumped implied volatility must be finite and positive");
            return sigmas;
        }
    } // namespace

    void AAD::Detail::CalibrateDupireRows(const IVS_& ivs, const Vector_<>& spots, const Vector_<>& times,
                                          const RiskView_<double>& riskView, Matrix_<>* rows) {
        CalibrateDupireRows<double>(ivs, spots, times, riskView, rows);
    }

    double AAD::Detail::EvaluateDupireExactNode(const DupireExactStencil_& s, const Matrix_<>& spreads) {
        const auto sigmas = ValidateStencilVols(s, spreads);
        const std::array<double, 5> calls{ExactCallAt(s.f0_, s.df0_, s.k_, sigmas[0], s.sqrtT0_),
                                          ExactCallAt(s.f1_, s.df1_, s.k_, sigmas[1], s.sqrtT1_),
                                          ExactCallAt(s.f2_, s.df2_, s.k_, sigmas[2], s.sqrtT2_),
                                          ExactCallAt(s.f0_, s.df0_, s.kMinus_, sigmas[3], s.sqrtT0_),
                                          ExactCallAt(s.f0_, s.df0_, s.kPlus_, sigmas[4], s.sqrtT0_)};
        for (double call : calls)
            REQUIRE(std::isfinite(call), "InvalidDupireCalibration: non-finite stencil call");
        const double dt = 1e-4 * s.t_, ds = 1e-4 * s.k_;
        const double centered = calls[3] + calls[4] - 2.0 * calls[0];
        const double scale = std::abs(calls[3]) + std::abs(calls[4]) + 2.0 * std::abs(calls[0]);
        REQUIRE(centered > 8.0 * std::numeric_limits<double>::epsilon() * scale,
                "InvalidDupireCalibration: discrete call curvature is nonpositive or numerically unresolved");
        const double curvature = centered / ds / ds;
        const double ct = (calls[2] - calls[1]) * 0.5 / dt;
        const double ck = (calls[4] - calls[3]) * 0.5 / ds;
        const double variance = 2.0 * (ct + s.div_ * calls[0] + (s.rate_ - s.div_) * s.k_ * ck) / curvature;
        REQUIRE(std::isfinite(curvature) && std::isfinite(ct) && std::isfinite(ck) && std::isfinite(variance) && variance > 0.0,
                "InvalidDupireCalibration: local variance is nonpositive or non-finite");
        return Dal::sqrt(variance) / s.k_;
    }

    Handle_<LocalVolSurfaceData_> CalibrateDupireLocalVolSurface(const String_& name,
                                                                 const AAD::IVS_& ivs,
                                                                 const Vector_<>& inclusionSpots,
                                                                 double maxSpotSpacing,
                                                                 const Vector_<>& inclusionTimes,
                                                                 double maxTimeSpacing) {
        const auto calibrated = AAD::DupireCalib<double>(ivs, inclusionSpots, maxSpotSpacing, inclusionTimes, maxTimeSpacing);
        return Handle_<LocalVolSurfaceData_>(new LocalVolSurfaceData_(name, calibrated.spots_, calibrated.times_, calibrated.lVols_));
    }
} // namespace Dal
