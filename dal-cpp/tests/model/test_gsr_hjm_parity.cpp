#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include <dal/math/distribution/black.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsreuropean.hpp>

using Dal::Caplet_;
using Dal::Date_;
using Dal::EuropeanRateOption_;
using Dal::GSRCurveData_;
using Dal::Handle_;
using Dal::Matrix_;
using Dal::MultiFactorGSRModelData_;
using Dal::MultiFactorGSRVolData_;
using Dal::MultiFactorGSRVolSettings_;
using Dal::PriceGSREuropeanOption;
using Dal::Swaption_;
using Dal::Vector_;

namespace {
    double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

    double NormCdf(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }
    double NormPdf(double x) { return 0.39894228040143267794 * std::exp(-0.5 * x * x); }

    // Continuous-time HJM bond loading G_i(t, T) = (1 - exp(-a_i * (T - t))) / a_i.
    double HjmG(double a, double dt) { return dt * ExpM1Ratio(-a * dt); }

    // Continuous-time HJM state covariance y_{ij}(t) = rho_{ij} * sigma_i * sigma_j * (1 - exp(-(a_i + a_j) * t)) / (a_i + a_j).
    double HjmY(double aI, double aJ, double sI, double sJ, double rho, double t) {
        return rho * sI * sJ * t * ExpM1Ratio(-(aI + aJ) * t);
    }

    // Independent 1F/2F payer swaption reference via exact inner analytical Jamshidian/normal truncation + outer Simpson quadrature.
    double ReferencePayerSwaption(int nFactors, int tenorYears, double strike) {
        constexpr double r = 0.02;
        constexpr double tExp = 5.0;
        const double a[2] = {0.03, 0.30};
        const double sig[2] = {0.010, 0.009};
        const double rho = -0.4;

        // 2x2 Cholesky of y(5).
        double y00 = HjmY(a[0], a[0], sig[0], sig[0], 1.0, tExp);
        double y01 = nFactors == 2 ? HjmY(a[0], a[1], sig[0], sig[1], rho, tExp) : 0.0;
        double y11 = nFactors == 2 ? HjmY(a[1], a[1], sig[1], sig[1], 1.0, tExp) : 0.0;
        const double l00 = std::sqrt(y00);
        const double l10 = nFactors == 2 ? (y01 / l00) : 0.0;
        const double l11 = nFactors == 2 ? std::sqrt(std::max(0.0, y11 - l10 * l10)) : 0.0;

        std::vector<double> c(static_cast<size_t>(tenorYears));
        std::vector<double> b0(static_cast<size_t>(tenorYears));
        std::vector<double> b1(static_cast<size_t>(tenorYears), 0.0);
        std::vector<double> base(static_cast<size_t>(tenorYears));
        for (int j = 1; j <= tenorYears; ++j) {
            const size_t idx = static_cast<size_t>(j - 1);
            c[idx] = (j == tenorYears ? 1.0 : 0.0) + strike;
            const double g0 = HjmG(a[0], static_cast<double>(j));
            const double g1 = nFactors == 2 ? HjmG(a[1], static_cast<double>(j)) : 0.0;
            // b_j = L^T G_j.
            b0[idx] = l00 * g0 + l10 * g1;
            b1[idx] = l11 * g1;
            base[idx] = -r * static_cast<double>(j) - 0.5 * (b0[idx] * b0[idx] + b1[idx] * b1[idx]);
        }

        // For fixed z1, f(z0) = 1 - sum_j c_j * exp(base_j - b0_j * z0 - b1_j * z1) is strictly increasing in z0 (since b0_j > 0).
        const auto innerExpectation = [&](double z1) {
            const auto f = [&](double z0) {
                double sum = 0.0;
                for (size_t j = 0; j < c.size(); ++j)
                    sum += c[j] * std::exp(base[j] - b0[j] * z0 - b1[j] * z1);
                return 1.0 - sum;
            };
            double lo = -20.0;
            double hi = 20.0;
            if (f(hi) <= 0.0)
                return 0.0;
            if (f(lo) >= 0.0) {
                double val = 1.0;
                for (size_t j = 0; j < c.size(); ++j)
                    val -= c[j] * std::exp(base[j] - b1[j] * z1 + 0.5 * b0[j] * b0[j]);
                return val;
            }
            for (int iter = 0; iter < 100; ++iter) {
                const double mid = 0.5 * (lo + hi);
                if (f(mid) > 0.0)
                    hi = mid;
                else
                    lo = mid;
            }
            const double zStar = 0.5 * (lo + hi);
            double val = NormCdf(-zStar);
            for (size_t j = 0; j < c.size(); ++j)
                val -= c[j] * std::exp(base[j] - b1[j] * z1 + 0.5 * b0[j] * b0[j]) * NormCdf(-zStar - b0[j]);
            return val;
        };

        const double disc5 = std::exp(-r * tExp);
        if (nFactors == 1)
            return disc5 * innerExpectation(0.0);

        // Outer composite Simpson integration over [-9, 9] with 512 sub-intervals.
        constexpr int nSub = 512;
        constexpr double aLim = -9.0;
        constexpr double bLim = 9.0;
        const double h = (bLim - aLim) / static_cast<double>(nSub);
        double integral = 0.0;
        for (int i = 0; i <= nSub; ++i) {
            const double z1 = aLim + h * static_cast<double>(i);
            const double weight = (i == 0 || i == nSub) ? 1.0 : ((i % 2 == 1) ? 4.0 : 2.0);
            integral += weight * NormPdf(z1) * innerExpectation(z1);
        }
        return disc5 * (h / 3.0) * integral;
    }

