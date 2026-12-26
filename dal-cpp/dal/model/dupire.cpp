//
// Created by wegam on 2022/12/4.
//

#include <limits>

#include <dal/model/dupire.hpp>
#include <dal/platform/platform.hpp>

#if defined(_MSC_VER)
#define DAL_DUPIRE_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define DAL_DUPIRE_NOINLINE __attribute__((noinline))
#else
#define DAL_DUPIRE_NOINLINE
#endif

namespace Dal {
    namespace {
        struct AxisBracket_ {
            int lo_ = 0;
            int hi_ = 0;
            double w_ = 0.0;
        };

        struct MaturityEval_ {
            double t_, dt_, t1_, t2_;
            double f0_, df0_, sqrtT0_;
            double f1_, df1_, sqrtT1_;
            double f2_, df2_, sqrtT2_;
            AxisBracket_ cb0_, cb1_, cb2_;
        };

        struct StrikeEval_ {
            double k_, ds_, kMinus_, kPlus_;
            AxisBracket_ rb0_, rbM_, rbP_;
        };

        struct NodeMetrics_ {
            std::array<double, 5> calls_;
            double centered_;
            double curvature_;
            double ct_;
            double ck_;
            double variance_;
            double localVol_;
        };

        AxisBracket_ TimeBracket(const Vector_<>& mats, double t) {
            const auto upper = LowerBound(mats, t);
            if (upper == mats.end()) {
                const int last = static_cast<int>(mats.size()) - 1;
                return {last, last, 0.0};
            }
            const int col = static_cast<int>(upper - mats.begin());
            if (col == 0 || IsZero(t - *upper))
                return {col, col, 0.0};
            return {col - 1, col, (t - mats[col - 1]) / (mats[col] - mats[col - 1])};
        }

        AxisBracket_ StrikeBracket(const Vector_<>& strikes, double k) {
            const int row = static_cast<int>(UpperBound(strikes, k) - strikes.begin());
            if (row == 0)
                return {0, 0, 0.0};
            if (row == static_cast<int>(strikes.size()))
                return {row - 1, row - 1, 0.0};
            return {row - 1, row, (k - strikes[row - 1]) / (strikes[row] - strikes[row - 1])};
        }

        double EvalRowLerp(const Matrix_<>& grid, int row, const AxisBracket_& cb) {
            const double left = grid(row, cb.lo_);
            return cb.lo_ == cb.hi_ ? left : left + cb.w_ * (grid(row, cb.hi_) - left);
        }

        double EvalBilinearExact(const Matrix_<>& grid, const AxisBracket_& rb, const AxisBracket_& cb) {
            const double lo = EvalRowLerp(grid, rb.lo_, cb);
            if (rb.lo_ == rb.hi_)
                return lo;
            const double hi = EvalRowLerp(grid, rb.hi_, cb);
            return lo + (hi - lo) * rb.w_;
        }

        DAL_DUPIRE_NOINLINE MaturityEval_ PrecomputeMaturity(
            double spot, double rate, double div, double t, const Vector_<>& quoteMats, bool hasSpreads) {
            const double dt = 1e-4 * t;
            const double t1 = t - dt, t2 = t + dt;
            const double carry = rate - div;
            const AxisBracket_ cb0 = hasSpreads ? TimeBracket(quoteMats, t) : AxisBracket_{};
            const AxisBracket_ cb1 = hasSpreads ? TimeBracket(quoteMats, t1) : AxisBracket_{};
            const AxisBracket_ cb2 = hasSpreads ? TimeBracket(quoteMats, t2) : AxisBracket_{};
            return {t,
                    dt,
                    t1,
                    t2,
                    spot * Dal::exp(carry * t),
                    Dal::exp(-rate * t),
                    Dal::sqrt(t),
                    spot * Dal::exp(carry * t1),
                    Dal::exp(-rate * t1),
                    Dal::sqrt(t1),
                    spot * Dal::exp(carry * t2),
                    Dal::exp(-rate * t2),
                    Dal::sqrt(t2),
                    cb0,
                    cb1,
                    cb2};
        }

        DAL_DUPIRE_NOINLINE StrikeEval_ PrecomputeStrike(double k, const Vector_<>& quoteStrikes, bool hasSpreads) {
            const double ds = 1e-4 * k;
            const double kMinus = k - ds, kPlus = k + ds;
            const AxisBracket_ rb0 = hasSpreads ? StrikeBracket(quoteStrikes, k) : AxisBracket_{};
            const AxisBracket_ rbM = hasSpreads ? StrikeBracket(quoteStrikes, kMinus) : AxisBracket_{};
            const AxisBracket_ rbP = hasSpreads ? StrikeBracket(quoteStrikes, kPlus) : AxisBracket_{};
            return {k, ds, kMinus, kPlus, rb0, rbM, rbP};
        }

