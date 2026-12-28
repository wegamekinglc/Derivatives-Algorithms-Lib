#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <sstream>
#include <string_view>

#include <dal/math/compensatedsum.hpp>
#include <dal/math/pde/earlyexercisepdeinternal.hpp>
#include <dal/math/pde/marketivearlyexercisepde.hpp>
#include <dal/model/marketivlocalvolinternal.hpp>
#include <dal/model/surface/marketivsurfaceinternal.hpp>
#include <dal/storage/canonicaljson_internal.hpp>

namespace Dal {
#include <dal/auto/MG_EarlyExercisePdeLevelKind_enum.inc>
#include <dal/auto/MG_EarlyExercisePdeStatus_enum.inc>
#include <dal/auto/MG_EarlyExerciseStyle_enum.inc>
} // namespace Dal

namespace Dal::PDE {
    namespace {
        using Status_ = EarlyExercisePdeStatus_::Value_;
        using Kind_ = EarlyExercisePdeLevelKind_::Value_;
        using EarlyExercisePdeInternal::MarketPlan_;
        using EarlyExercisePdeInternal::PlanCounts_;
        using EarlyExercisePdeInternal::PlanStep_;

        void Check(bool valid, const String_& field, const char* constraint) {
            REQUIRE(valid, "InvalidEarlyExercisePdeRequest; " + field + "; " + constraint);
        }
        template <class T_> String_ ValueField(const String_& field, T_ value) {
            std::ostringstream text;
            text.precision(std::numeric_limits<double>::max_digits10);
            text << value;
            return field + "; value=" + String_(text.str());
        }
        String_ Indexed(const char* field, size_t i) { return String_(field) + "[" + String_(std::to_string(i)) + "]"; }
        size_t Add(size_t a, size_t b) {
            Check(b <= (std::numeric_limits<size_t>::max)() - a, "extent", "size_t addition overflow");
            return a + b;
        }
        size_t Multiply(size_t a, size_t b) {
            Check(a == 0 || b <= (std::numeric_limits<size_t>::max)() / a, "extent", "size_t multiplication overflow");
            return a * b;
        }
        void Budget(size_t needed, size_t available, const char* field) {
            REQUIRE(needed <= available, String_("EarlyExercisePdeBudgetExceeded; ") + field + "=" + String_(std::to_string(available)) +
                                             "; required_upper_bound=" + String_(std::to_string(needed)));
        }
        double Years(Date_ date, Date_ start) { return (date - start) / 365.0; }
        double Upper(const EarlyExercisePdeRequest_& r) { return r.settings_.upper_.value_or(4.0 * std::max(r.market_.spot_, r.contract_.strike_)); }
        bool American(const EarlyExercisePdeRequest_& r) { return r.contract_.exerciseStyle_ == EarlyExerciseStyle_::Value_::AMERICAN; }

        struct Coefficients_ {
            double minus_, plus_;
            bool upwind_;
        };
        Coefficients_ Coefficients(double vol, double rate, double yield, int i) {
            const double diffusion = 0.5 * (vol * i) * (vol * i);
            const double drift = (rate - yield) * i;
            const bool upwind = diffusion < 0.5 * std::abs(drift);
            return {diffusion + (upwind ? std::max(-drift, 0.0) : -0.5 * drift), diffusion + (upwind ? std::max(drift, 0.0) : 0.5 * drift), upwind};
        }
        double PlanPoint(double low, double high, size_t j, size_t subdivisions) {
            return j == subdivisions ? low : high - (high - low) * j / subdivisions;
        }
        size_t StableSubdivisions(double low, double high, double theta, double rate, double maxDiagonal, int emitted, int limit) {
            Check(high > low, "time_grid", "substep endpoints must be representable and strictly separated");
            size_t subdivisions = 1;
            for (;;) {
                Budget(Add(emitted, subdivisions), limit, "max_actual_steps");
                bool valid = true;
                for (size_t j = 0; j < subdivisions; ++j) {
                    const double dt = PlanPoint(low, high, j, subdivisions) - PlanPoint(low, high, j + 1, subdivisions);
                    Check(dt > 0.0, "time_grid", "cannot bisect representable substep");
                    if (!(1.0 + theta * dt * rate > 0.0) || !(1.0 - (1.0 - theta) * dt * maxDiagonal >= 0.0)) {
                        valid = false;
                        break;
                    }
                }
                if (valid)
                    return subdivisions;
                subdivisions = Multiply(subdivisions, 2);
            }
        }
        void PreviousExercise(const EarlyExercisePdeContract_& c, Date_ right, int* exercise) {
            while (*exercise >= 0 && c.exerciseDates_[*exercise] >= right)
                --*exercise;
        }
        void PreviousCarry(const EarlyExercisePdeMarket_& market, Date_ right, int* carry) {
            while (*carry > 0 && market.carry_[*carry - 1].endDate_ >= right)
                --*carry;
        }
        Date_ LeftAnchor(const EarlyExercisePdeRequest_& r, int carry, int exercise) {
            Date_ left = carry > 0 ? r.market_.carry_[carry - 1].endDate_ : r.contract_.evaluationDate_;
            if (exercise >= 0 && r.contract_.exerciseDates_[exercise] > left)
                left = r.contract_.exerciseDates_[exercise];
            return left;
        }
        double SegmentDiagonal(const EarlyExercisePdeMarket_& market, int nodes, int carry, PlanCounts_* counts) {
            const auto& segment = market.carry_[carry];
            double maxDiagonal = segment.rate_;
            int upwind = 0;
            for (int i = 1; i < nodes - 1; ++i) {
                const auto a = Coefficients(market.volatility_, segment.rate_, segment.dividendYield_, i);
                Check(std::isfinite(a.minus_) && std::isfinite(a.plus_) && std::isfinite(a.minus_ + a.plus_ + segment.rate_), Indexed("operator", i),
                      "coefficients must be finite");
                maxDiagonal = std::max(maxDiagonal, a.minus_ + a.plus_ + segment.rate_);
                upwind += a.upwind_;
            }
            counts->upwind_ = std::max(counts->upwind_, upwind);
            return maxDiagonal;
        }
        int IntervalSteps(const EarlyExercisePdeRequest_& r, Date_ left, Date_ right, PlanCounts_* counts) {
            const uint64_t numerator = uint64_t(r.settings_.ordinarySteps_) * uint64_t(right - left);
            const auto days = uint64_t(r.contract_.maturityDate_ - r.contract_.evaluationDate_);
            const auto base = std::max(uint64_t(1), (numerator + days - 1) / days);
            Budget(Add(counts->base_, base), r.settings_.maxActualSteps_, "max_actual_steps");
            counts->base_ += static_cast<int>(base);
            return static_cast<int>(base);
        }
        double DampingMidpoint(const PlanStep_& step) { return step.target_ + (step.source_ - step.target_) * 0.5; }
        template <class F_>
        void EmitParts(const EarlyExercisePdeRequest_& r,
                       PlanStep_ step,
                       double rate,
                       double maxDiagonal,
                       std::optional<Date_> date,
                       PlanCounts_* counts,
                       F_ emit,
                       int parts) {
            for (int part = 0; part < parts; ++part) {
                const double high = part == 0 ? step.source_ : DampingMidpoint(step);
                const double low = part + 1 == parts ? step.target_ : DampingMidpoint(step);
                const auto endpoint = part + 1 == parts ? date : std::nullopt;
                const size_t subdivisions =
                    StableSubdivisions(low, high, step.theta_, rate, maxDiagonal, counts->steps_, r.settings_.maxActualSteps_);
                for (size_t j = 0; j < subdivisions; ++j) {
                    emit(PlanStep_{PlanPoint(low, high, j + 1, subdivisions), PlanPoint(low, high, j, subdivisions), step.theta_, step.carry_,
                                   step.damped_, j + 1 == subdivisions ? endpoint : std::nullopt});
                    ++counts->steps_;
                }
            }
        }
        template <class F_>
        void EmitParts(const EarlyExercisePdeRequest_& r,
                       PlanStep_ step,
                       double rate,
                       double maxDiagonal,
                       std::optional<Date_> date,
                       PlanCounts_* counts,
                       F_ emit) {
            EmitParts(r, step, rate, maxDiagonal, date, counts, emit, step.damped_ ? 2 : 1);
        }
        PlanStep_ BaseStep(double lo, double hi, int b, int base, int carry, int* damping, PlanCounts_* counts, double theta) {
            const double source = b == 0 ? hi : hi - (hi - lo) * b / base;
            const double target = b + 1 == base ? lo : hi - (hi - lo) * (b + 1) / base;
            const bool damped = *damping > 0;
            if (damped) {
                --*damping;
                ++counts->damping_;
            }
            return {target, source, damped ? 1.0 : theta, carry, damped, std::nullopt};
        }
        struct StabilityBounds_ {
            double rate_, diagonal_;
        };
        StabilityBounds_
        SegmentBounds(const EarlyExercisePdeRequest_& r, int carry, const Vector_<EarlyExercisePdeMarket_>& extraMarkets, PlanCounts_* counts) {
            StabilityBounds_ bounds{r.market_.carry_[carry].rate_, SegmentDiagonal(r.market_, r.settings_.gridPoints_, carry, counts)};
            for (const auto& market : extraMarkets) {
                bounds.diagonal_ = std::max(bounds.diagonal_, SegmentDiagonal(market, r.settings_.gridPoints_, carry, counts));
                bounds.rate_ = std::min(bounds.rate_, market.carry_[carry].rate_);
            }
            return bounds;
        }
        template <class F_> PlanCounts_ Plan(const EarlyExercisePdeRequest_& r, F_ emit, const Vector_<EarlyExercisePdeMarket_>& extraMarkets = {}) {
            PlanCounts_ counts;
            Vector_<StabilityBounds_> segmentBounds;
            segmentBounds.reserve(r.market_.carry_.size());
            for (size_t carry = 0; carry < r.market_.carry_.size(); ++carry)
                segmentBounds.push_back(SegmentBounds(r, static_cast<int>(carry), extraMarkets, &counts));
            const auto& c = r.contract_;
            const auto& s = r.settings_;
            Date_ right = c.maturityDate_;
            int carry = static_cast<int>(r.market_.carry_.size()) - 1;
            int exercise = static_cast<int>(c.exerciseDates_.size()) - 1;
            int damping = s.theta_ == 0.5 ? s.rannacherIntervals_ : 0;
            while (right > c.evaluationDate_) {
                PreviousExercise(c, right, &exercise);
                PreviousCarry(r.market_, right, &carry);
                const Date_ left = LeftAnchor(r, carry, exercise);
                const auto& bounds = segmentBounds[carry];
                const int base = IntervalSteps(r, left, right, &counts);
                const double lo = Years(left, c.evaluationDate_), hi = Years(right, c.evaluationDate_);
                for (int b = 0; b < base; ++b) {
                    const auto step = BaseStep(lo, hi, b, base, carry, &damping, &counts, s.theta_);
                    EmitParts(r, step, bounds.rate_, bounds.diagonal_, b + 1 == base ? std::optional<Date_>(left) : std::nullopt, &counts, emit);
                }
                right = left;
                if (s.theta_ == 0.5 && exercise >= 0 && c.exerciseDates_[exercise] == left)
                    damping = s.rannacherIntervals_;
            }
            return counts;
        }

        struct CarryIntegral_ {
            double end_, rate_, yield_, cumulativeRate_, cumulativeYield_;
        };
        using Integral_ = std::pair<double, double>;
        Integral_ Integral(const Vector_<CarryIntegral_>& carry, double t) {
            const auto it = std::lower_bound(carry.begin(), carry.end(), t, [](const auto& x, double y) { return x.end_ < y; });
            const auto& x = it == carry.end() ? carry.back() : *it;
            return {x.cumulativeRate_ - (x.end_ - t) * x.rate_, x.cumulativeYield_ - (x.end_ - t) * x.yield_};
        }
        template <class F_>
        void AmericanBoundaryCandidates(
            const EarlyExercisePdeRequest_& r, const Vector_<CarryIntegral_>& carry, double t, double spot, const Integral_& at, F_ consider) {
            consider(t);
            double start = t;
            for (const auto& x : carry) {
                if (x.end_ <= t)
                    continue;
                consider(x.end_);
                if (spot > 0.0 && x.rate_ * x.yield_ > 0.0 && x.rate_ != x.yield_) {
                    const auto from = Integral(carry, start);
                    const double logRatio = std::log(std::abs(x.rate_)) + std::log(r.contract_.strike_) - (from.first - at.first) -
                                            std::log(std::abs(x.yield_)) - std::log(spot) + (from.second - at.second);
                    const double h = logRatio / (x.rate_ - x.yield_);
                    if (h > 0.0 && h < x.end_ - start)
                        consider(start + h);
                }
                start = x.end_;
            }
        }
        Integral_ FastIntegral(const Vector_<CarryIntegral_>& carry, double t) noexcept {
            if (carry.size() == 1) {
                const auto& x = carry[0];
                return {x.cumulativeRate_ - (x.end_ - t) * x.rate_, x.cumulativeYield_ - (x.end_ - t) * x.yield_};
            }
            return Integral(carry, t);
        }
        double DiscountedPayoffLog(long double logSpot, long double logStrike, bool call, double rate, double yield) {
            const long double a = logSpot - yield;
            const long double b = logStrike - rate;
            long double value = 0.0;
            if (call && a > b)
                value = std::exp(a) * -std::expm1(b - a);
            else if (!call && b > a)
                value = std::exp(b) * -std::expm1(a - b);
            Check(std::isfinite(value) && value <= (std::numeric_limits<double>::max)(), "boundary", "discounted payoff must be representable");
            return static_cast<double>(value);
        }
        struct BoundaryCache_ {
            bool call_ = false;
            bool american_ = false;
            double upper_ = 0.0;
            long double logStrike_ = 0.0L;
            long double logUpper_ = 0.0L;
            int nextIdx_ = -1;
            double maxNegRate_ = -std::numeric_limits<double>::infinity();
            double maxYieldMinusRate_ = -std::numeric_limits<double>::infinity();

            explicit BoundaryCache_(const EarlyExercisePdeRequest_& r)
                : call_(r.contract_.optionType_ == OptionType_::Value_::CALL), american_(American(r)), upper_(*r.settings_.upper_),
                  logStrike_(std::log(static_cast<long double>(r.contract_.strike_))),
                  logUpper_(std::log(static_cast<long double>(upper_))),
                  nextIdx_(american_ ? -1 : static_cast<int>(r.contract_.exerciseDates_.size()) - 1) {}
            void AdvanceBermudan(const EarlyExercisePdeRequest_& r, const Vector_<CarryIntegral_>& carry, double t) noexcept {
                while (nextIdx_ >= 0) {
                    const double e = Years(r.contract_.exerciseDates_[nextIdx_], r.contract_.evaluationDate_);
                    if (e <= t)
                        break;
                    const auto to = FastIntegral(carry, e);
                    maxNegRate_ = std::max(maxNegRate_, -to.first);
                    maxYieldMinusRate_ = std::max(maxYieldMinusRate_, to.second - to.first);
                    --nextIdx_;
                }
            }
            [[nodiscard]] double
            ZeroBoundary(const EarlyExercisePdeRequest_& r, const Vector_<CarryIntegral_>& carry, double t, const Integral_& at) {
                if (call_)
                    return 0.0;
                if (!american_) {
                    if (maxNegRate_ == -std::numeric_limits<double>::infinity())
                        return 0.0;
                    const long double value = std::exp(logStrike_ + static_cast<long double>(at.first + maxNegRate_));
                    Check(std::isfinite(value) && value <= (std::numeric_limits<double>::max)(), "boundary",
                          "discounted payoff must be representable");
                    return static_cast<double>(value);
                }
                double best = 0.0;
                const auto consider = [&](double e) {
                    const auto to = FastIntegral(carry, e);
                    best = std::max(best, DiscountedPayoffLog(-std::numeric_limits<long double>::infinity(), logStrike_, false, to.first - at.first,
                                                              to.second - at.second));
                };
                AmericanBoundaryCandidates(r, carry, t, 0.0, at, consider);
                return best;
            }
            [[nodiscard]] double
            UpperBoundary(const EarlyExercisePdeRequest_& r, const Vector_<CarryIntegral_>& carry, double t, const Integral_& at) const {
                double best = 0.0;
                if (!american_) {
                    if (!call_ && (logStrike_ - logUpper_) + static_cast<long double>(maxYieldMinusRate_ - (at.second - at.first)) <= -1e-9L)
                        return 0.0;
                    for (int idx = static_cast<int>(r.contract_.exerciseDates_.size()) - 1; idx > nextIdx_; --idx) {
                        const double e = Years(r.contract_.exerciseDates_[idx], r.contract_.evaluationDate_);
                        const auto to = FastIntegral(carry, e);
                        best = std::max(best, DiscountedPayoffLog(logUpper_, logStrike_, call_, to.first - at.first, to.second - at.second));
                    }
                    return best;
                }
                const auto consider = [&](double e) {
                    const auto to = FastIntegral(carry, e);
                    best = std::max(best, DiscountedPayoffLog(logUpper_, logStrike_, call_, to.first - at.first, to.second - at.second));
                };
                AmericanBoundaryCandidates(r, carry, t, upper_, at, consider);
                return best;
            }
        };
        void MaxOptional(std::optional<double>* target, const std::optional<double>& value) {
            if (value)
                *target = std::max(target->value_or(0.0), *value);
        }
        // Binary64 significands with separate exponents retain diffusion tails beyond hardware underflow.
        struct RangeValue_ {
            double fraction_;
            int exponent_ = 0;

