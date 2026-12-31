#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <sstream>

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
        double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

        double NormCdf(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }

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

        double BilinearLookup(const Vector_<>& shifts, const Vector_<>& times, const Matrix_<>& values, double time, double shift) {
            const auto lookupAtRow = [&](int row) {
                if (time <= times.front())
                    return values(row, 0);
                if (time >= times.back())
                    return values(row, values.Cols() - 1);
                const int hi = static_cast<int>(std::upper_bound(times.begin(), times.end(), time) - times.begin());
                const double w = (time - times[static_cast<size_t>(hi - 1)]) / (times[static_cast<size_t>(hi)] - times[static_cast<size_t>(hi - 1)]);
                return (1.0 - w) * values(row, hi - 1) + w * values(row, hi);
            };
            if (shift <= shifts.front())
                return lookupAtRow(0);
            if (shift >= shifts.back())
                return lookupAtRow(values.Rows() - 1);
            const int hi = static_cast<int>(std::upper_bound(shifts.begin(), shifts.end(), shift) - shifts.begin());
            const double w = (shift - shifts[static_cast<size_t>(hi - 1)]) / (shifts[static_cast<size_t>(hi)] - shifts[static_cast<size_t>(hi - 1)]);
            return (1.0 - w) * lookupAtRow(hi - 1) + w * lookupAtRow(hi);
        }

        // Exact Andersen (2008) QE CIR variance transition for dv = kappa*(1 - v) dt + eta*sqrt(v) dZ.
        double AdvanceAndersenQe(double v, double kappa, double eta, double dt, double zVar) {
            const double vPos = std::max(0.0, v);
            const double e = std::exp(-kappa * dt);
            const double m = 1.0 + (vPos - 1.0) * e;
            if (eta <= 1e-15)
                return std::max(0.0, m);

            const double scaledWidth = dt * ExpM1Ratio(-kappa * dt); // (1 - exp(-kappa * dt)) / kappa, smooth at kappa = 0.
            const double s2 = vPos * eta * eta * e * scaledWidth + 0.5 * eta * eta * kappa * scaledWidth * scaledWidth;
            if (s2 <= 1e-30 || m <= 1e-15)
                return std::max(0.0, m);

            const double psi = s2 / (m * m);
            constexpr double PSI_CRITICAL = 1.5;
            if (psi <= PSI_CRITICAL) {
                const double invPsi = 2.0 / psi;
                const double b2 = invPsi - 1.0 + std::sqrt(invPsi) * std::sqrt(std::max(0.0, invPsi - 1.0));
                const double b = std::sqrt(std::max(0.0, b2));
                const double a = m / (1.0 + b2);
                const double term = b + zVar;
                return a * term * term;
            }
            const double p = (psi - 1.0) / (psi + 1.0);
            const double u = NormCdf(zVar);
            if (u <= p)
                return 0.0;
            const double beta = (1.0 - p) / m;
            const double ratio = (1.0 - p) / std::max(1e-15, 1.0 - u);
            return std::log(std::max(1.0, ratio)) / beta;
        }

        double OptionExpiryTime(const Date_& evalDate, const EuropeanRateOption_& opt) {
            return std::visit([&](const auto& item) { return (item.expiry_ - evalDate) / DAYS_PER_YEAR; }, opt);
        }

        struct PreparedOptionAtExpiry_ {
            size_t expiryIdx_ = 0;
            bool isCall_ = true;
            double strike_ = 0.0;
            // Smooth unbiased linear control variate: Y = df*max(S,0) - cvBeta_ * (df*S - exactSignedForwardPv_).
            // cvBeta_ = Phi(exactSignedForwardPv_ / scale) is C^infinity in strike and independent of calibrated parameters.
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

        double EvalStateBond(const PreparedOptionAtExpiry_::CashflowBond_& b, const Vector_<>& x, const Matrix_<>& y) {
            double exponent = b.initialLogRatio_;
            const size_t n = b.loading_.size();
            for (size_t i = 0; i < n; ++i) {
                exponent -= b.loading_[i] * x[i];
                for (size_t j = 0; j < n; ++j)
                    exponent -= 0.5 * b.loading_[i] * y(static_cast<int>(i), static_cast<int>(j)) * b.loading_[j];
            }
            return std::exp(exponent);
        }

        // Evaluates the discounted variance-reduced payoff:
        //   df * max(S, 0) - cvBeta_ * (df * S - exactSignedForwardPv_)
        // Smooth in strike (zero discontinuity across ATM) and unbiased whenever E[df * S] == exactSignedForwardPv_.
        double EvaluateDiscountedOptionPayoff(const PreparedOptionAtExpiry_& opt, double df, const Vector_<>& x, const Matrix_<>& y) {
            const double sign = opt.isCall_ ? 1.0 : -1.0;
            double signedIntrinsic = 0.0;
            if (opt.isBondOption_) {
                const double pMat = EvalStateBond(opt.bondOptMaturity_, x, y);
                signedIntrinsic = sign * (pMat - opt.strike_);
            } else if (opt.isCaplet_) {
                const double pS = EvalStateBond(opt.capStartBond_, x, y);
                const double pE = EvalStateBond(opt.capEndBond_, x, y);
                const double pP = EvalStateBond(opt.capPayBond_, x, y);
                const double rate = (opt.capScale_ * pS / pE - 1.0) / opt.capIndexAccrual_;
                signedIntrinsic = opt.capCouponAccrual_ * pP * sign * (rate - opt.strike_);
            } else {
                double swapValue = 0.0;
                for (const auto& term : opt.swaptionTerms_)
                    swapValue += term.weight_ * EvalStateBond(term, x, y);
                signedIntrinsic = sign * swapValue;
            }
            const double raw = df * std::max(signedIntrinsic, 0.0);
            if (!opt.useControlVariate_)
                return raw;
            return raw - opt.cvBeta_ * (df * signedIntrinsic - opt.exactSignedForwardPv_);
        }

        void ParseLeverageLabel(const String_& label, bool perFactor, int* factorOut, int* rowOut, int* colOut) {
            // Formats:
            //   scalar:     "leverage:<row>:<col>"
            //   per-factor: "leverage:<factor>:<row>:<col>"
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
            const double normPrice = std::max(price / mkt.annuity_, 0.0);
            return Distribution::BachelierIV(mkt.forward_, strike, type, normPrice) / std::sqrt(std::max(T, 1e-12));
        }

        void SolveLinearSystem(const Matrix_<>& aIn, const Vector_<>& bIn, Vector_<>* xOut) {
            const int n = aIn.Rows();
            Matrix_<> a = aIn;
            Vector_<> b = bIn;
            xOut->Resize(static_cast<size_t>(n));
            for (int col = 0; col < n; ++col) {
                int pivot = col;
                double maxAbs = std::abs(a(col, col));
                for (int r = col + 1; r < n; ++r) {
                    if (std::abs(a(r, col)) > maxAbs) {
                        maxAbs = std::abs(a(r, col));
                        pivot = r;
                    }
                }
                REQUIRE(maxAbs > 1e-18, "SingularCalibrationSystem: damped normal equations are singular");
                if (pivot != col) {
                    for (int c = col; c < n; ++c)
                        std::swap(a(col, c), a(pivot, c));
                    std::swap(b[static_cast<size_t>(col)], b[static_cast<size_t>(pivot)]);
                }
                const double diag = a(col, col);
                for (int r = col + 1; r < n; ++r) {
                    const double factor = a(r, col) / diag;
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
    } // namespace

    void GSRFactorLeverageData_::Validate(size_t numFactors) const {
        REQUIRE(!rateShifts_.empty() && !times_.empty(), "InvalidGSRFactorLeverage: rateShifts and times must be non-empty");
        for (size_t i = 0; i < rateShifts_.size(); ++i)
            REQUIRE(std::isfinite(rateShifts_[i]) && (i == 0 || rateShifts_[i] > rateShifts_[i - 1]),
                    "InvalidGSRFactorLeverage: rateShifts must be finite and strictly increasing");
        for (size_t i = 0; i < times_.size(); ++i)
            REQUIRE(std::isfinite(times_[i]) && times_[i] >= 0.0 && (i == 0 || times_[i] > times_[i - 1]),
                    "InvalidGSRFactorLeverage: times must be finite, non-negative, and strictly increasing");
        const size_t expectedSurfaces = perFactor_ ? numFactors : 1;
        REQUIRE(factorSurfaces_.size() == expectedSurfaces, "InvalidGSRFactorLeverage: factorSurfaces count mismatch");
        for (const auto& mat : factorSurfaces_) {
            REQUIRE(mat.Rows() == static_cast<int>(rateShifts_.size()) && mat.Cols() == static_cast<int>(times_.size()),
                    "InvalidGSRFactorLeverage: surface dimensions must match rateShifts x times");
            for (int r = 0; r < mat.Rows(); ++r)
                for (int c = 0; c < mat.Cols(); ++c)
                    REQUIRE(std::isfinite(mat(r, c)) && mat(r, c) > 0.0,
                            "InvalidGSRFactorLeverage: leverage values must be finite and strictly positive");
        }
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
        if (!leverage_.perFactor_) {
            for (int r = 0; r < nRows; ++r)
                for (int c = 0; c < nCols; ++c)
                    labels.push_back("leverage:" + String::FromInt(r) + ":" + String::FromInt(c));
        } else {
            for (size_t f = 0; f < leverage_.factorSurfaces_.size(); ++f)
                for (int r = 0; r < nRows; ++r)
                    for (int c = 0; c < nCols; ++c)
                        labels.push_back("leverage:" + String::FromInt(static_cast<int>(f)) + ":" + String::FromInt(r) + ":" + String::FromInt(c));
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

        const AAD::GSR_<double> kernel(*model.gaussian_);
        const Date_ evalDate = *kernel.EvaluationDate();
        const size_t nFactors = kernel.NumFactors();
        const Matrix_<> rateCorr = model.gaussian_->vol_->correlations_;
        const Matrix_<> driverLower = AAD::CovarianceFactor(model.DriverCorrelation());

        // Schur complement Sigma_{rates | v} = R - rho_v * rho_v^T for drift-free Andersen (2008) QE-M correlation.
        Vector_<> rhoV(nFactors, 0.0);
        if (!model.varianceCorrelations_.empty())
            rhoV = model.varianceCorrelations_;
        Matrix_<> condRateCorr(static_cast<int>(nFactors), static_cast<int>(nFactors), 0.0);
        for (size_t i = 0; i < nFactors; ++i)
            for (size_t j = 0; j < nFactors; ++j)
                condRateCorr(static_cast<int>(i), static_cast<int>(j)) =
                    rateCorr(static_cast<int>(i), static_cast<int>(j)) - rhoV[i] * rhoV[j];
        const Matrix_<> condRateLower = CholeskySemiDefinite(condRateCorr);

        // Collect unique option expiry times.
        Vector_<> expiryTimes;
        for (const auto& opt : options) {
            const double t = OptionExpiryTime(evalDate, opt);
            REQUIRE(t > 0.0, "InvalidGSRSLVEnhancedPricing: option expiry must strictly follow evaluationDate");
            expiryTimes.push_back(t);
        }
        std::sort(expiryTimes.begin(), expiryTimes.end());
        expiryTimes.erase(std::unique(expiryTimes.begin(), expiryTimes.end()), expiryTimes.end());
        const double maxTime = expiryTimes.back();

        // Prepare per-option expiry bond templates.
        Vector_<PreparedOptionAtExpiry_> preparedOpts(options.size());
        for (size_t i = 0; i < options.size(); ++i) {
            const double tExp = OptionExpiryTime(evalDate, options[i]);
            const size_t expIdx =
                static_cast<size_t>(std::lower_bound(expiryTimes.begin(), expiryTimes.end(), tExp) - expiryTimes.begin());
            auto& p = preparedOpts[i];
            p.expiryIdx_ = expIdx;
            std::visit(
                [&](const auto& item) {
                    using OptT_ = std::decay_t<decltype(item)>;
                    p.isCall_ = (item.type_ == OptionType_("CALL"));
                    p.strike_ = item.strike_;
                    if constexpr (std::is_same_v<OptT_, BondOption_>) {
                        p.isBondOption_ = true;
                        const double tMat = (item.maturity_ - evalDate) / DAYS_PER_YEAR;
                        p.bondOptMaturity_ = PrepareExpiryBond(kernel, tExp, tMat, 1.0);
                        const double sign = p.isCall_ ? 1.0 : -1.0;
                        p.useControlVariate_ = true;
                        p.exactSignedForwardPv_ = sign * (std::exp(kernel.InitialLogDiscount(tMat)) -
                                                          item.strike_ * std::exp(kernel.InitialLogDiscount(tExp)));
                        const double scale = std::max(1e-6, std::exp(kernel.InitialLogDiscount(tMat)) * 0.01 * std::sqrt(tExp) * std::max(0.5, tMat - tExp));
                        p.cvBeta_ = NormCdf(p.exactSignedForwardPv_ / scale);
                    } else if constexpr (std::is_same_v<OptT_, Caplet_>) {
                        p.isCaplet_ = true;
                        p.capCouponAccrual_ = item.couponAccrual_;
                        p.capIndexAccrual_ = item.indexAccrual_;
                        const double tS = (item.start_ - evalDate) / DAYS_PER_YEAR;
                        const double tE = (item.end_ - evalDate) / DAYS_PER_YEAR;
                        const double tP = (item.payment_ - evalDate) / DAYS_PER_YEAR;
                        if (item.tenor_.empty() || String::Equivalent(item.tenor_, "OIS") ||
                            model.gaussian_->curve_->projectionTenors_.empty()) {
                            p.capScale_ = 1.0;
                        } else {
                            const double lp = kernel.InitialLogProjection(tS, item.tenor_) - kernel.InitialLogProjection(tE, item.tenor_);
                            const double ld = kernel.InitialLogDiscount(tS) - kernel.InitialLogDiscount(tE);
                            p.capScale_ = std::exp(lp - ld);
                        }
                        p.capStartBond_ = PrepareExpiryBond(kernel, tExp, tS, 1.0);
                        p.capEndBond_ = PrepareExpiryBond(kernel, tExp, tE, 1.0);
                        p.capPayBond_ = PrepareExpiryBond(kernel, tExp, tP, 1.0);
                        if (std::abs(tP - tE) <= 1e-10) {
                            const double sign = p.isCall_ ? 1.0 : -1.0;
                            const double ratio = item.couponAccrual_ / item.indexAccrual_;
                            const double pS0 = std::exp(kernel.InitialLogDiscount(tS));
                            const double pE0 = std::exp(kernel.InitialLogDiscount(tE));
                            p.useControlVariate_ = true;
                            p.exactSignedForwardPv_ = sign * (ratio * (p.capScale_ * pS0 - pE0) - item.couponAccrual_ * item.strike_ * pE0);
                            const double scale = std::max(1e-6, item.couponAccrual_ * pE0 * 0.0085 * std::sqrt(tExp));
                            p.cvBeta_ = NormCdf(p.exactSignedForwardPv_ / scale);
                        }
                    } else {
                        p.isCaplet_ = false;
                        double swapPv0 = 0.0;
                        double annuity0 = 0.0;
                        for (const auto& flt : item.floating_) {
                            const double tS = (flt.start_ - evalDate) / DAYS_PER_YEAR;
                            const double tE = (flt.end_ - evalDate) / DAYS_PER_YEAR;
                            const double tP = (flt.payment_ - evalDate) / DAYS_PER_YEAR;
                            double scale = 1.0;
                            if (!flt.tenor_.empty() && !String::Equivalent(flt.tenor_, "OIS") &&
                                !model.gaussian_->curve_->projectionTenors_.empty()) {
                                const double lp = kernel.InitialLogProjection(tS, flt.tenor_) - kernel.InitialLogProjection(tE, flt.tenor_);
                                const double ld = kernel.InitialLogDiscount(tS) - kernel.InitialLogDiscount(tE);
                                scale = std::exp(lp - ld);
                            }
                            const double ratio = flt.couponAccrual_ / flt.indexAccrual_;
                            REQUIRE(std::abs(tP - tE) <= 1e-10, "UnsupportedGSRSLVEnhancedSwaption: delayed-payment swaption float requires nested MC");
                            p.swaptionTerms_.push_back(PrepareExpiryBond(kernel, tExp, tS, ratio * scale));
                            p.swaptionTerms_.push_back(PrepareExpiryBond(kernel, tExp, tE, -ratio));
                            swapPv0 += ratio * scale * std::exp(kernel.InitialLogDiscount(tS)) -
                                       ratio * std::exp(kernel.InitialLogDiscount(tE));
                        }
                        for (const auto& fix : item.fixed_) {
                            const double tP = (fix.payment_ - evalDate) / DAYS_PER_YEAR;
                            const double dfP = std::exp(kernel.InitialLogDiscount(tP));
                            p.swaptionTerms_.push_back(PrepareExpiryBond(kernel, tExp, tP, -fix.accrual_ * item.strike_));
                            swapPv0 -= fix.accrual_ * item.strike_ * dfP;
                            annuity0 += fix.accrual_ * dfP;
                        }
                        const double sign = p.isCall_ ? 1.0 : -1.0;
                        p.useControlVariate_ = true;
                        p.exactSignedForwardPv_ = sign * swapPv0;
                        const double scale = std::max(1e-6, annuity0 * 0.0085 * std::sqrt(tExp));
                        p.cvBeta_ = NormCdf(p.exactSignedForwardPv_ / scale);
                    }
                },
                options[i]);
        }

        // Build refined time-stepping grid matching all rate knots, leverage time knots, expiry times, and maxStep_.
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

        Vector_<size_t> expiryStepIdx(expiryTimes.size(), 0);
        for (size_t e = 0; e < expiryTimes.size(); ++e) {
            const auto it = std::lower_bound(grid.begin(), grid.end(), expiryTimes[e] - 1e-12);
            expiryStepIdx[e] = static_cast<size_t>(it - grid.begin());
        }

        struct Step_ {
            double from_ = 0.0;
            double dt_ = 0.0;
            double sqrtDt_ = 0.0;
            double bankBase_ = 0.0;
            Vector_<> g_;
            Vector_<> h_;
        };
        const size_t nSteps = grid.size() - 1;
        Vector_<Step_> steps(nSteps);
        for (size_t s = 0; s < nSteps; ++s) {
            steps[s].from_ = grid[s];
            steps[s].dt_ = grid[s + 1] - grid[s];
            steps[s].sqrtDt_ = std::sqrt(steps[s].dt_);
            steps[s].bankBase_ = kernel.InitialLogDiscount(grid[s]) - kernel.InitialLogDiscount(grid[s + 1]);
            steps[s].g_ = kernel.FactorVolatilities(grid[s]);
            steps[s].h_ = kernel.ShortRateLoadings(grid[s]);
        }

        const size_t perStepDrivers = nFactors + 2; // nFactors rate + 1 variance + 1 independent bridge.
        const size_t dim = nSteps * perStepDrivers;
        auto gen = New(RNGType_("MRG32"), seed, dim, true);
        Vector_<> normals(dim);
        Vector_<> corrDrivers(nFactors + 1);
        Vector_<> deltaM(nFactors, 0.0);
        Vector_<> lev(nFactors, 1.0);
        Vector_<> effG(nFactors, 0.0);
        Vector_<> effHg(nFactors, 0.0);
        Vector_<> covH(nFactors, 0.0);

        const size_t nPairs = (nPaths + 1) / 2;
        const size_t actualPaths = 2 * nPairs;

        Vector_<> sumPayoff(options.size(), 0.0);
        Vector_<> sumPayoffSq(options.size(), 0.0);
        double sumDfLast = 0.0;

        Vector_<> x(nFactors, 0.0);
        Matrix_<> y(static_cast<int>(nFactors), static_cast<int>(nFactors), 0.0);
        Vector_<> pairPayoff(options.size(), 0.0);

        const bool useQe = (model.varianceScheme_ == GSRSLVVarianceScheme_::Value_::AndersenQE);

        for (size_t pair = 0; pair < nPairs; ++pair) {
            gen->FillNormal(&normals);
            std::fill(pairPayoff.begin(), pairPayoff.end(), 0.0);

            for (const double signAntithetic : {1.0, -1.0}) {
                std::fill(x.begin(), x.end(), 0.0);
                for (int i = 0; i < y.Rows(); ++i)
                    for (int j = 0; j < y.Cols(); ++j)
                        y(i, j) = 0.0;
                double v = 1.0;
                double latentV = 1.0;
                double logN = 0.0;
                size_t nextExp = 0;

                for (size_t s = 0; s < nSteps; ++s) {
                    const auto& step = steps[s];
                    const double* zRaw = &normals[s * perStepDrivers];
                    const double zBridge = signAntithetic * zRaw[nFactors + 1];

                    double shift = 0.0;
                    for (size_t i = 0; i < nFactors; ++i)
                        shift += step.h_[i] * x[i];

                    if (!model.leverage_.perFactor_) {
                        const double l = BilinearLookup(model.leverage_.rateShifts_, model.leverage_.times_, model.leverage_.factorSurfaces_[0],
                                                        step.from_, shift);
                        for (size_t i = 0; i < nFactors; ++i)
                            lev[i] = l;
                    } else {
                        for (size_t i = 0; i < nFactors; ++i) {
                            const double coord = model.leverage_.useFactorCoordinate_ ? (step.h_[i] * x[i]) : shift;
                            lev[i] = BilinearLookup(model.leverage_.rateShifts_, model.leverage_.times_, model.leverage_.factorSurfaces_[i],
                                                    step.from_, coord);
                        }
                    }

                    // Advance variance & build exact correlated rate Brownian increments deltaM_i = int sqrt(v_u) dW_i(u).
                    double vBar = v;
                    double vNext = v;
                    if (useQe) {
                        const double zVar = signAntithetic * zRaw[nFactors];
                        vNext = AdvanceAndersenQe(v, model.kappa_, model.volOfVol_, step.dt_, zVar);
                        vBar = 0.5 * (v + vNext);
                        latentV = vNext;
                        const double sqrtVBarDt = vBar > 0.0 ? std::sqrt(vBar * step.dt_) : 0.0;
                        const double iv = model.volOfVol_ > 1e-8
                                              ? ((vNext - v - model.kappa_ * (1.0 - vBar) * step.dt_) / model.volOfVol_)
                                              : (sqrtVBarDt * zVar);
                        for (size_t i = 0; i < nFactors; ++i) {
                            double orth = 0.0;
                            for (size_t j = 0; j <= i; ++j)
                                orth += condRateLower(static_cast<int>(i), static_cast<int>(j)) * (signAntithetic * zRaw[j]);
                            deltaM[i] = rhoV[i] * iv + sqrtVBarDt * orth;
                        }
                    } else {
                        for (size_t i = 0; i < nFactors + 1; ++i) {
                            double acc = 0.0;
                            for (size_t j = 0; j <= i; ++j)
                                acc += driverLower(static_cast<int>(i), static_cast<int>(j)) * (signAntithetic * zRaw[j]);
                            corrDrivers[i] = acc;
                        }
                        const double sqrtV = v > 0.0 ? std::sqrt(v) : 0.0;
                        vBar = v;
                        latentV += step.dt_ * model.kappa_ * (1.0 - v) + model.volOfVol_ * step.sqrtDt_ * sqrtV * corrDrivers[nFactors];
                        vNext = latentV > 0.0 ? latentV : 0.0;
                        for (size_t i = 0; i < nFactors; ++i)
                            deltaM[i] = sqrtV * step.sqrtDt_ * corrDrivers[i];
                    }

                    for (size_t i = 0; i < nFactors; ++i) {
                        effG[i] = lev[i] * step.g_[i];
                        effHg[i] = step.h_[i] * effG[i];
                    }
                    double bridgeBaseVar = 0.0;
                    double noiseH = 0.0;
                    for (size_t i = 0; i < nFactors; ++i) {
                        double cHi = 0.0;
                        for (size_t j = 0; j < nFactors; ++j) {
                            const double covIJ = effG[i] * effG[j] * rateCorr(static_cast<int>(i), static_cast<int>(j));
                            cHi += covIJ * step.h_[j];
                            bridgeBaseVar += effHg[i] * rateCorr(static_cast<int>(i), static_cast<int>(j)) * effHg[j];
                        }
                        covH[i] = cHi;
                        noiseH += effHg[i] * deltaM[i];
                    }

                    const double dt = step.dt_;
                    double yHH = 0.0;
                    for (size_t i = 0; i < nFactors; ++i) {
                        double driftI = 0.0;
                        for (size_t j = 0; j < nFactors; ++j)
                            driftI += y(static_cast<int>(i), static_cast<int>(j)) * step.h_[j];
                        yHH += step.h_[i] * driftI;
                        x[i] += dt * driftI + 0.5 * dt * dt * vBar * covH[i] + effG[i] * deltaM[i];
                    }
                    for (size_t i = 0; i < nFactors; ++i) {
                        for (size_t j = 0; j <= i; ++j) {
                            const double inc = dt * vBar * effG[i] * effG[j] * rateCorr(static_cast<int>(i), static_cast<int>(j));
                            y(static_cast<int>(i), static_cast<int>(j)) += inc;
                            y(static_cast<int>(j), static_cast<int>(i)) = y(static_cast<int>(i), static_cast<int>(j));
                        }
                    }

                    const double bridgeStd =
                        bridgeBaseVar > 0.0 ? std::sqrt(vBar * bridgeBaseVar * (dt * dt * dt / 12.0)) : 0.0;
                    logN += step.bankBase_ + dt * shift + 0.5 * dt * dt * yHH + vBar * bridgeBaseVar * (dt * dt * dt / 6.0) + 0.5 * dt * noiseH +
                            bridgeStd * zBridge;
                    v = vNext;

                    while (nextExp < expiryTimes.size() && s + 1 == expiryStepIdx[nextExp]) {
                        const double df = std::exp(-logN);
                        for (size_t o = 0; o < options.size(); ++o) {
                            if (preparedOpts[o].expiryIdx_ == nextExp)
                                pairPayoff[o] += 0.5 * EvaluateDiscountedOptionPayoff(preparedOpts[o], df, x, y);
                        }
                        if (nextExp + 1 == expiryTimes.size())
                            sumDfLast += df;
                        ++nextExp;
                    }
                }
            }

            for (size_t o = 0; o < options.size(); ++o) {
                sumPayoff[o] += pairPayoff[o];
                sumPayoffSq[o] += pairPayoff[o] * pairPayoff[o];
            }
        }

        GSRSLVEnhancedPricingResult_ out;
        out.prices_.Resize(options.size());
        out.standardErrors_.Resize(options.size());
        const double invPairs = 1.0 / static_cast<double>(nPairs);
        for (size_t o = 0; o < options.size(); ++o) {
            const double mean = sumPayoff[o] * invPairs;
            const double var = std::max(0.0, sumPayoffSq[o] * invPairs - mean * mean);
            out.prices_[o] = std::max(0.0, mean);
            out.standardErrors_[o] = std::sqrt(var * invPairs);
        }
        const double meanDfLast = sumDfLast / static_cast<double>(actualPaths);
        out.numeraireMartingaleError_ = std::abs(meanDfLast - std::exp(kernel.InitialLogDiscount(maxTime)));
        return out;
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
        Vector_<> targetPrices(nQ);
        Vector_<> weights(nQ);
        for (size_t i = 0; i < nQ; ++i) {
            quoteOpts.push_back(quotes[i].option_);
            targetPrices[i] = mktQuotes[i].price_;
            // Normalize residuals in normal-vol units scaled by quote priceScale_.
            const double vega = std::max(1e-8, mktQuotes[i].vega_);
            weights[i] = 1.0 / (vega * std::max(1e-6, quotes[i].priceScale_));
        }

        GSRSLVEnhancedModelData_ current = initial;
        Vector_<> theta(nP);
        for (size_t j = 0; j < nP; ++j)
            theta[j] = std::clamp(current.GetParameter(parameters[j].label_), parameters[j].lower_, parameters[j].upper_);
        const Vector_<> guessTheta = theta;

        auto applyTheta = [&](const Vector_<>& v, GSRSLVEnhancedModelData_* dst) {
            for (size_t j = 0; j < nP; ++j)
                dst->SetParameter(parameters[j].label_, std::clamp(v[j], parameters[j].lower_, parameters[j].upper_));
        };

        auto appendRegularization = [&](const GSRSLVEnhancedModelData_& cand, const Vector_<>& v, Vector_<>* rOut) {
            if (settings.priorWeight_ > 0.0) {
                const double wPrior = std::sqrt(settings.priorWeight_);
                for (size_t j = 0; j < nP; ++j)
                    rOut->push_back(wPrior * (v[j] - guessTheta[j]) / std::max(1e-8, parameters[j].scale_));
            }
            if (settings.smoothingWeight_ > 0.0) {
                const double wSmooth = std::sqrt(settings.smoothingWeight_);
                for (const auto& surf : cand.leverage_.factorSurfaces_) {
                    for (int c = 0; c < surf.Cols(); ++c) {
                        for (int r = 1; r + 1 < surf.Rows(); ++r)
                            rOut->push_back(wSmooth * (surf(r - 1, c) - 2.0 * surf(r, c) + surf(r + 1, c)));
                    }
                    for (int r = 0; r < surf.Rows(); ++r) {
                        for (int c = 1; c < surf.Cols(); ++c)
                            rOut->push_back(wSmooth * (surf(r, c) - surf(r, c - 1)));
                    }
                }
            }
        };

        int evals = 0;
        auto evalRes = [&](const Vector_<>& v, Vector_<>* pricesOut) {
            GSRSLVEnhancedModelData_ cand = current;
            applyTheta(v, &cand);
            const auto pr = PriceGSRSLVEnhanced(cand, quoteOpts, settings.pricingPaths_, settings.pricingSeed_);
            ++evals;
            if (pricesOut != nullptr)
                *pricesOut = pr.prices_;
            Vector_<> r;
            for (size_t i = 0; i < nQ; ++i)
                r.push_back(weights[i] * (pr.prices_[i] - targetPrices[i]));
            appendRegularization(cand, v, &r);
            double obj = 0.0;
            for (double ri : r)
                obj += 0.5 * ri * ri;
            return std::make_pair(r, obj);
        };

        int totalIters = 0;
        bool converged = false;
        Matrix_<> lastQuoteJac(static_cast<int>(nQ), static_cast<int>(nP), 0.0);

        auto runLmSubset = [&](const Vector_<size_t>& activeIdx, int maxIters, bool recordQuoteJac) {
            const size_t m = activeIdx.size();
            if (m == 0)
                return false;
            Vector_<> curPrices;
            auto [rCur, objCur] = evalRes(theta, &curPrices);
            const size_t nR = rCur.size();
            double lambda = 1e-2;
            bool subConverged = false;
            Matrix_<> jac(static_cast<int>(nR), static_cast<int>(m), 0.0);

            for (int iter = 0; iter < maxIters; ++iter) {
                ++totalIters;
                for (size_t col = 0; col < m; ++col) {
                    const size_t j = activeIdx[col];
                    const double h = settings.fdBump_ * parameters[j].scale_;
                    const double upVal = std::min(parameters[j].upper_, theta[j] + h);
                    const double dnVal = std::max(parameters[j].lower_, theta[j] - h);
                    const double span = upVal - dnVal;
                    if (span <= 1e-12) {
                        for (size_t i = 0; i < nR; ++i)
                            jac(static_cast<int>(i), static_cast<int>(col)) = 0.0;
                        continue;
                    }
                    Vector_<> tUp = theta;
                    Vector_<> tDn = theta;
                    tUp[j] = upVal;
                    tDn[j] = dnVal;
                    const auto [rUp, oUp] = evalRes(tUp, nullptr);
                    const auto [rDn, oDn] = evalRes(tDn, nullptr);
                    static_cast<void>(oUp);
                    static_cast<void>(oDn);
                    for (size_t i = 0; i < nR; ++i)
                        jac(static_cast<int>(i), static_cast<int>(col)) = (rUp[i] - rDn[i]) / span;
                }
                if (recordQuoteJac && m == nP) {
                    for (size_t i = 0; i < nQ; ++i)
                        for (size_t j = 0; j < nP; ++j)
                            lastQuoteJac(static_cast<int>(i), static_cast<int>(j)) = jac(static_cast<int>(i), static_cast<int>(j));
                }

                Matrix_<> jtj(static_cast<int>(m), static_cast<int>(m), 0.0);
                Vector_<> g(m, 0.0);
                double gradInf = 0.0;
                for (size_t a = 0; a < m; ++a) {
                    double ga = 0.0;
                    for (size_t i = 0; i < nR; ++i)
                        ga += jac(static_cast<int>(i), static_cast<int>(a)) * rCur[i];
                    g[a] = -ga;
                    gradInf = std::max(gradInf, std::abs(ga));
                    for (size_t b = a; b < m; ++b) {
                        double s = 0.0;
                        for (size_t i = 0; i < nR; ++i)
                            s += jac(static_cast<int>(i), static_cast<int>(a)) * jac(static_cast<int>(i), static_cast<int>(b));
                        jtj(static_cast<int>(a), static_cast<int>(b)) = s;
                        jtj(static_cast<int>(b), static_cast<int>(a)) = s;
                    }
                }

                if (gradInf <= settings.gradientTolerance_) {
                    subConverged = true;
                    break;
                }

                bool accepted = false;
                for (int trial = 0; trial < 8; ++trial) {
                    Matrix_<> damped = jtj;
                    for (size_t a = 0; a < m; ++a)
                        damped(static_cast<int>(a), static_cast<int>(a)) += lambda * std::max(1.0, jtj(static_cast<int>(a), static_cast<int>(a)));
                    Vector_<> step;
                    SolveLinearSystem(damped, g, &step);

                    Vector_<> candTheta = theta;
                    double stepInf = 0.0;
                    for (size_t col = 0; col < m; ++col) {
                        const size_t j = activeIdx[col];
                        candTheta[j] = std::clamp(theta[j] + step[col], parameters[j].lower_, parameters[j].upper_);
                        stepInf = std::max(stepInf, std::abs(candTheta[j] - theta[j]));
                    }
                    if (stepInf <= 1e-8) {
                        subConverged = true;
                        break;
                    }
                    Vector_<> candPrices;
                    const auto [rCand, objCand] = evalRes(candTheta, &candPrices);
                    if (objCand < objCur) {
                        const double relImprov = (objCur - objCand) / std::max(1.0, objCur);
                        theta = std::move(candTheta);
                        rCur = std::move(rCand);
                        objCur = objCand;
                        curPrices = std::move(candPrices);
                        lambda = std::max(1e-5, lambda * 0.35);
                        accepted = true;
                        if (relImprov < 1e-5)
                            subConverged = true;
                        break;
                    }
                    lambda = std::min(1e6, lambda * 4.0);
                }
                if (subConverged || !accepted)
                    break;
            }
            return subConverged;
        };

        if (settings.staged_) {
            Vector_<size_t> stochIdx, levIdx;
            for (size_t j = 0; j < nP; ++j) {
                if (parameters[j].label_ == "kappa" || parameters[j].label_ == "volOfVol")
                    stochIdx.push_back(j);
                else
                    levIdx.push_back(j);
            }
            if (!stochIdx.empty() && !levIdx.empty()) {
                // Fit leverage first so ATM level and wings align before jointly releasing (kappa, volOfVol, leverage).
                const int warmIters = std::max(3, settings.maxIterations_ / 3);
                static_cast<void>(runLmSubset(levIdx, warmIters, false));
            }
        }
        Vector_<size_t> allIdx(nP);
        std::iota(allIdx.begin(), allIdx.end(), size_t{0});
        converged = runLmSubset(allIdx, settings.maxIterations_, true);
        const int iters = totalIters;
        const Matrix_<>& jac = lastQuoteJac;

        applyTheta(theta, &current);

        // Final pricing + independent-seed half-step (dt/2) numerical validation + held-out validation.
        const auto finalPrice = PriceGSRSLVEnhanced(current, quoteOpts, settings.pricingPaths_, settings.pricingSeed_);
        GSRSLVEnhancedModelData_ fineModel = current;
        fineModel.maxStep_ = 0.5 * current.maxStep_;
        const auto valPrice = PriceGSRSLVEnhanced(fineModel, quoteOpts, settings.validationPaths_, settings.validationSeed_);

        GSRSLVEnhancedCalibrationResult_ res;
        res.model_ = current;
        res.modelPrices_ = finalPrice.prices_;
        res.marketPrices_ = targetPrices;
        res.standardErrors_ = finalPrice.standardErrors_;
        res.validationPrices_ = valPrice.prices_;
        res.validationStandardErrors_ = valPrice.standardErrors_;
        res.numericalErrors_.Resize(nQ);
        res.modelNormalIvs_.Resize(nQ);
        res.marketNormalIvs_.Resize(nQ);
        res.parameters_ = theta;
        res.converged_ = converged;
        res.iterations_ = iters;
        res.evaluations_ = evals;

        // Compute rank & condition estimate via diagonal spread of J^T J.
        double diagMax = 0.0;
        double diagMin = std::numeric_limits<double>::max();
        int rank = 0;
        for (size_t j = 0; j < nP; ++j) {
            double colNormSq = 0.0;
            for (size_t i = 0; i < nQ; ++i)
                colNormSq += jac(static_cast<int>(i), static_cast<int>(j)) * jac(static_cast<int>(i), static_cast<int>(j));
            if (colNormSq > 1e-12) {
                ++rank;
                diagMax = std::max(diagMax, colNormSq);
                diagMin = std::min(diagMin, colNormSq);
            }
        }
        res.jacobianRank_ = rank;
        res.jacobianConditionEstimate_ = (rank > 0 && diagMin > 0.0) ? std::sqrt(diagMax / diagMin) : std::numeric_limits<double>::infinity();

        double sqInBp = 0.0;
        bool numPass = true;
        for (size_t i = 0; i < nQ; ++i) {
            res.modelNormalIvs_[i] = ComputeNormalIv(curve, quoteOpts[i], finalPrice.prices_[i]);
            res.marketNormalIvs_[i] = quotes[i].volatility_;
            const double diffBp = (res.modelNormalIvs_[i] - res.marketNormalIvs_[i]) * 1e4;
            sqInBp += diffBp * diffBp;

            const double numErr = std::abs(finalPrice.prices_[i] - valPrice.prices_[i]);
            res.numericalErrors_[i] = numErr;
            const double fineIv = ComputeNormalIv(curve, quoteOpts[i], valPrice.prices_[i]);
            res.maxNumericalErrorBp_ = std::max(res.maxNumericalErrorBp_, std::abs(res.modelNormalIvs_[i] - fineIv) * 1e4);
            const double combSe = std::hypot(finalPrice.standardErrors_[i], valPrice.standardErrors_[i]);
            // Guard both statistical significance (validationSigma * SE) and practical tolerance (0.5 bp in price).
            const double practicalTol = 0.5e-4 * mktQuotes[i].vega_;
            if (numErr > std::max(settings.validationSigma_ * combSe, practicalTol))
                numPass = false;
        }
        res.inSampleIvRmseBp_ = std::sqrt(sqInBp / static_cast<double>(nQ));
        res.numericalValidationPassed_ = numPass;

        if (!heldOut.empty()) {
            Vector_<EuropeanRateOption_> hoOpts;
            for (const auto& q : heldOut)
                hoOpts.push_back(q.option_);
            const auto hoPrice = PriceGSRSLVEnhanced(fineModel, hoOpts, settings.validationPaths_, settings.validationSeed_ + 37);
            res.heldOutPrices_ = hoPrice.prices_;
            res.heldOutModelNormalIvs_.Resize(heldOut.size());
            res.heldOutMarketNormalIvs_.Resize(heldOut.size());
            double sqHoBp = 0.0;
            for (size_t i = 0; i < heldOut.size(); ++i) {
                res.heldOutModelNormalIvs_[i] = ComputeNormalIv(curve, hoOpts[i], hoPrice.prices_[i]);
                res.heldOutMarketNormalIvs_[i] = heldOut[i].volatility_;
                const double diffBp = (res.heldOutModelNormalIvs_[i] - res.heldOutMarketNormalIvs_[i]) * 1e4;
                sqHoBp += diffBp * diffBp;
            }
            res.heldOutIvRmseBp_ = std::sqrt(sqHoBp / static_cast<double>(heldOut.size()));
        }

        return res;
    }
} // namespace Dal
