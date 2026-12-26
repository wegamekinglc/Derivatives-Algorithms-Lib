#include <dal/platform/platform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>

#include <dal/math/distribution/black.hpp>
#include <dal/math/integral/quadrature.hpp>
#include <dal/math/operators.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsreuropean.hpp>
#include <dal/model/gsreuropeaninternal.hpp>

namespace Dal {
    namespace {
        double NormalCDF(double x) { return 0.5 * std::erfc(-x / std::sqrt(2.0)); }

        double NormalInterval(double lo, double hi) { return lo > 0.0 ? NormalCDF(-lo) - NormalCDF(-hi) : NormalCDF(hi) - NormalCDF(lo); }

        double Direction(const OptionType_& type) {
            REQUIRE(type == OptionType_::Value_::CALL || type == OptionType_::Value_::PUT, "InvalidGSROption: type must be CALL or PUT");
            return type == OptionType_::Value_::CALL ? 1.0 : -1.0;
        }

        struct Exponential_ {
            double coefficient_;
            double exponent_;
            double logAbs_ = 0.0;
        };

        Exponential_ MakeTerm(double coefficient, double exponent) {
            return {coefficient, exponent, coefficient == 0.0 ? -std::numeric_limits<double>::infinity() : std::log(std::abs(coefficient))};
        }

        int SignAt(const Vector_<Exponential_>& terms, double x) {
            double largest = -std::numeric_limits<double>::infinity();
            for (const auto& term : terms)
                largest = std::max(largest, term.logAbs_ + term.exponent_ * x);
            double value = 0.0;
            for (const auto& term : terms)
                value += std::copysign(std::exp(term.logAbs_ + term.exponent_ * x - largest), term.coefficient_);
            return (value > 0.0) - (value < 0.0);
        }

        double Root(const Vector_<Exponential_>& terms, double lo, double hi, int leftSign) {
            for (int i = 0; i < 70; ++i) {
                const double mid = 0.5 * (lo + hi);
                if (mid == lo || mid == hi)
                    break;
                const int sign = SignAt(terms, mid);
                if (sign == 0)
                    return mid;
                if (sign == leftSign)
                    lo = mid;
                else
                    hi = mid;
            }
            return 0.5 * (lo + hi);
        }

        size_t SignChanges(const Vector_<Exponential_>& terms) {
            size_t changes = 0;
            for (size_t i = 1; i < terms.size(); ++i)
                if ((terms[i].coefficient_ > 0.0) != (terms[i - 1].coefficient_ > 0.0))
                    ++changes;
            return changes;
        }

        Vector_<> MonotoneRoot(const Vector_<Exponential_>& terms, double lo, double hi) {
            // Sorted exponents with one coefficient sign change yield a strictly monotone sum after dividing by exp(a_k x).
            Vector_<> roots;
            const int left = SignAt(terms, lo);
            const int right = SignAt(terms, hi);
            if (left == 0)
                roots.push_back(lo);
            else if (left * right < 0)
                roots.push_back(Root(terms, lo, hi, left));
            else if (right == 0)
                roots.push_back(hi);
            return roots;
        }

        Vector_<Exponential_> ExponentialDerivative(const Vector_<Exponential_>& terms) {
            Vector_<Exponential_> derivative;
            derivative.reserve(terms.size() - 1);
            for (size_t i = 1; i < terms.size(); ++i)
                derivative.push_back(MakeTerm(terms[i].coefficient_ * (terms[i].exponent_ - terms.front().exponent_),
                                              terms[i].exponent_ - terms.front().exponent_));
            return derivative;
        }

        Vector_<> ExerciseRoots(const Vector_<Exponential_>& terms, double lo, double hi) {
            Vector_<> roots;
            const size_t changes = terms.size() < 2 ? 0U : SignChanges(terms);
            if (changes == 0)
                return roots;
            if (changes == 1)
                return MonotoneRoot(terms, lo, hi);
            Vector_<> stationary{lo};
            for (const auto root : ExerciseRoots(ExponentialDerivative(terms), lo, hi))
                stationary.push_back(root);
            stationary.push_back(hi);
            for (size_t i = 1; i < stationary.size(); ++i) {
                const int left = SignAt(terms, stationary[i - 1]);
                const int right = SignAt(terms, stationary[i]);
                if (left == 0)
                    roots.push_back(stationary[i - 1]);
                if (left * right < 0)
                    roots.push_back(Root(terms, stationary[i - 1], stationary[i], left));
            }
            return roots;
        }