            explicit RangeValue_(double fraction, int exponent = 0) : fraction_(fraction), exponent_(exponent) {}
            static RangeValue_ Pack(double fraction, int exponent) {
                if (fraction == 0.0)
                    return RangeValue_(0.0);
                if (exponent > -500 && exponent < 1000)
                    return RangeValue_(std::scalbn(fraction, exponent));
                return RangeValue_(fraction, exponent);
            }
            [[nodiscard]] RangeValue_ Times(double coefficient) const {
                const double product = fraction_ * coefficient;
                if (fraction_ == 0.0 || coefficient == 0.0 || (exponent_ == 0 && std::isfinite(product) && std::abs(product) >= 0x1p-500))
                    return RangeValue_(product);
                int leftExponent = 0, rightExponent = 0;
                const double left = std::frexp(fraction_, &leftExponent), right = std::frexp(coefficient, &rightExponent);
                return Pack(left * right, exponent_ + leftExponent + rightExponent);
            }
            [[nodiscard]] RangeValue_ DividedBy(double divisor) const {
                const double quotient = fraction_ / divisor;
                if (fraction_ == 0.0 || (exponent_ == 0 && std::isfinite(quotient) && std::abs(quotient) >= 0x1p-500))
                    return RangeValue_(quotient);
                int leftExponent = 0, rightExponent = 0;
                const double left = std::frexp(fraction_, &leftExponent), right = std::frexp(divisor, &rightExponent);
                return Pack(left / right, exponent_ + leftExponent - rightExponent);
            }
            [[nodiscard]] RangeValue_ Minus(const RangeValue_& other) const {
                if (exponent_ == 0 && other.exponent_ == 0)
                    return RangeValue_(fraction_ - other.fraction_);
                if (other.fraction_ == 0.0)
                    return *this;
                if (fraction_ == 0.0)
                    return RangeValue_(-other.fraction_, other.exponent_);
                int leftExponent = 0, rightExponent = 0;
                const double left = std::frexp(fraction_, &leftExponent), right = std::frexp(other.fraction_, &rightExponent);
                leftExponent += exponent_;
                rightExponent += other.exponent_;
                const int common = std::max(leftExponent, rightExponent);
                return Pack(std::scalbn(left, leftExponent - common) - std::scalbn(right, rightExponent - common), common);
            }
            [[nodiscard]] double Value() const { return exponent_ == 0 ? fraction_ : std::scalbn(fraction_, exponent_); }
        };
        struct Scratch_ {
            Vector_<> minus_, plus_, rhs_, payoff_, correction_;
            Vector_<> current_, iterate_, previous_, pivots_, invPivots_, solveRhs_;
            Vector_<> cachedExpMinus_, cachedExpPlus_, cachedExpDiag_, cachedCorrOffset_;
            Vector_<> cachedFactors_, cachedPivots_, cachedUpper_;
            Vector_<int> iterateExponents_, previousExponents_, rhsExponents_;
            double scale_ = 1.0;
            double cachedTheta_ = -1.0;
            double cachedDt_ = -1.0;
            int cachedCarry_ = -1;
            bool cachedOperatorValid_ = false;
            bool cachedFactorsValid_ = false;
            bool extendedRange_ = false;
            Scratch_(size_t n, bool cacheFactors, bool american, bool market)
                : minus_(n), plus_(n), rhs_(n), payoff_(n), correction_(n), current_(n), iterate_(n), previous_(n), pivots_(n), invPivots_(n),
                  solveRhs_(n), cachedExpMinus_(n), cachedExpPlus_(market ? 0 : n), cachedExpDiag_(market ? 0 : n),
                  cachedCorrOffset_(american && !market ? n : 0), cachedFactors_(cacheFactors ? n : 0), cachedPivots_(cacheFactors ? n : 0),
                  cachedUpper_(cacheFactors ? n : 0), iterateExponents_(n, 0), previousExponents_(n, 0), rhsExponents_(n, 0) {}
            [[nodiscard]] size_t Bytes() const {
                return sizeof(double) * (minus_.capacity() + plus_.capacity() + rhs_.capacity() + payoff_.capacity() + correction_.capacity() +
                                         current_.capacity() + iterate_.capacity() + previous_.capacity() + pivots_.capacity() +
                                         invPivots_.capacity() + solveRhs_.capacity() + cachedExpMinus_.capacity() + cachedExpPlus_.capacity() +
                                         cachedExpDiag_.capacity() + cachedCorrOffset_.capacity() + cachedFactors_.capacity() +
                                         cachedPivots_.capacity() + cachedUpper_.capacity()) +
                       sizeof(int) * (iterateExponents_.capacity() + previousExponents_.capacity() + rhsExponents_.capacity());
            }
        };
        // Error-free double-double arithmetic gives 106-bit accuracy in pure IEEE-754 double and vectorizes cleanly.
        struct DoubleDouble_ {
            double hi_, lo_;
        };
        FORCE_INLINE DoubleDouble_ TwoSum(double a, double b) noexcept {
            const double s = a + b;
            const double v = s - a;
            return {s, (a - (s - v)) + (b - v)};
        }
        FORCE_INLINE DoubleDouble_ TwoProd(double a, double b) noexcept {
            const double p = a * b;
            return {p, std::fma(a, b, -p)};
        }
        FORCE_INLINE double DualRow(double curr, double rhs, double minusVal, double prevCurr, double plusVal, double nextCurr) noexcept {
            const auto left = TwoProd(minusVal, prevCurr);
            const auto right = TwoProd(plusVal, nextCurr);
            const auto d0 = TwoSum(curr, -rhs);
            const auto d1 = TwoSum(d0.hi_, left.hi_);
            const auto d2 = TwoSum(d1.hi_, right.hi_);
            return d2.hi_ + (d0.lo_ + d1.lo_ + d2.lo_ + left.lo_ + right.lo_);
        }
        double Dual(const Scratch_& a, int i) {
            const int n = static_cast<int>(a.current_.size());
            const double minusVal = i > 1 ? a.minus_[i] : 0.0;
            const double prevCurr = i > 1 ? a.current_[i - 1] : 0.0;
            const double plusVal = i + 2 < n ? a.plus_[i] : 0.0;
            const double nextCurr = i + 2 < n ? a.current_[i + 1] : 0.0;
            return DualRow(a.current_[i], a.rhs_[i], minusVal, prevCurr, plusVal, nextCurr);
        }
        FORCE_INLINE bool UpdateResidualRow(double gap, double w, double* obstacle, double* dual, double* comp) noexcept {
            if (!std::isfinite(gap) || !std::isfinite(w))
                return false;
            *obstacle = std::max(*obstacle, -gap);
            *dual = std::max(*dual, -w);
            *comp = std::max(*comp, std::abs(std::min(gap, w)));
            return true;
        }
        bool ResidualEndpoints(const Scratch_& a, double* obstacle, double* dual, double* comp) noexcept {
            const int n = static_cast<int>(a.current_.size());
            if (n <= 2)
                return true;
            const double *curr = a.current_.data(), *payoff = a.payoff_.data(), *rhs = a.rhs_.data(), *minus = a.minus_.data(),
                         *plus = a.plus_.data();
            const double w1 = DualRow(curr[1], rhs[1], 0.0, 0.0, n > 3 ? plus[1] : 0.0, n > 3 ? curr[2] : 0.0);
            if (!UpdateResidualRow(curr[1] - payoff[1], w1, obstacle, dual, comp))
                return false;
            if (n <= 3)
                return true;
            const int last = n - 2;
            const double wLast = DualRow(curr[last], rhs[last], minus[last], curr[last - 1], 0.0, 0.0);
            return UpdateResidualRow(curr[last] - payoff[last], wLast, obstacle, dual, comp);
        }
        bool Residuals(const Scratch_& a, double scale, EarlyExercisePdeStepDiagnostic_* d) {
            const int n = static_cast<int>(a.current_.size());
            const double *curr = a.current_.data(), *payoff = a.payoff_.data(), *rhs = a.rhs_.data(), *minus = a.minus_.data(),
                         *plus = a.plus_.data();
            double obstacle = 0.0, dual = 0.0, complementarity = 0.0;
            if (!ResidualEndpoints(a, &obstacle, &dual, &complementarity))
                return false;
            for (int i = 2; i < n - 2; ++i) {
                const double w = DualRow(curr[i], rhs[i], minus[i], curr[i - 1], plus[i], curr[i + 1]);
                if (!UpdateResidualRow(curr[i] - payoff[i], w, &obstacle, &dual, &complementarity))
                    return false;
            }
            d->obstacleViolation_ = obstacle;
            d->dualViolation_ = dual;
            d->complementarityResidual_ = complementarity;
            d->normalizedObstacleViolation_ = obstacle / scale;
            d->normalizedDualViolation_ = dual / scale;
            d->normalizedComplementarityResidual_ = complementarity / scale;
            return true;
        }
        bool Admitted(const EarlyExercisePdeStepDiagnostic_& d, double epsilon) {
            return d.iterationChange_ <= epsilon && *d.obstacleViolation_ <= epsilon && *d.dualViolation_ <= epsilon &&
                   *d.complementarityResidual_ <= epsilon;
        }

        struct SolveChangeSummary_ {
            double maxScaledDiff_ = 0.0;
            bool anyNonFinite_ = false;
        };

        FORCE_INLINE bool InvalidSolutionValue(double value) noexcept {
            return !std::isfinite(value) || std::abs(value) > (std::numeric_limits<double>::max)();
        }

        FORCE_INLINE SolveChangeSummary_ BackSubstituteFast(Scratch_* a, bool shifted) noexcept {
            const int n = static_cast<int>(a->current_.size());
            const double invScale = 1.0 / a->scale_;
            double *iterate = a->iterate_.data(), *current = a->current_.data();
            const double *prev = a->previous_.data(), *solveRhs = a->solveRhs_.data(), *plus = a->plus_.data(), *invPivots = a->invPivots_.data(),
                         *payoff = a->payoff_.data();
            SolveChangeSummary_ summary;
            double next = 0.0;
            for (int i = n - 2; i > 0; --i) {
                const double iterVal = (solveRhs[i] - plus[i] * next) * invPivots[i];
                const double cur = (shifted ? payoff[i] : 0.0) + iterVal * invScale;
                iterate[i] = iterVal;
                current[i] = cur;
                summary.maxScaledDiff_ = std::max(summary.maxScaledDiff_, std::abs(iterVal - prev[i]));
                summary.anyNonFinite_ = summary.anyNonFinite_ || InvalidSolutionValue(cur);
                next = iterVal;
            }
            return summary;
        }

        template <bool EXTENDED> FORCE_INLINE SolveChangeSummary_ BackSubstitute(Scratch_* a, bool shifted) {
            if constexpr (!EXTENDED)
                return BackSubstituteFast(a, shifted);
            const int n = static_cast<int>(a->current_.size());
            double *iterate = a->iterate_.data(), *current = a->current_.data();
            const double *solveRhs = a->solveRhs_.data(), *plus = a->plus_.data(), *pivots = a->pivots_.data(), *payoff = a->payoff_.data();
            for (int i = n - 2; i > 0; --i) {
                const auto right = i < n - 2 ? RangeValue_(iterate[i + 1], a->iterateExponents_[i + 1]).Times(plus[i]) : RangeValue_(0.0);
                const auto value = RangeValue_(solveRhs[i], a->rhsExponents_[i]).Minus(right).DividedBy(pivots[i]);
                iterate[i] = value.fraction_;
                a->iterateExponents_[i] = value.exponent_;
                current[i] = (shifted ? payoff[i] : 0.0) + value.DividedBy(a->scale_).Value();
            }
            return {};
        }
        void ExtendedForwardRow(Scratch_* a, int i, double factor) {
            const auto rhs = RangeValue_(a->solveRhs_[i]).Minus(RangeValue_(a->solveRhs_[i - 1], a->rhsExponents_[i - 1]).Times(factor));
            a->solveRhs_[i] = rhs.fraction_;
            a->rhsExponents_[i] = rhs.exponent_;
        }
        void ExtendSolveRange(Scratch_* a, bool shifted) {
            // Reuse the same factors; only the two triangular sweeps need a wider exponent range.
            for (int i = 1; i + 1 < static_cast<int>(a->current_.size()); ++i) {
                a->solveRhs_[i] = a->correction_[i] * a->scale_;
                a->rhsExponents_[i] = 0;
                if (i > 1)
                    ExtendedForwardRow(a, i, a->minus_[i] / a->pivots_[i - 1]);
            }
            a->extendedRange_ = true;
            static_cast<void>(BackSubstitute<true>(a, shifted));
        }
        FORCE_INLINE SolveChangeSummary_ SolveCachedBermudan(Scratch_* a) {
            const int n = static_cast<int>(a->current_.size());
            const double scale = a->scale_;
            const double invScale = 1.0 / scale;
            const double maxDouble = (std::numeric_limits<double>::max)();
            const double* corr = a->correction_.data();
            const double* prev = a->previous_.data();
            const double* factors = a->cachedFactors_.data();
            const double* invPivots = a->cachedPivots_.data();
            const double* cachedUpper = a->cachedUpper_.data();
            double* solveRhs = a->solveRhs_.data();
            double* iterate = a->iterate_.data();
            double* current = a->current_.data();
            solveRhs[1] = corr[1] * scale;
            for (int i = 2; i < n - 1; ++i)
                solveRhs[i] = corr[i] * scale - factors[i] * solveRhs[i - 1];
            double next = 0.0;
            SolveChangeSummary_ summary;
            for (int i = n - 2; i > 0; --i) {
                const double iterVal = solveRhs[i] * invPivots[i] - cachedUpper[i] * next;
                const double cur = iterVal * invScale;
                iterate[i] = iterVal;
                current[i] = cur;
                summary.maxScaledDiff_ = std::max(summary.maxScaledDiff_, std::abs(iterVal - prev[i]));
                summary.anyNonFinite_ = summary.anyNonFinite_ || !std::isfinite(cur) || std::abs(cur) > maxDouble;
                next = iterVal;
            }
            return summary;
        }
        FORCE_INLINE bool CanUseCachedBermudan(const Scratch_& a, double penalty, bool shifted) noexcept {
            return penalty == 0.0 && !shifted && a.cachedFactorsValid_;
        }
        FORCE_INLINE bool ShouldCacheBermudan(const Scratch_& a, double penalty, bool shifted) noexcept {
            return penalty == 0.0 && !shifted && a.cachedOperatorValid_ && !a.cachedFactors_.empty();
        }
        template <bool EXTENDED>
        FORCE_INLINE void EliminateRow(Scratch_* a, int i, double factor, bool cacheFactors, double* pivot, double* rhsVal) {
            *pivot -= factor * a->plus_[i - 1];
            if (cacheFactors)
                a->cachedFactors_[i] = factor;
            if constexpr (EXTENDED) {
                a->solveRhs_[i] = *rhsVal;
                ExtendedForwardRow(a, i, factor);
                *rhsVal = a->solveRhs_[i];
            } else {
                *rhsVal -= factor * a->solveRhs_[i - 1];
            }
        }
        FORCE_INLINE bool InvalidPivot(double pivot) noexcept { return !std::isfinite(pivot) || pivot <= 0.0; }
        FORCE_INLINE double ShiftedPivotDiag(double prevVal, double penalty) noexcept { return 1.0 + (prevVal < 0.0 ? penalty : 0.0); }

        FORCE_INLINE std::optional<int> SolveForwardSweepFast(Scratch_* a, double penalty, bool cacheFactors) {
            const int n = static_cast<int>(a->current_.size());
            const double scale = a->scale_;
            const double *minus = a->minus_.data(), *plus = a->plus_.data();
            const double *corr = a->correction_.data(), *prev = a->previous_.data();
            double *pivots = a->pivots_.data(), *invPivots = a->invPivots_.data(), *solveRhs = a->solveRhs_.data();
            double prevPivot = ShiftedPivotDiag(prev[1], penalty);
            double prevRhs = corr[1] * scale;
            pivots[1] = prevPivot;
            solveRhs[1] = prevRhs;
            if (InvalidPivot(prevPivot))
                return 1;
            double prevInv = 1.0 / prevPivot;
            invPivots[1] = prevInv;
            for (int i = 2; i < n - 1; ++i) {
                const double factor = minus[i] * prevInv;
                const double pivot = ShiftedPivotDiag(prev[i], penalty) - factor * plus[i - 1];
                const double rhsVal = corr[i] * scale - factor * prevRhs;
                if (cacheFactors)
                    a->cachedFactors_[i] = factor;
                pivots[i] = pivot;
                solveRhs[i] = rhsVal;
                if (InvalidPivot(pivot))
                    return i;
                prevInv = 1.0 / pivot;
                invPivots[i] = prevInv;
                prevRhs = rhsVal;
            }
            return std::nullopt;
        }
        template <bool EXTENDED> FORCE_INLINE std::optional<int> SolveForwardSweep(Scratch_* a, double penalty, bool cacheFactors) {
            if constexpr (!EXTENDED)
                return SolveForwardSweepFast(a, penalty, cacheFactors);
            const int n = static_cast<int>(a->current_.size());
            const double scale = a->scale_;
            for (int i = 1; i < n - 1; ++i) {
                double pivot = 1.0 + (a->previous_[i] < 0.0 ? penalty : 0.0);
                double rhsVal = a->correction_[i] * scale;
                a->rhsExponents_[i] = 0;
                if (i > 1)
                    EliminateRow<true>(a, i, a->minus_[i] / a->pivots_[i - 1], cacheFactors, &pivot, &rhsVal);
                a->pivots_[i] = pivot;
                a->solveRhs_[i] = rhsVal;
                if (!std::isfinite(pivot) || pivot <= 0.0)
                    return i;
            }
            return std::nullopt;
        }
        void PopulateBermudanFactorCache(Scratch_* a) noexcept {
            const int n = static_cast<int>(a->current_.size());
            for (int i = 1; i < n - 1; ++i) {
                const double inv = a->invPivots_[i];
                a->cachedPivots_[i] = inv;
                a->cachedUpper_[i] = i < n - 2 ? a->plus_[i] * inv : 0.0;
            }
            a->cachedFactorsValid_ = true;
        }
        // The exercise style fixes penalty/shift constants across both triangular sweeps.
        template <bool EXTENDED>
        FORCE_INLINE std::optional<int> Solve(Scratch_* a, double penalty, bool shifted, SolveChangeSummary_* summary) {
            if constexpr (!EXTENDED) {
                if (CanUseCachedBermudan(*a, penalty, shifted)) {
                    *summary = SolveCachedBermudan(a);
                    return std::nullopt;
                }
            }
            const bool cacheFactors = !EXTENDED && ShouldCacheBermudan(*a, penalty, shifted);
            const auto failed = SolveForwardSweep<EXTENDED>(a, penalty, cacheFactors);
            if (failed)
                return failed;
            if (cacheFactors)
                PopulateBermudanFactorCache(a);
            *summary = BackSubstitute<EXTENDED>(a, shifted);
            return std::nullopt;
        }
        double RelativeBackwardError(double numerator, double denominator) {
            if (!std::isfinite(numerator) || !std::isfinite(denominator))
                return std::numeric_limits<double>::infinity();
            return denominator == 0.0 ? (numerator == 0.0 ? 0.0 : std::numeric_limits<double>::infinity()) : numerator / denominator;
        }
        double TailBackwardError(const Scratch_& a, int i, double lambda, bool shifted) {
            const auto value = [&](int j) {
                return RangeValue_((shifted ? a.payoff_[j] : 0.0) * a.scale_).Minus(RangeValue_(-a.iterate_[j], a.iterateExponents_[j]));
            };
            const RangeValue_ terms[] = {value(i).Times(1.0 + lambda), i > 1 ? value(i - 1).Times(a.minus_[i]) : RangeValue_(0.0),
                                         i + 2 < static_cast<int>(a.current_.size()) ? value(i + 1).Times(a.plus_[i]) : RangeValue_(0.0),
                                         RangeValue_(-(a.rhs_[i] * a.scale_ + lambda * (a.payoff_[i] * a.scale_)))};
            int common = std::numeric_limits<int>::lowest();
            for (const auto& term : terms)
                if (term.fraction_ != 0.0)
                    common = std::max(common, term.exponent_);
            if (common == std::numeric_limits<int>::lowest())
                return 0.0;
            double residual = 0.0, denominator = 0.0;
            for (const auto& term : terms) {
                const double scaled = term.fraction_ == 0.0 ? 0.0 : std::scalbn(term.fraction_, term.exponent_ - common);
                residual += scaled;
                denominator += std::abs(scaled);
            }
            return RelativeBackwardError(std::abs(residual), denominator);
        }
        FORCE_INLINE void UpdateBackwardRow(double numerator, double denominator, double* maximum, bool* needsExtended) noexcept {
            if (denominator > 0.0 && denominator < 0x1p-500)
                *needsExtended = true;
            if (numerator <= (*maximum * (1.0 - 4e-16)) * denominator && std::isfinite(denominator) && denominator > 0.0)
                return;
            *maximum = std::max(*maximum, RelativeBackwardError(numerator, denominator));
        }
        FORCE_INLINE std::pair<double, bool> BackwardErrorBermudan(const Scratch_& a) {
            const int n = static_cast<int>(a.current_.size());
            const double scale = a.scale_;
            const double *rhsArr = a.rhs_.data(), *iter = a.iterate_.data(), *minus = a.minus_.data(), *plus = a.plus_.data();
            double maximum = 0.0;
            bool needsExtendedRange = false;
            if (n > 2) {
                const double rhs = rhsArr[1] * scale, center = iter[1], right = n > 3 ? plus[1] * iter[2] : 0.0;
                const double num = std::abs((center + right) - rhs);
                const double den = std::abs(rhs) + std::abs(center) + std::abs(right);
                UpdateBackwardRow(num, den, &maximum, &needsExtendedRange);
            }
            for (int i = 2; i < n - 2; ++i) {
                const double rhs = rhsArr[i] * scale, center = iter[i];
                const double left = minus[i] * iter[i - 1], right = plus[i] * iter[i + 1];
                const double num = std::abs(((center + left) + right) - rhs);
                const double den = std::abs(rhs) + std::abs(center) + std::abs(left) + std::abs(right);
                UpdateBackwardRow(num, den, &maximum, &needsExtendedRange);
            }
            if (n > 3) {
                const int last = n - 2;
                const double rhs = rhsArr[last] * scale, center = iter[last], left = minus[last] * iter[last - 1];
                const double num = std::abs((center + left) - rhs);
                const double den = std::abs(rhs) + std::abs(center) + std::abs(left);
                UpdateBackwardRow(num, den, &maximum, &needsExtendedRange);
            }
            return {maximum, needsExtendedRange};
        }
        FORCE_INLINE double ShiftedScaledValue(bool shifted, double payoff, double scale, double iter) noexcept {
            return (shifted ? payoff * scale : 0.0) + iter;
        }
        FORCE_INLINE std::pair<double, bool> BackwardErrorFast(const Scratch_& a, double penalty, bool shifted) {
            if (!shifted && penalty == 0.0)
                return BackwardErrorBermudan(a);
            const int n = static_cast<int>(a.current_.size());
            if (n <= 2)
                return {0.0, false};
            const double scale = a.scale_;
            const double *prev = a.previous_.data(), *rhsArr = a.rhs_.data(), *payoff = a.payoff_.data();
            const double *iter = a.iterate_.data(), *minus = a.minus_.data(), *plus = a.plus_.data();
            double maximum = 0.0;
            bool needsExtendedRange = false;
            double valPrev = 0.0;
            double valCurr = ShiftedScaledValue(shifted, payoff[1], scale, iter[1]);
            for (int i = 1; i < n - 1; ++i) {
                const bool hasNext = i + 2 < n;
                const double valNext = hasNext ? ShiftedScaledValue(shifted, payoff[i + 1], scale, iter[i + 1]) : 0.0;
                const double lambda = prev[i] < 0.0 ? penalty : 0.0;
                const double rhs = rhsArr[i] * scale + lambda * (payoff[i] * scale);
                const double center = (1.0 + lambda) * valCurr;
                const double left = minus[i] * valPrev;
                const double right = hasNext ? plus[i] * valNext : 0.0;
                const double num = std::abs(((center + left) + right) - rhs);
                const double den = std::abs(rhs) + std::abs(center) + std::abs(left) + std::abs(right);
                UpdateBackwardRow(num, den, &maximum, &needsExtendedRange);
                valPrev = valCurr;
                valCurr = valNext;
            }
            return {maximum, needsExtendedRange};
        }
        bool RowHasExtendedExponent(const Scratch_& a, int i, int n) noexcept {
            return a.iterateExponents_[i] != 0 || (i > 1 && a.iterateExponents_[i - 1] != 0) || (i + 2 < n && a.iterateExponents_[i + 1] != 0);
        }
        template <bool EXTENDED> FORCE_INLINE std::pair<double, bool> BackwardError(const Scratch_& a, double penalty, bool shifted) {
            if constexpr (!EXTENDED)
                return BackwardErrorFast(a, penalty, shifted);
            const int n = static_cast<int>(a.current_.size());
            double maximum = 0.0;
            for (int i = 1; i + 1 < n; ++i) {
                const double lambda = a.previous_[i] < 0.0 ? penalty : 0.0;
                if (RowHasExtendedExponent(a, i, n)) {
                    maximum = std::max(maximum, TailBackwardError(a, i, lambda, shifted));
                    continue;
                }
                const auto value = [&](int j) { return (shifted ? a.payoff_[j] * a.scale_ : 0.0) + a.iterate_[j]; };
                const double rhs = a.rhs_[i] * a.scale_ + lambda * (a.payoff_[i] * a.scale_);
                const double center = (1.0 + lambda) * value(i);
                const double left = i > 1 ? a.minus_[i] * value(i - 1) : 0.0;
                const double right = i + 2 < n ? a.plus_[i] * value(i + 1) : 0.0;
                const double numerator = std::abs(((center + left) + right) - rhs);
                const double denominator = std::abs(rhs) + std::abs(center) + std::abs(left) + std::abs(right);
                maximum = std::max(maximum, RelativeBackwardError(numerator, denominator));
            }
            return {maximum, false};
        }
        template <class T_> size_t CapacityBytes(const Vector_<T_>& x) { return Multiply(x.capacity(), sizeof(T_)); }