    // Independent exact analytical caplet reference with arbitrary payment lag h = tPay - 5.
    double ReferenceCaplet(int nFactors, double lagYears, double strike) {
        constexpr double r = 0.02;
        constexpr double tExp = 5.0;
        const double a[2] = {0.03, 0.30};
        const double sig[2] = {0.010, 0.009};
        const double rho = -0.4;

        double y[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
        for (int i = 0; i < nFactors; ++i)
            for (int j = 0; j < nFactors; ++j)
                y[i][j] = HjmY(a[i], a[j], sig[i], sig[j], i == j ? 1.0 : rho, tExp);

        double g1[2] = {HjmG(a[0], 1.0), nFactors == 2 ? HjmG(a[1], 1.0) : 0.0};
        const double h = 1.0 + lagYears;
        double gh[2] = {HjmG(a[0], h), nFactors == 2 ? HjmG(a[1], h) : 0.0};

        double var1 = 0.0;
        double cov1Diff = 0.0;
        for (int i = 0; i < nFactors; ++i) {
            for (int j = 0; j < nFactors; ++j) {
                var1 += g1[i] * y[i][j] * g1[j];
                cov1Diff += g1[i] * y[i][j] * (gh[j] - g1[j]);
            }
        }
        const double vol1 = std::sqrt(var1);
        const double fwdGrowth = std::exp(r - cov1Diff);
        const double payDisc = std::exp(-r * (tExp + h));
        const double d1 = (std::log(fwdGrowth / (1.0 + strike)) + 0.5 * var1) / vol1;
        const double d2 = d1 - vol1;
        return payDisc * (fwdGrowth * NormCdf(d1) - (1.0 + strike) * NormCdf(d2));
    }

    MultiFactorGSRModelData_ BuildAlignedHjmGsr(const Date_& today, int nFactors) {
        const auto date = [&](int y) { return today.AddDays(y * 365); };
        Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, date(15)}, {0.0, -0.30}, {}, Matrix_<>(0, 0)));

        const double a[2] = {0.03, 0.30};
        const double vol[2] = {0.010, 0.009};
        MultiFactorGSRVolSettings_ s;
        s.factorNames_.push_back("x");
        if (nFactors == 2)
            s.factorNames_.push_back("y");
        s.gValues_ = Matrix_<>(nFactors, 15, 0.0);
        s.hValues_ = Matrix_<>(nFactors, 16, 0.0);
        for (int k = 0; k < 15; ++k) {
            s.gKnotDates_.push_back(date(k));
            s.hKnotDates_.push_back(date(k));
            if (k == 6)
                s.hKnotDates_.push_back(date(6).AddDays(2));
            for (int i = 0; i < nFactors; ++i) {
                s.gValues_(i, k) = vol[i] * std::exp(a[i] * k) * std::sqrt(ExpM1Ratio(2.0 * a[i]));
                const double z = 2.0 / 365.0;
                s.hValues_(i, k + (k > 6 ? 1 : 0)) = std::exp(-a[i] * k) * ExpM1Ratio(-a[i] * (k == 6 ? z : 1.0));
                if (k == 6)
                    s.hValues_(i, k + 1) = std::exp(-a[i] * (k + z)) * ExpM1Ratio(-a[i] * (1.0 - z));
            }
        }
        s.correlations_ = Matrix_<>(nFactors, nFactors, 1.0);
        if (nFactors == 2)
            s.correlations_(0, 1) = s.correlations_(1, 0) = -0.4 * ExpM1Ratio(a[0] + a[1]) / std::sqrt(ExpM1Ratio(2.0 * a[0]) * ExpM1Ratio(2.0 * a[1]));

        return MultiFactorGSRModelData_("aligned_hjm", curve, Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("vol", s)));
    }
} // namespace

