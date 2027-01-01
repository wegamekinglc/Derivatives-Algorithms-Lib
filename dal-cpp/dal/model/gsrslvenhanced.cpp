#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <sstream>
#include <type_traits>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/profiling.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/matrix/cholesky.hpp>
#include <dal/math/matrix/covariance.hpp>
#include <dal/math/matrix/squarematrix.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsrmarketcalibration.hpp>
#include <dal/model/gsrslvenhanced.hpp>
#include <dal/platform/consts.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
#include <dal/auto/MG_GSRSLVVarianceScheme_enum.inc>

    namespace {
        using Rec_ = AAD::Jit::RecordNumber_;

        double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

        double NormCdfDouble(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }

        Matrix_<> CholeskySemiDefinite(const Matrix_<>& cov) {
            const int n = cov.Rows();
            Matrix_<> lower(n, n, 0.0);
            Vector_<int> active;
            for (int i = 0; i < n; ++i)
                if (cov(i, i) > 1e-18)
                    active.push_back(i);
            if (active.empty())
                return lower;
            const int m = static_cast<int>(active.size());
            Matrix_<> sub(m, m, 0.0);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j < m; ++j)
                    sub(i, j) = cov(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]);
            const Matrix_<> subLower = AAD::CovarianceFactor(sub);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j <= i; ++j)
                    lower(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]) = subLower(i, j);
            return lower;
        }

        void ResolveTimeBracket(const Vector_<>& times, double time, int* c0, int* c1, double* w) {
            if (time <= times.front()) {
                *c0 = 0;
                *c1 = 0;
                *w = 0.0;
                return;
            }
            const int last = static_cast<int>(times.size()) - 1;
            if (time >= times.back()) {
                *c0 = last;
                *c1 = last;
                *w = 0.0;
                return;
            }
            const int hi = static_cast<int>(std::upper_bound(times.begin(), times.end(), time) - times.begin());
            *c0 = hi - 1;
            *c1 = hi;
            *w = (time - times[static_cast<size_t>(hi - 1)]) / (times[static_cast<size_t>(hi)] - times[static_cast<size_t>(hi - 1)]);
        }

        double BilinearLookupDouble(const Vector_<>& shifts, const Vector_<>& times, const Matrix_<>& values, double time, double shift) {
            int c0 = 0, c1 = 0;
            double wt = 0.0;
            ResolveTimeBracket(times, time, &c0, &c1, &wt);
            const auto atRow = [&](int r) { return (1.0 - wt) * values(r, c0) + wt * values(r, c1); };
            if (shift <= shifts.front())
                return atRow(0);
            if (shift >= shifts.back())
                return atRow(values.Rows() - 1);
            const int hi = static_cast<int>(std::upper_bound(shifts.begin(), shifts.end(), shift) - shifts.begin());
            const double ws = (shift - shifts[static_cast<size_t>(hi - 1)]) / (shifts[static_cast<size_t>(hi)] - shifts[static_cast<size_t>(hi - 1)]);
            return (1.0 - ws) * atRow(hi - 1) + ws * atRow(hi);
        }

        double BilinearLookupPrimal(const Vector_<>& shifts, const Vector_<>& times, const Matrix_<Rec_>& values, double time, double shift) {
            int c0 = 0, c1 = 0;
            double wt = 0.0;
            ResolveTimeBracket(times, time, &c0, &c1, &wt);
            const auto atRow = [&](int r) { return (1.0 - wt) * values(r, c0).PrimalValue() + wt * values(r, c1).PrimalValue(); };
            if (shift <= shifts.front())
                return atRow(0);
            if (shift >= shifts.back())
                return atRow(values.Rows() - 1);
            const int hi = static_cast<int>(std::upper_bound(shifts.begin(), shifts.end(), shift) - shifts.begin());
            const double ws = (shift - shifts[static_cast<size_t>(hi - 1)]) / (shifts[static_cast<size_t>(hi)] - shifts[static_cast<size_t>(hi - 1)]);
            return (1.0 - ws) * atRow(hi - 1) + ws * atRow(hi);
        }

        Rec_ BilinearLookupRec(const Vector_<>& shifts, const Vector_<>& times, const Matrix_<Rec_>& values, double time, const Rec_& shift) {
            const size_t nRows = static_cast<size_t>(values.Rows());
            const size_t nCols = static_cast<size_t>(values.Cols());
            if (auto* scope = AAD::Jit::RecordScope_::Current(); scope != nullptr && nRows > 0 && nCols > 0) {
                size_t baseSlot = 0;
                const bool contiguous = scope->TryContiguousActiveBase(
                    nRows * nCols, [&](size_t idx) -> const Rec_& { return values(static_cast<int>(idx / nCols), static_cast<int>(idx % nCols)); },
                    &baseSlot);
                if (contiguous) {
                    const double primalVal = BilinearLookupPrimal(shifts, times, values, time, shift.PrimalValue());
                    return scope->RecordLookup2D(shift, time, baseSlot, nRows, nCols, std::vector<double>(shifts.begin(), shifts.end()),
                                                 std::vector<double>(times.begin(), times.end()), primalVal);
                }
            }
            int c0 = 0, c1 = 0;
            double wt = 0.0;
            ResolveTimeBracket(times, time, &c0, &c1, &wt);
            const int iRows = values.Rows();
            Vector_<Rec_> col(static_cast<size_t>(iRows));
            for (int r = 0; r < iRows; ++r)
                col[static_cast<size_t>(r)] = Rec_(1.0 - wt) * values(r, c0) + Rec_(wt) * values(r, c1);
            if (iRows == 1)
                return col[0];
            Rec_ acc = col[static_cast<size_t>(iRows - 1)];
            for (int r = iRows - 1; r-- > 0;) {
                const double x0 = shifts[static_cast<size_t>(r)];
                const double x1 = shifts[static_cast<size_t>(r + 1)];
                const Rec_ w = (shift - Rec_(x0)) / Rec_(x1 - x0);
                const Rec_ interp = col[static_cast<size_t>(r)] + w * (col[static_cast<size_t>(r + 1)] - col[static_cast<size_t>(r)]);
                acc = AAD::Jit::Select(shift < Rec_(x1), interp, acc);
            }
            return AAD::Jit::Select(shift <= Rec_(shifts.front()), col[0], acc);
        }

        double AdvanceAndersenQeDouble(double v, double kappa, double eta, double dt, double zVar) {
            const double vPos = std::max(0.0, v);
            const double e = std::exp(-kappa * dt);
            const double m = 1.0 + (vPos - 1.0) * e;
            if (eta <= 1e-15)
                return std::max(0.0, m);
            const double scaledWidth = dt * ExpM1Ratio(-kappa * dt);
            const double s2 = vPos * eta * eta * e * scaledWidth + 0.5 * eta * eta * kappa * scaledWidth * scaledWidth;
            if (s2 <= 1e-30 || m <= 1e-15)
                return std::max(0.0, m);
            const double psi = s2 / (m * m);
            if (psi <= 1.5) {
                const double invPsi = 2.0 / psi;
                const double b2 = invPsi - 1.0 + std::sqrt(invPsi) * std::sqrt(std::max(0.0, invPsi - 1.0));
                const double term = std::sqrt(std::max(0.0, b2)) + zVar;
                return (m / (1.0 + b2)) * term * term;
            }
            const double p = (psi - 1.0) / (psi + 1.0);
            const double u = NormCdfDouble(zVar);
            if (u <= p)
                return 0.0;
            const double beta = (1.0 - p) / m;
            return std::log(std::max(1.0, (1.0 - p) / std::max(1e-15, 1.0 - u))) / beta;
        }

        Rec_ AdvanceAndersenQeRec(const Rec_& v, const Rec_& kappa, const Rec_& eta, double dt, const Rec_& zVar) {
            const Rec_ zero(0.0);
            const Rec_ one(1.0);
            const Rec_ vPos = Dal::max(v, zero);
            const Rec_ kdt = kappa * Rec_(dt);
            const Rec_ e = Dal::exp(-kdt);
            const Rec_ m = one + (vPos - one) * e;
            const Rec_ mPos = Dal::max(m, zero);
            const Rec_ safeK = AAD::Jit::Select(kappa > Rec_(1e-10), kappa, one);
            const Rec_ scaledWidth = AAD::Jit::Select(kappa > Rec_(1e-10), (one - e) / safeK, Rec_(dt) * (one - Rec_(0.5) * kdt));
            const Rec_ eta2 = eta * eta;
            const Rec_ s2 = vPos * eta2 * e * scaledWidth + Rec_(0.5) * eta2 * kappa * scaledWidth * scaledWidth;
            const Rec_ safeM2 = AAD::Jit::Select(m > Rec_(1e-15), m * m, one);
            const Rec_ psi = s2 / safeM2;

            const Rec_ safePsi = AAD::Jit::Select(psi > Rec_(1e-15), psi, one);
            const Rec_ invPsi = Rec_(2.0) / safePsi;
            const Rec_ b2 = invPsi - one + Dal::sqrt(Dal::max(invPsi, zero)) * Dal::sqrt(Dal::max(invPsi - one, zero));
            const Rec_ term = Dal::sqrt(Dal::max(b2, zero)) + zVar;
            const Rec_ vQuad = (m / (one + b2)) * term * term;

            const Rec_ p = (psi - one) / (psi + one);
            const Rec_ u = Dal::NCDF(zVar);
            const Rec_ safeM = AAD::Jit::Select(m > Rec_(1e-15), m, one);
            const Rec_ beta = (one - p) / safeM;
            const Rec_ safeBeta = AAD::Jit::Select(beta > Rec_(1e-15), beta, one);
            const Rec_ ratio = (one - p) / Dal::max(one - u, Rec_(1e-15));
            const Rec_ vExp = AAD::Jit::Select(u <= p, zero, Dal::log(Dal::max(ratio, one)) / safeBeta);

            const Rec_ vQe = AAD::Jit::Select(psi <= Rec_(1.5), vQuad, vExp);
            const auto deg = (eta <= Rec_(1e-15)) || (s2 <= Rec_(1e-30)) || (m <= Rec_(1e-15));
            return AAD::Jit::Select(deg, mPos, vQe);
        }

        double OptionExpiryTime(const Date_& evalDate, const EuropeanRateOption_& opt) {
            return std::visit([&](const auto& item) { return (item.expiry_ - evalDate) / DAYS_PER_YEAR; }, opt);
        }

        struct PreparedOptionAtExpiry_ {
            size_t expiryIdx_ = 0;
            bool isCall_ = true;
            double strike_ = 0.0;
            bool useControlVariate_ = false;
            double exactSignedForwardPv_ = 0.0;
            double cvBeta_ = 0.0;
            struct CashflowBond_ {
                double weight_ = 0.0;
                double initialLogRatio_ = 0.0;
                Vector_<> loading_;
            };
            bool isBondOption_ = false;
            bool isCaplet_ = false;
            CashflowBond_ bondOptMaturity_;
            double capCouponAccrual_ = 0.0;
            double capIndexAccrual_ = 1.0;
            double capScale_ = 1.0;
            CashflowBond_ capStartBond_;
            CashflowBond_ capEndBond_;
            CashflowBond_ capPayBond_;
            Vector_<CashflowBond_> swaptionTerms_;
        };

        PreparedOptionAtExpiry_::CashflowBond_ PrepareExpiryBond(const AAD::GSR_<double>& kernel, double tExp, double tMat, double weight) {
            return {weight, kernel.InitialLogDiscount(tMat) - kernel.InitialLogDiscount(tExp), kernel.GaussianBondLoading(tExp, tMat)};
        }

        double ProjectionRatioScale(const AAD::GSR_<double>& kernel, const GSRCurveData_& curve, double tS, double tE, const String_& tenor) {
            if (tenor.empty() || String::Equivalent(tenor, "OIS") || curve.projectionTenors_.empty())
                return 1.0;
            const double lp = kernel.InitialLogProjection(tS, tenor) - kernel.InitialLogProjection(tE, tenor);
            const double ld = kernel.InitialLogDiscount(tS) - kernel.InitialLogDiscount(tE);
            return std::exp(lp - ld);
        }

        void PrepareBondOptionAtExpiry(const AAD::GSR_<double>& kernel, const Date_& evalDate, double tExp, const BondOption_& item, PreparedOptionAtExpiry_* p) {
            p->isBondOption_ = true;
            const double tMat = (item.maturity_ - evalDate) / DAYS_PER_YEAR;
            p->bondOptMaturity_ = PrepareExpiryBond(kernel, tExp, tMat, 1.0);
            const double sign = p->isCall_ ? 1.0 : -1.0;
            p->useControlVariate_ = true;
            p->exactSignedForwardPv_ = sign * (std::exp(kernel.InitialLogDiscount(tMat)) - item.strike_ * std::exp(kernel.InitialLogDiscount(tExp)));
            const double scale = std::max(1e-6, std::exp(kernel.InitialLogDiscount(tMat)) * 0.01 * std::sqrt(tExp) * std::max(0.5, tMat - tExp));
            p->cvBeta_ = NormCdfDouble(p->exactSignedForwardPv_ / scale);
        }

        void PrepareCapletAtExpiry(const AAD::GSR_<double>& kernel,
                                   const GSRCurveData_& curve,
                                   const Date_& evalDate,
                                   double tExp,
                                   const Caplet_& item,
                                   PreparedOptionAtExpiry_* p) {
            p->isCaplet_ = true;
            p->capCouponAccrual_ = item.couponAccrual_;
            p->capIndexAccrual_ = item.indexAccrual_;
            const double tS = (item.start_ - evalDate) / DAYS_PER_YEAR;
            const double tE = (item.end_ - evalDate) / DAYS_PER_YEAR;
            const double tP = (item.payment_ - evalDate) / DAYS_PER_YEAR;
            p->capScale_ = ProjectionRatioScale(kernel, curve, tS, tE, item.tenor_);
            p->capStartBond_ = PrepareExpiryBond(kernel, tExp, tS, 1.0);
            p->capEndBond_ = PrepareExpiryBond(kernel, tExp, tE, 1.0);
            p->capPayBond_ = PrepareExpiryBond(kernel, tExp, tP, 1.0);
            if (std::abs(tP - tE) <= 1e-10) {
                const double sign = p->isCall_ ? 1.0 : -1.0;
                const double ratio = item.couponAccrual_ / item.indexAccrual_;
                const double pS0 = std::exp(kernel.InitialLogDiscount(tS));
                const double pE0 = std::exp(kernel.InitialLogDiscount(tE));
                p->useControlVariate_ = true;
                p->exactSignedForwardPv_ = sign * (ratio * (p->capScale_ * pS0 - pE0) - item.couponAccrual_ * item.strike_ * pE0);
                p->cvBeta_ = NormCdfDouble(p->exactSignedForwardPv_ / std::max(1e-6, item.couponAccrual_ * pE0 * 0.0085 * std::sqrt(tExp)));
            }
        }

        void PrepareSwaptionAtExpiry(const AAD::GSR_<double>& kernel,
                                     const GSRCurveData_& curve,
                                     const Date_& evalDate,
                                     double tExp,
                                     const Swaption_& item,
                                     PreparedOptionAtExpiry_* p) {
            double swapPv0 = 0.0;
            double annuity0 = 0.0;
            for (const auto& flt : item.floating_) {
                const double tS = (flt.start_ - evalDate) / DAYS_PER_YEAR;
                const double tE = (flt.end_ - evalDate) / DAYS_PER_YEAR;
                const double tP = (flt.payment_ - evalDate) / DAYS_PER_YEAR;
                REQUIRE(std::abs(tP - tE) <= 1e-10, "UnsupportedGSRSLVEnhancedSwaption: delayed-payment swaption float requires nested MC");
                const double scale = ProjectionRatioScale(kernel, curve, tS, tE, flt.tenor_);
                const double ratio = flt.couponAccrual_ / flt.indexAccrual_;
                p->swaptionTerms_.push_back(PrepareExpiryBond(kernel, tExp, tS, ratio * scale));
                p->swaptionTerms_.push_back(PrepareExpiryBond(kernel, tExp, tE, -ratio));
                swapPv0 += ratio * scale * std::exp(kernel.InitialLogDiscount(tS)) - ratio * std::exp(kernel.InitialLogDiscount(tE));
            }
            for (const auto& fix : item.fixed_) {
                const double tP = (fix.payment_ - evalDate) / DAYS_PER_YEAR;
                const double dfP = std::exp(kernel.InitialLogDiscount(tP));
                p->swaptionTerms_.push_back(PrepareExpiryBond(kernel, tExp, tP, -fix.accrual_ * item.strike_));
                swapPv0 -= fix.accrual_ * item.strike_ * dfP;
                annuity0 += fix.accrual_ * dfP;
            }
            const double sign = p->isCall_ ? 1.0 : -1.0;
            p->useControlVariate_ = true;
            p->exactSignedForwardPv_ = sign * swapPv0;
            p->cvBeta_ = NormCdfDouble(p->exactSignedForwardPv_ / std::max(1e-6, annuity0 * 0.0085 * std::sqrt(tExp)));
        }

        template <class T_> T_ EvalStateBond(const PreparedOptionAtExpiry_::CashflowBond_& b, const Vector_<T_>& x, const Matrix_<T_>& y) {
            T_ exponent(b.initialLogRatio_);
            const size_t n = b.loading_.size();
            for (size_t i = 0; i < n; ++i) {
                exponent -= T_(b.loading_[i]) * x[i];
                for (size_t j = 0; j < n; ++j)
                    exponent -= T_(0.5 * b.loading_[i] * b.loading_[j]) * y(static_cast<int>(i), static_cast<int>(j));
            }
            if constexpr (std::is_same_v<T_, double>)
                return std::exp(exponent);
            else
                return Dal::exp(exponent);
        }

        template <class T_> T_ EvaluateDiscountedOptionPayoff(const PreparedOptionAtExpiry_& opt, const T_& df, const Vector_<T_>& x, const Matrix_<T_>& y) {
            const double sign = opt.isCall_ ? 1.0 : -1.0;
            T_ signedIntrinsic(0.0);
            if (opt.isBondOption_) {
                signedIntrinsic = T_(sign) * (EvalStateBond(opt.bondOptMaturity_, x, y) - T_(opt.strike_));
            } else if (opt.isCaplet_) {
                const T_ rate = (T_(opt.capScale_) * EvalStateBond(opt.capStartBond_, x, y) / EvalStateBond(opt.capEndBond_, x, y) - T_(1.0)) /
                                T_(opt.capIndexAccrual_);
                signedIntrinsic = T_(opt.capCouponAccrual_ * sign) * EvalStateBond(opt.capPayBond_, x, y) * (rate - T_(opt.strike_));
            } else {
                T_ swapValue(0.0);
                for (const auto& term : opt.swaptionTerms_)
                    swapValue += T_(term.weight_) * EvalStateBond(term, x, y);
                signedIntrinsic = T_(sign) * swapValue;
            }
            const T_ raw = df * Dal::max(signedIntrinsic, T_(0.0));
            return opt.useControlVariate_ ? (raw - T_(opt.cvBeta_) * (df * signedIntrinsic - T_(opt.exactSignedForwardPv_))) : raw;
        }

        void ParseLeverageLabel(const String_& label, bool perFactor, int* factorOut, int* rowOut, int* colOut) {
            std::string s(label.begin(), label.end());
            std::vector<std::string> parts;
            std::stringstream ss(s);
            std::string tok;
            while (std::getline(ss, tok, ':'))
                parts.push_back(tok);
            REQUIRE(!parts.empty() && parts[0] == "leverage", "InvalidGSRSLVLabel: unknown parameter label '" + label + "'");
            if (!perFactor) {
                REQUIRE(parts.size() == 3, "InvalidGSRSLVLabel: scalar leverage label must be 'leverage:<row>:<col>'");
                *factorOut = 0;
                *rowOut = std::stoi(parts[1]);
                *colOut = std::stoi(parts[2]);
            } else {
                REQUIRE(parts.size() == 4, "InvalidGSRSLVLabel: per-factor leverage label must be 'leverage:<factor>:<row>:<col>'");
                *factorOut = std::stoi(parts[1]);
                *rowOut = std::stoi(parts[2]);
                *colOut = std::stoi(parts[3]);
            }
        }

        double ComputeNormalIv(const GSRCurveData_& curve, const EuropeanRateOption_& opt, double price) {
            VolQuote_ dummy{"q", opt, 0.01, 0.001};
            const auto mkt = ConvertVolQuotes(curve, {dummy})[0];
            const double T = OptionExpiryTime(curve.evaluationDate_, opt);
            const OptionType_ type = std::visit([](const auto& item) { return item.type_; }, opt);
            const double strike = std::visit([](const auto& item) { return item.strike_; }, opt);
            return Distribution::BachelierIV(mkt.forward_, strike, type, std::max(price / mkt.annuity_, 0.0)) / std::sqrt(std::max(T, 1e-12));
        }

        int FindPivotRow(const Matrix_<>& a, int col) {
            int pivot = col;
            double maxAbs = std::abs(a(col, col));
            for (int r = col + 1; r < a.Rows(); ++r) {
                if (std::abs(a(r, col)) > maxAbs) {
                    maxAbs = std::abs(a(r, col));
                    pivot = r;
                }
            }
            REQUIRE(maxAbs > 1e-18, "SingularCalibrationSystem: damped normal equations are singular");
            return pivot;
        }

        void SolveLinearSystem(const Matrix_<>& aIn, const Vector_<>& bIn, Vector_<>* xOut) {
            const int n = aIn.Rows();
            Matrix_<> a = aIn;
            Vector_<> b = bIn;
            xOut->Resize(static_cast<size_t>(n));
            for (int col = 0; col < n; ++col) {
                const int pivot = FindPivotRow(a, col);
                if (pivot != col) {
                    for (int c = col; c < n; ++c)
                        std::swap(a(col, c), a(pivot, c));
                    std::swap(b[static_cast<size_t>(col)], b[static_cast<size_t>(pivot)]);
                }
                for (int r = col + 1; r < n; ++r) {
                    const double factor = a(r, col) / a(col, col);
                    for (int c = col + 1; c < n; ++c)
                        a(r, c) -= factor * a(col, c);
                    b[static_cast<size_t>(r)] -= factor * b[static_cast<size_t>(col)];
                }
            }
            for (int i = n; i-- > 0;) {
                double sum = b[static_cast<size_t>(i)];
                for (int c = i + 1; c < n; ++c)
                    sum -= a(i, c) * (*xOut)[static_cast<size_t>(c)];
                (*xOut)[static_cast<size_t>(i)] = sum / a(i, i);
            }
        }

        struct SlvStep_ {
            double from_ = 0.0;
            double dt_ = 0.0;
            double sqrtDt_ = 0.0;
            double bankBase_ = 0.0;
            Vector_<> g_;
            Vector_<> h_;
        };

        struct PreparedSlvSetup_ {
            size_t nFactors_ = 0;
            size_t perStepDrivers_ = 0;
            size_t dim_ = 0;
            double maxTime_ = 0.0;
            double lastInitialDf_ = 1.0;
            Matrix_<> rateCorr_;
            Matrix_<> driverLower_;
            Matrix_<> condRateLower_;
            Vector_<> rhoV_;
            Vector_<> expiryTimes_;
            Vector_<size_t> expiryStepIdx_;
            Vector_<PreparedOptionAtExpiry_> preparedOpts_;
            Vector_<SlvStep_> steps_;
        };

        Vector_<> BuildSlvGrid(const AAD::GSR_<double>& kernel, const GSRSLVEnhancedModelData_& model, const Vector_<>& expiryTimes) {
            const double maxTime = expiryTimes.back();
            Vector_<> knots = kernel.RateKnots(maxTime);
            for (double t : expiryTimes)
                knots.push_back(t);
            for (double t : model.leverage_.times_)
                if (t > 0.0 && t < maxTime)
                    knots.push_back(t);
            std::sort(knots.begin(), knots.end());
            knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
            Vector_<> grid{0.0};
            for (size_t i = 1; i < knots.size(); ++i) {
                const size_t nDiv = std::max<size_t>(1, static_cast<size_t>(std::ceil((knots[i] - knots[i - 1]) / model.maxStep_ - 1e-12)));
                for (size_t j = 1; j <= nDiv; ++j)
                    grid.push_back(j == nDiv ? knots[i] : knots[i - 1] + (knots[i] - knots[i - 1]) * static_cast<double>(j) / static_cast<double>(nDiv));
            }
            return grid;
        }

        void PrepareOptionEntry(const AAD::GSR_<double>& kernel,
                                const GSRCurveData_& curve,
                                const Date_& evalDate,
                                const Vector_<>& expiryTimes,
                                const EuropeanRateOption_& opt,
                                PreparedOptionAtExpiry_* p) {
            const double tExp = OptionExpiryTime(evalDate, opt);
            p->expiryIdx_ = static_cast<size_t>(std::lower_bound(expiryTimes.begin(), expiryTimes.end(), tExp) - expiryTimes.begin());
            if (const auto* bo = std::get_if<BondOption_>(&opt)) {
                p->isCall_ = (bo->type_ == OptionType_("CALL"));
                p->strike_ = bo->strike_;
                PrepareBondOptionAtExpiry(kernel, evalDate, tExp, *bo, p);
            } else if (const auto* cap = std::get_if<Caplet_>(&opt)) {
                p->isCall_ = (cap->type_ == OptionType_("CALL"));
                p->strike_ = cap->strike_;
                PrepareCapletAtExpiry(kernel, curve, evalDate, tExp, *cap, p);
            } else {
                const auto& sw = std::get<Swaption_>(opt);
                p->isCall_ = (sw.type_ == OptionType_("CALL"));
                p->strike_ = sw.strike_;
                PrepareSwaptionAtExpiry(kernel, curve, evalDate, tExp, sw, p);
            }
        }

        PreparedSlvSetup_ PrepareSlvSetup(const GSRSLVEnhancedModelData_& model, const Vector_<EuropeanRateOption_>& options) {
            const AAD::GSR_<double> kernel(*model.gaussian_);
            const Date_ evalDate = *kernel.EvaluationDate();
            PreparedSlvSetup_ s;
            s.nFactors_ = kernel.NumFactors();
            s.rateCorr_ = model.gaussian_->vol_->correlations_;
            s.driverLower_ = AAD::CovarianceFactor(model.DriverCorrelation());
            s.rhoV_ = model.varianceCorrelations_.empty() ? Vector_<>(s.nFactors_, 0.0) : model.varianceCorrelations_;
            Matrix_<> condCorr(static_cast<int>(s.nFactors_), static_cast<int>(s.nFactors_), 0.0);
            for (size_t i = 0; i < s.nFactors_; ++i)
                for (size_t j = 0; j < s.nFactors_; ++j)
                    condCorr(static_cast<int>(i), static_cast<int>(j)) = s.rateCorr_(static_cast<int>(i), static_cast<int>(j)) - s.rhoV_[i] * s.rhoV_[j];
            s.condRateLower_ = CholeskySemiDefinite(condCorr);

            for (const auto& opt : options) {
                const double t = OptionExpiryTime(evalDate, opt);
                REQUIRE(t > 0.0, "InvalidGSRSLVEnhancedPricing: option expiry must strictly follow evaluationDate");
                s.expiryTimes_.push_back(t);
            }
            std::sort(s.expiryTimes_.begin(), s.expiryTimes_.end());
            s.expiryTimes_.erase(std::unique(s.expiryTimes_.begin(), s.expiryTimes_.end()), s.expiryTimes_.end());
            s.maxTime_ = s.expiryTimes_.back();
            s.lastInitialDf_ = std::exp(kernel.InitialLogDiscount(s.maxTime_));

            s.preparedOpts_.Resize(options.size());
            for (size_t i = 0; i < options.size(); ++i)
                PrepareOptionEntry(kernel, *model.gaussian_->curve_, evalDate, s.expiryTimes_, options[i], &s.preparedOpts_[i]);

            const auto grid = BuildSlvGrid(kernel, model, s.expiryTimes_);
            s.expiryStepIdx_.Resize(s.expiryTimes_.size());
            for (size_t e = 0; e < s.expiryTimes_.size(); ++e)
                s.expiryStepIdx_[e] = static_cast<size_t>(std::lower_bound(grid.begin(), grid.end(), s.expiryTimes_[e] - 1e-12) - grid.begin());

            const size_t nSteps = grid.size() - 1;
            s.steps_.Resize(nSteps);
            for (size_t k = 0; k < nSteps; ++k) {
                s.steps_[k] = {grid[k],
                               grid[k + 1] - grid[k],
                               std::sqrt(grid[k + 1] - grid[k]),
                               kernel.InitialLogDiscount(grid[k]) - kernel.InitialLogDiscount(grid[k + 1]),
                               kernel.FactorVolatilities(grid[k]),
                               kernel.ShortRateLoadings(grid[k])};
            }
            s.perStepDrivers_ = s.nFactors_ + 2;
            s.dim_ = nSteps * s.perStepDrivers_;
            return s;
        }

        double SafePositiveSqrt(double x) { return x > 0.0 ? std::sqrt(x) : 0.0; }

        Rec_ SafePositiveSqrt(const Rec_& x) { return AAD::Jit::Select(x > Rec_(0.0), Dal::sqrt(Dal::max(x, Rec_(1e-300))), Rec_(0.0)); }

        double SafeExpNeg(double x) { return std::exp(-x); }

        Rec_ SafeExpNeg(const Rec_& x) { return Dal::exp(-x); }

        double AdvanceQeScalarOrRec(double v, double kappa, double volOfVol, double dt, double z) {
            return AdvanceAndersenQeDouble(v, kappa, volOfVol, dt, z);
        }

        Rec_ AdvanceQeScalarOrRec(const Rec_& v, const Rec_& kappa, const Rec_& volOfVol, double dt, const Rec_& z) {
            return AdvanceAndersenQeRec(v, kappa, volOfVol, dt, z);
        }

        double ComputeQeIv(double v, double vNext, double vBar, double kappa, double volOfVol, double dt, double sqrtVBarDt, double zVar) {
            return volOfVol > 1e-8 ? ((vNext - v - kappa * (1.0 - vBar) * dt) / volOfVol) : (sqrtVBarDt * zVar);
        }

        Rec_ ComputeQeIv(const Rec_& v,
                         const Rec_& vNext,
                         const Rec_& vBar,
                         const Rec_& kappa,
                         const Rec_& volOfVol,
                         double dt,
                         const Rec_& sqrtVBarDt,
                         const Rec_& zVar) {
            const Rec_ safeEta = AAD::Jit::Select(volOfVol > Rec_(1e-8), volOfVol, Rec_(1.0));
            const Rec_ exactIv = (vNext - v - kappa * (Rec_(1.0) - vBar) * Rec_(dt)) / safeEta;
            return AAD::Jit::Select(volOfVol > Rec_(1e-8), exactIv, sqrtVBarDt * zVar);
        }

        template <class T_, class ZAccess_>
        void AdvanceSlvQeIncrements(const PreparedSlvSetup_& setup,
                                    const SlvStep_& step,
                                    const T_& kappa,
                                    const T_& volOfVol,
                                    const ZAccess_& zAt,
                                    T_* v,
                                    T_* latentV,
                                    T_* vBarOut,
                                    Vector_<T_>* deltaM) {
            const size_t n = setup.nFactors_;
            const T_ zVar = zAt(n);
            const T_ vNext = AdvanceQeScalarOrRec(*v, kappa, volOfVol, step.dt_, zVar);
            const T_ vBar = T_(0.5) * (*v + vNext);
            const T_ sqrtVBarDt = SafePositiveSqrt(vBar * T_(step.dt_));
            const T_ iv = ComputeQeIv(*v, vNext, vBar, kappa, volOfVol, step.dt_, sqrtVBarDt, zVar);
            for (size_t i = 0; i < n; ++i) {
                T_ orth(0.0);
                for (size_t j = 0; j <= i; ++j)
                    orth += T_(setup.condRateLower_(static_cast<int>(i), static_cast<int>(j))) * zAt(j);
                (*deltaM)[i] = T_(setup.rhoV_[i]) * iv + sqrtVBarDt * orth;
            }
            *vBarOut = vBar;
            *v = vNext;
            *latentV = vNext;
        }

        template <class T_, class ZAccess_>
        void AdvanceSlvEulerIncrements(const PreparedSlvSetup_& setup,
                                       const SlvStep_& step,
                                       const T_& kappa,
                                       const T_& volOfVol,
                                       const ZAccess_& zAt,
                                       T_* v,
                                       T_* latentV,
                                       T_* vBarOut,
                                       Vector_<T_>* deltaM) {
            const size_t n = setup.nFactors_;
            Vector_<T_> corr(n + 1, T_(0.0));
            for (size_t i = 0; i < n + 1; ++i)
                for (size_t j = 0; j <= i; ++j)
                    corr[i] += T_(setup.driverLower_(static_cast<int>(i), static_cast<int>(j))) * zAt(j);
            const T_ sqrtV = SafePositiveSqrt(*v);
            *vBarOut = *v;
            *latentV += T_(step.dt_) * kappa * (T_(1.0) - *v) + volOfVol * T_(step.sqrtDt_) * sqrtV * corr[n];
            *v = Dal::max(*latentV, T_(0.0));
            for (size_t i = 0; i < n; ++i)
                (*deltaM)[i] = sqrtV * T_(step.sqrtDt_) * corr[i];
        }

        template <class T_>
        void UpdateSlvCovariance(const Matrix_<>& rateCorr, const Vector_<T_>& effG, const T_& vBar, double dt, Matrix_<T_>* y) {
            const size_t n = effG.size();
            for (size_t i = 0; i < n; ++i) {
                for (size_t j = 0; j <= i; ++j) {
                    const T_ inc = T_(dt * rateCorr(static_cast<int>(i), static_cast<int>(j))) * vBar * effG[i] * effG[j];
                    (*y)(static_cast<int>(i), static_cast<int>(j)) += inc;
                    (*y)(static_cast<int>(j), static_cast<int>(i)) = (*y)(static_cast<int>(i), static_cast<int>(j));
                }
            }
        }

        template <class T_>
        void AdvanceSlvStateOneStep(const PreparedSlvSetup_& setup,
                                    const SlvStep_& step,
                                    const Vector_<T_>& lev,
                                    const T_& shift,
                                    const T_& vBar,
                                    const Vector_<T_>& deltaM,
                                    const T_& zBridge,
                                    Vector_<T_>* x,
                                    Matrix_<T_>* y,
                                    T_* logN) {
            const size_t n = setup.nFactors_;
            Vector_<T_> effG(n), effHg(n), covH(n, T_(0.0));
            T_ bridgeBaseVar(0.0), noiseH(0.0), yHH(0.0);
            for (size_t i = 0; i < n; ++i) {
                effG[i] = lev[i] * T_(step.g_[i]);
                effHg[i] = T_(step.h_[i]) * effG[i];
                noiseH += effHg[i] * deltaM[i];
            }
            for (size_t i = 0; i < n; ++i) {
                T_ driftI(0.0);
                for (size_t j = 0; j < n; ++j) {
                    const double rho = setup.rateCorr_(static_cast<int>(i), static_cast<int>(j));
                    covH[i] += effG[i] * effG[j] * T_(rho * step.h_[j]);
                    bridgeBaseVar += effHg[i] * effHg[j] * T_(rho);
                    driftI += (*y)(static_cast<int>(i), static_cast<int>(j)) * T_(step.h_[j]);
                }
                yHH += T_(step.h_[i]) * driftI;
                (*x)[i] += T_(step.dt_) * driftI + T_(0.5 * step.dt_ * step.dt_) * vBar * covH[i] + effG[i] * deltaM[i];
            }
            UpdateSlvCovariance(setup.rateCorr_, effG, vBar, step.dt_, y);
            const T_ bVar = vBar * bridgeBaseVar * T_(step.dt_ * step.dt_ * step.dt_ / 12.0);
            *logN += T_(step.bankBase_) + T_(step.dt_) * shift + T_(0.5 * step.dt_ * step.dt_) * yHH + T_(2.0) * bVar +
                     T_(0.5 * step.dt_) * noiseH + SafePositiveSqrt(bVar) * zBridge;
        }

        double BilinearLookupTyped(const Vector_<>& shifts, const Vector_<>& times, const Matrix_<>& values, double time, double shift) {
            return BilinearLookupDouble(shifts, times, values, time, shift);
        }

        Rec_ BilinearLookupTyped(const Vector_<>& shifts, const Vector_<>& times, const Matrix_<Rec_>& values, double time, const Rec_& shift) {
            return BilinearLookupRec(shifts, times, values, time, shift);
        }

        template <class T_>
        void ComputeStepLeverage(const GSRFactorLeverageData_& levMeta,
                                 const Vector_<Matrix_<T_>>& surfaces,
                                 const SlvStep_& step,
                                 const Vector_<T_>& x,
                                 const T_& shift,
                                 Vector_<T_>* levOut) {
            if (!levMeta.perFactor_) {
                const T_ scalar = BilinearLookupTyped(levMeta.rateShifts_, levMeta.times_, surfaces[0], step.from_, shift);
                for (size_t i = 0; i < levOut->size(); ++i)
                    (*levOut)[i] = scalar;
                return;
            }
            for (size_t i = 0; i < levOut->size(); ++i) {
                const T_ coord = levMeta.useFactorCoordinate_ ? (T_(step.h_[i]) * x[i]) : shift;
                (*levOut)[i] = BilinearLookupTyped(levMeta.rateShifts_, levMeta.times_, surfaces[i], step.from_, coord);
            }
        }

        template <class T_>
        void RecordOptionsAtExpiry(const PreparedSlvSetup_& setup,
                                   size_t expIdx,
                                   const T_& logN,
                                   const Vector_<T_>& x,
                                   const Matrix_<T_>& y,
                                   Vector_<T_>* payoffsOut,
                                   T_* lastDfOut) {
            const T_ df = SafeExpNeg(logN);
            for (size_t o = 0; o < setup.preparedOpts_.size(); ++o)
                if (setup.preparedOpts_[o].expiryIdx_ == expIdx)
                    (*payoffsOut)[o] = EvaluateDiscountedOptionPayoff(setup.preparedOpts_[o], df, x, y);
            if (expIdx + 1 == setup.expiryTimes_.size())
                *lastDfOut = df;
        }

        template <class T_, class ZAccess_>
        void TraceOneSlvPath(const PreparedSlvSetup_& setup,
                             const GSRFactorLeverageData_& levMeta,
                             bool useQe,
                             const T_& kappa,
                             const T_& volOfVol,
                             const Vector_<Matrix_<T_>>& surfaces,
                             const ZAccess_& zStepAt,
                             Vector_<T_>* payoffsOut,
                             T_* lastDfOut) {
            const size_t n = setup.nFactors_;
            Vector_<T_> x(n, T_(0.0)), lev(n, T_(1.0)), deltaM(n, T_(0.0));
            Matrix_<T_> y(static_cast<int>(n), static_cast<int>(n), T_(0.0));
            T_ v(1.0), latentV(1.0), logN(0.0);
            size_t nextExp = 0;
            for (size_t s = 0; s < setup.steps_.size(); ++s) {
                const auto& step = setup.steps_[s];
                T_ shift(0.0);
                for (size_t i = 0; i < n; ++i)
                    shift += T_(step.h_[i]) * x[i];
                ComputeStepLeverage(levMeta, surfaces, step, x, shift, &lev);
                T_ vBar(1.0);
                const auto zAt = [&](size_t j) { return zStepAt(s, j); };
                if (useQe)
                    AdvanceSlvQeIncrements(setup, step, kappa, volOfVol, zAt, &v, &latentV, &vBar, &deltaM);
                else
                    AdvanceSlvEulerIncrements(setup, step, kappa, volOfVol, zAt, &v, &latentV, &vBar, &deltaM);
                AdvanceSlvStateOneStep(setup, step, lev, shift, vBar, deltaM, zStepAt(s, n + 1), &x, &y, &logN);
                while (nextExp < setup.expiryTimes_.size() && s + 1 == setup.expiryStepIdx_[nextExp])
                    RecordOptionsAtExpiry(setup, nextExp++, logN, x, y, payoffsOut, lastDfOut);
            }
        }

        Vector_<> PackModelActiveParams(const GSRSLVEnhancedModelData_& model) {
            Vector_<> out{model.kappa_, model.volOfVol_};
            for (const auto& mat : model.leverage_.factorSurfaces_)
                for (int r = 0; r < mat.Rows(); ++r)
                    for (int c = 0; c < mat.Cols(); ++c)
                        out.push_back(mat(r, c));
            return out;
        }

        size_t ActiveSlotForLabel(const GSRSLVEnhancedModelData_& model, const String_& label) {
            if (label == "kappa")
                return 0;
            if (label == "volOfVol")
                return 1;
            int f = 0, r = 0, c = 0;
            ParseLeverageLabel(label, model.leverage_.perFactor_, &f, &r, &c);
            const size_t nRows = model.leverage_.rateShifts_.size();
            const size_t nCols = model.leverage_.times_.size();
            return 2 + static_cast<size_t>(f) * nRows * nCols + static_cast<size_t>(r) * nCols + static_cast<size_t>(c);
        }

        template <class PackT_>
        void FillAntitheticSlvPack(Random_* gen, size_t dim, size_t activeCount, size_t pairsInPack, Vector_<>* draw, PackT_* space) {
            for (size_t d = 0; d < dim; ++d)
                space[activeCount + d].fill(0.0);
            for (size_t p = 0; p < pairsInPack; ++p) {
                gen->FillNormal(draw);
                for (size_t d = 0; d < dim; ++d) {
                    space[activeCount + d][2 * p] = (*draw)[d];
                    space[activeCount + d][2 * p + 1] = -(*draw)[d];
                }
            }
        }

        Vector_<Matrix_<Rec_>> MarkLeverageInputs(const Vector_<Matrix_<>>& srcSurfaces, AAD::Jit::RecordScope_* scope) {
            Vector_<Matrix_<Rec_>> surfaces(srcSurfaces.size());
            for (size_t f = 0; f < surfaces.size(); ++f) {
                const auto& src = srcSurfaces[f];
                surfaces[f] = Matrix_<Rec_>(src.Rows(), src.Cols());
                for (int r = 0; r < src.Rows(); ++r)
                    for (int c = 0; c < src.Cols(); ++c)
                        surfaces[f](r, c) = scope->MarkInput(src(r, c));
            }
            return surfaces;
        }

        template <class PackT_>
        void AccumulateSlvOptionAdjoints(const AAD::Jit::Kernel_& kernel,
                                         const Vector_<size_t>& activeSlots,
                                         size_t optIdx,
                                         size_t liveLanes,
                                         std::vector<PackT_>* space,
                                         double* priceAcc,
                                         Matrix_<>* jacOut) {
            for (size_t l = 0; l < liveLanes; ++l) {
                *priceAcc += (*space)[kernel.outputs_[optIdx]][l];
                (*space)[kernel.outputSeeds_[optIdx]][l] = 1.0;
            }
            kernel.ClearAdjoints(space->data());
            kernel.Reverse(space->data());
            (*space)[kernel.outputSeeds_[optIdx]].fill(0.0);
            for (size_t c = 0; c < activeSlots.size(); ++c) {
                double acc = 0.0;
                for (size_t l = 0; l < liveLanes; ++l)
                    acc += (*space)[kernel.primalPacks_ + activeSlots[c]][l];
                (*jacOut)(static_cast<int>(optIdx), static_cast<int>(c)) += acc;
            }
        }

        struct CompiledSlvKernel_ {
            AAD::Jit::Kernel_ kernel_;
            size_t nActive_ = 0;
            size_t nOpts_ = 0;
            size_t dim_ = 0;
            double lastInitialDf_ = 1.0;

            static std::optional<CompiledSlvKernel_> TryBuild(const GSRSLVEnhancedModelData_& model, const PreparedSlvSetup_& setup) {
                if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT")
                    return std::nullopt;
                try {
                    AAD::Jit::RecordScope_ scope;
                    scope.ShareOperations();
                    const Rec_ kappa = scope.MarkInput(model.kappa_);
                    const Rec_ volOfVol = scope.MarkInput(model.volOfVol_);
                    const auto surfaces = MarkLeverageInputs(model.leverage_.factorSurfaces_, &scope);
                    Vector_<Rec_> zVars;
                    zVars.reserve(setup.dim_);
                    for (size_t d = 0; d < setup.dim_; ++d)
                        zVars.push_back(scope.MarkInputNoDiff(0.0));

                    Vector_<Rec_> payoffs(setup.preparedOpts_.size(), Rec_(0.0));
                    Rec_ lastDf(1.0);
                    const bool useQe = (model.varianceScheme_ == GSRSLVVarianceScheme_::Value_::AndersenQE);
                    TraceOneSlvPath(
                        setup, model.leverage_, useQe, kappa, volOfVol, surfaces,
                        [&](size_t stepIdx, size_t driverIdx) { return zVars[stepIdx * setup.perStepDrivers_ + driverIdx]; }, &payoffs, &lastDf);

                    for (size_t o = 0; o < payoffs.size(); ++o)
                        scope.MarkOutput(payoffs[o]);
                    scope.MarkOutput(lastDf);
                    return CompiledSlvKernel_{scope.CompileWide(), scope.ActiveInputCount(), payoffs.size(), setup.dim_, setup.lastInitialDf_};
                } catch (...) {
                    return std::nullopt;
                }
            }

            static bool ShouldParallelSlv(size_t tasks) noexcept {
                const auto* pool = ThreadPool_::GetInstance();
                return tasks > 1 && pool->NumThreads() > 1 && !AAD::ProfilingActive();
            }

            struct ChunkPriceAcc_ {
                Vector_<> sumPay_;
                Vector_<> sumPaySq_;
                double sumDf_ = 0.0;
            };

            struct ChunkJacAcc_ {
                Vector_<> prices_;
                Matrix_<> jac_;
            };

            static std::pair<size_t, size_t> PlanSlvChunks(size_t nPairs, size_t pairsPerPack) {
                const size_t target = ShouldParallelSlv(nPairs / 64) ? std::max<size_t>(1, 4 * ThreadPool_::GetInstance()->NumThreads()) : 1;
                const size_t chunkPairs = target > 1 ? std::max<size_t>(pairsPerPack * 8, (nPairs + target - 1) / target) : nPairs;
                return {chunkPairs, (nPairs + chunkPairs - 1) / chunkPairs};
            }

            template <class PackT_>
            void EvalPriceChunkTyped(size_t pairStart,
                                     size_t pairCount,
                                     int seed,
                                     Vector_<>* draw,
                                     std::vector<PackT_>* space,
                                     ChunkPriceAcc_* acc) const {
                constexpr size_t PAIRS_PER_PACK = (sizeof(PackT_) / sizeof(double)) / 2;
                auto gen = New(RNGType_("MRG32"), seed, dim_, true);
                if (pairStart > 0)
                    gen->SkipNormalTo(pairStart);
                acc->sumPay_ = Vector_<>(nOpts_, 0.0);
                acc->sumPaySq_ = Vector_<>(nOpts_, 0.0);
                for (size_t done = 0; done < pairCount; done += PAIRS_PER_PACK) {
                    const size_t cnt = std::min(PAIRS_PER_PACK, pairCount - done);
                    FillAntitheticSlvPack(gen.get(), dim_, nActive_, cnt, draw, space->data());
                    kernel_.Forward(space->data());
                    for (size_t p = 0; p < cnt; ++p) {
                        acc->sumDf_ += (*space)[kernel_.outputs_[nOpts_]][2 * p] + (*space)[kernel_.outputs_[nOpts_]][2 * p + 1];
                        for (size_t o = 0; o < nOpts_; ++o) {
                            const double pairVal = 0.5 * ((*space)[kernel_.outputs_[o]][2 * p] + (*space)[kernel_.outputs_[o]][2 * p + 1]);
                            acc->sumPay_[o] += pairVal;
                            acc->sumPaySq_[o] += pairVal * pairVal;
                        }
                    }
                }
            }

            template <class PackT_>
            void EvalJacChunkTyped(const Vector_<size_t>& activeSlots,
                                   size_t pairStart,
                                   size_t pairCount,
                                   int seed,
                                   Vector_<>* draw,
                                   std::vector<PackT_>* space,
                                   ChunkJacAcc_* acc) const {
                constexpr size_t PAIRS_PER_PACK = (sizeof(PackT_) / sizeof(double)) / 2;
                auto gen = New(RNGType_("MRG32"), seed, dim_, true);
                if (pairStart > 0)
                    gen->SkipNormalTo(pairStart);
                acc->prices_ = Vector_<>(nOpts_, 0.0);
                acc->jac_ = Matrix_<>(static_cast<int>(nOpts_), static_cast<int>(activeSlots.size()), 0.0);
                for (size_t done = 0; done < pairCount; done += PAIRS_PER_PACK) {
                    const size_t cnt = std::min(PAIRS_PER_PACK, pairCount - done);
                    FillAntitheticSlvPack(gen.get(), dim_, nActive_, cnt, draw, space->data());
                    kernel_.Forward(space->data());
                    for (size_t o = 0; o < nOpts_; ++o)
                        AccumulateSlvOptionAdjoints(kernel_, activeSlots, o, 2 * cnt, space, &acc->prices_[o], &acc->jac_);
                }
            }

            GSRSLVEnhancedPricingResult_ FinalizePrices(const std::vector<ChunkPriceAcc_>& chunkAccs, size_t nPairs) const {
                Vector_<> sumPay(nOpts_, 0.0), sumPaySq(nOpts_, 0.0);
                double sumDf = 0.0;
                for (const auto& acc : chunkAccs) {
                    sumDf += acc.sumDf_;
                    for (size_t o = 0; o < nOpts_; ++o) {
                        sumPay[o] += acc.sumPay_[o];
                        sumPaySq[o] += acc.sumPaySq_[o];
                    }
                }
                GSRSLVEnhancedPricingResult_ out;
                out.prices_.Resize(nOpts_);
                out.standardErrors_.Resize(nOpts_);
                const double invPairs = 1.0 / static_cast<double>(nPairs);
                for (size_t o = 0; o < nOpts_; ++o) {
                    const double mean = sumPay[o] * invPairs;
                    const double var = std::max(0.0, sumPaySq[o] * invPairs - mean * mean);
                    out.prices_[o] = std::max(0.0, mean);
                    out.standardErrors_[o] = std::sqrt(var * invPairs);
                }
                out.numeraireMartingaleError_ = std::abs(sumDf / static_cast<double>(2 * nPairs) - lastInitialDf_);
                out.usedCompiledJit_ = true;
                AAD::Jit::RecordExecutionHit();
                return out;
            }

            void FinalizeJacobian(const std::vector<ChunkJacAcc_>& chunkAccs,
                                  size_t nActiveSlots,
                                  size_t nPairs,
                                  Vector_<>* pricesOut,
                                  Matrix_<>* jacOut) const {
                pricesOut->Resize(nOpts_);
                pricesOut->Fill(0.0);
                *jacOut = Matrix_<>(static_cast<int>(nOpts_), static_cast<int>(nActiveSlots), 0.0);
                for (const auto& acc : chunkAccs)
                    for (size_t o = 0; o < nOpts_; ++o) {
                        (*pricesOut)[o] += acc.prices_[o];
                        for (size_t c = 0; c < nActiveSlots; ++c)
                            (*jacOut)(static_cast<int>(o), static_cast<int>(c)) += acc.jac_(static_cast<int>(o), static_cast<int>(c));
                    }
                const double invTotal = 1.0 / static_cast<double>(2 * nPairs);
                for (size_t o = 0; o < nOpts_; ++o) {
                    (*pricesOut)[o] = std::max(0.0, (*pricesOut)[o] * invTotal);
                    for (size_t c = 0; c < nActiveSlots; ++c)
                        (*jacOut)(static_cast<int>(o), static_cast<int>(c)) *= invTotal;
                }
                AAD::Jit::CountSweep(true);
                AAD::Jit::RecordExecutionHit();
            }

            template <class PackT_>
            GSRSLVEnhancedPricingResult_ EvalPricesTyped(const Vector_<>& activeVals, size_t nPaths, int seed) const {
                constexpr size_t PAIRS_PER_PACK = (sizeof(PackT_) / sizeof(double)) / 2;
                const size_t nPairs = (nPaths + 1) / 2;
                const auto [chunkPairs, nChunks] = PlanSlvChunks(nPairs, PAIRS_PER_PACK);
                std::vector<ChunkPriceAcc_> chunkAccs(nChunks);
                const auto runRange = [&](size_t begin, size_t end) {
                    Vector_<> draw(dim_);
                    std::vector<PackT_> space(kernel_.workspacePacks_);
                    for (size_t i = 0; i < nActive_; ++i)
                        space[i].fill(activeVals[i]);
                    kernel_.Prepare(space.data());
                    for (size_t c = begin; c < end; ++c)
                        EvalPriceChunkTyped(c * chunkPairs, std::min(chunkPairs, nPairs - c * chunkPairs), seed, &draw, &space, &chunkAccs[c]);
                };
                if (ShouldParallelSlv(nChunks))
                    ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
                else
                    runRange(0, nChunks);
                return FinalizePrices(chunkAccs, nPairs);
            }

            template <class PackT_>
            void EvalJacobianTyped(const Vector_<>& activeVals,
                                   const Vector_<size_t>& activeSlots,
                                   size_t nPaths,
                                   int seed,
                                   Vector_<>* pricesOut,
                                   Matrix_<>* jacOut) const {
                constexpr size_t PAIRS_PER_PACK = (sizeof(PackT_) / sizeof(double)) / 2;
                const size_t nPairs = (nPaths + 1) / 2;
                const auto [chunkPairs, nChunks] = PlanSlvChunks(nPairs, PAIRS_PER_PACK);
                std::vector<ChunkJacAcc_> chunkAccs(nChunks);
                const auto runRange = [&](size_t begin, size_t end) {
                    Vector_<> draw(dim_);
                    std::vector<PackT_> space(kernel_.workspacePacks_);
                    for (size_t i = 0; i < nActive_; ++i)
                        space[i].fill(activeVals[i]);
                    kernel_.Prepare(space.data());
                    kernel_.ClearSeeds(space.data());
                    for (size_t c = begin; c < end; ++c)
                        EvalJacChunkTyped(activeSlots, c * chunkPairs, std::min(chunkPairs, nPairs - c * chunkPairs), seed, &draw, &space,
                                          &chunkAccs[c]);
                };
                if (ShouldParallelSlv(nChunks))
                    ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
                else
                    runRange(0, nChunks);
                FinalizeJacobian(chunkAccs, activeSlots.size(), nPairs, pricesOut, jacOut);
            }

            GSRSLVEnhancedPricingResult_ EvalPrices(const GSRSLVEnhancedModelData_& model, size_t nPaths, int seed) const {
                const auto vals = PackModelActiveParams(model);
                return kernel_.lanes_ == 8 ? EvalPricesTyped<AAD::Jit::Pack512_>(vals, nPaths, seed)
                                           : EvalPricesTyped<AAD::Jit::Pack_>(vals, nPaths, seed);
            }

            void EvalPricesAndJacobian(const GSRSLVEnhancedModelData_& model,
                                       const Vector_<size_t>& activeSlots,
                                       size_t nPaths,
                                       int seed,
                                       Vector_<>* pricesOut,
                                       Matrix_<>* jacOut) const {
                const auto vals = PackModelActiveParams(model);
                if (kernel_.lanes_ == 8)
                    EvalJacobianTyped<AAD::Jit::Pack512_>(vals, activeSlots, nPaths, seed, pricesOut, jacOut);
                else
                    EvalJacobianTyped<AAD::Jit::Pack_>(vals, activeSlots, nPaths, seed, pricesOut, jacOut);
            }
        };

        GSRSLVEnhancedPricingResult_ PriceSlvScalarFallback(const GSRSLVEnhancedModelData_& model,
                                                            const PreparedSlvSetup_& setup,
                                                            size_t nPaths,
                                                            int seed) {
            const size_t nOpts = setup.preparedOpts_.size();
            const size_t nPairs = (nPaths + 1) / 2;
            auto gen = New(RNGType_("MRG32"), seed, setup.dim_, true);
            Vector_<> normals(setup.dim_);
            Vector_<> sumPay(nOpts, 0.0), sumPaySq(nOpts, 0.0);
            Vector_<> onePay(nOpts, 0.0), pairPay(nOpts, 0.0);
            double sumDf = 0.0;
            const bool useQe = (model.varianceScheme_ == GSRSLVVarianceScheme_::Value_::AndersenQE);

            for (size_t pair = 0; pair < nPairs; ++pair) {
                gen->FillNormal(&normals);
                std::fill(pairPay.begin(), pairPay.end(), 0.0);
                for (const double sgn : {1.0, -1.0}) {
                    double lastDf = 1.0;
                    TraceOneSlvPath(
                        setup, model.leverage_, useQe, model.kappa_, model.volOfVol_, model.leverage_.factorSurfaces_,
                        [&](size_t s, size_t j) { return sgn * normals[s * setup.perStepDrivers_ + j]; }, &onePay, &lastDf);
                    sumDf += lastDf;
                    for (size_t o = 0; o < nOpts; ++o)
                        pairPay[o] += 0.5 * onePay[o];
                }
                for (size_t o = 0; o < nOpts; ++o) {
                    sumPay[o] += pairPay[o];
                    sumPaySq[o] += pairPay[o] * pairPay[o];
                }
            }
            GSRSLVEnhancedPricingResult_ out;
            out.prices_.Resize(nOpts);
            out.standardErrors_.Resize(nOpts);
            const double invPairs = 1.0 / static_cast<double>(nPairs);
            for (size_t o = 0; o < nOpts; ++o) {
                const double mean = sumPay[o] * invPairs;
                const double var = std::max(0.0, sumPaySq[o] * invPairs - mean * mean);
                out.prices_[o] = std::max(0.0, mean);
                out.standardErrors_[o] = std::sqrt(var * invPairs);
            }
            out.numeraireMartingaleError_ = std::abs(sumDf / static_cast<double>(2 * nPairs) - setup.lastInitialDf_);
            out.usedCompiledJit_ = false;
            return out;
        }

        void AppendSmoothingResiduals(const GSRSLVEnhancedModelData_& cand, double wSmooth, Vector_<>* rOut) {
            for (const auto& surf : cand.leverage_.factorSurfaces_) {
                for (int c = 0; c < surf.Cols(); ++c)
                    for (int r = 1; r + 1 < surf.Rows(); ++r)
                        rOut->push_back(wSmooth * (surf(r - 1, c) - 2.0 * surf(r, c) + surf(r + 1, c)));
                for (int r = 0; r < surf.Rows(); ++r)
                    for (int c = 1; c < surf.Cols(); ++c)
                        rOut->push_back(wSmooth * (surf(r, c) - surf(r, c - 1)));
            }
        }

        void AppendRegularizationResiduals(const GSRSLVEnhancedModelData_& cand,
                                           const Vector_<>& v,
                                           const Vector_<>& guessTheta,
                                           const Vector_<GSRSLVCalibrationParameter_>& parameters,
                                           const GSRSLVEnhancedCalibrationSettings_& settings,
                                           Vector_<>* rOut) {
            if (settings.priorWeight_ > 0.0) {
                const double wPrior = std::sqrt(settings.priorWeight_);
                for (size_t j = 0; j < parameters.size(); ++j)
                    rOut->push_back(wPrior * (v[j] - guessTheta[j]) / std::max(1e-8, parameters[j].scale_));
            }
            if (settings.smoothingWeight_ > 0.0)
                AppendSmoothingResiduals(cand, std::sqrt(settings.smoothingWeight_), rOut);
        }

        void FillSurfaceShiftSmoothCol(int nRows, int nCols, int rr, int cc, bool matchSurf, size_t col, double wSmooth, size_t* row, Matrix_<>* jac) {
            for (int c = 0; c < nCols; ++c) {
                for (int r = 1; r + 1 < nRows; ++r) {
                    if (matchSurf && c == cc) {
                        if (r - 1 == rr || r + 1 == rr)
                            (*jac)(static_cast<int>(*row), static_cast<int>(col)) = wSmooth;
                        else if (r == rr)
                            (*jac)(static_cast<int>(*row), static_cast<int>(col)) = -2.0 * wSmooth;
                    }
                    ++(*row);
                }
            }
        }

        void FillSurfaceTimeSmoothCol(int nRows, int nCols, int rr, int cc, bool matchSurf, size_t col, double wSmooth, size_t* row, Matrix_<>* jac) {
            for (int r = 0; r < nRows; ++r) {
                for (int c = 1; c < nCols; ++c) {
                    if (matchSurf && r == rr) {
                        if (c == cc)
                            (*jac)(static_cast<int>(*row), static_cast<int>(col)) = wSmooth;
                        else if (c - 1 == cc)
                            (*jac)(static_cast<int>(*row), static_cast<int>(col)) = -wSmooth;
                    }
                    ++(*row);
                }
            }
        }

        void FillSmoothingJacobianCol(const GSRSLVEnhancedModelData_& model,
                                      const String_& label,
                                      size_t col,
                                      size_t rowBase,
                                      double wSmooth,
                                      Matrix_<>* jac) {
            if (label == "kappa" || label == "volOfVol")
                return;
            int f = 0, rr = 0, cc = 0;
            ParseLeverageLabel(label, model.leverage_.perFactor_, &f, &rr, &cc);
            size_t row = rowBase;
            for (size_t sf = 0; sf < model.leverage_.factorSurfaces_.size(); ++sf) {
                const auto& surf = model.leverage_.factorSurfaces_[sf];
                const bool matchSurf = (static_cast<int>(sf) == f);
                FillSurfaceShiftSmoothCol(surf.Rows(), surf.Cols(), rr, cc, matchSurf, col, wSmooth, &row, jac);
                FillSurfaceTimeSmoothCol(surf.Rows(), surf.Cols(), rr, cc, matchSurf, col, wSmooth, &row, jac);
            }
        }

        void BuildNormalEquations(const Matrix_<>& jac, const Vector_<>& rCur, Matrix_<>* jtj, Vector_<>* g, double* gradInfOut) {
            const size_t nR = rCur.size();
            const size_t m = static_cast<size_t>(jac.Cols());
            *jtj = Matrix_<>(static_cast<int>(m), static_cast<int>(m), 0.0);
            g->Resize(m);
            double gradInf = 0.0;
            for (size_t a = 0; a < m; ++a) {
                double ga = 0.0;
                for (size_t i = 0; i < nR; ++i)
                    ga += jac(static_cast<int>(i), static_cast<int>(a)) * rCur[i];
                (*g)[a] = -ga;
                gradInf = std::max(gradInf, std::abs(ga));
                for (size_t b = a; b < m; ++b) {
                    double s = 0.0;
                    for (size_t i = 0; i < nR; ++i)
                        s += jac(static_cast<int>(i), static_cast<int>(a)) * jac(static_cast<int>(i), static_cast<int>(b));
                    (*jtj)(static_cast<int>(a), static_cast<int>(b)) = s;
                    (*jtj)(static_cast<int>(b), static_cast<int>(a)) = s;
                }
            }
            *gradInfOut = gradInf;
        }

        void ComputeJacobianDiagnostics(const Matrix_<>& jac, int* rankOut, double* condOut) {
            double diagMax = 0.0;
            double diagMin = std::numeric_limits<double>::max();
            int rank = 0;
            for (int j = 0; j < jac.Cols(); ++j) {
                double colNormSq = 0.0;
                for (int i = 0; i < jac.Rows(); ++i)
                    colNormSq += jac(i, j) * jac(i, j);
                if (colNormSq > 1e-12) {
                    ++rank;
                    diagMax = std::max(diagMax, colNormSq);
                    diagMin = std::min(diagMin, colNormSq);
                }
            }
            *rankOut = rank;
            *condOut = (rank > 0 && diagMin > 0.0) ? std::sqrt(diagMax / diagMin) : std::numeric_limits<double>::infinity();
        }

        void ValidateStrictlyIncreasingGrid(const Vector_<>& grid, bool requireNonNeg, const char* msg) {
            REQUIRE(!grid.empty(), msg);
            for (size_t i = 0; i < grid.size(); ++i)
                REQUIRE(std::isfinite(grid[i]) && (!requireNonNeg || grid[i] >= 0.0) && (i == 0 || grid[i] > grid[i - 1]), msg);
        }

        void ValidatePositiveSurface(const Matrix_<>& mat, size_t expectedRows, size_t expectedCols) {
            REQUIRE(mat.Rows() == static_cast<int>(expectedRows) && mat.Cols() == static_cast<int>(expectedCols),
                    "InvalidGSRFactorLeverage: surface dimensions must match rateShifts x times");
            for (int r = 0; r < mat.Rows(); ++r)
                for (int c = 0; c < mat.Cols(); ++c)
                    REQUIRE(std::isfinite(mat(r, c)) && mat(r, c) > 0.0,
                            "InvalidGSRFactorLeverage: leverage values must be finite and strictly positive");
        }

        struct SlvCalContext_ {
            const GSRSLVEnhancedModelData_& baseModel_;
            const Vector_<EuropeanRateOption_>& quoteOpts_;
            const Vector_<>& targetPrices_;
            const Vector_<>& weights_;
            const Vector_<GSRSLVCalibrationParameter_>& parameters_;
            const Vector_<>& guessTheta_;
            const GSRSLVEnhancedCalibrationSettings_& settings_;
            const std::optional<CompiledSlvKernel_>& compiled_;
            const PreparedSlvSetup_& setup_;
            int evals_ = 0;

            GSRSLVEnhancedModelData_ MakeCandidate(const Vector_<>& v) const {
                GSRSLVEnhancedModelData_ cand = baseModel_;
                for (size_t j = 0; j < parameters_.size(); ++j)
                    cand.SetParameter(parameters_[j].label_, std::clamp(v[j], parameters_[j].lower_, parameters_[j].upper_));
                return cand;
            }

            std::pair<Vector_<>, double> EvalResiduals(const Vector_<>& v, Vector_<>* pricesOut) {
                const auto cand = MakeCandidate(v);
                const auto pr = compiled_.has_value()
                                    ? compiled_->EvalPrices(cand, settings_.pricingPaths_, settings_.pricingSeed_)
                                    : PriceSlvScalarFallback(cand, setup_, settings_.pricingPaths_, settings_.pricingSeed_);
                ++evals_;
                if (pricesOut != nullptr)
                    *pricesOut = pr.prices_;
                Vector_<> r;
                for (size_t i = 0; i < quoteOpts_.size(); ++i)
                    r.push_back(weights_[i] * (pr.prices_[i] - targetPrices_[i]));
                AppendRegularizationResiduals(cand, v, guessTheta_, parameters_, settings_, &r);
                double obj = 0.0;
                for (double ri : r)
                    obj += 0.5 * ri * ri;
                return {std::move(r), obj};
            }

            void EvalJacobianJit(const Vector_<>& theta, const Vector_<size_t>& activeIdx, Matrix_<>* jac) {
                const size_t nQ = quoteOpts_.size();
                const size_t m = activeIdx.size();
                const auto cand = MakeCandidate(theta);
                Vector_<size_t> activeSlots(m);
                for (size_t col = 0; col < m; ++col)
                    activeSlots[col] = ActiveSlotForLabel(cand, parameters_[activeIdx[col]].label_);
                Vector_<> dummyPrices;
                Matrix_<> priceJac;
                compiled_->EvalPricesAndJacobian(cand, activeSlots, settings_.pricingPaths_, settings_.pricingSeed_, &dummyPrices, &priceJac);
                ++evals_;
                for (size_t i = 0; i < nQ; ++i)
                    for (size_t col = 0; col < m; ++col)
                        (*jac)(static_cast<int>(i), static_cast<int>(col)) = weights_[i] * priceJac(static_cast<int>(i), static_cast<int>(col));
                FillRegJacobianRows(cand, activeIdx, nQ, jac);
            }

            void FillRegJacobianRows(const GSRSLVEnhancedModelData_& cand, const Vector_<size_t>& activeIdx, size_t nQ, Matrix_<>* jac) const {
                if (settings_.priorWeight_ > 0.0) {
                    const double wPrior = std::sqrt(settings_.priorWeight_);
                    for (size_t col = 0; col < activeIdx.size(); ++col) {
                        const size_t j = activeIdx[col];
                        (*jac)(static_cast<int>(nQ + j), static_cast<int>(col)) = wPrior / std::max(1e-8, parameters_[j].scale_);
                    }
                }
                const size_t smoothBase = nQ + (settings_.priorWeight_ > 0.0 ? parameters_.size() : 0U);
                if (settings_.smoothingWeight_ > 0.0) {
                    const double wSmooth = std::sqrt(settings_.smoothingWeight_);
                    for (size_t col = 0; col < activeIdx.size(); ++col)
                        FillSmoothingJacobianCol(cand, parameters_[activeIdx[col]].label_, col, smoothBase, wSmooth, jac);
                }
            }

            void EvalJacobianFd(const Vector_<>& theta, const Vector_<size_t>& activeIdx, size_t nR, Matrix_<>* jac) {
                for (size_t col = 0; col < activeIdx.size(); ++col) {
                    const size_t j = activeIdx[col];
                    const double h = settings_.fdBump_ * parameters_[j].scale_;
                    const double upVal = std::min(parameters_[j].upper_, theta[j] + h);
                    const double dnVal = std::max(parameters_[j].lower_, theta[j] - h);
                    const double span = upVal - dnVal;
                    if (span <= 1e-12)
                        continue;
                    Vector_<> tUp = theta, tDn = theta;
                    tUp[j] = upVal;
                    tDn[j] = dnVal;
                    const auto [rUp, oUp] = EvalResiduals(tUp, nullptr);
                    const auto [rDn, oDn] = EvalResiduals(tDn, nullptr);
                    static_cast<void>(oUp);
                    static_cast<void>(oDn);
                    for (size_t i = 0; i < nR; ++i)
                        (*jac)(static_cast<int>(i), static_cast<int>(col)) = (rUp[i] - rDn[i]) / span;
                }
            }

            Matrix_<> EvalJacobian(const Vector_<>& theta, const Vector_<size_t>& activeIdx, size_t nR) {
                Matrix_<> jac(static_cast<int>(nR), static_cast<int>(activeIdx.size()), 0.0);
                if (settings_.useJitAadJacobian_ && compiled_.has_value())
                    EvalJacobianJit(theta, activeIdx, &jac);
                else
                    EvalJacobianFd(theta, activeIdx, nR, &jac);
                return jac;
            }
        };

        bool TryLmStep(SlvCalContext_* ctx,
                       const Vector_<size_t>& activeIdx,
                       const Matrix_<>& jtj,
                       const Vector_<>& g,
                       double* lambda,
                       Vector_<>* theta,
                       Vector_<>* rCur,
                       double* objCur,
                       bool* converged) {
            const size_t m = activeIdx.size();
            for (int trial = 0; trial < 8; ++trial) {
                Matrix_<> damped = jtj;
                for (size_t a = 0; a < m; ++a)
                    damped(static_cast<int>(a), static_cast<int>(a)) += (*lambda) * std::max(1.0, jtj(static_cast<int>(a), static_cast<int>(a)));
                Vector_<> step;
                SolveLinearSystem(damped, g, &step);
                Vector_<> candTheta = *theta;
                double stepInf = 0.0;
                for (size_t col = 0; col < m; ++col) {
                    const size_t j = activeIdx[col];
                    candTheta[j] = std::clamp((*theta)[j] + step[col], ctx->parameters_[j].lower_, ctx->parameters_[j].upper_);
                    stepInf = std::max(stepInf, std::abs(candTheta[j] - (*theta)[j]));
                }
                if (stepInf <= 1e-8) {
                    *converged = true;
                    return true;
                }
                const auto [rCand, objCand] = ctx->EvalResiduals(candTheta, nullptr);
                if (objCand < *objCur) {
                    const double relImprov = (*objCur - objCand) / std::max(1.0, *objCur);
                    *theta = std::move(candTheta);
                    *rCur = std::move(rCand);
                    *objCur = objCand;
                    *lambda = std::max(1e-5, (*lambda) * 0.35);
                    if (relImprov < 1e-5)
                        *converged = true;
                    return true;
                }
                *lambda = std::min(1e6, (*lambda) * 4.0);
            }
            return false;
        }

        void CopyQuoteJacobian(const Matrix_<>& jac, Matrix_<>* dst) {
            if (dst == nullptr)
                return;
            for (int i = 0; i < dst->Rows(); ++i)
                for (int j = 0; j < dst->Cols(); ++j)
                    (*dst)(i, j) = jac(i, j);
        }

        bool RunLmSubset(SlvCalContext_* ctx,
                         const Vector_<size_t>& activeIdx,
                         int maxIters,
                         Vector_<>* theta,
                         int* totalIters,
                         Matrix_<>* lastQuoteJac) {
            if (activeIdx.empty())
                return false;
            auto [rCur, objCur] = ctx->EvalResiduals(*theta, nullptr);
            double lambda = 1e-2;
            bool converged = false;
            for (int iter = 0; iter < maxIters; ++iter) {
                ++(*totalIters);
                const Matrix_<> jac = ctx->EvalJacobian(*theta, activeIdx, rCur.size());
                CopyQuoteJacobian(jac, lastQuoteJac);
                Matrix_<> jtj;
                Vector_<> g;
                double gradInf = 0.0;
                BuildNormalEquations(jac, rCur, &jtj, &g, &gradInf);
                if (gradInf <= ctx->settings_.gradientTolerance_)
                    return true;
                if (!TryLmStep(ctx, activeIdx, jtj, g, &lambda, theta, &rCur, &objCur, &converged) || converged)
                    break;
            }
            return converged;
        }

        void RunOptionalStagedWarmup(SlvCalContext_* ctx,
                                     const Vector_<GSRSLVCalibrationParameter_>& parameters,
                                     const GSRSLVEnhancedCalibrationSettings_& settings,
                                     Vector_<>* theta,
                                     int* totalIters) {
            if (!settings.staged_)
                return;
            Vector_<size_t> stochIdx, levIdx;
            for (size_t j = 0; j < parameters.size(); ++j)
                ((parameters[j].label_ == "kappa" || parameters[j].label_ == "volOfVol") ? stochIdx : levIdx).push_back(j);
            if (!stochIdx.empty() && !levIdx.empty())
                static_cast<void>(RunLmSubset(ctx, levIdx, std::max(3, settings.maxIterations_ / 3), theta, totalIters, nullptr));
        }

        void PopulateCalibrationValidation(const GSRSLVEnhancedModelData_& current,
                                           const Vector_<VolQuote_>& quotes,
                                           const Vector_<VolQuoteValue_>& mktQuotes,
                                           const Vector_<EuropeanRateOption_>& quoteOpts,
                                           const Vector_<VolQuote_>& heldOut,
                                           const GSRSLVEnhancedCalibrationSettings_& settings,
                                           GSRSLVEnhancedCalibrationResult_* res) {
            const auto& curve = *current.gaussian_->curve_;
            const auto finalPrice = PriceGSRSLVEnhanced(current, quoteOpts, settings.pricingPaths_, settings.pricingSeed_);
            GSRSLVEnhancedModelData_ fineModel = current;
            fineModel.maxStep_ = 0.5 * current.maxStep_;
            const auto valPrice = PriceGSRSLVEnhanced(fineModel, quoteOpts, settings.validationPaths_, settings.validationSeed_);
            const size_t nQ = quotes.size();

            res->modelPrices_ = finalPrice.prices_;
            res->standardErrors_ = finalPrice.standardErrors_;
            res->validationPrices_ = valPrice.prices_;
            res->validationStandardErrors_ = valPrice.standardErrors_;
            res->numericalErrors_.Resize(nQ);
            res->modelNormalIvs_.Resize(nQ);
            res->marketNormalIvs_.Resize(nQ);

            double sqInBp = 0.0;
            bool numPass = true;
            for (size_t i = 0; i < nQ; ++i) {
                res->modelNormalIvs_[i] = ComputeNormalIv(curve, quoteOpts[i], finalPrice.prices_[i]);
                res->marketNormalIvs_[i] = quotes[i].volatility_;
                const double diffBp = (res->modelNormalIvs_[i] - res->marketNormalIvs_[i]) * 1e4;
                sqInBp += diffBp * diffBp;
                const double numErr = std::abs(finalPrice.prices_[i] - valPrice.prices_[i]);
                res->numericalErrors_[i] = numErr;
                const double fineIv = ComputeNormalIv(curve, quoteOpts[i], valPrice.prices_[i]);
                res->maxNumericalErrorBp_ = std::max(res->maxNumericalErrorBp_, std::abs(res->modelNormalIvs_[i] - fineIv) * 1e4);
                const double combSe = std::hypot(finalPrice.standardErrors_[i], valPrice.standardErrors_[i]);
                if (numErr > std::max(settings.validationSigma_ * combSe, 0.5e-4 * mktQuotes[i].vega_))
                    numPass = false;
            }
            res->inSampleIvRmseBp_ = std::sqrt(sqInBp / static_cast<double>(nQ));
            res->numericalValidationPassed_ = numPass;

            if (heldOut.empty())
                return;
            Vector_<EuropeanRateOption_> hoOpts;
            for (const auto& q : heldOut)
                hoOpts.push_back(q.option_);
            const auto hoPrice = PriceGSRSLVEnhanced(fineModel, hoOpts, settings.validationPaths_, settings.validationSeed_ + 37);
            res->heldOutPrices_ = hoPrice.prices_;
            res->heldOutModelNormalIvs_.Resize(heldOut.size());
            res->heldOutMarketNormalIvs_.Resize(heldOut.size());
            double sqHoBp = 0.0;
            for (size_t i = 0; i < heldOut.size(); ++i) {
                res->heldOutModelNormalIvs_[i] = ComputeNormalIv(curve, hoOpts[i], hoPrice.prices_[i]);
                res->heldOutMarketNormalIvs_[i] = heldOut[i].volatility_;
                const double diffBp = (res->heldOutModelNormalIvs_[i] - res->heldOutMarketNormalIvs_[i]) * 1e4;
                sqHoBp += diffBp * diffBp;
            }
            res->heldOutIvRmseBp_ = std::sqrt(sqHoBp / static_cast<double>(heldOut.size()));
        }
    } // namespace

    void GSRFactorLeverageData_::Validate(size_t numFactors) const {
        ValidateStrictlyIncreasingGrid(rateShifts_, false, "InvalidGSRFactorLeverage: rateShifts must be finite and strictly increasing");
        ValidateStrictlyIncreasingGrid(times_, true, "InvalidGSRFactorLeverage: times must be finite, non-negative, and strictly increasing");
        const size_t expectedSurfaces = perFactor_ ? numFactors : 1;
        REQUIRE(factorSurfaces_.size() == expectedSurfaces, "InvalidGSRFactorLeverage: factorSurfaces count mismatch");
        for (const auto& mat : factorSurfaces_)
            ValidatePositiveSurface(mat, rateShifts_.size(), times_.size());
    }

    GSRFactorLeverageData_ GSRFactorLeverageData_::FromScalar(const GSRLeverageData_& scalar) {
        return {false, true, scalar.rateShifts_, scalar.times_, {scalar.values_}};
    }

    GSRFactorLeverageData_ GSRFactorLeverageData_::UniformPerFactor(size_t numFactors,
                                                                    const Vector_<>& rateShifts,
                                                                    const Vector_<>& times,
                                                                    double initialValue,
                                                                    bool useFactorCoordinate) {
        GSRFactorLeverageData_ out;
        out.perFactor_ = true;
        out.useFactorCoordinate_ = useFactorCoordinate;
        out.rateShifts_ = rateShifts;
        out.times_ = times;
        out.factorSurfaces_.Resize(numFactors);
        for (size_t f = 0; f < numFactors; ++f)
            out.factorSurfaces_[f] = Matrix_<>(static_cast<int>(rateShifts.size()), static_cast<int>(times.size()), initialValue);
        out.Validate(numFactors);
        return out;
    }

    void GSRSLVEnhancedModelData_::Validate() const {
        REQUIRE(bool(gaussian_), "InvalidGSRSLVEnhancedModel: null gaussian model");
        const size_t n = gaussian_->vol_->factorNames_.size();
        leverage_.Validate(n);
        REQUIRE(std::isfinite(kappa_) && kappa_ >= 0.0 && std::isfinite(volOfVol_) && volOfVol_ >= 0.0,
                "InvalidGSRSLVEnhancedModel: kappa and volOfVol must be finite and non-negative");
        REQUIRE(std::isfinite(maxStep_) && maxStep_ > 0.0, "InvalidGSRSLVEnhancedModel: maxStep must be finite and positive");
        REQUIRE(varianceScheme_ != GSRSLVVarianceScheme_::Value_::_NOT_SET, "InvalidGSRSLVEnhancedModel: varianceScheme must be set");
        REQUIRE(varianceCorrelations_.empty() || varianceCorrelations_.size() == n,
                "InvalidGSRSLVEnhancedModel: varianceCorrelations must be empty or match factor count");
        static_cast<void>(AAD::CovarianceFactor(DriverCorrelation()));
    }

    Matrix_<> GSRSLVEnhancedModelData_::DriverCorrelation() const {
        const int n = static_cast<int>(gaussian_->vol_->factorNames_.size());
        Matrix_<> corr(n + 1, n + 1, 0.0);
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j)
                corr(i, j) = gaussian_->vol_->correlations_(i, j);
            const double rv = varianceCorrelations_.empty() ? 0.0 : varianceCorrelations_[static_cast<size_t>(i)];
            corr(i, n) = corr(n, i) = rv;
        }
        corr(n, n) = 1.0;
        return corr;
    }

    Vector_<String_> GSRSLVEnhancedModelData_::ParameterLabels() const {
        Vector_<String_> labels{"kappa", "volOfVol"};
        const int nRows = static_cast<int>(leverage_.rateShifts_.size());
        const int nCols = static_cast<int>(leverage_.times_.size());
        for (size_t f = 0; f < leverage_.factorSurfaces_.size(); ++f) {
            const String_ prefix = leverage_.perFactor_ ? ("leverage:" + String::FromInt(static_cast<int>(f)) + ":") : String_("leverage:");
            for (int r = 0; r < nRows; ++r)
                for (int c = 0; c < nCols; ++c)
                    labels.push_back(prefix + String::FromInt(r) + ":" + String::FromInt(c));
        }
        return labels;
    }

    double GSRSLVEnhancedModelData_::GetParameter(const String_& label) const {
        if (label == "kappa")
            return kappa_;
        if (label == "volOfVol")
            return volOfVol_;
        int f = 0, r = 0, c = 0;
        ParseLeverageLabel(label, leverage_.perFactor_, &f, &r, &c);
        return leverage_.factorSurfaces_[static_cast<size_t>(f)](r, c);
    }

    void GSRSLVEnhancedModelData_::SetParameter(const String_& label, double value) {
        if (label == "kappa") {
            kappa_ = value;
            return;
        }
        if (label == "volOfVol") {
            volOfVol_ = value;
            return;
        }
        int f = 0, r = 0, c = 0;
        ParseLeverageLabel(label, leverage_.perFactor_, &f, &r, &c);
        leverage_.factorSurfaces_[static_cast<size_t>(f)](r, c) = value;
    }

    GSRSLVEnhancedPricingResult_ PriceGSRSLVEnhanced(const GSRSLVEnhancedModelData_& model,
                                                     const Vector_<EuropeanRateOption_>& options,
                                                     size_t nPaths,
                                                     int seed) {
        model.Validate();
        REQUIRE(!options.empty() && nPaths >= 2, "InvalidGSRSLVEnhancedPricing: options must be non-empty and nPaths >= 2");
        const auto setup = PrepareSlvSetup(model, options);
        if (const auto compiled = CompiledSlvKernel_::TryBuild(model, setup); compiled.has_value())
            return compiled->EvalPrices(model, nPaths, seed);
        return PriceSlvScalarFallback(model, setup, nPaths, seed);
    }

    GSRSLVEnhancedCalibrationResult_ CalibrateGSRSLVEnhanced(const GSRSLVEnhancedModelData_& initial,
                                                             const Vector_<VolQuote_>& quotes,
                                                             const Vector_<GSRSLVCalibrationParameter_>& parameters,
                                                             const GSRSLVEnhancedCalibrationSettings_& settings,
                                                             const Vector_<VolQuote_>& heldOut) {
        initial.Validate();
        REQUIRE(!quotes.empty() && !parameters.empty(), "InvalidGSRSLVEnhancedCalibration: quotes and parameters must be non-empty");

        const auto& curve = *initial.gaussian_->curve_;
        const auto mktQuotes = ConvertVolQuotes(curve, quotes);
        const size_t nQ = quotes.size();
        const size_t nP = parameters.size();
        Vector_<EuropeanRateOption_> quoteOpts;
        Vector_<> targetPrices(nQ), weights(nQ);
        for (size_t i = 0; i < nQ; ++i) {
            quoteOpts.push_back(quotes[i].option_);
            targetPrices[i] = mktQuotes[i].price_;
            weights[i] = 1.0 / (std::max(1e-8, mktQuotes[i].vega_) * std::max(1e-6, quotes[i].priceScale_));
        }

        const auto setup = PrepareSlvSetup(initial, quoteOpts);
        const auto compiled = CompiledSlvKernel_::TryBuild(initial, setup);
        Vector_<> theta(nP);
        for (size_t j = 0; j < nP; ++j)
            theta[j] = std::clamp(initial.GetParameter(parameters[j].label_), parameters[j].lower_, parameters[j].upper_);

        SlvCalContext_ ctx{initial, quoteOpts, targetPrices, weights, parameters, theta, settings, compiled, setup, 0};
        int totalIters = 0;
        RunOptionalStagedWarmup(&ctx, parameters, settings, &theta, &totalIters);

        Vector_<size_t> allIdx(nP);
        std::iota(allIdx.begin(), allIdx.end(), size_t{0});
        Matrix_<> lastQuoteJac(static_cast<int>(nQ), static_cast<int>(nP), 0.0);
        const bool converged = RunLmSubset(&ctx, allIdx, settings.maxIterations_, &theta, &totalIters, &lastQuoteJac);

        const GSRSLVEnhancedModelData_ current = ctx.MakeCandidate(theta);
        GSRSLVEnhancedCalibrationResult_ res;
        res.model_ = current;
        res.marketPrices_ = targetPrices;
        res.parameters_ = theta;
        res.converged_ = converged;
        res.usedCompiledJit_ = compiled.has_value();
        res.iterations_ = totalIters;
        res.evaluations_ = ctx.evals_;
        ComputeJacobianDiagnostics(lastQuoteJac, &res.jacobianRank_, &res.jacobianConditionEstimate_);
        PopulateCalibrationValidation(current, quotes, mktQuotes, quoteOpts, heldOut, settings, &res);
        return res;
    }
} // namespace Dal