        struct StorageLayout_ {
            size_t levels_, regions_, payload_, workspace_;
        };
        StorageLayout_ RollbackLayout(const EarlyExercisePdeRequest_& r, const PlanCounts_& counts) {
            const size_t n = r.settings_.gridPoints_, m = counts.steps_, c = r.market_.carry_.size(), d = r.contract_.exerciseDates_.size();
            const size_t levels = American(r) ? Add(m, 1) : d;
            const size_t regions = Multiply(levels - 1, (n + 1) / 2);
            const size_t payload =
                Add(Add(Add(Add(Add(Add(Add(4096, Multiply(32, c)), Multiply(8, d)), Multiply(16, n)), Multiply(64, m + 1)), Multiply(256, m)),
                        Multiply(64, levels)),
                    Multiply(32, regions));
            const size_t workspace = Add(Add(Add(Add(4096, Multiply(256, n)), Multiply(64, m + 1)), Multiply(64, c)), Multiply(16, d));
            return {levels, regions, payload, workspace};
        }
        StorageLayout_ AdmitStorage(const EarlyExercisePdeRequest_& r, const PlanCounts_& counts) {
            const auto layout = RollbackLayout(r, counts);
            Budget(layout.payload_, r.settings_.numericPayloadBudgetBytes_, "numeric_payload_budget_bytes");
            Budget(layout.workspace_, r.settings_.workspaceBudgetBytes_, "workspace_budget_bytes");
            return layout;
        }
    } // namespace

    namespace {
        void ValidateGridSettings(const EarlyExercisePdeSettings_& s) {
            Check(s.gridPoints_ >= 5 && s.gridPoints_ <= 100001, ValueField("settings.grid_points", s.gridPoints_), "must be in 5..100001");
            Check(s.ordinarySteps_ > 0, ValueField("settings.ordinary_steps", s.ordinarySteps_), "must be positive");
            Check(s.theta_ == 0.5 || s.theta_ == 1.0, ValueField("settings.theta", s.theta_), "must be 0.5 or 1.0");
            Check(s.rannacherIntervals_ >= 0 && s.rannacherIntervals_ <= s.ordinarySteps_,
                  ValueField("settings.rannacher_intervals", s.rannacherIntervals_), "must be in 0..ordinary_steps");
            Check(!s.upper_ || (std::isfinite(*s.upper_) && *s.upper_ > 0.0), ValueField("settings.upper", s.upper_.value_or(0.0)),
                  "must be finite and positive or unset");
        }
        void ValidatePrecisionSettings(const EarlyExercisePdeSettings_& s) {
            Check(std::isfinite(s.penaltyFactor_) && s.penaltyFactor_ >= 1.0 && s.penaltyFactor_ <= 1e12,
                  ValueField("settings.penalty_factor", s.penaltyFactor_), "must be in 1..1e12");
            Check(std::isfinite(s.absoluteTolerance_) && s.absoluteTolerance_ > 0.0, ValueField("settings.absolute_tolerance", s.absoluteTolerance_),
                  "must be finite and positive");
            Check(std::isfinite(s.relativeTolerance_) && s.relativeTolerance_ > 0.0 && s.relativeTolerance_ <= 1.0,
                  ValueField("settings.relative_tolerance", s.relativeTolerance_), "must be in (0,1]");
            Check(std::isfinite(s.linearBackwardErrorLimit_) && s.linearBackwardErrorLimit_ > 0.0 && s.linearBackwardErrorLimit_ <= 1.0,
                  ValueField("settings.linear_backward_error_limit", s.linearBackwardErrorLimit_), "must be in (0,1]");
            Check(s.maxIterationsPerStep_ > 0, ValueField("settings.max_iterations_per_step", s.maxIterationsPerStep_), "must be positive");
            Check(s.maxActualSteps_ > 0, ValueField("settings.max_actual_steps", s.maxActualSteps_), "must be positive");
        }
    } // namespace
    void ValidateEarlyExercisePdeSettings(const EarlyExercisePdeSettings_& s) {
        ValidateGridSettings(s);
        ValidatePrecisionSettings(s);
    }

    namespace {
        void ValidateContract(const EarlyExercisePdeContract_& c) {
            Check(c.evaluationDate_ >= Date::Minimum(), ValueField("contract.evaluation_date", Date::ToExcel(c.evaluationDate_)),
                  "must be a valid date");
            Check(c.maturityDate_ > c.evaluationDate_, ValueField("contract.maturity_date", Date::ToExcel(c.maturityDate_)),
                  "must be later than evaluation_date");
            Check(std::isfinite(c.strike_) && c.strike_ > 0.0, ValueField("contract.strike", c.strike_), "must be finite and positive");
            Check(c.optionType_ == OptionType_::Value_::CALL || c.optionType_ == OptionType_::Value_::PUT,
                  ValueField("contract.option_type", c.optionType_.String() ? c.optionType_.String() : "<unset>"), "must be CALL or PUT");
            Check(c.exerciseStyle_ == EarlyExerciseStyle_::Value_::AMERICAN || c.exerciseStyle_ == EarlyExerciseStyle_::Value_::BERMUDAN,
                  ValueField("contract.exercise_style", c.exerciseStyle_.String() ? c.exerciseStyle_.String() : "<unset>"),
                  "must be AMERICAN or BERMUDAN");
        }
        void ValidateMarketGrid(const EarlyExercisePdeRequest_& r) {
            const auto& c = r.contract_;
            Check(std::isfinite(r.market_.spot_) && r.market_.spot_ > 0.0, ValueField("market.spot", r.market_.spot_), "must be finite and positive");
            Check(std::isfinite(r.market_.volatility_) && r.market_.volatility_ >= 0.0, ValueField("market.volatility", r.market_.volatility_),
                  "must be finite and nonnegative");
            const double upper = Upper(r);
            Check(std::isfinite(upper) && upper > std::max(c.strike_, r.market_.spot_), ValueField("settings.upper", upper),
                  "must be finite and exceed spot and strike");
            Check(std::isfinite(r.settings_.absoluteTolerance_ + r.settings_.relativeTolerance_ * std::max(c.strike_, r.market_.spot_)),
                  ValueField("settings.tolerance",
                             r.settings_.absoluteTolerance_ + r.settings_.relativeTolerance_ * std::max(c.strike_, r.market_.spot_)),
                  "combined price tolerance must be finite");
            double lastNode = 0.0;
            for (int i = 1; i < r.settings_.gridPoints_; ++i) {
                const double node = upper * (double(i) / (r.settings_.gridPoints_ - 1));
                Check(node > lastNode && std::isfinite(node), ValueField(Indexed("grid", i), node), "nodes must be finite and strictly increasing");
                lastNode = node;
            }
        }
        void ValidateCarry(const EarlyExercisePdeRequest_& r) {
            const auto& c = r.contract_;
            const double upper = Upper(r);
            Check(!r.market_.carry_.empty(), ValueField("market.carry", r.market_.carry_.size()), "must be nonempty and end at maturity_date");
            Date_ previous = c.evaluationDate_;
            long double rate = 0.0L, yield = 0.0L, maxRate = 0.0L, maxYield = 0.0L;
            for (size_t i = 0; i < r.market_.carry_.size(); ++i) {
                const auto& x = r.market_.carry_[i];
                const auto field = Indexed("market.carry", i);
                Check(x.endDate_ > previous && x.endDate_ <= c.maturityDate_, ValueField(field + ".end_date", Date::ToExcel(x.endDate_)),
                      "must be strictly increasing in (evaluation,maturity]");
                Check(std::isfinite(x.rate_), ValueField(field + ".rate", x.rate_), "must be finite");
                Check(std::isfinite(x.dividendYield_), ValueField(field + ".dividend_yield", x.dividendYield_), "must be finite");
                const double dt = Years(x.endDate_, previous);
                rate += (long double)x.rate_ * dt;
                yield += (long double)x.dividendYield_ * dt;
                Check(std::abs(rate) <= (std::numeric_limits<double>::max)() && std::abs(yield) <= (std::numeric_limits<double>::max)(), field,
                      "carry integrals must be representable");
                Check(std::exp(maxRate - rate) * c.strike_ <= (std::numeric_limits<double>::max)() &&
                          std::exp(maxYield - yield) * upper <= (std::numeric_limits<double>::max)(),
                      field, "discounted boundary terms must be representable");
                maxRate = std::max(maxRate, rate);
                maxYield = std::max(maxYield, yield);
                previous = x.endDate_;
            }
            Check(previous == c.maturityDate_, ValueField("market.carry.back.end_date", Date::ToExcel(previous)), "must equal maturity_date");
        }
        void ValidateExerciseDates(const EarlyExercisePdeRequest_& r) {
            const auto& c = r.contract_;
            if (American(r))
                Check(c.exerciseDates_.empty(), ValueField("contract.exercise_dates", c.exerciseDates_.size()), "must be empty for AMERICAN");
            else {
                Check(!c.exerciseDates_.empty(), ValueField("contract.exercise_dates", c.exerciseDates_.size()), "must be nonempty for BERMUDAN");
                for (size_t i = 0; i < c.exerciseDates_.size(); ++i) {
                    const auto d = c.exerciseDates_[i];
                    Check(d >= c.evaluationDate_ && d <= c.maturityDate_ && (i == 0 || d > c.exerciseDates_[i - 1]),
                          ValueField(Indexed("contract.exercise_dates", i), Date::ToExcel(d)),
                          "must be strictly increasing in [evaluation,maturity]");
                }
                Check(c.exerciseDates_.back() == c.maturityDate_, ValueField("contract.exercise_dates.back", Date::ToExcel(c.exerciseDates_.back())),
                      "must equal maturity_date");
            }
        }
    } // namespace
    void ValidateEarlyExercisePdeRequest(const EarlyExercisePdeRequest_& r) {
        ValidateEarlyExercisePdeSettings(r.settings_);
        ValidateContract(r.contract_);
        ValidateMarketGrid(r);
        ValidateCarry(r);
        ValidateExerciseDates(r);
    }

    namespace {
        struct ResolvedMarketRequest_ {
            EarlyExercisePdeRequest_ value_;
            size_t preparationBytes_;
        };
        size_t ResolvedWorkspaceBytes(const EarlyExercisePdeRequest_& r) {
            return Add(sizeof(r), Add(CapacityBytes(r.market_.carry_), CapacityBytes(r.contract_.exerciseDates_)));
        }
        size_t CarryIntervals(const MarketIvMarket_& market, Date_ maturity) {
            if (market.IsFlatCarry())
                return 1;
            Check(maturity <= market.Terms().back().expiry_, "contract.maturity_date", "must be within the F/D knots");
            const auto at = std::lower_bound(market.Terms().begin(), market.Terms().end(), maturity,
                                             [](const MarketIvTerm_& term, Date_ date) { return term.expiry_ < date; });
            return static_cast<size_t>(at - market.Terms().begin()) + 1;
        }
        EarlyExercisePdeMarket_ MarketCarry(const MarketIvMarket_& market, const EarlyExercisePdeContract_& contract, size_t intervals) {
            using MarketIvLocalVolDetail::Carry_;
            EarlyExercisePdeMarket_ result{market.Spot(), 0.0, {}};
            if (market.IsFlatCarry()) {
                result.carry_.push_back({contract.maturityDate_, market.Rate(), market.DividendYield()});
                return result;
            }
            const Carry_ carry(market);
            result.carry_.reserve(intervals);
            double start = 0.0;
            for (size_t i = 0; i < intervals; ++i) {
                const Date_ end = std::min(market.Terms()[i].expiry_, contract.maturityDate_);
                const double time = Years(end, contract.evaluationDate_);
                const auto integral = carry.Integrated(start, time);
                const double duration = time - start;
                result.carry_.push_back({end, integral.rate_ / duration, integral.yield_ / duration});
                start = time;
            }
            return result;
        }
        ResolvedMarketRequest_ ResolveMarketRequest(const EarlyExercisePdeContract_& c,
                                                    const MarketIvMarket_& market,
                                                    const Vector_<>& times,
                                                    const EarlyExercisePdeSettings_& settings) {
            ValidateContract(c);
            ValidateEarlyExercisePdeSettings(settings);
            Check(c.evaluationDate_ == market.EvaluationDate(), "contract.evaluation_date", "must equal the market evaluation date");
            Check(Years(c.maturityDate_, c.evaluationDate_) <= times.back(), "contract.maturity_date",
                  "must be within the local-volatility time grid");
            const size_t intervals = CarryIntervals(market, c.maturityDate_);
            const size_t carryBytes =
                market.IsFlatCarry() ? 0 : Add(sizeof(MarketIvLocalVolDetail::Carry_), Multiply(Add(market.Terms().size(), 1), 3 * sizeof(double)));
            const size_t payload = Add(Multiply(c.exerciseDates_.size(), sizeof(Date_)), Multiply(intervals, sizeof(EarlyExercisePdeCarrySegment_)));
            const size_t workspace = Add(sizeof(EarlyExercisePdeRequest_), Add(payload, carryBytes));
            Budget(workspace, settings.workspaceBudgetBytes_, "workspace_budget_bytes");
            EarlyExercisePdeRequest_ resolved{c, MarketCarry(market, c, intervals), settings};
            ValidateEarlyExercisePdeRequest(resolved);
            return {std::move(resolved), workspace};
        }
        ResolvedMarketRequest_ ResolveMarketRequest(const MarketIvEarlyExercisePdeRequest_& input) {
            ValidateContract(input.contract_);
            ValidateEarlyExercisePdeSettings(input.settings_);
            MarketIvLocalVolDetail::ValidateGrid(input.grid_);
            return ResolveMarketRequest(input.contract_, input.grid_.Snapshot().Request().market_, input.grid_.Request().times_, input.settings_);
        }