        double ExactCallAt(double forward, double discount, double strike, double sigma, double sqrtT) {
            return discount * Distribution::BlackOpt<double>(forward, sigma * sqrtT, strike, OptionType_("CALL"));
        }

        DAL_DUPIRE_NOINLINE std::array<double, 5> EvalStencilVols(
            const std::array<double, 5>& baseVols, const Matrix_<>& spreads, const StrikeEval_& sp, const MaturityEval_& mp) {
            return {baseVols[0] + EvalBilinearExact(spreads, sp.rb0_, mp.cb0_),
                    baseVols[1] + EvalBilinearExact(spreads, sp.rb0_, mp.cb1_),
                    baseVols[2] + EvalBilinearExact(spreads, sp.rb0_, mp.cb2_),
                    baseVols[3] + EvalBilinearExact(spreads, sp.rbM_, mp.cb0_),
                    baseVols[4] + EvalBilinearExact(spreads, sp.rbP_, mp.cb0_)};
        }

        // Single out-of-line numeric kernel shared by DupireCalib and DupireRisk so scalar
        // calibration and replay snapshots execute identical floating-point instructions.
        DAL_DUPIRE_NOINLINE NodeMetrics_ EvalNodeMetrics(
            const StrikeEval_& sp, const MaturityEval_& mp, double rate, double div, const std::array<double, 5>& sigmas) {
            const std::array<double, 5> calls{ExactCallAt(mp.f0_, mp.df0_, sp.k_, sigmas[0], mp.sqrtT0_),
                                              ExactCallAt(mp.f1_, mp.df1_, sp.k_, sigmas[1], mp.sqrtT1_),
                                              ExactCallAt(mp.f2_, mp.df2_, sp.k_, sigmas[2], mp.sqrtT2_),
                                              ExactCallAt(mp.f0_, mp.df0_, sp.kMinus_, sigmas[3], mp.sqrtT0_),
                                              ExactCallAt(mp.f0_, mp.df0_, sp.kPlus_, sigmas[4], mp.sqrtT0_)};
            const double centered = calls[3] + calls[4] - 2.0 * calls[0];
            const double curvature = centered / sp.ds_ / sp.ds_;
            const double ct = (calls[2] - calls[1]) * 0.5 / mp.dt_;
            const double ck = (calls[4] - calls[3]) * 0.5 / sp.ds_;
            const double variance = 2.0 * (ct + div * calls[0] + (rate - div) * sp.k_ * ck) / curvature;
            return {calls, centered, curvature, ct, ck, variance, Dal::sqrt(variance) / sp.k_};
        }

        void ValidateStencilVols(const std::array<double, 5>& sigmas) {
            for (double sigma : sigmas)
                REQUIRE(std::isfinite(sigma) && sigma > 0.0, "InvalidDupireQuote: bumped implied volatility must be finite and positive");
        }

        void ValidateNodeMetrics(const NodeMetrics_& m) {
            for (double call : m.calls_)
                REQUIRE(std::isfinite(call), "InvalidDupireCalibration: non-finite stencil call");
            const double scale = std::abs(m.calls_[3]) + std::abs(m.calls_[4]) + 2.0 * std::abs(m.calls_[0]);
            REQUIRE(m.centered_ > 8.0 * std::numeric_limits<double>::epsilon() * scale,
                    "InvalidDupireCalibration: discrete call curvature is nonpositive or numerically unresolved");
            const bool finiteDeriv = std::isfinite(m.curvature_) && std::isfinite(m.ct_) && std::isfinite(m.ck_);
            REQUIRE(finiteDeriv && std::isfinite(m.variance_) && m.variance_ > 0.0,
                    "InvalidDupireCalibration: local variance is nonpositive or non-finite");
        }

        std::pair<size_t, size_t> FindCalibBand(const AAD::IVS_& ivs, const Vector_<>& spots, double maturity) {
            const size_t nSpots = spots.size();
            REQUIRE(nSpots > 0, "DupireCalib: spot grid must be nonempty");
            const double atmCall = ivs.Call(ivs.Spot(), maturity);
            const double width = 2.5 * atmCall * M_SQRT_2_PI;
            size_t low = 0;
            while (low < nSpots && spots[low] < ivs.Spot() - width)
                ++low;
            size_t high = nSpots;
            while (high > 0 && spots[high - 1] > ivs.Spot() + width)
                --high;
            REQUIRE(low < high, "DupireCalib: no spot nodes inside stable calibration band");
            return {low, high};
        }