        Vector_<Exponential_> CombineTerms(Vector_<Exponential_> terms) {
            std::sort(terms.begin(), terms.end(), [](const auto& a, const auto& b) { return a.exponent_ < b.exponent_; });
            Vector_<Exponential_> combined;
            for (const auto& term : terms) {
                if (!combined.empty() && term.exponent_ == combined.back().exponent_)
                    combined.back().coefficient_ += term.coefficient_;
                else
                    combined.push_back(term);
            }
            combined.erase(std::remove_if(combined.begin(), combined.end(), [](const auto& term) { return term.coefficient_ == 0.0; }),
                           combined.end());
            for (auto& term : combined)
                term.logAbs_ = std::log(std::abs(term.coefficient_));
            return combined;
        }

        Vector_<std::pair<double, double>> PositiveIntervals(const Vector_<Exponential_>& terms, double range) {
            Vector_<> boundaries{-range};
            for (const auto root : ExerciseRoots(terms, -range, range))
                boundaries.push_back(root);
            boundaries.push_back(range);
            Vector_<std::pair<double, double>> intervals;
            for (size_t i = 1; i < boundaries.size(); ++i)
                if (SignAt(terms, 0.5 * (boundaries[i - 1] + boundaries[i])) > 0)
                    intervals.push_back({boundaries[i - 1], boundaries[i]});
            return intervals;
        }

        GSRPriceResult_ ConditionalPositivePart(Vector_<Exponential_> terms) {
            const auto combined = CombineTerms(std::move(terms));
            if (combined.empty())
                return {};
            double range = 10.0;
            for (const auto& term : combined)
                range = std::max(range, 10.0 + std::abs(term.exponent_));
            const auto intervals = PositiveIntervals(combined, range);
            double price = 0.0, tail = 0.0;
            for (const auto& term : combined) {
                const double moment = term.coefficient_ * std::exp(0.5 * term.exponent_ * term.exponent_);
                REQUIRE(std::isfinite(moment), "InvalidGSROption: exponential moment overflow");
                tail += std::abs(moment) * (NormalCDF(-range - term.exponent_) + NormalCDF(term.exponent_ - range));
                for (const auto& interval : intervals)
                    price += moment * NormalInterval(interval.first - term.exponent_, interval.second - term.exponent_);
            }
            return {std::max(price, 0.0), tail};
        }

        struct Bond_ {
            double logValue_;
            Vector_<> loading_;
        };

        struct Cashflow_ {
            double coefficient_;
            Vector_<> loading_;
        };

        double Norm(const Vector_<>& values) {
            double result = 0.0;
            for (const double value : values)
                result = std::hypot(result, value);
            return result;
        }

        Vector_<> OrthogonalResidual(Vector_<> loading, const Vector_<Vector_<>>& basis) {
            for (int pass = 0; pass < 2; ++pass)
                for (const auto& direction : basis) {
                    const double projection = std::inner_product(loading.begin(), loading.end(), direction.begin(), 0.0);
                    for (size_t i = 0; i < loading.size(); ++i)
                        loading[i] -= projection * direction[i];
                }
            return loading;
        }

        Vector_<Vector_<>> IndependentDirections(const Vector_<Cashflow_>& cashflows) {
            double scale = 0.0;
            for (const auto& cashflow : cashflows)
                if (cashflow.coefficient_ != 0.0)
                    scale = std::max(scale, Norm(cashflow.loading_));
            Vector_<Vector_<>> basis;
            for (const auto& cashflow : cashflows) {
                if (cashflow.coefficient_ == 0.0)
                    continue;
                auto residual = OrthogonalResidual(cashflow.loading_, basis);
                const double norm = Norm(residual);
                if (norm > 1e-12 * scale) {
                    for (double& value : residual)
                        value /= norm;
                    basis.push_back(std::move(residual));
                }
            }
            return basis;
        }

        Vector_<Cashflow_> ReduceDirections(Vector_<Cashflow_> cashflows) {
            const auto basis = IndependentDirections(cashflows);
            if (basis.size() == cashflows.front().loading_.size())
                return cashflows;
            for (auto& cashflow : cashflows) {
                Vector_<> projected;
                for (const auto& direction : basis)
                    projected.push_back(std::inner_product(cashflow.loading_.begin(), cashflow.loading_.end(), direction.begin(), 0.0));
                cashflow.loading_ = std::move(projected);
            }
            return cashflows;
        }