        struct LocalVolWeights_ {
            int low_, high_;
            double weight_;
        };
        template <class F_> double Interpolate(const LocalVolWeights_& w, F_ value) {
            const double low = value(w.low_);
            return w.low_ == w.high_ ? low : (1.0 - w.weight_) * low + w.weight_ * value(w.high_);
        }
        LocalVolWeights_ TimeWeights(const Vector_<>& times, double time) {
            if (time <= times.front())
                return {0, 0, 0.0};
            const int last = static_cast<int>(times.size()) - 1;
            if (time >= times.back())
                return {last, last, 0.0};
            const int high = static_cast<int>(std::upper_bound(times.begin(), times.end(), time) - times.begin());
            const int low = high - 1;
            return {low, high, (time - times[low]) / (times[high] - times[low])};
        }
        LocalVolWeights_ SpotWeights(const Vector_<>& spots, double spot) {
            auto result = TimeWeights(spots, spot);
            if (result.low_ != result.high_) {
                const double lo = std::log(spots[result.low_]), hi = std::log(spots[result.high_]);
                Check(hi > lo, "grid.spots", "local-volatility log-spot knots must be distinct");
                result.weight_ = (std::log(spot) - lo) / (hi - lo);
            }
            return result;
        }
        struct MarketAnchor_ {
            double time_;
            std::optional<Date_> date_;
        };
        Vector_<MarketAnchor_> MarketAnchors(const EarlyExercisePdeRequest_& r, const Vector_<>& times) {
            const auto& c = r.contract_;
            const double maturity = Years(c.maturityDate_, c.evaluationDate_);
            const auto end = std::lower_bound(times.begin(), times.end(), maturity);
            const size_t count = static_cast<size_t>(end - times.begin());
            const size_t capacity = Add(Add(Add(1, r.market_.carry_.size()), c.exerciseDates_.size()), count);
            Budget(Add(ResolvedWorkspaceBytes(r), Multiply(capacity, sizeof(MarketAnchor_))), r.settings_.workspaceBudgetBytes_,
                   "workspace_budget_bytes");
            Vector_<MarketAnchor_> anchors;
            anchors.reserve(capacity);
            const auto addDate = [&](Date_ date) { anchors.push_back({Years(date, c.evaluationDate_), date}); };
            addDate(c.evaluationDate_);
            for (const auto& carry : r.market_.carry_)
                addDate(carry.endDate_);
            for (const auto& date : c.exerciseDates_)
                addDate(date);
            for (size_t i = 0; i < count; ++i)
                anchors.push_back({times[i], std::nullopt});
            std::sort(anchors.begin(), anchors.end(),
                      [](const auto& a, const auto& b) { return a.time_ < b.time_ || (a.time_ == b.time_ && a.date_.has_value() && !b.date_); });
            anchors.erase(std::unique(anchors.begin(), anchors.end(), [](const auto& a, const auto& b) { return a.time_ == b.time_; }),
                          anchors.end());
            return anchors;
        }
        int MarketIntervalSteps(const EarlyExercisePdeRequest_& r, const MarketAnchor_& low, const MarketAnchor_& high, PlanCounts_* counts) {
            if (low.date_ && high.date_)
                return IntervalSteps(r, *low.date_, *high.date_, counts);
            const double horizon = Years(r.contract_.maturityDate_, r.contract_.evaluationDate_);
            const auto base = static_cast<size_t>(std::max(1.0, std::ceil(r.settings_.ordinarySteps_ * ((high.time_ - low.time_) / horizon))));
            Budget(Add(counts->base_, base), r.settings_.maxActualSteps_, "max_actual_steps");
            counts->base_ += static_cast<int>(base);
            return static_cast<int>(base);
        }
        double MaxMarketVol(const LocalVolSurfaceData_& surface) { return *std::max_element(surface.vols_.begin(), surface.vols_.end()); }
        size_t MarketOperatorBytes(const Vector_<MarketAnchor_>& anchors, size_t nodes);
        struct MarketOperator_ {
            const LocalVolSurfaceData_& surface_;
            const Vector_<MarketAnchor_>& anchors_;
            double maxVol_;
            Vector_<LocalVolWeights_> spots_;
            size_t planned_ = 0, evaluated_ = 0;

            size_t WorkspaceBytes(size_t nodes) const { return MarketOperatorBytes(anchors_, nodes); }
            void PrepareSpots(int nodes, double upper) {
                spots_.reserve(nodes - 2);
                for (int i = 1; i < nodes - 1; ++i)
                    spots_.push_back(SpotWeights(surface_.spots_, upper * (double(i) / (nodes - 1))));
            }
            [[nodiscard]] double Vol(int node, const LocalVolWeights_& time) const {
                return Interpolate(spots_[node - 1], [&](int row) { return Interpolate(time, [&](int col) { return surface_.vols_(row, col); }); });
            }
        };
        size_t MarketOperatorBytes(const Vector_<MarketAnchor_>& anchors, size_t nodes) {
            return Add(sizeof(MarketOperator_), Add(CapacityBytes(anchors), Multiply(nodes - 2, sizeof(LocalVolWeights_))));
        }
        double MarketDiagonal(const EarlyExercisePdeCarrySegment_& segment, int nodes, double vol) {
            const double scaledVol = vol * (nodes - 2);
            const double drift = (segment.rate_ - segment.dividendYield_) * (nodes - 2);
            const double maxDiagonal = scaledVol * scaledVol + std::abs(drift) + segment.rate_;
            Check(std::isfinite(maxDiagonal), "operator", "local-volatility coefficient bound must be finite");
            return maxDiagonal;
        }
        bool MarketExerciseAt(const EarlyExercisePdeContract_& contract, const MarketAnchor_& anchor) {
            return anchor.date_ && std::binary_search(contract.exerciseDates_.begin(), contract.exerciseDates_.end(), *anchor.date_);
        }
        int MarketDampingParts(const PlanStep_& step, PlanCounts_* counts) {
            if (!step.damped_)
                return 1;
            const double midpoint = DampingMidpoint(step);
            if (step.target_ < midpoint && midpoint < step.source_)
                return 2;
            --counts->damping_;
            return 1;
        }
        template <class F_> PlanCounts_ PlanMarket(const EarlyExercisePdeRequest_& r, const Vector_<MarketAnchor_>& anchors, double maxVol, F_ emit) {
            PlanCounts_ counts;
            const auto& s = r.settings_;
            int carry = static_cast<int>(r.market_.carry_.size()) - 1;
            const int dampingIntervals = s.theta_ == 0.5 ? s.rannacherIntervals_ : 0;
            int damping = dampingIntervals;
            for (size_t i = anchors.size() - 1; i > 0; --i) {
                const auto& high = anchors[i];
                const auto& low = anchors[i - 1];
                if (high.date_)
                    PreviousCarry(r.market_, *high.date_, &carry);
                const auto& segment = r.market_.carry_[carry];
                const double bound = MarketDiagonal(segment, s.gridPoints_, maxVol);
                const int base = MarketIntervalSteps(r, low, high, &counts);
                for (int b = 0; b < base; ++b) {
                    const auto step = BaseStep(low.time_, high.time_, b, base, carry, &damping, &counts, s.theta_);
                    const int parts = MarketDampingParts(step, &counts);
                    EmitParts(r, step, segment.rate_, bound, b + 1 == base ? low.date_ : std::nullopt, &counts, emit, parts);
                }
                if (MarketExerciseAt(r.contract_, low))
                    damping = dampingIntervals;
            }
            return counts;
        }
        MarketPlan_ MakeMarketPlan(const EarlyExercisePdeRequest_& r, const Vector_<MarketAnchor_>& anchors, double vol, PlanCounts_ counts) {
            MarketPlan_ plan{counts, {}};
            plan.steps_.reserve(counts.steps_);
            PlanMarket(r, anchors, vol, [&](const PlanStep_& step) { plan.steps_.push_back(step); });
            return plan;
        }