TEST(GsrHjmParityTest, Test200EntryCovarianceMatrixParityOneAndTwoFactor) {
    const Date_ today(2026, 1, 2);
    const double a[2] = {0.03, 0.30};
    const double sig[2] = {0.010, 0.009};
    constexpr double rho = -0.4;

    double maxAbsErr = 0.0;
    int entriesChecked = 0;

    for (const int d : {1, 2}) {
        const auto model = BuildAlignedHjmGsr(today, d);
        const Dal::AAD::GSR_<double> kernel(model);
        const auto V = kernel.GaussianVariance(5.0);

        double yHjm[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
        for (int i = 0; i < d; ++i)
            for (int j = 0; j < d; ++j)
                yHjm[i][j] = HjmY(a[i], a[j], sig[i], sig[j], i == j ? 1.0 : rho, 5.0);

        for (int u = 1; u <= 10; ++u) {
            const auto bU = kernel.GaussianBondLoading(5.0, 5.0 + u);
            const double gU[2] = {HjmG(a[0], static_cast<double>(u)), d == 2 ? HjmG(a[1], static_cast<double>(u)) : 0.0};
            for (int v = 1; v <= 10; ++v) {
                const auto bV = kernel.GaussianBondLoading(5.0, 5.0 + v);
                const double gV[2] = {HjmG(a[0], static_cast<double>(v)), d == 2 ? HjmG(a[1], static_cast<double>(v)) : 0.0};
                double dalCov = 0.0;
                double hjmCov = 0.0;
                for (int i = 0; i < d; ++i) {
                    for (int j = 0; j < d; ++j) {
                        dalCov += bU[static_cast<size_t>(i)] * V(i, j) * bV[static_cast<size_t>(j)];
                        hjmCov += gU[i] * yHjm[i][j] * gV[j];
                    }
                }
                maxAbsErr = std::max(maxAbsErr, std::abs(dalCov - hjmCov));
                ASSERT_NEAR(dalCov, hjmCov, 1e-14);
                ++entriesChecked;
            }
        }
    }
    ASSERT_EQ(entriesChecked, 200);
    ASSERT_LT(maxAbsErr, 1e-14);
}

TEST(GsrHjmParityTest, TestAll30EuropeanSwaptionsAndDelayedCapletsMatchIndependentReference) {
    const Date_ today(2026, 1, 2);
    const auto date = [&](int y) { return today.AddDays(y * 365); };
    const Vector_<> strikes{0.01, std::expm1(0.02), 0.04};

    int casesChecked = 0;
    double maxAbsErr = 0.0;

    for (const int d : {1, 2}) {
        const auto model = BuildAlignedHjmGsr(today, d);
        for (const double strike : strikes) {
            double swaption1YPrice = 0.0;
            for (const int tenor : {1, 10}) {
                Swaption_ sw;
                sw.expiry_ = date(5);
                sw.strike_ = strike;
                for (int j = 6; j <= 5 + tenor; ++j) {
                    sw.fixed_.push_back({date(j), 1.0});
                    sw.floating_.push_back({date(j - 1), date(j - 1), date(j), date(j), 1.0, 1.0, "12M"});
                }
                const auto res = PriceGSREuropeanOption(model, sw, {32, true});
                const double ref = ReferencePayerSwaption(d, tenor, strike);
                maxAbsErr = std::max(maxAbsErr, std::abs(res.price_ - ref));
                ASSERT_NEAR(res.price_, ref, 1e-13);
                if (tenor == 1)
                    swaption1YPrice = res.price_;
                ++casesChecked;
            }

            // Caplet 0d lag (in-arrears at year 6), 2d lag, and 365d lag (year 7).
            struct CapCase_ {
                Date_ payDate_;
                double lagYears_;
            };
            const CapCase_ capCases[3] = {
                {date(6), 0.0},
                {date(6).AddDays(2), 2.0 / 365.0},
                {date(7), 1.0},
            };
            for (size_t c = 0; c < 3; ++c) {
                const Caplet_ cap{date(5), date(5), date(6), capCases[c].payDate_, 1.0, 1.0, "12M", strike};
                const auto res = PriceGSREuropeanOption(model, cap, {32, true});
                const double ref = ReferenceCaplet(d, capCases[c].lagYears_, strike);
                maxAbsErr = std::max(maxAbsErr, std::abs(res.price_ - ref));
                ASSERT_NEAR(res.price_, ref, 1e-14);
                if (c == 0)
                    ASSERT_NEAR(res.price_, swaption1YPrice, 1e-14);
                ++casesChecked;
            }
        }
    }

    ASSERT_EQ(casesChecked, 30);
    ASSERT_LT(maxAbsErr, 1e-13);
}