        void ValidateCoupon(const FloatingCoupon_& coupon) {
            REQUIRE(coupon.fixing_ <= coupon.start_ && coupon.start_ < coupon.end_ && coupon.payment_ >= coupon.end_,
                    "InvalidGSROption: fixing <= start < end <= payment is required");
            REQUIRE(std::isfinite(coupon.indexAccrual_) && coupon.indexAccrual_ > 0.0 && std::isfinite(coupon.couponAccrual_) &&
                        coupon.couponAccrual_ > 0.0,
                    "InvalidGSROption: accrual fractions must be finite and positive");
        }

        const NormalExpectation_<>& CachedNormalExpectation(int order) {
            static std::array<std::once_flag, 129> flags;
            static std::array<std::optional<NormalExpectation_<>>, 129> cache;
            std::call_once(flags[static_cast<size_t>(order)], [&] { cache[static_cast<size_t>(order)].emplace(order); });
            return *cache[static_cast<size_t>(order)];
        }

        class Pricer_ {
            const AAD::GSR_<double>& model_;
            Date_ today_, lastDate_;
            double expiry_, discount_;
            Matrix_<> variance_, lower_;

            [[nodiscard]] double Time(const Date_& date) const {
                REQUIRE(date.IsValid() && date >= today_ && date <= lastDate_,
                        "InvalidGSROption: dates must lie within the curve evaluation date and final node");
                return (date - today_) / DAYS_PER_YEAR;
            }

            [[nodiscard]] Bond_ Bond(const Date_& date) const {
                const double time = Time(date);
                REQUIRE(time >= expiry_, "InvalidGSROption: cashflow date precedes expiry");
                const auto loading = model_.GaussianBondLoading(expiry_, time);
                Vector_<> beta(loading.size(), 0.0);
                for (int j = 0; j < lower_.Cols(); ++j)
                    for (int i = 0; i < lower_.Rows(); ++i)
                        beta[j] -= loading[i] * lower_(i, j);
                const double norm = std::inner_product(beta.begin(), beta.end(), beta.begin(), 0.0);
                return {model_.InitialLogDiscount(time) - model_.InitialLogDiscount(expiry_) - 0.5 * norm, std::move(beta)};
            }

            [[nodiscard]] double CouponConvexity(const FloatingCoupon_& coupon) const {
                const double start = Time(coupon.start_), end = Time(coupon.end_);
                const double fixing = Time(coupon.fixing_);
                REQUIRE(fixing >= expiry_, "InvalidGSROption: coupon fixing precedes expiry");
                const auto covariance = model_.GaussianVariance(fixing);
                const auto a = model_.GaussianBondLoading(fixing, start), b = model_.GaussianBondLoading(fixing, end),
                           d = model_.GaussianBondLoading(fixing, Time(coupon.payment_));
                double convexity = 0.0;
                for (int i = 0; i < covariance.Rows(); ++i)
                    for (int j = 0; j < covariance.Cols(); ++j)
                        convexity += (a[i] - b[i]) * (covariance(i, j) - variance_(i, j)) * (d[j] - b[j]);
                return convexity;
            }

            [[nodiscard]] double ProjectionScale(const FloatingCoupon_& coupon) const {
                ValidateCoupon(coupon);
                REQUIRE(!coupon.tenor_.empty() && PeriodLength_(coupon.tenor_).Months() > 0, "InvalidGSROption: floating tenor must be positive");
                const double start = Time(coupon.start_), end = Time(coupon.end_);
                return model_.InitialLogProjection(start, coupon.tenor_) - model_.InitialLogProjection(end, coupon.tenor_) -
                       model_.InitialLogDiscount(start) + model_.InitialLogDiscount(end) + CouponConvexity(coupon);
            }