        struct RollbackOutput_ {
            const Vector_<EarlyExercisePdeTimeNode_>& timeGrid_;
            Vector_<>* values_;
            Vector_<EarlyExercisePdeExerciseLevel_>* levels_;
            Vector_<EarlyExercisePdeExerciseRegion_>* regions_;
            EarlyExercisePdeExecution_* execution_;
            EarlyExercisePdeStatus_* status_;
            std::optional<EarlyExercisePdeFailure_>* failure_;
        };
        struct StepOperator_ {
            double volatility_, rate_, yield_, theta_, dt_;
            int nodes_;
        };
        static_assert(sizeof(StepOperator_) <= 6 * sizeof(double)); // Within the fixed scalar workspace allowance.
        struct AssemblyArrays_ {
            const double *values_, *payoff_;
            double *minus_, *plus_, *rhs_, *correction_, *current_, *iterate_;
        };
        static_assert(sizeof(AssemblyArrays_) <= 8 * sizeof(double)); // Within the fixed scalar workspace allowance.
        template <bool TEST_SEAM> struct ControlState_ {
            explicit ControlState_(const EarlyExercisePdeInternal::RollbackControl_*) {}
        };
        template <> struct ControlState_<true> {
            const EarlyExercisePdeInternal::RollbackControl_* control_ = nullptr;
            explicit ControlState_(const EarlyExercisePdeInternal::RollbackControl_* control) : control_(control) {}
        };
        template <bool MARKET> struct MarketState_ {
            explicit MarketState_(MarketOperator_*) {}
        };
        template <> struct MarketState_<true> {
            MarketOperator_* market_ = nullptr;
            explicit MarketState_(MarketOperator_* market) : market_(market) {}
        };
        template <bool AMERICAN, bool TEST_SEAM = false, bool MARKET = false> struct Rollback_ : ControlState_<TEST_SEAM>, MarketState_<MARKET> {
            const EarlyExercisePdeRequest_& r_;
            const Vector_<CarryIntegral_>& carry_;
            const RollbackOutput_ out_;
            const size_t regionCapacity_;
            const double scale_;
            BoundaryCache_ boundaries_;
            Scratch_ a_;

            Rollback_(const EarlyExercisePdeRequest_& r,
                      const Vector_<CarryIntegral_>& carry,
                      RollbackOutput_ output,
                      size_t regionCapacity,
                      const EarlyExercisePdeInternal::RollbackControl_* control,
                      MarketOperator_* market)
                : ControlState_<TEST_SEAM>(control), MarketState_<MARKET>(market), r_(r), carry_(carry), out_(output),
                  regionCapacity_(regionCapacity), scale_(std::max(r.market_.spot_, r.contract_.strike_)), boundaries_(r),
                  a_(r.settings_.gridPoints_, !AMERICAN && !MARKET, AMERICAN, MARKET) {}
            bool IsSuccess() const { return *out_.status_ == Status_::SUCCESS; }
            void Fail(Status_ status,
                      const EarlyExercisePdeStepDiagnostic_* step,
                      const String_& reason,
                      std::optional<int> row = std::nullopt,
                      std::optional<double> residual = std::nullopt,
                      std::optional<double> threshold = std::nullopt) {
                *out_.status_ = EarlyExercisePdeStatus_(status);
                *out_.failure_ =
                    EarlyExercisePdeFailure_{*out_.status_, step->timeIndex_, step->solveCount_, out_.timeGrid_[step->timeIndex_].calendarDate_,
                                             row,           residual,         threshold,         out_.execution_->workUnits_,
                                             reason};
            }
            void PrepareBoundaries(const PlanStep_& p, EarlyExercisePdeStepDiagnostic_* step) {
                try {
                    const auto at = FastIntegral(carry_, p.target_);
                    if constexpr (!AMERICAN)
                        boundaries_.AdvanceBermudan(r_, carry_, p.target_);
                    a_.current_.front() = boundaries_.ZeroBoundary(r_, carry_, p.target_, at);
                    a_.current_.back() = boundaries_.UpperBoundary(r_, carry_, p.target_, at);
                } catch (const Exception_& error) {
                    Fail(Status_::NONFINITE, step, String_(error.what()));
                }
            }
            double RowRhs(int i,
                          const Coefficients_& coeff,
                          const StepOperator_& op,
                          double diagonal,
                          double explicitDiagonal,
                          const AssemblyArrays_& rows) const {
                double rhs = explicitDiagonal * rows.values_[i] +
                             (1.0 - op.theta_) * op.dt_ * (coeff.minus_ * rows.values_[i - 1] + coeff.plus_ * rows.values_[i + 1]);
                rhs /= diagonal;
                if (i == 1)
                    rhs -= rows.minus_[i] * rows.current_[0];
                if (i == op.nodes_ - 2)
                    rhs -= rows.plus_[i] * rows.current_[op.nodes_ - 1];
                return rhs;
            }
            double Correction(int i, double rhs, int n, const AssemblyArrays_& rows) const {
                return rhs - rows.payoff_[i] - (i > 1 ? rows.minus_[i] * rows.payoff_[i - 1] : 0.0) -
                       (i < n - 2 ? rows.plus_[i] * rows.payoff_[i + 1] : 0.0);
            }
            void InitializeRow(int i, double rhs, int n, const AssemblyArrays_* rows) {
                rows->rhs_[i] = rhs;
                rows->correction_[i] = AMERICAN ? Correction(i, rhs, n, *rows) : rhs;
                rows->current_[i] = AMERICAN ? std::max(rows->values_[i], rows->payoff_[i]) : rows->values_[i];
                rows->iterate_[i] = rows->current_[i] - (AMERICAN ? rows->payoff_[i] : 0.0);
            }
            static bool Monotone(double diagonal, double explicitDiagonal, double discountDiagonal) {
                return diagonal > 0.0 && explicitDiagonal >= 0.0 && discountDiagonal > 0.0;
            }
            static bool FiniteRow(double diagonal, double rhs, double correction) {
                return std::isfinite(diagonal) && std::isfinite(rhs) && std::isfinite(correction);
            }
            bool AssembleRow(int i,
                             const StepOperator_& op,
                             const AssemblyArrays_* rows,
                             const Coefficients_& coeff,
                             const Coefficients_& explicitCoeff,
                             EarlyExercisePdeStepDiagnostic_* step) {
                const double diagonal = 1.0 + op.theta_ * op.dt_ * (coeff.minus_ + coeff.plus_ + op.rate_);
                const double explicitDiagonal = 1.0 - (1.0 - op.theta_) * op.dt_ * (explicitCoeff.minus_ + explicitCoeff.plus_ + op.rate_);
                if (!Monotone(diagonal, explicitDiagonal, 1.0 + op.theta_ * op.dt_ * op.rate_)) {
                    Fail(Status_::NON_MONOTONE_OPERATOR, step, "matrix sufficient monotonicity conditions failed", i);
                    return false;
                }
                rows->minus_[i] = -op.theta_ * op.dt_ * coeff.minus_ / diagonal;
                rows->plus_[i] = -op.theta_ * op.dt_ * coeff.plus_ / diagonal;
                const double rhs = RowRhs(i, explicitCoeff, op, diagonal, explicitDiagonal, *rows);
                InitializeRow(i, rhs, op.nodes_, rows);
                if (!FiniteRow(diagonal, rhs, rows->correction_[i])) {
                    Fail(Status_::NONFINITE, step, "nonfinite assembled row", i);
                    return false;
                }
                return true;
            }
            static double InterpolateVolFast(const double* vols, int cols, const LocalVolWeights_& spot, const LocalVolWeights_& time) noexcept {
                const double* r0 = vols + static_cast<size_t>(spot.low_) * cols;
                const double* r1 = vols + static_cast<size_t>(spot.high_) * cols;
                const double v0 = r0[time.low_] + time.weight_ * (r0[time.high_] - r0[time.low_]);
                const double v1 = r1[time.low_] + time.weight_ * (r1[time.high_] - r1[time.low_]);
                return v0 + spot.weight_ * (v1 - v0);
            }
            static double SourceVolForRow(bool twoLayers,
                                          bool reuseSource,
                                          double targetVol,
                                          const double* vols,
                                          int cols,
                                          const LocalVolWeights_& spot,
                                          const LocalVolWeights_& source,
                                          double cached) noexcept {
                if (!twoLayers)
                    return targetVol;
                return reuseSource ? cached : InterpolateVolFast(vols, cols, spot, source);
            }
            bool AssembleMarketRowStep(int i,
                                       bool twoLayers,
                                       bool reuseSource,
                                       const LocalVolWeights_& target,
                                       const LocalVolWeights_& source,
                                       const double* vols,
                                       int cols,
                                       double* volCache,
                                       const StepOperator_& op,
                                       const AssemblyArrays_* rows,
                                       EarlyExercisePdeStepDiagnostic_* step,
                                       int* upwindTarget,
                                       int* upwindSource) {
                auto& market = *this->market_;
                const double targetVol = InterpolateVolFast(vols, cols, market.spots_[i - 1], target);
                const double sourceVol =
                    SourceVolForRow(twoLayers, reuseSource, targetVol, vols, cols, market.spots_[i - 1], source, volCache[i]);
                if (twoLayers)
                    volCache[i] = targetVol;
                const auto coeff = Coefficients(targetVol, op.rate_, op.yield_, i);
                const auto explicitCoeff = twoLayers ? Coefficients(sourceVol, op.rate_, op.yield_, i) : coeff;
                market.evaluated_ += twoLayers ? 2 : 1;
                *upwindTarget += coeff.upwind_;
                *upwindSource += explicitCoeff.upwind_;
                return AssembleRow(i, op, rows, coeff, explicitCoeff, step);
            }
            void AssembleMarketRows(const PlanStep_& p, const StepOperator_& op, const AssemblyArrays_* rows, EarlyExercisePdeStepDiagnostic_* step) {
                auto& market = *this->market_;
                const bool twoLayers = p.theta_ < 1.0;
                const auto target = TimeWeights(market.surface_.times_, p.target_);
                const bool reuseSource = twoLayers && a_.cachedOperatorValid_ && a_.cachedDt_ == p.source_;
                const auto source = twoLayers && !reuseSource ? TimeWeights(market.surface_.times_, p.source_) : target;
                const double* vols = market.surface_.vols_.Data();
                const int cols = market.surface_.vols_.Cols();
                double* volCache = a_.cachedExpMinus_.data();
                int upwindTarget = 0, upwindSource = 0;
                bool completed = true;
                for (int i = 1; i < op.nodes_ - 1; ++i) {
                    if (!AssembleMarketRowStep(i, twoLayers, reuseSource, target, source, vols, cols, volCache, op, rows, step, &upwindTarget,
                                               &upwindSource)) {
                        completed = false;
                        break;
                    }
                }
                a_.cachedOperatorValid_ = twoLayers && completed;
                a_.cachedDt_ = p.target_;
                out_.execution_->upwindRows_ = std::max(out_.execution_->upwindRows_, std::max(upwindTarget, upwindSource));
            }
            bool OperatorCacheMatches(const PlanStep_& p, const StepOperator_& op) const noexcept {
                return a_.cachedOperatorValid_ && a_.cachedCarry_ == p.carry_ && a_.cachedTheta_ == op.theta_ && a_.cachedDt_ == op.dt_;
            }
            int FindFirstNonFiniteAssembledRow(int n, const double* rhsArr, const double* corrArr) const noexcept {
                for (int i = 1; i < n - 1; ++i)
                    if (!std::isfinite(rhsArr[i]) || !std::isfinite(corrArr[i]))
                        return i;
                return -1;
            }
            bool PopulateCachedRows(int n, const double* corrOffset, const AssemblyArrays_* rows) const noexcept {
                const double *vals = rows->values_, *payoff = rows->payoff_, *rhsArr = rows->rhs_;
                double *corrArr = rows->correction_, *currArr = rows->current_, *iterArr = rows->iterate_;
                bool anyBad = false;
                for (int i = 1; i < n - 1; ++i) {
                    const double rhs = rhsArr[i];
                    const double corr = AMERICAN ? rhs + corrOffset[i] : rhs;
                    const double cur = AMERICAN ? std::max(vals[i], payoff[i]) : vals[i];
                    corrArr[i] = corr;
                    currArr[i] = cur;
                    iterArr[i] = cur - (AMERICAN ? payoff[i] : 0.0);
                    anyBad = anyBad || !std::isfinite(rhs) || !std::isfinite(corr);
                }
                return anyBad;
            }
            void AssembleCachedConstant(const StepOperator_& op, const AssemblyArrays_* rows, EarlyExercisePdeStepDiagnostic_* step) {
                const int n = op.nodes_;
                const double *expMinus = a_.cachedExpMinus_.data(), *expPlus = a_.cachedExpPlus_.data(), *expDiag = a_.cachedExpDiag_.data();
                const double* vals = rows->values_;
                double* rhsArr = rows->rhs_;
                for (int i = 1; i < n - 1; ++i)
                    rhsArr[i] = expDiag[i] * vals[i] + expMinus[i] * vals[i - 1] + expPlus[i] * vals[i + 1];
                rhsArr[1] -= rows->minus_[1] * rows->current_[0];
                rhsArr[n - 2] -= rows->plus_[n - 2] * rows->current_[n - 1];
                if (PopulateCachedRows(n, AMERICAN ? a_.cachedCorrOffset_.data() : nullptr, rows)) {
                    const int bad = FindFirstNonFiniteAssembledRow(n, rhsArr, rows->correction_);
                    if (bad >= 0)
                        Fail(Status_::NONFINITE, step, "nonfinite assembled row", bad);
                }
            }
            void BuildConstantOperatorCache(
                const PlanStep_& p, const StepOperator_& op, const AssemblyArrays_* rows, EarlyExercisePdeStepDiagnostic_* step) {
                const int n = op.nodes_;
                const double oneMinusThetaDt = (1.0 - op.theta_) * op.dt_;
                const double thetaDt = op.theta_ * op.dt_;
                const double discDiag = 1.0 + thetaDt * op.rate_;
                for (int i = 1; i < n - 1; ++i) {
                    const auto coeff = Coefficients(op.volatility_, op.rate_, op.yield_, i);
                    const double diagonal = 1.0 + thetaDt * (coeff.minus_ + coeff.plus_ + op.rate_);
                    const double explicitDiagonal = 1.0 - oneMinusThetaDt * (coeff.minus_ + coeff.plus_ + op.rate_);
                    if (!Monotone(diagonal, explicitDiagonal, discDiag)) {
                        Fail(Status_::NON_MONOTONE_OPERATOR, step, "matrix sufficient monotonicity conditions failed", i);
                        return;
                    }
                    rows->minus_[i] = -thetaDt * coeff.minus_ / diagonal;
                    rows->plus_[i] = -thetaDt * coeff.plus_ / diagonal;
                    a_.cachedExpDiag_[i] = explicitDiagonal / diagonal;
                    a_.cachedExpMinus_[i] = oneMinusThetaDt * coeff.minus_ / diagonal;
                    a_.cachedExpPlus_[i] = oneMinusThetaDt * coeff.plus_ / diagonal;
                    if constexpr (AMERICAN)
                        a_.cachedCorrOffset_[i] = -rows->payoff_[i] - (i > 1 ? rows->minus_[i] * rows->payoff_[i - 1] : 0.0) -
                                                  (i < n - 2 ? rows->plus_[i] * rows->payoff_[i + 1] : 0.0);
                    const double rhs = RowRhs(i, coeff, op, diagonal, explicitDiagonal, *rows);
                    InitializeRow(i, rhs, n, rows);
                    if (!FiniteRow(diagonal, rhs, rows->correction_[i])) {
                        Fail(Status_::NONFINITE, step, "nonfinite assembled row", i);
                        return;
                    }
                }
                a_.cachedCarry_ = p.carry_;
                a_.cachedTheta_ = op.theta_;
                a_.cachedDt_ = op.dt_;
                a_.cachedOperatorValid_ = true;
                a_.cachedFactorsValid_ = false;
            }
            // Keep allocation/alias information visible across the row assembly loop.
            FORCE_INLINE void Assemble(const PlanStep_& p, EarlyExercisePdeStepDiagnostic_* step) {
                PrepareBoundaries(p, step);
                if (!IsSuccess())
                    return;
                const int n = r_.settings_.gridPoints_;
                const auto& segment = r_.market_.carry_[p.carry_];
                const StepOperator_ op{r_.market_.volatility_, segment.rate_, segment.dividendYield_, p.theta_, step->dt_, n};
                const AssemblyArrays_ rows{&(*out_.values_)[0], &a_.payoff_[0],     &a_.minus_[0],   &a_.plus_[0],
                                           &a_.rhs_[0],         &a_.correction_[0], &a_.current_[0], &a_.iterate_[0]};
                if constexpr (MARKET)
                    AssembleMarketRows(p, op, &rows, step);
                else if (OperatorCacheMatches(p, op))
                    AssembleCachedConstant(op, &rows, step);
                else
                    BuildConstantOperatorCache(p, op, &rows, step);
                if (AMERICAN && IsSuccess() && !Residuals(a_, scale_, step))
                    Fail(Status_::NONFINITE, step, "nonfinite original LCP residual");
            }
            void ScaleIterates() {
                const int n = r_.settings_.gridPoints_;
                double magnitude = 0.0;
                for (int i = 1; i < static_cast<int>(n) - 1; ++i)
                    magnitude = std::max({magnitude, std::abs(a_.rhs_[i]), std::abs(a_.correction_[i]), a_.payoff_[i]});
                int exponent = 0;
                std::frexp(magnitude, &exponent);
                // Uniform powers of two cancel in physical backward errors and protect tiny diffusion tails.
                a_.scale_ = std::ldexp(1.0, std::clamp(800 - exponent, -1000, 900));
                if (a_.extendedRange_) {
                    std::fill(a_.iterateExponents_.begin(), a_.iterateExponents_.end(), 0);
                    std::fill(a_.previousExponents_.begin(), a_.previousExponents_.end(), 0);
                    a_.extendedRange_ = false;
                }
                for (int i = 1; i < static_cast<int>(n) - 1; ++i)
                    a_.iterate_[i] *= a_.scale_;
            }
            template <bool EXTENDED> void UpdateIterationChange(EarlyExercisePdeStepDiagnostic_* step) {
                const int n = r_.settings_.gridPoints_;
                const double invScale = 1.0 / a_.scale_;
                step->iterationChange_ = 0.0;
                for (int i = 1; i < static_cast<int>(n) - 1; ++i) {
                    if (!std::isfinite(a_.current_[i]) || std::abs(a_.current_[i]) > (std::numeric_limits<double>::max)()) {
                        Fail(Status_::NONFINITE, step, "nonfinite linear solution", i);
                        break;
                    }
                    double change;
                    if constexpr (EXTENDED)
                        change = RangeValue_(a_.iterate_[i], a_.iterateExponents_[i])
                                     .Minus(RangeValue_(a_.previous_[i], a_.previousExponents_[i]))
                                     .DividedBy(a_.scale_)
                                     .Value();
                    else
                        change = (a_.iterate_[i] - a_.previous_[i]) * invScale;
                    step->iterationChange_ = std::max(step->iterationChange_, std::abs(change));
                }
            }
            void CheckSolveResiduals(double penalty, EarlyExercisePdeStepDiagnostic_* step) {
                auto measured = a_.extendedRange_ ? BackwardError<true>(a_, penalty, AMERICAN) : BackwardError<false>(a_, penalty, AMERICAN);
                if (!a_.extendedRange_ && measured.second) {
                    ExtendSolveRange(&a_, AMERICAN);
                    UpdateIterationChange<true>(step);
                    if (!IsSuccess())
                        return;
                    measured = BackwardError<true>(a_, penalty, AMERICAN);
                }
                const double error = measured.first;
                MaxOptional(&step->linearBackwardError_, error);
                if (AMERICAN && !Residuals(a_, scale_, step))
                    Fail(Status_::NONFINITE, step, "nonfinite original LCP residual");
                if (!std::isfinite(error) || error > r_.settings_.linearBackwardErrorLimit_)
                    Fail(Status_::LINEAR_SOLVE_FAILURE, step, "linear backward-error limit exceeded", std::nullopt, error,
                         r_.settings_.linearBackwardErrorLimit_);
            }
            void ApplySolveChange(const SolveChangeSummary_& summary, EarlyExercisePdeStepDiagnostic_* step) {
                if (a_.extendedRange_)
                    UpdateIterationChange<true>(step);
                else if (summary.anyNonFinite_)
                    UpdateIterationChange<false>(step);
                else
                    step->iterationChange_ = summary.maxScaledDiff_ / a_.scale_;
            }
            void MaybeTriggerTestSeamFailure(EarlyExercisePdeStepDiagnostic_* step) {
                if constexpr (TEST_SEAM)
                    if (this->control_->failFirstSolve_ && out_.execution_->totalSolves_ == 1) {
                        step->linearBackwardError_ = 2.0 * r_.settings_.linearBackwardErrorLimit_;
                        Fail(Status_::LINEAR_SOLVE_FAILURE, step, "private solver test seam", std::nullopt, step->linearBackwardError_,
                             r_.settings_.linearBackwardErrorLimit_);
                    }
            }
            bool SolveOnce(EarlyExercisePdeStepDiagnostic_* step) {
                const size_t n = a_.current_.size();
                auto& e = *out_.execution_;
                if (n - 2 > r_.settings_.maxWorkUnits_ - e.workUnits_) {
                    Fail(Status_::WORK_LIMIT, step, "max_work_units exhausted before linear solve");
                    return false;
                }
                e.workUnits_ += n - 2;
                ++e.totalSolves_;
                ++step->solveCount_;
                std::copy(a_.iterate_.begin(), a_.iterate_.end(), a_.previous_.begin());
                if (a_.extendedRange_)
                    std::copy(a_.iterateExponents_.begin(), a_.iterateExponents_.end(), a_.previousExponents_.begin());
                const double penalty = AMERICAN ? r_.settings_.penaltyFactor_ : 0.0;
                SolveChangeSummary_ summary;
                const auto pivot =
                    a_.extendedRange_ ? Solve<true>(&a_, penalty, AMERICAN, &summary) : Solve<false>(&a_, penalty, AMERICAN, &summary);
                if (pivot) {
                    Fail(Status_::LINEAR_SOLVE_FAILURE, step, "nonpositive or nonfinite pivot", pivot);
                    return false;
                }
                ApplySolveChange(summary, step);
                if (!IsSuccess())
                    return false;
                CheckSolveResiduals(penalty, step);
                MaybeTriggerTestSeamFailure(step);
                return true;
            }
            bool NeedsSolve(const EarlyExercisePdeStepDiagnostic_& step) const {
                return !AMERICAN ? step.solveCount_ == 0 : !Admitted(step, out_.execution_->epsilon_);
            }
            void CheckConvergence(EarlyExercisePdeStepDiagnostic_* step) {
                if (IsSuccess() && AMERICAN && !Admitted(*step, out_.execution_->epsilon_))
                    Fail(step->iterationChange_ <= out_.execution_->epsilon_ ? Status_::LCP_RESIDUAL_LIMIT : Status_::MAX_ITERATIONS, step,
                         "original LCP or iteration-change tolerance not reached", std::nullopt, step->complementarityResidual_,
                         out_.execution_->epsilon_);
            }
            void SolveStep(EarlyExercisePdeStepDiagnostic_* step) {
                const int limit = AMERICAN ? r_.settings_.maxIterationsPerStep_ : 1;
                while (IsSuccess() && NeedsSolve(*step) && step->solveCount_ < limit) {
                    if (!SolveOnce(step))
                        break;
                    if constexpr (TEST_SEAM)
                        if (IsSuccess() && this->control_->extraFirstSolve_ && out_.execution_->totalSolves_ == 1)
                            SolveOnce(step);
                }
                CheckConvergence(step);
            }
            void Project(EarlyExercisePdeStepDiagnostic_* step) {
                const size_t n = a_.current_.size();
                std::copy(a_.current_.begin(), a_.current_.end(), a_.previous_.begin());
                double change = 0.0, residual = 0.0, obstacle = 0.0;
                for (size_t i = 0; i < n; ++i) {
                    const double projected = std::max(a_.current_[i], a_.payoff_[i]);
                    change = std::max(change, static_cast<double>(projected - a_.current_[i]));
                    a_.current_[i] = projected;
                    residual = std::max(residual, std::abs(std::max(a_.previous_[i], a_.payoff_[i]) - a_.current_[i]));
                    obstacle = std::max(obstacle, a_.payoff_[i] - a_.current_[i]);
                }
                step->projectionChange_ = change;
                step->projectionResidual_ = residual;
                step->obstacleViolation_ = obstacle;
                step->normalizedObstacleViolation_ = obstacle / scale_;
            }
            bool Contact(int i) const {
                const int n = r_.settings_.gridPoints_;
                if (a_.payoff_[i] <= 0.0 || std::abs(a_.current_[i] - a_.payoff_[i]) > out_.execution_->epsilon_)
                    return false;
                if (i == 0 || i == static_cast<int>(n) - 1)
                    return true;
                return AMERICAN ? Dual(a_, i) >= -out_.execution_->epsilon_ : a_.previous_[i] <= a_.payoff_[i] + out_.execution_->epsilon_;
            }
            void RecordExercise(EarlyExercisePdeStepDiagnostic_* step) {
                const int target = step->timeIndex_, n = r_.settings_.gridPoints_;
                EarlyExercisePdeExerciseLevel_ level{target,
                                                     out_.timeGrid_[target].calendarDate_,
                                                     EarlyExercisePdeLevelKind_(AMERICAN ? Kind_::AMERICAN_LCP : Kind_::BERMUDAN_PROJECTION),
                                                     (*out_.regions_).size(),
                                                     0,
                                                     out_.execution_->epsilon_};
                for (int i = 0; i < static_cast<int>(n); ++i) {
                    if (!Contact(i))
                        continue;
                    const int first = i;
                    while (i + 1 < static_cast<int>(n) && Contact(i + 1))
                        ++i;
                    REQUIRE((*out_.regions_).size() < regionCapacity_, "EarlyExercisePde: region capacity invariant");
                    (*out_.regions_).push_back({target, static_cast<int>(level.regionCount_), first, i, first == 0, i + 1 == static_cast<int>(n)});
                    ++level.regionCount_;
                }
                (*out_.levels_).push_back(level);
            }
            void CompleteStep(EarlyExercisePdeStepDiagnostic_* step) {
                if (!IsSuccess())
                    return;
                step->completed_ = true;
                ++out_.execution_->completedSteps_;
                if (AMERICAN || step->projection_)
                    RecordExercise(step);
                a_.current_.Swap(out_.values_);
            }
            // Keep the step kernel separate from request setup to limit register pressure.
#if defined(_MSC_VER)
            __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
            __attribute__((noinline))
#endif
            EarlyExercisePdeStepDiagnostic_
            RunStep(const PlanStep_& p, int rollbackStep, int target) {
                EarlyExercisePdeStepDiagnostic_ step;
                step.rollbackStep_ = rollbackStep;
                step.timeIndex_ = target;
                step.sourceTimeIndex_ = target + 1;
                step.dt_ = p.source_ - p.target_;
                step.theta_ = p.theta_;
                step.damped_ = p.damped_;
                step.projection_ = !AMERICAN && out_.timeGrid_[target].isExerciseDate_;
                ++out_.execution_->actualSteps_;
                Assemble(p, &step);
                ScaleIterates();
                SolveStep(&step);
                if (IsSuccess() && step.projection_)
                    Project(&step);
                CompleteStep(&step);
                auto& e = *out_.execution_;
                e.maxIterations_ = std::max(e.maxIterations_, step.solveCount_);
                MaxOptional(&e.maxLinearBackwardError_, step.linearBackwardError_);
                MaxOptional(&e.maxObstacleViolation_, step.obstacleViolation_);
                MaxOptional(&e.maxDualViolation_, step.dualViolation_);
                MaxOptional(&e.maxComplementarityResidual_, step.complementarityResidual_);
                return step;
            }
        };
        Vector_<CarryIntegral_> CarryIntegrals(const EarlyExercisePdeRequest_& r) {
            Vector_<CarryIntegral_> carry;
            carry.reserve(r.market_.carry_.size());
            double start = 0.0, rate = 0.0, yield = 0.0;
            for (const auto& x : r.market_.carry_) {
                const double end = Years(x.endDate_, r.contract_.evaluationDate_);
                rate += (end - start) * x.rate_;
                yield += (end - start) * x.dividendYield_;
                carry.push_back({end, x.rate_, x.dividendYield_, rate, yield});
                start = end;
            }
            return carry;
        }
        EarlyExercisePdeTimeNode_ TimeNode(const EarlyExercisePdeRequest_& r, double t, std::optional<Date_> date) {
            const bool american = American(r);
            EarlyExercisePdeTimeNode_ x;
            x.timeYears_ = t;
            x.calendarDate_ = date;
            x.isExerciseDate_ = american;
            if (date) {
                x.isMaturity_ = *date == r.contract_.maturityDate_;
                x.isExerciseDate_ = american || std::binary_search(r.contract_.exerciseDates_.begin(), r.contract_.exerciseDates_.end(), *date);
                x.isCarryKnot_ =
                    std::any_of(r.market_.carry_.begin(), r.market_.carry_.end(), [&](const auto& segment) { return segment.endDate_ == *date; });
            }
            return x;
        }
        void InitializeTimeGrid(const EarlyExercisePdeRequest_& r, const Vector_<PlanStep_>& plan, Vector_<EarlyExercisePdeTimeNode_>* timeGrid) {
            const size_t m = plan.size();
            for (size_t k = 0; k < m; ++k)
                (*timeGrid)[m - 1 - k] = TimeNode(r, plan[k].target_, plan[k].date_);
            (*timeGrid)[m] = TimeNode(r, Years(r.contract_.maturityDate_, r.contract_.evaluationDate_), r.contract_.maturityDate_);
        }
        void InitializeGrid(const EarlyExercisePdeRequest_& r, Vector_<>* grid, Vector_<>* values, Scratch_* a) {
            const size_t n = grid->size();
            for (size_t i = 0; i < n; ++i) {
                (*grid)[i] = i + 1 == n ? *r.settings_.upper_ : *r.settings_.upper_ * (double(i) / (n - 1));
                const double intrinsic = (*grid)[i] - r.contract_.strike_;
                a->payoff_[i] = std::max(r.contract_.optionType_ == OptionType_::Value_::CALL ? intrinsic : -intrinsic, 0.0);
                (*values)[i] = a->payoff_[i];
            }
        }
        template <bool AMERICAN, bool TEST_SEAM = false, bool MARKET = false>
        FORCE_INLINE void RunRollback(const EarlyExercisePdeRequest_& r,
                                      const Vector_<CarryIntegral_>& carry,
                                      const Vector_<PlanStep_>& plan,
                                      const PlanCounts_& counts,
                                      RollbackOutput_ output,
                                      Vector_<>* grid,
                                      Vector_<EarlyExercisePdeStepDiagnostic_>* steps,
                                      size_t regions,
                                      const EarlyExercisePdeInternal::RollbackControl_* control = nullptr,
                                      MarketOperator_* market = nullptr) {
            const size_t m = plan.size();
            Rollback_<AMERICAN, TEST_SEAM, MARKET> rollback(r, carry, output, regions, control, market);
            InitializeGrid(r, grid, output.values_, &rollback.a_);
            constexpr size_t fixedWorkspace = sizeof(Rollback_<AMERICAN, TEST_SEAM, MARKET>) + sizeof(plan) + sizeof(carry) + sizeof(counts) +
                                              sizeof(PlanStep_) + sizeof(EarlyExercisePdeStepDiagnostic_) + sizeof(EarlyExercisePdeExerciseLevel_) +
                                              sizeof(EarlyExercisePdeFailure_) + sizeof(Coefficients_) + 32 * sizeof(double) + 16 * sizeof(int);
            static_assert(fixedWorkspace <= 4096);
            output.execution_->peakWorkspaceBytes_ = fixedWorkspace + rollback.a_.Bytes() + CapacityBytes(plan) + CapacityBytes(carry);
            if constexpr (MARKET)
                output.execution_->peakWorkspaceBytes_ = Add(output.execution_->peakWorkspaceBytes_, market->WorkspaceBytes(grid->size()));
            Budget(output.execution_->peakWorkspaceBytes_, output.execution_->plannedWorkspaceBytes_, "workspace_storage_layout");
            output.levels_->push_back(
                {static_cast<int>(m), r.contract_.maturityDate_, EarlyExercisePdeLevelKind_(Kind_::TERMINAL), 0, 0, output.execution_->epsilon_});
            for (size_t k = 0; k < m; ++k) {
                steps->push_back(rollback.RunStep(plan[k], static_cast<int>(k + 1), static_cast<int>(m - 1 - k)));
                if (!rollback.IsSuccess())
                    break;
            }
        }
        template <bool MARKET>
        FORCE_INLINE void DispatchRollback(const EarlyExercisePdeRequest_& r,
                                           const Vector_<CarryIntegral_>& carry,
                                           const Vector_<PlanStep_>& plan,
                                           const PlanCounts_& counts,
                                           RollbackOutput_ output,
                                           Vector_<>* grid,
                                           Vector_<EarlyExercisePdeStepDiagnostic_>* steps,
                                           size_t regions,
                                           const EarlyExercisePdeInternal::RollbackControl_* control,
                                           MarketOperator_* market) {
            const bool american = American(r);
            if constexpr (MARKET) {
                if (american)
                    RunRollback<true, false, true>(r, carry, plan, counts, output, grid, steps, regions, nullptr, market);
                else
                    RunRollback<false, false, true>(r, carry, plan, counts, output, grid, steps, regions, nullptr, market);
            } else if (american && control)
                RunRollback<true, true>(r, carry, plan, counts, output, grid, steps, regions, control);
            else if (control)
                RunRollback<false, true>(r, carry, plan, counts, output, grid, steps, regions, control);
            else if (american)
                RunRollback<true>(r, carry, plan, counts, output, grid, steps, regions);
            else
                RunRollback<false>(r, carry, plan, counts, output, grid, steps, regions);
        }
        double InterpolatedPrice(const Vector_<double>& grid, const Vector_<double>& values, double spot) {
            const auto it = std::lower_bound(grid.begin(), grid.end(), spot);
            const size_t high = static_cast<size_t>(it - grid.begin());
            const double weight = (spot - grid[high - 1]) / (grid[high] - grid[high - 1]);
            return weight == 1.0 ? values[high] : (1.0 - weight) * values[high - 1] + weight * values[high];
        }
    } // namespace