        void FillRowEdges(Matrix_<>::Row_ row, size_t nSpots, size_t low, size_t high) {
            for (size_t i = 0; i < low; ++i)
                row[i] = row[low];
            for (size_t i = high; i < nSpots; ++i)
                row[i] = row[high - 1];
        }

        void FillMatrixBandEdges(const Vector_<std::pair<size_t, size_t>>& bands, size_t nSpots, Matrix_<>* lVols) {
            for (size_t col = 0; col < bands.size(); ++col) {
                const auto band = bands[col];
                const double loVal = (*lVols)(static_cast<int>(band.first), static_cast<int>(col));
                const double hiVal = (*lVols)(static_cast<int>(band.second - 1), static_cast<int>(col));
                for (size_t row = 0; row < band.first; ++row)
                    (*lVols)(static_cast<int>(row), static_cast<int>(col)) = loVal;
                for (size_t row = band.second; row < nSpots; ++row)
                    (*lVols)(static_cast<int>(row), static_cast<int>(col)) = hiVal;
            }
        }
    } // namespace

    void AAD::Detail::CalibrateDupireRows(const IVS_& ivs, const Vector_<>& spots, const Vector_<>& times,
                                          const RiskView_<double>& riskView, Matrix_<>* rows) {
        const bool hasSpreads = !riskView.IsEmpty();
        Vector_<StrikeEval_> strikePre;
        strikePre.reserve(spots.size());
        for (double k : spots)
            strikePre.push_back(PrecomputeStrike(k, riskView.Strikes(), hasSpreads));
        for (size_t j = 0; j < times.size(); ++j) {
            const auto band = FindCalibBand(ivs, spots, times[j]);
            const auto mp = PrecomputeMaturity(ivs.Spot(), ivs.Rate(), ivs.DividendYield(), times[j], riskView.Mats(), hasSpreads);
            auto outRow = (*rows)[j];
            for (size_t i = band.first; i < band.second; ++i) {
                const auto& sp = strikePre[i];
                const std::array<double, 5> baseVols{ivs.ImpliedVol(sp.k_, mp.t_), ivs.ImpliedVol(sp.k_, mp.t1_), ivs.ImpliedVol(sp.k_, mp.t2_),
                                                     ivs.ImpliedVol(sp.kMinus_, mp.t_), ivs.ImpliedVol(sp.kPlus_, mp.t_)};
                const auto sigmas = hasSpreads ? EvalStencilVols(baseVols, riskView.Risks(), sp, mp) : baseVols;
                outRow[i] = EvalNodeMetrics(sp, mp, ivs.Rate(), ivs.DividendYield(), sigmas).localVol_;
            }
            FillRowEdges(outRow, spots.size(), band.first, band.second);
        }
    }

    void AAD::Detail::CalibrateDupireExact(double spot,
                                           double rate,
                                           double dividend,
                                           const Vector_<>& spots,
                                           const Vector_<>& times,
                                           const Vector_<std::pair<size_t, size_t>>& bands,
                                           const Vector_<DupireStencilEntry_>& entries,
                                           const Vector_<>& quoteStrikes,
                                           const Vector_<>& quoteMaturities,
                                           const Matrix_<>& quoteSpreads,
                                           Matrix_<>* lVols) {
        Vector_<MaturityEval_> matPre;
        matPre.reserve(times.size());
        for (double t : times)
            matPre.push_back(PrecomputeMaturity(spot, rate, dividend, t, quoteMaturities, true));
        Vector_<StrikeEval_> strPre;
        strPre.reserve(spots.size());
        for (double k : spots)
            strPre.push_back(PrecomputeStrike(k, quoteStrikes, true));
        for (const auto& e : entries) {
            const auto sigmas = EvalStencilVols(e.baseVols_, quoteSpreads, strPre[e.row_], matPre[e.col_]);
            ValidateStencilVols(sigmas);
            const auto metrics = EvalNodeMetrics(strPre[e.row_], matPre[e.col_], rate, dividend, sigmas);
            ValidateNodeMetrics(metrics);
            if (lVols)
                (*lVols)(static_cast<int>(e.row_), static_cast<int>(e.col_)) = metrics.localVol_;
        }
        if (lVols)
            FillMatrixBandEdges(bands, spots.size(), lVols);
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