            [[nodiscard]] Vector_<Cashflow_> Cashflows(const Swaption_& option) const {
                REQUIRE(!option.fixed_.empty() && !option.floating_.empty(), "InvalidGSROption: fixed and floating schedules must be nonempty");
                const double sign = Direction(option.type_);
                Vector_<Cashflow_> result;
                for (const auto& coupon : option.fixed_) {
                    REQUIRE(std::isfinite(coupon.accrual_) && coupon.accrual_ > 0.0, "InvalidGSROption: fixed accrual must be finite and positive");
                    const auto bond = Bond(coupon.payment_);
                    result.push_back({-sign * option.strike_ * coupon.accrual_ * std::exp(bond.logValue_), bond.loading_});
                }
                for (const auto& coupon : option.floating_) {
                    const double scale = ProjectionScale(coupon);
                    const auto start = Bond(coupon.start_), end = Bond(coupon.end_), pay = Bond(coupon.payment_);
                    auto beta = pay.loading_;
                    for (size_t i = 0; i < beta.size(); ++i)
                        beta[i] += start.loading_[i] - end.loading_[i];
                    const double accrual = sign * coupon.couponAccrual_ / coupon.indexAccrual_;
                    result.push_back({accrual * std::exp(scale + start.logValue_ - end.logValue_ + pay.logValue_), beta});
                    result.push_back({-accrual * std::exp(pay.logValue_), pay.loading_});
                }
                return result;
            }

            [[nodiscard]] static GSRPriceResult_ Integrate(const Vector_<Cashflow_>& cashflows,
                                                           const Vector_<size_t>& axes,
                                                           const NormalExpectation_<>& quadrature,
                                                           Vector_<>* normals,
                                                           size_t level) {
                if (level + 1 < axes.size()) {
                    GSRPriceResult_ result;
                    for (size_t i = 0; i < quadrature.Abscissa().size(); ++i) {
                        (*normals)[axes[level]] = quadrature.Abscissa()[i];
                        const auto part = Integrate(cashflows, axes, quadrature, normals, level + 1);
                        result.price_ += quadrature.Weight()[i] * part.price_;
                        result.numericalError_ += quadrature.Weight()[i] * part.numericalError_;
                    }
                    return result;
                }
                Vector_<Exponential_> terms;
                for (const auto& cashflow : cashflows) {
                    double exponent = 0.0;
                    for (size_t i = 0; i + 1 < axes.size(); ++i)
                        exponent += cashflow.loading_[axes[i]] * (*normals)[axes[i]];
                    const double coefficient = cashflow.coefficient_ * std::exp(exponent);
                    REQUIRE(std::isfinite(coefficient), "InvalidGSROption: cashflow overflow");
                    terms.push_back({coefficient, axes.empty() ? 0.0 : cashflow.loading_[axes.back()]});
                }
                return ConditionalPositivePart(std::move(terms));
            }

        public:
            Pricer_(const AAD::GSR_<double>& model, const Date_& today, const Date_& lastDate, const Date_& expiry)
                : model_(model), today_(today), lastDate_(lastDate), expiry_(Time(expiry)) {
                variance_ = model_.GaussianVariance(expiry_);
                lower_ = AAD::CovarianceFactor(variance_);
                discount_ = std::exp(model_.InitialLogDiscount(expiry_));
            }

            [[nodiscard]] GSRPriceResult_ Price(const BondOption_& option, const GSRPricingSettings_&) const {
                Direction(option.type_);
                const auto bond = Bond(option.maturity_);
                const double variance = std::inner_product(bond.loading_.begin(), bond.loading_.end(), bond.loading_.begin(), 0.0);
                const double forward = std::exp(bond.logValue_ + 0.5 * variance);
                return {discount_ * Distribution::BlackOpt(forward, std::sqrt(variance), option.strike_, option.type_), 0.0};
            }

            [[nodiscard]] GSRPriceResult_ Price(const Caplet_& option, const GSRPricingSettings_&) const {
                Direction(option.type_);
                const FloatingCoupon_ coupon{option.expiry_,       option.start_,         option.end_,  option.payment_,
                                             option.indexAccrual_, option.couponAccrual_, option.tenor_};
                const double scale = ProjectionScale(coupon);
                const auto start = Bond(coupon.start_), end = Bond(coupon.end_), pay = Bond(coupon.payment_);
                double variance = 0.0, convexity = 0.0;
                for (size_t i = 0; i < start.loading_.size(); ++i) {
                    const double difference = start.loading_[i] - end.loading_[i];
                    variance += difference * difference;
                    convexity += difference * pay.loading_[i];
                }
                const double forward = std::exp(scale + start.logValue_ - end.logValue_ + 0.5 * variance + convexity);
                const double payDF = std::exp(model_.InitialLogDiscount(Time(option.payment_)));
                return {payDF * option.couponAccrual_ / option.indexAccrual_ *
                            Distribution::BlackOpt(forward, std::sqrt(variance), 1.0 + option.indexAccrual_ * option.strike_, option.type_),
                        0.0};
            }