    static_assert(sizeof(EarlyExercisePdeCarrySegment_) <= 32 && sizeof(Date_) <= 8);
    static_assert(sizeof(EarlyExercisePdeTimeNode_) <= 64 && sizeof(PlanStep_) <= 64 && sizeof(CarryIntegral_) <= 64);
    static_assert(sizeof(EarlyExercisePdeStepDiagnostic_) <= 256 && sizeof(EarlyExercisePdeExerciseLevel_) <= 64);
    static_assert(sizeof(EarlyExercisePdeExerciseRegion_) <= 32 && sizeof(EarlyExercisePdeResult_) <= 4096);

    namespace EarlyExercisePdeInternal {
        namespace {
            struct CanonicalWriter_ {
                std::string* output_;
                size_t bytes_ = 0;
                void Integer(uint64_t value, int width = 8) {
                    bytes_ = Add(bytes_, width);
                    if (output_)
                        for (int i = 0; i < width; ++i)
                            output_->push_back(static_cast<char>((value >> (8 * i)) & 0xff));
                }
                void Real(double value) {
                    static_assert(sizeof(double) == sizeof(uint64_t) && std::numeric_limits<double>::is_iec559);
                    uint64_t bits = 0;
                    if (value != 0.0)
                        std::memcpy(&bits, &value, sizeof(bits));
                    Integer(bits);
                }
                void Date(std::optional<Date_> date) {
                    Integer(date.has_value(), 1);
                    if (date)
                        Integer(static_cast<uint64_t>(static_cast<int64_t>(Dal::Date::ToExcel(*date))));
                }
                void Text(std::string_view value) {
                    const size_t length = value.size();
                    Integer(length);
                    bytes_ = Add(bytes_, length);
                    if (output_)
                        output_->append(value.data(), length);
                }
            };
            size_t CanonicalPlan(const Plan_& plan, std::string* output) {
                CanonicalWriter_ w{output};
                const auto& r = plan.Request();
                const auto& s = r.settings_;
                w.Integer(1, 4);
                w.Date(r.contract_.evaluationDate_);
                w.Date(r.contract_.maturityDate_);
                w.Real(plan.Upper());
                w.Integer(s.gridPoints_);
                w.Real(plan.Upper() / (s.gridPoints_ - 1));
                w.Integer(plan.Grid().size());
                for (double node : plan.Grid())
                    w.Real(node);
                w.Integer(plan.TimeGrid().size());
                for (const auto& node : plan.TimeGrid()) {
                    w.Real(node.timeYears_);
                    w.Date(node.calendarDate_);
                    w.Integer(node.isExerciseDate_, 1);
                    w.Integer(node.isCarryKnot_, 1);
                    w.Integer(node.isMaturity_, 1);
                }
                w.Integer(plan.Steps().size());
                for (size_t i = 0; i < plan.Steps().size(); ++i) {
                    const auto& step = plan.Steps()[plan.Steps().size() - 1 - i];
                    w.Integer(i + 1);
                    w.Integer(i);
                    w.Real(step.source_ - step.target_);
                    w.Real(step.theta_);
                    w.Integer(step.carry_);
                    w.Integer(step.damped_, 1);
                    w.Integer(!American(r) && plan.TimeGrid()[i].isExerciseDate_, 1);
                }
                w.Real(plan.Epsilon());
                w.Real(s.theta_);
                w.Integer(s.theta_ == 0.5 ? s.rannacherIntervals_ : 0);
                w.Real(s.penaltyFactor_);
                w.Integer(s.maxIterationsPerStep_);
                w.Real(s.linearBackwardErrorLimit_);
                w.Text("LINEAR_SPOT");
                return w.bytes_;
            }
            EarlyExercisePdeRequest_ ResolvedScenario(const EarlyExercisePdeRequest_& input, double upper) {
                auto result = input;
                result.settings_.upper_ = upper;
                ValidateEarlyExercisePdeRequest(result);
                return result;
            }
            void CheckCarryLayout(const EarlyExercisePdeMarket_& market, const EarlyExercisePdeMarket_& base) {
                Check(market.carry_.size() == base.carry_.size(), "plan.carry", "scenario must preserve carry layout");
                for (size_t i = 0; i < market.carry_.size(); ++i)
                    Check(market.carry_[i].endDate_ == base.carry_[i].endDate_, "plan.carry", "scenario must preserve carry dates");
            }
            void CheckPlanContract(const EarlyExercisePdeContract_& c, const EarlyExercisePdeContract_& b) {
                Check(c.evaluationDate_ == b.evaluationDate_ && c.maturityDate_ == b.maturityDate_ && c.strike_ == b.strike_ &&
                          c.optionType_ == b.optionType_ && c.exerciseStyle_ == b.exerciseStyle_ && c.exerciseDates_ == b.exerciseDates_,
                      "plan.contract", "scenario must preserve contract");
            }
            void CheckPlanSettings(const EarlyExercisePdeSettings_& s, const EarlyExercisePdeSettings_& t) {
                Check(s.gridPoints_ == t.gridPoints_ && s.ordinarySteps_ == t.ordinarySteps_ && s.theta_ == t.theta_ &&
                          s.rannacherIntervals_ == t.rannacherIntervals_,
                      "plan.settings", "scenario must preserve grid settings");
                Check(s.penaltyFactor_ == t.penaltyFactor_ && s.absoluteTolerance_ == t.absoluteTolerance_ &&
                          s.relativeTolerance_ == t.relativeTolerance_ && s.maxIterationsPerStep_ == t.maxIterationsPerStep_ &&
                          s.linearBackwardErrorLimit_ == t.linearBackwardErrorLimit_,
                      "plan.settings", "scenario must preserve numerical settings");
            }
            void CheckPlanRequest(const EarlyExercisePdeRequest_& r, const EarlyExercisePdeRequest_& base) {
                CheckPlanContract(r.contract_, base.contract_);
                CheckPlanSettings(r.settings_, base.settings_);
                CheckCarryLayout(r.market_, base.market_);
            }
            void CheckFixedPlan(const EarlyExercisePdeRequest_& input, const Plan_& plan) {
                Check(!input.settings_.upper_ || *input.settings_.upper_ == plan.Upper(), "plan.upper", "scenario must use fixed upper");
                const auto r = ResolvedScenario(input, plan.Upper());
                CheckPlanRequest(r, plan.Request());
                Check(plan.Epsilon() <=
                          r.settings_.absoluteTolerance_ + r.settings_.relativeTolerance_ * std::max(r.market_.spot_, r.contract_.strike_),
                      "plan.epsilon", "fixed tolerance must not relax scenario tolerance");
            }
            PlanCounts_ ScenarioCounts(const EarlyExercisePdeRequest_& r, const Plan_* fixed) {
                if (!fixed) {
                    ValidateEarlyExercisePdeRequest(r);
                    return Plan(r, [](const PlanStep_&) {});
                }
                auto counts = fixed->Counts();
                counts.upwind_ = 0;
                for (size_t i = 0; i < r.market_.carry_.size(); ++i)
                    SegmentDiagonal(r.market_, r.settings_.gridPoints_, static_cast<int>(i), &counts);
                return counts;
            }
            EarlyExercisePdeRequest_ ResultRequest(const EarlyExercisePdeRequest_& input, const Plan_* fixed) {
                auto r = input;
                r.settings_.upper_ = fixed ? fixed->Upper() : Upper(input);
                if (fixed)
                    ValidateEarlyExercisePdeRequest(r);
                return r;
            }
            EarlyExercisePdeExecution_
            Execution(const EarlyExercisePdeRequest_& r, const PlanCounts_& counts, const StorageLayout_& layout, double epsilon) {
                EarlyExercisePdeExecution_ e;
                e.plannedSteps_ = counts.steps_;
                e.baseSteps_ = counts.base_;
                e.dampingAddedSteps_ = counts.damping_;
                e.stabilityAddedSteps_ = counts.steps_ - counts.base_ - counts.damping_;
                e.upwindRows_ = counts.upwind_;
                e.effectiveRannacherIntervals_ = r.settings_.theta_ == 0.5 ? r.settings_.rannacherIntervals_ : 0;
                e.plannedRegionCapacity_ = layout.regions_;
                e.plannedNumericPayloadBytes_ = layout.payload_;
                e.plannedWorkspaceBytes_ = layout.workspace_;
                e.epsilon_ = epsilon;
                return e;
            }
            Vector_<PlanStep_> SinglePlan(const EarlyExercisePdeRequest_& r, int steps, bool fixed) {
                Vector_<PlanStep_> plan;
                if (!fixed) {
                    plan.reserve(steps);
                    Plan(r, [&](const PlanStep_& step) { plan.push_back(step); });
                }
                return plan;
            }
            template <bool MARKET>
            PlanCounts_ CountRollbackSteps(const EarlyExercisePdeRequest_& r,
                                           const Plan_* fixed,
                                           MarketOperator_* market,
                                           size_t maxCoefficients,
                                           const MarketPlan_* marketPlan) {
                if constexpr (MARKET) {
                    const size_t interior = r.settings_.gridPoints_ - 2;
                    const auto count = [&](const PlanStep_& step) {
                        market->planned_ = Add(market->planned_, Multiply(interior, step.theta_ < 1.0 ? 2 : 1));
                        Budget(market->planned_, maxCoefficients, "max_coefficient_evaluations");
                    };
                    if (marketPlan) {
                        for (const auto& step : marketPlan->steps_)
                            count(step);
                        return marketPlan->counts_;
                    }
                    return PlanMarket(r, market->anchors_, market->maxVol_, count);
                } else
                    return ScenarioCounts(r, fixed);
            }
            template <bool MARKET>
            Vector_<PlanStep_> RollbackPlan(const EarlyExercisePdeRequest_& r, PlanCounts_ counts, bool fixed, MarketOperator_* market) {
                if constexpr (MARKET) {
                    market->PrepareSpots(r.settings_.gridPoints_, *r.settings_.upper_);
                    return fixed ? Vector_<PlanStep_>() : MakeMarketPlan(r, market->anchors_, market->maxVol_, counts).steps_;
                } else
                    return SinglePlan(r, counts.steps_, fixed);
            }
            StorageLayout_ MarketRollbackLayout(
                const EarlyExercisePdeRequest_& r, const PlanCounts_& counts, size_t operatorBytes, size_t preparationBytes, size_t resolvedBytes) {
                auto layout = RollbackLayout(r, counts);
                layout.payload_ = Add(layout.payload_, sizeof(MarketIvEarlyExercisePdeResult_) - sizeof(EarlyExercisePdeResult_));
                layout.workspace_ = std::max(preparationBytes, Add(layout.workspace_, Add(operatorBytes, resolvedBytes)));
                return layout;
            }
            template <bool MARKET>
            StorageLayout_ RollbackStorage(const EarlyExercisePdeRequest_& r,
                                           const PlanCounts_& counts,
                                           const MarketOperator_* market,
                                           size_t preparationBytes,
                                           size_t resolvedBytes) {
                if constexpr (MARKET) {
                    const auto layout =
                        MarketRollbackLayout(r, counts, market->WorkspaceBytes(r.settings_.gridPoints_), preparationBytes, resolvedBytes);
                    Budget(layout.payload_, r.settings_.numericPayloadBudgetBytes_, "numeric_payload_budget_bytes");
                    Budget(layout.workspace_, r.settings_.workspaceBudgetBytes_, "workspace_budget_bytes");
                    return layout;
                }
                return AdmitStorage(r, counts);
            }
        } // namespace

        PlanLayout_ PreviewPlan(const EarlyExercisePdeRequest_& r, const Vector_<EarlyExercisePdeMarket_>& extraMarkets) {
            const int basePlannedSteps = Plan(r, [](const PlanStep_&) {}).steps_;
            const auto counts = Plan(r, [](const PlanStep_&) {}, extraMarkets);
            const auto storage = AdmitStorage(r, counts);
            const size_t n = r.settings_.gridPoints_, m = counts.steps_;
            const size_t plan = Add(Add(Add(Add(4096, Multiply(8, n)), Multiply(128, m + 1)), Multiply(32, r.market_.carry_.size())),
                                    Multiply(8, r.contract_.exerciseDates_.size()));
            const size_t canonical = Add(Add(256, Multiply(8, n)), Multiply(128, m + 1));
            return {counts, basePlannedSteps, storage.payload_, storage.workspace_, plan, Add(4096, Multiply(4, Add(canonical, 72)))};
        }

        Plan_ BuildPlan(const EarlyExercisePdeRequest_& input, const Vector_<EarlyExercisePdeMarket_>& extraMarkets, const PlanLayout_* preview) {
            ValidateEarlyExercisePdeRequest(input);
            Plan_ result;
            result.request_ = ResolvedScenario(input, Upper(input));
            const auto& r = result.request_;
            result.epsilon_ = r.settings_.absoluteTolerance_ + r.settings_.relativeTolerance_ * std::max(r.market_.spot_, r.contract_.strike_);
            for (const auto& market : extraMarkets) {
                CheckCarryLayout(market, r.market_);
                auto scenario = r;
                scenario.market_ = market;
                ValidateEarlyExercisePdeRequest(scenario);
                result.epsilon_ = std::min(result.epsilon_, r.settings_.absoluteTolerance_ +
                                                                r.settings_.relativeTolerance_ * std::max(market.spot_, r.contract_.strike_));
            }
            result.basePlannedSteps_ = preview ? preview->basePlannedSteps_ : Plan(r, [](const PlanStep_&) {}).steps_;
            result.counts_ = preview ? preview->counts_ : Plan(r, [](const PlanStep_&) {}, extraMarkets);
            AdmitStorage(r, result.counts_);
            const size_t n = r.settings_.gridPoints_, m = result.counts_.steps_;
            const size_t envelope = Add(Add(Add(Add(4096, Multiply(8, n)), Multiply(128, m + 1)), Multiply(32, r.market_.carry_.size())),
                                        Multiply(8, r.contract_.exerciseDates_.size()));
            Budget(envelope, r.settings_.numericPayloadBudgetBytes_, "numeric_payload_budget_bytes");
            result.grid_.Resize(n);
            for (size_t i = 0; i < n; ++i)
                result.grid_[i] = i + 1 == n ? *r.settings_.upper_ : *r.settings_.upper_ * (double(i) / (n - 1));
            result.steps_.reserve(m);
            Plan(r, [&](const PlanStep_& step) { result.steps_.push_back(step); }, extraMarkets);
            result.timeGrid_.Resize(m + 1);
            InitializeTimeGrid(r, result.steps_, &result.timeGrid_);
            result.canonicalBytes_ = CanonicalPlan(result, nullptr);
            result.canonicalWorkspaceBytes_ = Add(4096, Multiply(4, Add(result.canonicalBytes_, 72)));
            Budget(result.canonicalWorkspaceBytes_, r.settings_.workspaceBudgetBytes_, "workspace_budget_bytes");
            std::string canonical;
            canonical.reserve(result.canonicalBytes_);
            Budget(Add(4096, Add(canonical.capacity(), Multiply(2, Add(result.canonicalBytes_, 72)))), result.canonicalWorkspaceBytes_,
                   "canonical_storage_layout");
            CanonicalPlan(result, &canonical);
            size_t hashPeak = 0;
            result.id_ = "p3v1:" + CanonicalJson::FingerprintCanonical(canonical, &hashPeak);
            result.storageBytes_ =
                Add(Add(Add(Add(Add(Add(sizeof(result), CapacityBytes(r.market_.carry_)), CapacityBytes(r.contract_.exerciseDates_)),
                                CapacityBytes(result.grid_)),
                            CapacityBytes(result.timeGrid_)),
                        CapacityBytes(result.steps_)),
                    Add(result.id_.capacity(), 1));
            Budget(result.storageBytes_, envelope, "plan_storage_layout");
            const size_t canonicalPeak = Add(Add(canonical.capacity(), 1), hashPeak);
            result.peakTemporaryBytes_ = Add(result.storageBytes_ - Add(result.id_.capacity(), 1), canonicalPeak);
            return result;
        }

        struct ResultAccess_ {
            template <bool MARKET = false>
            static EarlyExercisePdeResult_ Run(const EarlyExercisePdeRequest_& input,
                                               const Plan_* fixed,
                                               const RollbackControl_* control = nullptr,
                                               MarketOperator_* market = nullptr,
                                               size_t maxCoefficients = 0,
                                               size_t preparationBytes = 0,
                                               const MarketPlan_* marketPlan = nullptr);
            static void SanitizePrice(EarlyExercisePdeResult_* result, const RollbackControl_* control);
        };
    } // namespace EarlyExercisePdeInternal

    template <bool MARKET>
    EarlyExercisePdeResult_ EarlyExercisePdeInternal::ResultAccess_::Run(const EarlyExercisePdeRequest_& input,
                                                                         const Plan_* fixed,
                                                                         const RollbackControl_* control,
                                                                         MarketOperator_* market,
                                                                         size_t maxCoefficients,
                                                                         size_t preparationBytes,
                                                                         const MarketPlan_* marketPlan) {
        const size_t n = input.settings_.gridPoints_;
        const auto counts = CountRollbackSteps<MARKET>(input, fixed, market, maxCoefficients, marketPlan);
        Budget(counts.steps_, input.settings_.maxActualSteps_, "max_actual_steps");
        const size_t m = counts.steps_;
        const size_t resolvedBytes = MARKET ? ResolvedWorkspaceBytes(input) : 0;
        constexpr size_t resultExtra = MARKET ? sizeof(MarketIvEarlyExercisePdeResult_) - sizeof(EarlyExercisePdeResult_) : 0;
        const auto layout = RollbackStorage<MARKET>(input, counts, market, preparationBytes, resolvedBytes);
        const size_t levels = layout.levels_, regions = layout.regions_, payload = layout.payload_;
        EarlyExercisePdeResult_ result;
        result.request_ = ResultRequest(input, fixed);
        const auto& r = result.request_;
        const auto& s = r.settings_;
        auto& e = result.execution_;
        const double scale = std::max(r.market_.spot_, r.contract_.strike_);
        e = Execution(r, counts, layout, fixed ? fixed->Epsilon() : s.absoluteTolerance_ + s.relativeTolerance_ * scale);
        const auto singlePlan = RollbackPlan<MARKET>(r, counts, fixed || marketPlan, market);
        const auto& plan = marketPlan ? marketPlan->steps_ : fixed ? fixed->steps_ : singlePlan;
        const auto carry = CarryIntegrals(r);
        result.grid_.Resize(n);
        result.values_.Resize(n);
        result.timeGrid_.Resize(m + 1);
        result.steps_.reserve(m);
        result.levels_.reserve(levels);
        result.regions_.reserve(regions);
        e.regionCapacity_ = result.regions_.capacity();
        InitializeTimeGrid(r, plan, &result.timeGrid_);
        const RollbackOutput_ output{result.timeGrid_, &result.values_, &result.levels_, &result.regions_, &e, &result.status_, &result.failure_};
        if constexpr (MARKET) {
            if (auto* counter = EarlyExercisePdeInternal::MarketRollbackCounter())
                ++*counter;
        }
        DispatchRollback<MARKET>(r, carry, plan, counts, output, &result.grid_, &result.steps_, regions, control, market);
        if constexpr (MARKET) {
            e.peakWorkspaceBytes_ = std::max(preparationBytes, Add(e.peakWorkspaceBytes_, resolvedBytes));
            Budget(e.peakWorkspaceBytes_, e.plannedWorkspaceBytes_, "workspace_storage_layout");
        }
        std::reverse(result.steps_.begin(), result.steps_.end());
        std::reverse(result.levels_.begin(), result.levels_.end());
        if (result.IsSuccess())
            result.price_ = InterpolatedPrice(result.grid_, result.values_, r.market_.spot_);
        // The fixed plan owns its steps; only singlePlan belongs to this rollback.
        if (fixed)
            e.peakWorkspaceBytes_ -= CapacityBytes(plan);
        e.numericPayloadBytes_ = sizeof(result) + resultExtra + CapacityBytes(r.market_.carry_) + CapacityBytes(r.contract_.exerciseDates_) +
                                 CapacityBytes(result.grid_) + CapacityBytes(result.values_) + CapacityBytes(result.timeGrid_) +
                                 CapacityBytes(result.steps_) + CapacityBytes(result.levels_) + CapacityBytes(result.regions_);
        Budget(e.numericPayloadBytes_, payload, "numeric_payload_storage_layout");
        return result;
    }

    EarlyExercisePdeResult_ EvaluateEarlyExercisePde(const EarlyExercisePdeRequest_& input) {
        return EarlyExercisePdeInternal::ResultAccess_::Run(input, nullptr);
    }

    void ValidateMarketIvEarlyExercisePdeRequest(const MarketIvEarlyExercisePdeRequest_& request) {
        static_cast<void>(ResolveMarketRequest(request));
    }

    MarketIvEarlyExercisePdeResult_ EvaluateMarketIvEarlyExercisePde(const MarketIvEarlyExercisePdeRequest_& request) {
        const auto resolved = ResolveMarketRequest(request);
        const auto& surface = request.grid_.SurfaceData();
        const auto anchors = MarketAnchors(resolved.value_, surface.times_);
        MarketOperator_ market{surface, anchors, MaxMarketVol(surface), {}};
        using EarlyExercisePdeInternal::ResultAccess_;
        auto result =
            ResultAccess_::Run<true>(resolved.value_, nullptr, nullptr, &market, request.maxCoefficientEvaluations_, resolved.preparationBytes_);
        ResultAccess_::SanitizePrice(&result, nullptr);
        return {std::move(result), request, market.planned_, market.evaluated_};
    }

    namespace {
        using RiskRequest_ = MarketIvEarlyExercisePdeQuoteRiskRequest_;
        using RiskResult_ = MarketIvEarlyExercisePdeQuoteRiskResult_;
        using RiskSide_ = MarketIvEarlyExercisePdeQuoteRiskSide_;
        using RiskStep_ = MarketIvEarlyExercisePdeQuoteRiskStep_;
        using RiskExecution_ = MarketIvEarlyExercisePdeQuoteRiskExecution_;
        using MarketIvDetail::RefitQuoteSelection_;
        using PendingGrids_ = std::array<std::optional<MarketIvDupireResult_>, 4>;

        using RiskBucket_ = MarketIvEarlyExercisePdeQuoteRiskBucket_;
        using PortfolioRequest_ = MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_;
        using PortfolioResult_ = MarketIvEarlyExercisePdePortfolioQuoteRiskResult_;

        struct ContractAdmission_ {
            ResolvedMarketRequest_ resolved_;
            Vector_<MarketAnchor_> anchors_;
            RiskExecution_ execution_;
            size_t geometryBytes_;
        };
        struct RiskAdmission_ {
            ContractAdmission_ contract_;
            Vector_<RefitQuoteSelection_> quotes_;
            size_t refitCopyBytes_;
        };
        struct PortfolioAdmission_ {
            Vector_<ContractAdmission_> contracts_;
            Vector_<RefitQuoteSelection_> quotes_;
            RiskExecution_ execution_;
            size_t geometryBytes_ = 0, refitCopyBytes_ = 0, recordsBytes_ = 0;
        };

        void RiskBudget(size_t needed, size_t available, const char* field) {
            REQUIRE(needed <= available, String_("MarketIvEarlyExercisePdeQuoteRiskBudgetExceeded; ") + field + "; required_upper_bound=" +
                                             String_(std::to_string(needed)) + "; limit=" + String_(std::to_string(available)));
        }
        size_t SumBytes(std::initializer_list<size_t> sizes) {
            size_t total = 0;
            for (const auto bytes : sizes)
                total = Add(total, bytes);
            return total;
        }
        size_t TimelineBytes(size_t steps) { return Multiply(Add(steps, 1), sizeof(EarlyExercisePdeTimeNode_)); }

        size_t AdmitRiskTimeGrid(ContractAdmission_* admission) {
            auto& r = admission->resolved_.value_;
            auto& settings = r.settings_;
            const auto layout = [&](int steps) {
                return EarlyExercisePdeInternal::MarketRollbackLayout(r, PlanCounts_{steps},
                                                                      MarketOperatorBytes(admission->anchors_, settings.gridPoints_),
                                                                      admission->resolved_.preparationBytes_, ResolvedWorkspaceBytes(r));
            };
            // Reject a known storage shortfall before walking the time intervals.
            const auto required = layout(settings.ordinarySteps_);
            RiskBudget(required.payload_, settings.numericPayloadBudgetBytes_, "settings.numeric_payload_budget_bytes");
            RiskBudget(required.workspace_, settings.workspaceBudgetBytes_, "settings.workspace_budget_bytes");
            Budget(settings.ordinarySteps_, settings.maxActualSteps_, "max_actual_steps");
            int lower = settings.ordinarySteps_, upper = settings.maxActualSteps_;
            while (lower < upper) {
                const int middle = lower + (upper - lower) / 2 + 1;
                const auto candidate = layout(middle);
                if (candidate.payload_ <= settings.numericPayloadBudgetBytes_ && candidate.workspace_ <= settings.workspaceBudgetBytes_)
                    lower = middle;
                else
                    upper = middle - 1;
            }
            settings.maxActualSteps_ = lower;
            const auto structural = PlanMarket(r, admission->anchors_, 0.0, [](const PlanStep_&) {});
            if (settings.theta_ == 1.0)
                settings.maxActualSteps_ = structural.steps_;
            auto& execution = admission->execution_;
            execution.stepUpperBound_ = settings.maxActualSteps_;
            const auto maxRollback = layout(settings.maxActualSteps_);
            return Add(maxRollback.payload_, maxRollback.workspace_);
        }

        template <class R_> void ValidateRiskSelection(const R_& request) {
            using namespace MarketIvDetail;
            const size_t n = request.quoteIds_.size();
            Check(n > 0 && n == request.steps_.size(), "quote_ids, steps", "matching nonempty selections required");
            Check(n <= request.snapshot_.Request().quotes_.size(), "quote_ids", "cannot select more IDs than snapshot rows");
            ValidateRefitQuotes(request.quoteIds_, request.steps_);
            for (size_t i = 0; i < n; ++i) {
                const double h = request.steps_[i];
                Check(h / 2.0 > 0.0 && std::isfinite(2.0 * h), Indexed("steps", i) + "; ID=" + request.quoteIds_[i],
                      "h/2 and 2*h must be finite positive");
            }
            const auto& fit = MarketIvData(request.snapshot_);
            Check(request.snapshot_.Certificate().certified_ && (fit.status_ == "SUCCESS" || fit.status_ == "SUCCESS_WITH_WARNINGS"), "snapshot",
                  "a successful certified fit is required");
        }

        template <class R_> ContractAdmission_ AdmitContract(const R_& request, const EarlyExercisePdeContract_& contract) {
            auto resolved = ResolveMarketRequest(contract, request.snapshot_.Request().market_, request.grid_.times_, request.settings_);
            auto anchors = MarketAnchors(resolved.value_, request.grid_.times_);
            const size_t geometry = std::max(resolved.preparationBytes_, Add(ResolvedWorkspaceBytes(resolved.value_), CapacityBytes(anchors)));
            ContractAdmission_ admission{std::move(resolved), std::move(anchors), {}, geometry};
            const size_t rollback = AdmitRiskTimeGrid(&admission);
            auto& execution = admission.execution_;
            auto& work = execution.upperBound_;
            const auto& r = admission.resolved_.value_;
            work.rollbacks_ = Add(1, Multiply(4, request.quoteIds_.size()));
            const size_t interiorSteps = Multiply(Multiply(work.rollbacks_, r.settings_.gridPoints_ - 2), execution.stepUpperBound_);
            work.coefficientEvaluations_ = Multiply(interiorSteps, r.settings_.theta_ == 1.0 ? 1 : 2);
            work.solveWorkUnits_ = Multiply(interiorSteps, American(r) ? r.settings_.maxIterationsPerStep_ : 1);
            work.gridWorkUnits_ = Add(work.coefficientEvaluations_, work.solveWorkUnits_);
            const size_t plan = Add(geometry, Multiply(execution.stepUpperBound_, sizeof(PlanStep_)));
            work.peakNumericBytes_ = Add(TimelineBytes(execution.stepUpperBound_), std::max(plan, rollback));
            return admission;
        }

        size_t RefitCopyBytes(const MarketIvFitRequest_& request) {
            return SumBytes({sizeof(request), Multiply(request.quotes_.size(), sizeof(MarketIvQuote_)),
                             Multiply(request.market_.Terms().size(), sizeof(MarketIvTerm_))});
        }

        template <class R_>
        void AdmitSharedWork(const R_& request, const MarketIvExecution_& dupire, size_t geometry, size_t records, RiskExecution_* execution) {
            auto& work = execution->upperBound_;
            const auto& fit = request.snapshot_.Request();
            work.refits_ = Multiply(4, request.quoteIds_.size());
            work.modelRowEvaluations_ = Multiply(work.refits_, fit.settings_.maxModelRowEvaluations_);
            RiskBudget(work.modelRowEvaluations_, request.budget_.maxModelRowEvaluations_, "max_model_row_evaluations");
            const size_t gridNodes = Multiply(request.grid_.spots_.size(), request.grid_.times_.size());
            work.dupireNodes_ = Multiply(Add(1, work.refits_), gridNodes);
            work.gridWorkUnits_ = SumBytes({work.dupireNodes_, work.coefficientEvaluations_, work.solveWorkUnits_});
            RiskBudget(work.gridWorkUnits_, request.budget_.maxGridWorkUnits_, "max_grid_work_units");
            const size_t earlierGrids = Multiply(work.refits_, dupire.plannedNumericPayloadBytes_);
            const auto& fitWork = request.snapshot_.Execution();
            const size_t fitPeak =
                SumBytes({geometry, earlierGrids, RefitCopyBytes(fit), fitWork.plannedNumericPayloadBytes_, fitWork.plannedWorkspaceBytes_});
            const size_t allGrids = Add(earlierGrids, dupire.plannedNumericPayloadBytes_);
            const size_t dupirePeak = SumBytes({geometry, allGrids, dupire.plannedWorkspaceBytes_});
            work.peakNumericBytes_ = Add(records, std::max({fitPeak, dupirePeak, Add(allGrids, work.peakNumericBytes_)}));
            RiskBudget(work.peakNumericBytes_, request.budget_.maxPeakNumericBytes_, "max_peak_numeric_bytes");
        }

        RiskAdmission_ AdmitContracts(const RiskRequest_& request, const MarketIvExecution_& dupire, Vector_<RefitQuoteSelection_> quotes) {
            RiskAdmission_ admission{AdmitContract(request, request.contract_), std::move(quotes), RefitCopyBytes(request.snapshot_.Request())};
            const size_t records = SumBytes({sizeof(admission), sizeof(RiskResult_), CapacityBytes(admission.quotes_),
                                             Multiply(admission.quotes_.size(), sizeof(PendingGrids_) + sizeof(RiskBucket_))});
            AdmitSharedWork(request, dupire, admission.contract_.geometryBytes_, records, &admission.contract_.execution_);
            return admission;
        }

        PortfolioAdmission_ AdmitContracts(const PortfolioRequest_& request, const MarketIvExecution_& dupire, Vector_<RefitQuoteSelection_> quotes) {
            PortfolioAdmission_ admission;
            admission.quotes_ = std::move(quotes);
            admission.refitCopyBytes_ = RefitCopyBytes(request.snapshot_.Request());
            auto& execution = admission.execution_;
            auto& work = execution.upperBound_;
            const size_t count = request.trades_.size();
            Check(count > 0, "trades", "expected at least one trade");
            const size_t buckets = Multiply(Add(count, 1), admission.quotes_.size());
            admission.recordsBytes_ = SumBytes({sizeof(admission), sizeof(PortfolioResult_), CapacityBytes(admission.quotes_),
                                                Multiply(count, sizeof(ContractAdmission_) + sizeof(MarketIvEarlyExercisePdeTradeQuoteRisk_)),
                                                Multiply(buckets, sizeof(RiskBucket_)), Multiply(admission.quotes_.size(), sizeof(PendingGrids_))});
            RiskBudget(admission.recordsBytes_, request.budget_.maxPeakNumericBytes_, "max_peak_numeric_bytes");
            admission.contracts_.reserve(count);
            std::set<String_> ids;
            size_t timelines = 0;
            for (const auto& trade : request.trades_) {
                Check(!trade.id_.empty() && trade.id_.find('\0') == String_::npos && ids.insert(trade.id_).second, "trades.id",
                      "expected unique nonempty trade IDs without NUL");
                Check(std::isfinite(trade.weight_), "trades.weight", "expected finite weights");
                admission.contracts_.push_back(AdmitContract(request, trade.contract_));
                const auto& contract = admission.contracts_.back();
                const auto& e = contract.execution_;
                const auto& w = e.upperBound_;
                execution.stepUpperBound_ = Add(execution.stepUpperBound_, e.stepUpperBound_);
                work.rollbacks_ = Add(work.rollbacks_, w.rollbacks_);
                work.coefficientEvaluations_ = Add(work.coefficientEvaluations_, w.coefficientEvaluations_);
                work.solveWorkUnits_ = Add(work.solveWorkUnits_, w.solveWorkUnits_);
                admission.geometryBytes_ = Add(admission.geometryBytes_, contract.geometryBytes_);
                RiskBudget(Add(admission.recordsBytes_, admission.geometryBytes_), request.budget_.maxPeakNumericBytes_, "max_peak_numeric_bytes");
                // The active rollback already includes its own geometry. Earlier timelines stay live.
                work.peakNumericBytes_ = std::max(work.peakNumericBytes_, Add(timelines, w.peakNumericBytes_ - contract.geometryBytes_));
                timelines = Add(timelines, TimelineBytes(e.stepUpperBound_));
            }
            work.peakNumericBytes_ = Add(work.peakNumericBytes_, admission.geometryBytes_);
            AdmitSharedWork(request, dupire, admission.geometryBytes_, admission.recordsBytes_, &execution);
            return admission;
        }

        template <class R_> auto AdmitRisk(const R_& request) {
            try {
                using namespace MarketIvDetail;
                ValidateRiskSelection(request);
                const auto dupire = PlanDupire(request.snapshot_, request.grid_);
                for (size_t i = 1; i < request.grid_.spots_.size(); ++i)
                    Check(std::log(request.grid_.spots_[i]) > std::log(request.grid_.spots_[i - 1]), Indexed("grid.spots", i),
                          "log-spot knots must be distinct");
                size_t count = 1;
                if constexpr (std::is_same_v<R_, PortfolioRequest_>)
                    count = request.trades_.size();
                const size_t refits = Multiply(4, request.quoteIds_.size());
                RiskBudget(refits, request.budget_.maxRefits_, "max_refits");
                RiskBudget(Multiply(count, Add(1, refits)), request.budget_.maxRollbacks_, "max_rollbacks");
                return AdmitContracts(request, dupire, SelectRefitQuotes(request.snapshot_, request.quoteIds_, request.steps_));
            } catch (const Exception_& error) {
                const std::string_view message(error.what());
                if (message.find("MarketIvEarlyExercisePdeQuoteRiskBudgetExceeded") != std::string_view::npos)
                    throw;
                const bool capacity = message.find("BudgetExceeded") != std::string_view::npos || message.find("overflow") != std::string_view::npos;
                THROW(String_(capacity ? "MarketIvEarlyExercisePdeQuoteRiskBudgetExceeded; " : "InvalidMarketIvEarlyExercisePdeQuoteRiskRequest; ") +
                      error.what());
            }
        }

        void RiskSideFailure(RiskSide_* side, const char* stage, const String_& reason) {
            side->failureStage_ = stage;
            side->failure_ = reason;
        }
        struct RiskGridBuilder_ {
            const MarketIvCalibrationSnapshot_& snapshot_;
            const MarketIvDupireRequest_& grid_;
            RiskExecution_* execution_;
            size_t recordsBytes_, geometryBytes_, refitCopyBytes_, retainedBytes_ = 0;

            auto& Work() const { return execution_->actual_; }
            void RecordPeak(size_t live) const { Work().peakNumericBytes_ = std::max(Work().peakNumericBytes_, Add(recordsBytes_, live)); }