            [[nodiscard]] GSRPriceResult_ Price(const Swaption_& option, const GSRPricingSettings_& settings) const {
                const auto cashflows = ReduceDirections(Cashflows(option));
                Vector_<size_t> axes;
                Vector_<> importance(cashflows.front().loading_.size(), 0.0);
                for (size_t j = 0; j < importance.size(); ++j) {
                    for (const auto& cashflow : cashflows)
                        importance[j] += std::abs(cashflow.coefficient_ * cashflow.loading_[j]);
                    if (importance[j] != 0.0)
                        axes.push_back(j);
                }
                REQUIRE(axes.size() <= 3, "InvalidGSROption: swaption pricing supports at most three effective Gaussian directions");
                std::sort(axes.begin(), axes.end(), [&](size_t a, size_t b) { return importance[a] < importance[b]; });
                Vector_<> normals(importance.size(), 0.0);
                auto result = Integrate(cashflows, axes, CachedNormalExpectation(settings.quadratureOrder_), &normals, 0);
                if (settings.estimateError_ && axes.size() > 1) {
                    const auto refined = Integrate(cashflows, axes, CachedNormalExpectation(2 * settings.quadratureOrder_), &normals, 0);
                    result.numericalError_ = std::abs(refined.price_ - result.price_) + refined.numericalError_;
                    result.price_ = refined.price_;
                }
                result.price_ *= discount_;
                result.numericalError_ *= discount_;
                return result;
            }
        };

        GSRPriceResult_ PriceWithPricer(const Pricer_& pricer, const EuropeanRateOption_& option, const GSRPricingSettings_& settings) {
            return std::visit(
                [&](const auto& input) {
                    REQUIRE(std::isfinite(input.strike_), "InvalidGSROption: strike must be finite");
                    const auto result = pricer.Price(input, settings);
                    REQUIRE(std::isfinite(result.price_) && std::isfinite(result.numericalError_), "InvalidGSROption: nonfinite price");
                    return result;
                },
                option);
        }

        Date_ OptionExpiry(const EuropeanRateOption_& option) {
            return std::visit([](const auto& input) { return input.expiry_; }, option);
        }

        template <class D_> GSRPriceResult_ Price(const D_& model, const EuropeanRateOption_& option, const GSRPricingSettings_& settings) {
            REQUIRE(settings.quadratureOrder_ >= 2 && settings.quadratureOrder_ <= 64,
                    "InvalidGSRPricing: quadrature order must be between 2 and 64");
            const AAD::GSR_<double> gsr(model);
            const Pricer_ pricer(gsr, model.curve_->evaluationDate_, model.curve_->nodeDates_.back(), OptionExpiry(option));
            return PriceWithPricer(pricer, option, settings);
        }
    } // namespace

    namespace GSRInternal {
        Vector_<GSRPriceResult_> PriceEuropeanOptions(const MultiFactorGSRModelData_& model,
                                                      const Vector_<EuropeanRateOption_>& options,
                                                      const GSRPricingSettings_& settings) {
            REQUIRE(settings.quadratureOrder_ >= 2 && settings.quadratureOrder_ <= 64,
                    "InvalidGSRPricing: quadrature order must be between 2 and 64");
            const AAD::GSR_<double> gsr(model);
            const Date_ today = model.curve_->evaluationDate_;
            const Date_ lastDate = model.curve_->nodeDates_.back();
            std::map<Date_, Pricer_> pricers;
            Vector_<GSRPriceResult_> results;
            results.reserve(options.size());
            for (const auto& option : options) {
                const Date_ expiry = OptionExpiry(option);
                auto it = pricers.find(expiry);
                if (it == pricers.end())
                    it = pricers.emplace(expiry, Pricer_(gsr, today, lastDate, expiry)).first;
                results.push_back(PriceWithPricer(it->second, option, settings));
            }
            return results;
        }
    } // namespace GSRInternal

    GSRPriceResult_
    PriceGSREuropeanOption(const MultiFactorGSRModelData_& model, const EuropeanRateOption_& option, const GSRPricingSettings_& settings) {
        return Price(model, option, settings);
    }

    GSRPriceResult_ PriceGSREuropeanOption(const GSRModelData_& model, const EuropeanRateOption_& option, const GSRPricingSettings_& settings) {
        return Price(model, option, settings);
    }
} // namespace Dal