            std::optional<MarketIvDupireResult_> PrepareBase(RiskSide_* side) {
                const auto& fit = MarketIvData(snapshot_);
                side->fitStatus_ = fit.status_;
                side->selectedStart_ = fit.selectedStart_;
                return PrepareGrid(snapshot_, side);
            }
            std::optional<MarketIvDupireResult_> PrepareGrid(const MarketIvCalibrationSnapshot_& snapshot, RiskSide_* side) {
                const char* stage = "GRID";
                try {
                    auto grid = CalibrateMarketIvDupire(snapshot, grid_);
                    const auto& e = grid.Execution();
                    Work().dupireNodes_ += e.outputEvaluations_;
                    RecordPeak(SumBytes({geometryBytes_, retainedBytes_, e.numericPayloadBytes_, e.peakWorkspaceBytes_}));
                    if (!grid.IsSuccess()) {
                        RiskSideFailure(side, stage, grid.Failure());
                        return std::nullopt;
                    }
                    retainedBytes_ += e.numericPayloadBytes_;
                    return grid;
                } catch (const Exception_& error) {
                    RiskSideFailure(side, stage, error.what());
                    return std::nullopt;
                }
            }
            MarketIvFitResult_ FitQuote(size_t index, double bump, const char** stage) {
                RecordPeak(SumBytes({geometryBytes_, retainedBytes_, refitCopyBytes_}));
                const auto fit = MarketIvDetail::PrepareBumpedRefit(snapshot_, index, bump);
                *stage = "FIT";
                ++Work().refits_;
                auto result = MarketIvDetail::Access_::Result(MarketIvDetail::Fit(fit));
                const auto& e = result.Execution();
                Work().modelRowEvaluations_ += e.modelRowEvaluations_;
                RecordPeak(SumBytes({geometryBytes_, retainedBytes_, refitCopyBytes_, e.numericPayloadBytes_, e.peakWorkspaceBytes_}));
                return result;
            }
            std::optional<MarketIvDupireResult_> PrepareSide(size_t index, double bump, RiskSide_* side) {
                const char* stage = "BUMP";
                try {
                    const auto fit = FitQuote(index, bump, &stage);
                    side->fitStatus_ = fit.Status();
                    if (fit.IsSuccess()) {
                        const auto snapshot = fit.Snapshot();
                        side->selectedStart_ = fit.SelectedStart();
                        side->regimeChanged_ = snapshot.RegimeSignature() != snapshot_.RegimeSignature();
                        return PrepareGrid(snapshot, side);
                    }
                    RiskSideFailure(side, stage, fit.Failure());
                } catch (const Exception_& error) {
                    RiskSideFailure(side, stage, error.what());
                }
                return std::nullopt;
            }
            Vector_<PendingGrids_> PrepareBuckets(const Vector_<RefitQuoteSelection_>& selection, Vector_<RiskBucket_>* buckets) {
                buckets->reserve(selection.size());
                Vector_<PendingGrids_> pending(selection.size());
                const auto& quotes = snapshot_.Request().quotes_;
                for (size_t i = 0; i < selection.size(); ++i) {
                    const auto& selected = selection[i];
                    const size_t index = selected.quoteIndex_;
                    const double h = selected.step_;
                    const auto& quote = quotes[index];
                    buckets->emplace_back();
                    auto& bucket = buckets->back();
                    bucket.quoteIndex_ = index;
                    bucket.id_ = quote.id_;
                    bucket.inputUnit_ = MarketIvDetail::RefitInputUnit(quote);
                    bucket.fullStep_.step_ = h;
                    bucket.halfStep_.step_ = h / 2.0;
                    pending[i] =
                        PendingGrids_{PrepareSide(index, h, &bucket.fullStep_.plus_), PrepareSide(index, -h, &bucket.fullStep_.minus_),
                                      PrepareSide(index, h / 2.0, &bucket.halfStep_.plus_), PrepareSide(index, -h / 2.0, &bucket.halfStep_.minus_)};
                }
                return pending;
            }
        };

        struct RiskEvaluation_ {
            const ContractAdmission_& admission_;
            RiskResult_* result_;
            size_t recordsBytes_ = 0, retainedBytes_ = 0;
            double maxVol_ = 0.0;
            PlanCounts_ commonCounts_;

            auto& Work() const { return result_->execution_.actual_; }
            void RecordPeak(size_t live) const { Work().peakNumericBytes_ = std::max(Work().peakNumericBytes_, Add(recordsBytes_, live)); }

            bool PlanSide(const MarketIvDupireResult_& grid, bool bumped, RiskSide_* side) {
                try {
                    // Bilinear interpolation and row assembly can round above the exact diagonal bound.
                    const auto& r = admission_.resolved_.value_;
                    const double maxNode = MaxMarketVol(grid.SurfaceData());
                    const double vol = r.settings_.theta_ == 0.5 ? maxNode * (1.0 + 8.0 * std::numeric_limits<double>::epsilon()) : maxNode;
                    const auto counts = PlanMarket(r, admission_.anchors_, vol, [](const PlanStep_&) {});
                    // A Bermudan step needs one solve. An American step may already satisfy the obstacle residual.
                    if (bumped && !American(r))
                        Budget(Multiply(counts.steps_, r.settings_.gridPoints_ - 2), r.settings_.maxWorkUnits_, "max_work_units");
                    // Fixed anchors and carry make the CN subdivision rule monotone in this bound.
                    if (commonCounts_.steps_ == 0 || vol > maxVol_) {
                        maxVol_ = vol;
                        commonCounts_ = counts;
                    }
                    return true;
                } catch (const Exception_& error) {
                    RiskSideFailure(side, "TIME_PLAN", error.what());
                    return false;
                }
            }
            void Rollback(const MarketIvDupireResult_& grid, const MarketPlan_& plan, RiskSide_* side) const {
                try {
                    const auto& surface = grid.SurfaceData();
                    MarketOperator_ market{surface, admission_.anchors_, 0.0, {}};
                    const auto& resolved = admission_.resolved_;
                    using EarlyExercisePdeInternal::ResultAccess_;
                    ++Work().rollbacks_;
                    auto pde = ResultAccess_::Run<true>(resolved.value_, nullptr, nullptr, &market, (std::numeric_limits<size_t>::max)(),
                                                        resolved.preparationBytes_, &plan);
                    ResultAccess_::SanitizePrice(&pde, nullptr);
                    const auto& e = pde.Execution();
                    Work().coefficientEvaluations_ += market.evaluated_;
                    Work().solveWorkUnits_ += e.workUnits_;
                    RecordPeak(SumBytes({retainedBytes_, CapacityBytes(result_->commonTimeGrid_), e.numericPayloadBytes_, e.peakWorkspaceBytes_}));
                    side->pdeStatus_ = pde.Status().String();
                    if (pde.IsSuccess())
                        side->pv_ = pde.Price();
                    else
                        RiskSideFailure(side, "ROLLBACK", pde.Failure()->reason_);
                } catch (const Exception_& error) {
                    RiskSideFailure(side, "ROLLBACK", error.what());
                }
            }
        };

        double CentralRiskSlope(double plus, double minus, double step) {
            const double difference = plus - minus;
            // Scale by a power of two if subtraction overflowed before the division.
            return std::isfinite(difference) ? difference / (2.0 * step) : (0.5 * plus - 0.5 * minus) / step;
        }

        void PublishRiskSlope(RiskStep_* step, double slope) {
            step->slope_ = slope;
            step->status_ = step->plus_.regimeChanged_.value_or(false) || step->minus_.regimeChanged_.value_or(false) ? "REGIME_CHANGED" : "SUCCESS";
        }

        void CompleteRiskStep(RiskStep_* step) {
            if (!step->plus_.pv_ || !step->minus_.pv_)
                return;
            const double plus = *step->plus_.pv_, minus = *step->minus_.pv_;
            const double slope = CentralRiskSlope(plus, minus, step->step_);
            if (!std::isfinite(slope) || (plus != minus && slope == 0.0)) {
                step->slopeFailure_ = "central slope is outside the representable double range";
                return;
            }
            PublishRiskSlope(step, slope);
        }

        bool RollbackRiskBucket(const RiskEvaluation_& evaluation,
                                const MarketPlan_& plan,
                                const PendingGrids_& pending,
                                MarketIvEarlyExercisePdeQuoteRiskBucket_* bucket) {
            size_t sideIndex = 0;
            for (auto* step : {&bucket->fullStep_, &bucket->halfStep_}) {
                for (auto* side : {&step->plus_, &step->minus_}) {
                    const auto& grid = pending[sideIndex++];
                    if (grid && !side->failureStage_)
                        evaluation.Rollback(*grid, plan, side);
                }
                CompleteRiskStep(step);
            }
            return bucket->fullStep_.slope_.has_value() && bucket->halfStep_.slope_.has_value();
        }

        void RunRisk(RiskEvaluation_ evaluation, const MarketIvDupireResult_& base, const Vector_<PendingGrids_>& pending) {
            auto& result = *evaluation.result_;
            const auto& admission = evaluation.admission_;
            for (size_t i = 0; i < result.buckets_.size(); ++i) {
                auto& bucket = result.buckets_[i];
                size_t index = 0;
                for (auto* side : {&bucket.fullStep_.plus_, &bucket.fullStep_.minus_, &bucket.halfStep_.plus_, &bucket.halfStep_.minus_}) {
                    const auto& grid = pending[i][index++];
                    if (grid)
                        evaluation.PlanSide(*grid, true, side);
                }
            }
            const auto plan = MakeMarketPlan(admission.resolved_.value_, admission.anchors_, evaluation.maxVol_, evaluation.commonCounts_);
            result.execution_.commonSteps_ = plan.steps_.size();
            result.commonTimeGrid_.Resize(Add(plan.steps_.size(), 1));
            InitializeTimeGrid(admission.resolved_.value_, plan.steps_, &result.commonTimeGrid_);
            evaluation.RecordPeak(
                SumBytes({admission.geometryBytes_, evaluation.retainedBytes_, CapacityBytes(plan.steps_), CapacityBytes(result.commonTimeGrid_)}));
            evaluation.Rollback(base, plan, &result.base_);
            if (!result.base_.pv_) {
                result.buckets_ = {};
                return;
            }
            result.status_ = "COMPLETE";
            for (size_t i = 0; i < result.buckets_.size(); ++i)
                if (!RollbackRiskBucket(evaluation, plan, pending[i], &result.buckets_[i]))
                    result.status_ = "PARTIAL";
        }

        bool GridWorkWithinBudget(const MarketIvEarlyExercisePdeQuoteRiskWork_& actual, const MarketIvEarlyExercisePdeQuoteRiskWork_& upper) {
            return actual.dupireNodes_ <= upper.dupireNodes_ && actual.coefficientEvaluations_ <= upper.coefficientEvaluations_ &&
                   actual.solveWorkUnits_ <= upper.solveWorkUnits_ && actual.gridWorkUnits_ <= upper.gridWorkUnits_;
        }

        void FinishRiskWork(RiskExecution_* execution) {
            auto& a = execution->actual_;
            const auto& u = execution->upperBound_;
            a.gridWorkUnits_ = SumBytes({a.dupireNodes_, a.coefficientEvaluations_, a.solveWorkUnits_});
            REQUIRE(a.refits_ <= u.refits_ && a.rollbacks_ <= u.rollbacks_ && a.modelRowEvaluations_ <= u.modelRowEvaluations_ &&
                        GridWorkWithinBudget(a, u) && a.peakNumericBytes_ <= u.peakNumericBytes_ && execution->commonSteps_ <= execution->stepUpperBound_,
                    "MarketIvEarlyExercisePdeQuoteRiskBudgetExceeded; actual work exceeded the admitted layout");
        }

        template <class F_> std::optional<double> WeightedValue(const PortfolioResult_& result, F_ value, std::optional<String_>* failure) {
            Detail::CompensatedSum_ sum;
            for (const auto& trade : result.trades_) {
                if (trade.weight_ == 0.)
                    continue;
                const auto x = trade.risk_.base_.pv_ ? value(trade.risk_) : std::nullopt;
                if (!x) {
                    *failure = "missing value for trade " + trade.id_;
                    return std::nullopt;
                }
                const double weighted = trade.weight_ * *x;
                sum.Add(weighted);
                if (!std::isfinite(sum.Value()) || (weighted == 0. && *x != 0.)) {
                    *failure = "weighted value outside double range at trade " + trade.id_;
                    return std::nullopt;
                }
            }
            return sum.Value();
        }

        template <class F_> void AggregateSide(const PortfolioResult_& result, F_ value, RiskSide_* side) {
            if (side->failureStage_)
                return;
            side->pv_ = WeightedValue(result, value, &side->failure_);
            if (!side->pv_)
                side->failureStage_ = "AGGREGATION";
        }

        template <class F_> void AggregateRiskStep(const PortfolioResult_& result, F_ get, RiskStep_* step) {
            AggregateSide(result, [&](const RiskResult_& risk) { return get(risk).plus_.pv_; }, &step->plus_);
            AggregateSide(result, [&](const RiskResult_& risk) { return get(risk).minus_.pv_; }, &step->minus_);
            if (!step->plus_.pv_ || !step->minus_.pv_)
                return;
            const auto slope = WeightedValue(result, [&](const RiskResult_& risk) { return get(risk).slope_; }, &step->slopeFailure_);
            if (slope)
                PublishRiskSlope(step, *slope);
        }

        void AggregateRisk(PortfolioResult_* result) {
            AggregateSide(*result, [](const RiskResult_& risk) { return risk.base_.pv_; }, &result->base_);
            result->status_ = result->base_.pv_ ? "COMPLETE" : "BASE_FAILED";
            for (size_t i = 0; i < result->buckets_.size(); ++i) {
                for (auto member : {&RiskBucket_::fullStep_, &RiskBucket_::halfStep_}) {
                    auto& step = result->buckets_[i].*member;
                    const auto get = [&](const RiskResult_& risk) -> const RiskStep_& { return risk.buckets_[i].*member; };
                    AggregateRiskStep(*result, get, &step);
                    if (!step.slope_ && result->base_.pv_)
                        result->status_ = "PARTIAL";
                }
            }
        }
    } // namespace

    size_t*& EarlyExercisePdeInternal::MarketRollbackCounter() {
        static thread_local size_t* counter = nullptr;
        return counter;
    }
    MarketPlan_ EarlyExercisePdeInternal::BuildMarketPlan(const MarketIvEarlyExercisePdeRequest_& source) {
        const auto resolved = ResolveMarketRequest(source);
        const auto& surface = source.grid_.SurfaceData();
        const auto anchors = MarketAnchors(resolved.value_, surface.times_);
        const double vol = MaxMarketVol(surface);
        return MakeMarketPlan(resolved.value_, anchors, vol, PlanMarket(resolved.value_, anchors, vol, [](const PlanStep_&) {}));
    }
    EarlyExercisePdeResult_ EarlyExercisePdeInternal::RollbackMarketPlan(const MarketIvEarlyExercisePdeRequest_& request, const MarketPlan_& plan) {
        const auto resolved = ResolveMarketRequest(request);
        const auto& surface = request.grid_.SurfaceData();
        const auto anchors = MarketAnchors(resolved.value_, surface.times_);
        MarketOperator_ market{surface, anchors, 0.0, {}};
        auto result = ResultAccess_::Run<true>(resolved.value_, nullptr, nullptr, &market, request.maxCoefficientEvaluations_,
                                               resolved.preparationBytes_, &plan);
        ResultAccess_::SanitizePrice(&result, nullptr);
        return result;
    }
    void ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(const RiskRequest_& request) { static_cast<void>(AdmitRisk(request)); }

    RiskResult_ EvaluateMarketIvEarlyExercisePdeQuoteRisk(const RiskRequest_& request) {
        const auto admission = AdmitRisk(request);
        RiskResult_ result;
        result.execution_ = admission.contract_.execution_;
        RiskGridBuilder_ grids{request.snapshot_,
                               request.grid_,
                               &result.execution_,
                               SumBytes({sizeof(admission), sizeof(result), CapacityBytes(admission.quotes_)}),
                               admission.contract_.geometryBytes_,
                               admission.refitCopyBytes_};
        const auto base = grids.PrepareBase(&result.base_);
        RiskEvaluation_ evaluation{admission.contract_, &result};
        if (base && evaluation.PlanSide(*base, false, &result.base_)) {
            grids.recordsBytes_ = Add(grids.recordsBytes_, Multiply(admission.quotes_.size(), sizeof(PendingGrids_) + sizeof(RiskBucket_)));
            const auto pending = grids.PrepareBuckets(admission.quotes_, &result.buckets_);
            evaluation.recordsBytes_ = grids.recordsBytes_;
            evaluation.retainedBytes_ = grids.retainedBytes_;
            RunRisk(evaluation, *base, pending);
        }
        FinishRiskWork(&result.execution_);
        return result;
    }

    void ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(const PortfolioRequest_& request) { static_cast<void>(AdmitRisk(request)); }

    PortfolioResult_ EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(const PortfolioRequest_& request) {
        const auto admission = AdmitRisk(request);
        PortfolioResult_ result;
        result.execution_ = admission.execution_;
        RiskGridBuilder_ grids{request.snapshot_,        request.grid_, &result.execution_, admission.recordsBytes_, admission.geometryBytes_,
                               admission.refitCopyBytes_};
        const auto base = grids.PrepareBase(&result.base_);
        const auto pending = base ? grids.PrepareBuckets(admission.quotes_, &result.buckets_) : Vector_<PendingGrids_>{};
        result.trades_.reserve(request.trades_.size());
        size_t retained = Add(admission.geometryBytes_, grids.retainedBytes_);
        for (size_t i = 0; i < request.trades_.size(); ++i) {
            const auto& trade = request.trades_[i];
            result.trades_.push_back({trade.id_, trade.weight_, {}});
            auto& risk = result.trades_.back().risk_;
            risk.execution_ = admission.contracts_[i].execution_;
            risk.base_ = result.base_;
            RiskEvaluation_ evaluation{admission.contracts_[i], &risk};
            if (base && evaluation.PlanSide(*base, false, &risk.base_)) {
                risk.buckets_ = result.buckets_;
                RunRisk(evaluation, *base, pending);
            }
            FinishRiskWork(&risk.execution_);
            auto& actual = result.execution_.actual_;
            const auto& work = risk.execution_.actual_;
            actual.rollbacks_ += work.rollbacks_;
            actual.coefficientEvaluations_ += work.coefficientEvaluations_;
            actual.solveWorkUnits_ += work.solveWorkUnits_;
            result.execution_.commonSteps_ += risk.execution_.commonSteps_;
            grids.RecordPeak(Add(retained - admission.contracts_[i].geometryBytes_, work.peakNumericBytes_));
            retained = Add(retained, CapacityBytes(risk.commonTimeGrid_));
        }
        AggregateRisk(&result);
        FinishRiskWork(&result.execution_);
        return result;
    }

    EarlyExercisePdeResult_ EarlyExercisePdeInternal::Rollback(const EarlyExercisePdeRequest_& input, const Plan_& plan) {
        CheckFixedPlan(input, plan);
        return ResultAccess_::Run(input, &plan);
    }

    void EarlyExercisePdeInternal::ResultAccess_::SanitizePrice(EarlyExercisePdeResult_* result, const RollbackControl_* control) {
        if (!result->IsSuccess())
            return;
        if (control && control->nonfinitePrice_)
            result->price_ = std::numeric_limits<double>::infinity();
        if (result->price_ && std::isfinite(*result->price_))
            return;
        result->status_ = EarlyExercisePdeStatus_(EarlyExercisePdeStatus_::Value_::NONFINITE);
        result->price_.reset();
        result->failure_ = EarlyExercisePdeFailure_{result->status_,
                                                    0,
                                                    0,
                                                    result->request_.contract_.evaluationDate_,
                                                    {},
                                                    {},
                                                    {},
                                                    result->execution_.workUnits_,
                                                    "nonfinite interpolated price"};
    }

    EarlyExercisePdeResult_
    EarlyExercisePdeInternal::RollbackForRisk(const EarlyExercisePdeRequest_& input, const Plan_& plan, const RollbackControl_* control) {
        CheckFixedPlan(input, plan);
        auto result = ResultAccess_::Run(input, &plan, control);
        ResultAccess_::SanitizePrice(&result, control);
        return result;
    }

    double EarlyExercisePdeResult_::Price() const {
        REQUIRE(IsSuccess() && price_,
                String_("EarlyExercisePde; ") + status_.String() + "; price unavailable; " + (failure_ ? failure_->reason_ : String_()));
        return *price_;
    }
    const Vector_<double>& EarlyExercisePdeResult_::Values() const {
        REQUIRE(IsSuccess(),
                String_("EarlyExercisePde; ") + status_.String() + "; values unavailable; " + (failure_ ? failure_->reason_ : String_()));
        return values_;
    }
    String_ EarlyExercisePdeResult_::Method() const {
        return American(request_) ? "BlackScholesAmericanThetaPenalty" : "BlackScholesBermudanThetaProjection";
    }
    String_ MarketIvEarlyExercisePdeResult_::Method() const {
        return American(result_.Request()) ? "MarketIvAmericanThetaPenalty" : "MarketIvBermudanThetaProjection";
    }
} // namespace Dal::PDE
