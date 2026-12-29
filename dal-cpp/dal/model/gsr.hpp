#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include <dal/platform/platform.hpp>

#include <dal/currency/currencydata.hpp>
#include <dal/curve/logdfinterp.hpp>
#include <dal/indice/index/ir.hpp>
#include <dal/indice/index/termrate.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/math/aad/accumulate.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/protocol/conventions.hpp>
#include <dal/time/dateincrement.hpp>
#include <dal/time/schedules.hpp>

namespace Dal::AAD {
    namespace Jit {
        class RecordNumber_;
    }

    template <class T_ = double> class GSR_ final : public Model_<T_> {
        friend struct GsrJitAccess_;
        struct Step_ {
            Matrix_<T_> lower_;
            Vector_<T_> loading_;
            Vector_<T_> discountNormals_;
            T_ a_ = T_(0.0);
            bool advances_ = false;
            bool checkDiscountDirectionCondition_ = false;
            Vector_<T_> hybridStateVol_;
            Vector_<T_> hybridNormals_;
            T_ hybridDrift_ = T_(0.0);
            T_ hybridBridgeVol_ = T_(0.0);
        };

        // Inline coefficients avoid table indirection in direct observation calls.
        struct Bond_ {
            Vector_<T_> loading_;
            T_ intercept_;
            size_t index_ = 0;
        };
        struct DiscountObservation_ {
            Bond_ start_, end_;
        };
        struct LiborObservation_ {
            Bond_ start_, end_;
            T_ scale_;
            double accrual_;
        };
        struct FixedCoupon_ {
            Bond_ payment_;
            double accrual_;
        };
        struct FloatCoupon_ {
            LiborObservation_ fixing_;
            Bond_ payment_;
            double accrual_;
        };
        struct SwapObservation_ {
            Vector_<FixedCoupon_> fixed_;
            Vector_<FloatCoupon_> floating_;
        };
        using Observation_ = std::variant<DiscountObservation_, LiborObservation_, SwapObservation_>;

        Date_ evaluationDate_;
        String_ currency_;
        Vector_<Date_> nodeDates_;
        Vector_<String_> projectionTenors_;
        std::shared_ptr<const LogDfInterpolation_> interpolation_;
        Vector_<T_> discountLogDF_;
        Vector_<Vector_<T_>> projectionLogDF_;
        Vector_<> gTimes_;
        Vector_<> hTimes_;
        Vector_<String_> factorNames_;
        Matrix_<> correlations_;
        Matrix_<> factorLower_;
        Matrix_<> factorLowerInverse_;
        Vector_<Vector_<T_>> gValues_;
        Vector_<Vector_<T_>> hValues_;
        bool legacy_ = false;
        Vector_<T_*> parameters_;
        Vector_<String_> parameterLabels_;
        Vector_<> productTimeLine_;
        Vector_<Step_> steps_;
        Vector_<Vector_<Observation_>> observations_;
        Vector_<Vector_<Bond_>> bonds_;
        Vector_<Vector_<Bond_>> discountBonds_;
        Vector_<bool> reuseBonds_;
        Vector_<size_t> basisSlots_;

        [[nodiscard]] bool IsBasisFactor(size_t factor) const { return !basisSlots_.empty() && basisSlots_[factor] != 0; }

        [[nodiscard]] double Time(const Date_& date) const {
            REQUIRE(date >= evaluationDate_, "InvalidGSRDate: date precedes evaluation date");
            REQUIRE(date <= nodeDates_.back(), "InvalidGSRDate: date exceeds last curve node");
            return (date - evaluationDate_) / DAYS_PER_YEAR;
        }

        [[nodiscard]] Date_ DateAt(double time) const {
            const double days = time * DAYS_PER_YEAR;
            const auto rounded = static_cast<int>(std::llround(days));
            REQUIRE(std::abs(days - rounded) <= 1e-7, "InvalidGSRTimeline: expected whole calendar days on ACT/365 axis");
            return evaluationDate_.AddDays(rounded);
        }

        [[nodiscard]] T_ LogDF(double time, const Vector_<T_>& values) const { return interpolation_->Evaluate(values, time); }
        [[nodiscard]] T_ LogDF(double time) const { return LogDF(time, discountLogDF_); }
        [[nodiscard]] T_ LogDF(const Date_& date) const { return LogDF(Time(date)); }

        [[nodiscard]] const Vector_<T_>& Projection(size_t slot) const {
            return slot ? projectionLogDF_[slot - 1] : discountLogDF_;
        }

        [[nodiscard]] String_ TermRoute(const TermIndex_& index) const {
            REQUIRE(GSRProjection::Named(projectionTenors_), "Named term observations require a GSR term snapshot");
            const auto& first = projectionTenors_.front();
            return first.substr(0, first.rfind('.') + 1) + index.FixingKey();
        }

        [[nodiscard]] static size_t PieceAt(const Vector_<>& times, double time) {
            const auto upper = std::upper_bound(times.begin(), times.end(), time);
            return upper == times.begin() ? 0 : static_cast<size_t>(upper - times.begin() - 1);
        }

        [[nodiscard]] T_ G(size_t factor, double time) const { return gValues_[factor][PieceAt(gTimes_, time)]; }
        [[nodiscard]] T_ H(size_t factor, double time) const { return hValues_[factor][PieceAt(hTimes_, time)]; }

        [[nodiscard]] static Matrix_<> SingleRow(const Vector_<>& values) {
            Matrix_<> result(1, static_cast<int>(values.size()));
            for (size_t i = 0; i < values.size(); ++i)
                result(0, static_cast<int>(i)) = values[i];
            return result;
        }

        [[nodiscard]] static T_ Dot(const Vector_<T_>& lhs, const Vector_<T_>& rhs) {
            T_ result(0.0);
            for (size_t i = 0; i < lhs.size(); ++i)
                result += lhs[i] * rhs[i];
            return result;
        }

        [[nodiscard]] static T_ Quadratic(const Vector_<T_>& vector, const Matrix_<T_>& matrix) {
            T_ result(0.0);
            for (int i = 0; i < matrix.Rows(); ++i)
                for (int j = 0; j < matrix.Cols(); ++j)
                    result += vector[i] * matrix(i, j) * vector[j];
            return result;
        }

        // Empty when the factor Cholesky has a zero pivot: singular kernels keep working standalone.
        [[nodiscard]] static Matrix_<> TryLowerInverse(const Matrix_<>& lower) {
            for (int i = 0; i < lower.Rows(); ++i)
                if (!(lower(i, i) > 1e-14))
                    return {};
            return LowerInverse(lower);
        }

        [[nodiscard]] static Matrix_<> LowerInverse(const Matrix_<>& lower) {
            const int n = lower.Rows();
            Matrix_<> inverse(n, n, 0.0);
            for (int col = 0; col < n; ++col) {
                inverse(col, col) = 1.0 / lower(col, col);
                for (int row = col + 1; row < n; ++row) {
                    double value = 0.0;
                    for (int k = col; k < row; ++k)
                        value -= lower(row, k) * inverse(k, col);
                    inverse(row, col) = value / lower(row, row);
                }
            }
            return inverse;
        }

        [[nodiscard]] Vector_<> IntervalKnots(double from, double to) const {
            Vector_<> knots{from, to};
            for (const auto& time : gTimes_)
                if (from < time && time < to)
                    knots.push_back(time);
            for (const auto& time : hTimes_)
                if (from < time && time < to)
                    knots.push_back(time);
            std::sort(knots.begin(), knots.end());
            knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
            return knots;
        }

        [[nodiscard]] Matrix_<T_> StateVariance(double from, double to) const {
            REQUIRE(from <= to, "InvalidGSRInterval: state variance requires from <= to");
            const int n = static_cast<int>(NumFactors());
            Matrix_<T_> result(n, n, T_(0.0));
            const auto knots = IntervalKnots(from, to);
            for (size_t piece = 1; piece < knots.size(); ++piece)
                for (int i = 0; i < n; ++i)
                    for (int j = 0; j < n; ++j)
                        result(i, j) += G(i, knots[piece - 1]) * G(j, knots[piece - 1]) * correlations_(i, j) * (knots[piece] - knots[piece - 1]);
            return result;
        }

        [[nodiscard]] Vector_<T_> BondLoading(double from, double to) const {
            REQUIRE(from <= to, "InvalidGSRInterval: bond loading requires from <= to");
            Vector_<T_> result(NumFactors(), T_(0.0));
            const auto knots = IntervalKnots(from, to);
            for (size_t i = 1; i < knots.size(); ++i)
                for (size_t factor = 0; factor < NumFactors(); ++factor)
                    result[factor] += H(factor, knots[i - 1]) * (knots[i] - knots[i - 1]);
            return result;
        }

        [[nodiscard]] Vector_<T_> StateDiscountCovariance(double from, double to) const {
            REQUIRE(from <= to, "InvalidGSRInterval: covariance requires from <= to");
            const size_t n = NumFactors();
            Vector_<T_> result(n, T_(0.0));
            Vector_<T_> loading(n, T_(0.0));
            const auto knots = IntervalKnots(from, to);
            for (size_t piece = knots.size(); piece-- > 1;) {
                const double width = knots[piece] - knots[piece - 1];
                for (size_t i = 0; i < n; ++i)
                    for (size_t j = 0; j < n; ++j)
                        result[i] += G(i, knots[piece - 1]) * G(j, knots[piece - 1]) * correlations_(static_cast<int>(i), static_cast<int>(j)) *
                                     (width * loading[j] + 0.5 * width * width * H(j, knots[piece - 1]));
                for (size_t i = 0; i < n; ++i)
                    loading[i] += width * H(i, knots[piece - 1]);
            }
            return result;
        }

        [[nodiscard]] Vector_<T_> DiscountedStateMean(double time) const {
            auto result = StateDiscountCovariance(0.0, time);
            for (auto& value : result)
                value = -value;
            return result;
        }

        [[nodiscard]] Bond_ PrepareBond(double time, const Date_& maturity, const Matrix_<T_>& variance, const Vector_<T_>& mean, int basis) const {
            const double finalTime = Time(maturity);
            REQUIRE(finalTime >= time, "InvalidGSRObservation: bond maturity precedes observation");
            auto loading = BondLoading(time, finalTime);
            // Normalize the projected numerator with its full rate and spread covariance.
            if (basis >= 0)
                loading[basis] -= 1.;
            const T_ intercept = LogDF(finalTime) - LogDF(time) + Dot(loading, mean) - 0.5 * Quadratic(loading, variance);
            return {std::move(loading), intercept};
        }

        template <size_t N_, size_t Max_ = 3, class F_, class G_>
        static auto WithSmallFactorCount(size_t factors, const F_& fixed, const G_& general) {
            if (factors == N_)
                return fixed(std::integral_constant<size_t, N_>{});
            if constexpr (N_ < Max_)
                return WithSmallFactorCount<N_ + 1, Max_>(factors, fixed, general);
            else
                return general();
        }

        // Inputs stay alive until the local expression is converted to a Number_.
        template <size_t N_> struct LocalValue_ : Expression_<LocalValue_<N_>> {
            struct Input_ {
                const Number_* number_;
                double weight_;
            };
            static constexpr int numNumbers_ = N_;
            double value_;
            std::array<Input_, N_> inputs_;

            friend double Value(const LocalValue_& term) { return term.value_; }

#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
            void ValidateOperands(Tape_* tape, const char* operation) const {
                for (const auto& input : inputs_)
                    input.number_->ValidateOperands(tape, operation);
            }
#endif

            // Snapshot the pointers while writing through them to the shared edge arrays.
            template <size_t M_, size_t I_, size_t... J_>
            void Push(TapNode_ node, double adjoint, Tape_* tape, std::index_sequence<J_...>) const {
                (inputs_[J_].number_->template PushAdjoint<M_, I_ + J_>(node, adjoint * inputs_[J_].weight_, tape), ...);
            }

            template <size_t M_, size_t I_> void PushAdjoint(TapNode_& node, double adjoint, Tape_* tape) const {
                Push<M_, I_>(node, adjoint, tape, std::make_index_sequence<N_>{});
            }
        };

        template <size_t N_> [[nodiscard]] static T_ SmallBond(const Bond_& bond, const T_* state) {
            if constexpr (std::is_same_v<T_, Number_>) {
                double exponent = Value(bond.intercept_);
                for (size_t i = 0; i < N_; ++i)
                    exponent -= Value(bond.loading_[i]) * Value(state[i]);
                LocalValue_<1 + 2 * N_> result;
                result.value_ = std::exp(exponent);
                result.inputs_[0] = {&bond.intercept_, result.value_};
                for (size_t i = 0; i < N_; ++i) {
                    result.inputs_[1 + 2 * i] = {&bond.loading_[i], -result.value_ * Value(state[i])};
                    result.inputs_[2 + 2 * i] = {&state[i], -result.value_ * Value(bond.loading_[i])};
                }
                return Number_(result);
            } else
                return Dal::exp(Accumulate<N_>(bond.intercept_, [&](size_t i) { return -(bond.loading_[i] * state[i]); }));
        }

        // Round before accumulation so scalar AMC regressors match the JIT on FMA targets.
#if defined(__GNUC__) && __GNUC__ >= 12
        static double AmcProduct(double left, double right) { return __builtin_assoc_barrier(left * right); }
#elif defined(_MSC_VER)
        __declspec(noinline) static double AmcProduct(double left, double right) { return left * right; }
#else
        __attribute__((noinline)) static double AmcProduct(double left, double right) { return left * right; }
#endif

        template <bool Round_, class R_> static auto PathProduct(const T_& left, const R_& right) {
            if constexpr (Round_)
                return AmcProduct(left, right);
            else
                return left * right;
        }

        template <bool Round_ = false> [[nodiscard]] static T_ Bond(const Bond_& bond, const T_* state) {
            const auto general = [&]() -> T_ {
                T_ exponent = bond.intercept_;
                for (size_t i = 0; i < bond.loading_.size(); ++i)
                    exponent -= PathProduct<Round_>(bond.loading_[i], state[i]);
                return Dal::exp(exponent);
            };
            if constexpr (Round_)
                return general();
            else
                return WithSmallFactorCount<1, 4>(
                    bond.loading_.size(), [&](auto count) { return SmallBond<decltype(count)::value>(bond, state); }, general);
        }

        template <class F_>
        [[nodiscard]] LiborObservation_
        PrepareLibor(const Date_& start, const Date_& maturity, const String_& tenor, const DayBasis_& basis, const F_& prepareBond) const {
            const double accrual = basis(start, maturity, nullptr);
            REQUIRE(accrual > 0.0 && start < maturity, "InvalidGSRObservation: invalid Libor accrual");
            const size_t slot = GSRProjection::Slot(projectionTenors_, tenor);
            const auto& projection = Projection(slot);
            const T_ scale = Dal::exp(LogDF(Time(start), projection) - LogDF(Time(maturity), projection) - LogDF(start) + LogDF(maturity));
            int basisSlot = -1;
            if (slot && !basisSlots_.empty()) {
                const auto it = std::find(basisSlots_.begin(), basisSlots_.end(), slot);
                if (it != basisSlots_.end())
                    basisSlot = static_cast<int>(it - basisSlots_.begin());
            }
            return {prepareBond(start, basisSlot), prepareBond(maturity), scale, accrual};
        }

        [[nodiscard]] static T_ AddCoupon(const T_& previous, const FloatCoupon_& coupon, const T_& start, const T_& end, const T_& payment) {
            const auto& fixing = coupon.fixing_;
            if constexpr (std::is_same_v<T_, Number_>) {
                const double numerator = Value(fixing.scale_) * Value(start);
                const double amount = coupon.accrual_ * ((numerator / Value(end) - 1.0) / fixing.accrual_);
                const double rateWeight = Value(payment) * coupon.accrual_ * (1.0 / fixing.accrual_);
                const double numeratorWeight = rateWeight * (1.0 / Value(end));
                LocalValue_<5> result;
                result.value_ = Value(previous) + amount * Value(payment);
                result.inputs_[0] = {&previous, 1.0};
                result.inputs_[1] = {&fixing.scale_, numeratorWeight * Value(start)};
                result.inputs_[2] = {&start, numeratorWeight * Value(fixing.scale_)};
                result.inputs_[3] = {&end, rateWeight * (-numerator / Value(end) / Value(end))};
                result.inputs_[4] = {&payment, amount};
                return Number_(result);
            } else {
                const T_ libor = (fixing.scale_ * start / end - 1.0) / fixing.accrual_;
                return previous + coupon.accrual_ * libor * payment;
            }
        }

        template <class F_> [[nodiscard]] Observation_ PrepareObservation(const String_& name, const Date_& sampleDate, const F_& prepareBond) const {
            const Handle_<Index_> index(Index::Parse(name));
            const DateTime_ eventTime(sampleDate, 0.0);
            if (const auto* df = dynamic_cast<const Index::DF_*>(index.get())) {
                const Date_ start = df->StartDate(eventTime), maturity = df->Maturity(eventTime);
                REQUIRE(start >= sampleDate && maturity > start, "InvalidGSRObservation: invalid discount interval");
                return DiscountObservation_{prepareBond(start), prepareBond(maturity)};
            } else if (const auto* term = dynamic_cast<const Index::TermRate_*>(index.get())) {
                REQUIRE(term->start_ >= sampleDate, "InvalidGSRObservation: term accrual starts before observation");
                return PrepareLibor(term->start_, term->end_, TermRoute(term->index_), term->basis_, prepareBond);
            } else if (const auto* libor = dynamic_cast<const Index::Libor_*>(index.get())) {
                const Date_ start = libor->StartDate(eventTime);
                const Date_ maturity = Date::NominalMaturity(start, libor->tenor_.Period(), libor->ccy_);
                return PrepareLibor(start, maturity, libor->tenor_.Period().String(), Ccy::Conventions::LiborDayBasis()(libor->ccy_), prepareBond);
            } else if (const auto* swap = dynamic_cast<const Index::Swap_*>(index.get())) {
                const Date_ start = swap->StartDate(eventTime);
                const Date_ maturity = Date::ParseIncrement(swap->tenor_)->FwdFrom(start);
                const auto& fixedLeg = Ccy::Conventions::SwapFixedLeg()(swap->ccy_);
                const auto& floatLeg = Ccy::Conventions::SwapFloatLeg()(swap->ccy_);
                const auto floatIndex = Ccy::Conventions::SwapFloatIndex()(swap->ccy_);
                const auto fixedPeriods =
                    MakeSchedulePeriods(start, maturity, fixedLeg.paymentFrequency_, fixedLeg.accrualHolidays_, 0, Holidays::None(),
                                        fixedLeg.paymentLag_, fixedLeg.paymentHolidays_, DateGeneration_("Forward"), fixedLeg.businessDayConvention_,
                                        fixedLeg.paymentConvention_, fixedLeg.endOfMonth_);
                const auto floatPeriods =
                    MakeSchedulePeriods(start, maturity, floatLeg.paymentFrequency_, floatLeg.accrualHolidays_, 0, Holidays::None(),
                                        floatLeg.paymentLag_, floatLeg.paymentHolidays_, DateGeneration_("Forward"), floatLeg.businessDayConvention_,
                                        floatLeg.paymentConvention_, floatLeg.endOfMonth_);
                SwapObservation_ result;
                for (const auto& period : fixedPeriods)
                    result.fixed_.push_back({prepareBond(period.paymentDate_),
                                             fixedLeg.dayBasis_(period.accrualStart_, period.accrualEnd_, period.dayCountContext_.get())});
                for (const auto& period : floatPeriods)
                    result.floating_.push_back({PrepareLibor(period.accrualStart_, period.accrualEnd_, floatIndex.Period().String(),
                                                             Ccy::Conventions::LiborDayBasis()(swap->ccy_), prepareBond),
                                                prepareBond(period.paymentDate_),
                                                floatLeg.dayBasis_(period.accrualStart_, period.accrualEnd_, period.dayCountContext_.get())});
                return result;
            } else
                THROW("UnsupportedGSRObservation: " + name);
        }

        void SetParameterPointers() {
            parameters_.clear();
            parameterLabels_.clear();
            const auto add = [&](T_* value, const String_& label) {
                parameters_.push_back(value);
                parameterLabels_.push_back(label);
            };
            for (size_t i = 1; i < discountLogDF_.size(); ++i)
                add(&discountLogDF_[i], "logdf:OIS:" + Date::ToString(nodeDates_[i]));
            for (size_t row = 0; row < projectionLogDF_.size(); ++row)
                for (size_t i = 1; i < projectionLogDF_[row].size(); ++i)
                    add(&projectionLogDF_[row][i], "logdf:" + projectionTenors_[row] + ":" + Date::ToString(nodeDates_[i]));
            const auto addPieces = [&](Vector_<Vector_<T_>>* values, const Vector_<>& times, const String_& prefix, bool isH) {
                for (size_t factor = 0; factor < values->size(); ++factor) {
                    if (isH && IsBasisFactor(factor))
                        continue;
                    for (size_t i = 0; i < times.size(); ++i)
                        add(&(*values)[factor][i],
                            prefix + (legacy_ ? String_() : factorNames_[factor] + ":") +
                                Date::ToString(evaluationDate_.AddDays(static_cast<int>(std::llround(times[i] * DAYS_PER_YEAR)))));
                }
            };
            addPieces(&gValues_, gTimes_, "g:", false);
            addPieces(&hValues_, hTimes_, "H:", true);
        }

        [[nodiscard]] static double DifferenceOfProducts(double a, double b, double c, double d) {
            const double product = c * d;
            return std::fma(a, b, -product) - std::fma(c, d, -product);
        }

        struct ProjectionReference_ {
            double scaleA_, scaleB_, a_, b_, ratio_;
            size_t segment_;
        };

        struct ProjectionSegment_ {
            T_ a_, b_, centered_;
            double width_;
            size_t gPiece_;
        };

        struct ProjectionRow_ {
            Vector_<ProjectionSegment_> segments_;
            T_ ratio_, amplitude_ = T_(1.0);
        };

        [[nodiscard]] ProjectionReference_ TwoFactorProjectionReference(const Vector_<>& knots) const {
            std::array<double, 2> largest{};
            size_t reference = 0;
            for (size_t k = 0; k + 1 < knots.size(); ++k) {
                const size_t piece = PieceAt(gTimes_, knots[k]);
                if (Value(gValues_[0][piece]) > largest[0]) {
                    largest[0] = Value(gValues_[0][piece]);
                    reference = k;
                }
                largest[1] = std::max(largest[1], Value(gValues_[1][piece]));
            }
            const auto scale = [](double largest) { return largest > 0.0 ? std::scalbn(1.0, std::ilogb(largest)) : 1.0; };
            const double scaleA = scale(largest[0]), scaleB = scale(largest[1]);
            const size_t piece = PieceAt(gTimes_, knots[reference]);
            const double aRef = Value(gValues_[0][piece]) / scaleA;
            const double bRef = Value(gValues_[1][piece]) / scaleB;
            return {scaleA, scaleB, aRef, bRef, aRef > 0.0 ? bRef / aRef : 0.0, reference};
        }

        [[nodiscard]] static T_ EndpointDirection(const ProjectionSegment_& segment,
                                                  const ProjectionSegment_& anchor,
                                                  const ProjectionSegment_& pivot,
                                                  const T_& determinant) {
            if (segment.gPiece_ == anchor.gPiece_)
                return T_(0.0);
            if (segment.gPiece_ == pivot.gPiece_)
                return T_(1.0);

            const double a = Value(segment.a_), b = Value(segment.b_);
            const double anchorA = Value(anchor.a_), anchorB = Value(anchor.b_);
            const double pivotA = Value(pivot.a_), pivotB = Value(pivot.b_);
            const double ratio = DifferenceOfProducts(anchorA, b, a, anchorB) / Value(determinant);
            const double cofactor = DifferenceOfProducts(a, pivotB, pivotA, b) / Value(determinant);
            const T_ deltaA = (segment.a_ - a) - ratio * (pivot.a_ - pivotA);
            const T_ deltaB = (segment.b_ - b) - ratio * (pivot.b_ - pivotB);
            // Expand around the base point so the anchor adjoints use a compensated determinant.
            const T_ anchorDelta = anchorB * (anchor.a_ - anchorA) - anchorA * (anchor.b_ - anchorB);
            return ratio + (anchor.a_ * deltaB - anchor.b_ * deltaA + cofactor * anchorDelta) / determinant;
        }

        static void NormalizeEndpointResidual(size_t reference, ProjectionRow_* row) {
            const auto& anchor = row->segments_[reference];
            const double a = Value(anchor.a_), b = Value(anchor.b_);
            if (a == 0.0)
                return;
            const auto pivot = std::max_element(row->segments_.begin(), row->segments_.end(), [](const auto& lhs, const auto& rhs) {
                return std::abs(Value(lhs.centered_)) < std::abs(Value(rhs.centered_));
            });
            if (Value(pivot->centered_) == 0.0)
                return;

            const double pivotA = Value(pivot->a_), pivotB = Value(pivot->b_);
            const T_ determinant = DifferenceOfProducts(a, pivotB, pivotA, b) + (anchor.a_ - a) * pivot->b_ - (anchor.b_ - b) * pivot->a_ +
                                   a * (pivot->b_ - pivotB) - b * (pivot->a_ - pivotA);
            row->ratio_ = anchor.b_ / anchor.a_;
            row->amplitude_ = determinant / anchor.a_;
            // The signed amplitude changes the pivot size but cancels from the unit discount direction.
            for (auto& segment : row->segments_)
                segment.centered_ = EndpointDirection(segment, anchor, *pivot, determinant);
        }

        [[nodiscard]] ProjectionRow_ TwoFactorProjectionRow(const Vector_<>& knots, const ProjectionReference_& reference, bool endpoint) const {
            const auto [scaleA, scaleB, aRef, bRef, ratio, anchor] = reference;
            ProjectionRow_ row{{}, T_(ratio)};
            row.segments_.reserve(knots.size() - 1);
            for (size_t k = 0; k + 1 < knots.size(); ++k) {
                const size_t piece = PieceAt(gTimes_, knots[k]);
                const T_ a = gValues_[0][piece] / scaleA, b = gValues_[1][piece] / scaleB;
                const double a0 = Value(a), b0 = Value(b);
                // Center before projecting so proportional segments have a zero residual, even in a short step.
                const double center = aRef > 0.0 ? DifferenceOfProducts(b0, aRef, a0, bRef) / aRef : b0;
                const T_ centered = center + (b - b0) - ratio * (a - a0);
                row.segments_.push_back({a, b, centered, knots[k + 1] - knots[k], piece});
            }
            if (endpoint)
                NormalizeEndpointResidual(anchor, &row);
            return row;
        }

        struct DiscountProjection_ {
            T_ residualSq_ = T_(0.0), first_ = T_(0.0), residual_ = T_(0.0);
        };

        [[nodiscard]] DiscountProjection_ ProjectTwoFactorDiscount(const Vector_<>& knots,
                                                                   const ProjectionRow_& row,
                                                                   const T_& projection,
                                                                   double first,
                                                                   double common,
                                                                   double independent,
                                                                   double scaleB) const {
            std::array<T_, 2> loading{T_(0.0), T_(0.0)};
            DiscountProjection_ result;
            for (size_t k = row.segments_.size(); k-- > 0;) {
                const auto& [a, b, centered, width, piece] = row.segments_[k];
                const T_ h0 = H(0, knots[k]), h1 = H(1, knots[k]);
                const T_ mid0 = loading[0] + (0.5 * width) * h0, mid1 = loading[1] + (0.5 * width) * h1;
                const T_ shared = common * (centered - projection * a), separate = independent * b;
                const T_ discountShared = first * a * mid0 + (common * scaleB) * b * mid1;
                const T_ discountSeparate = scaleB * separate * mid1;
                result.residualSq_ += width * (shared * shared + separate * separate);
                result.first_ += width * a * discountShared;
                result.residual_ += width * (shared * discountShared + separate * discountSeparate);
                loading[0] += width * h0;
                loading[1] += width * h1;
            }
            return result;
        }

        void ComputeTwoFactorProjection(double previous, double current, Step_* step) const {
            const auto knots = IntervalKnots(previous, current);
            const auto reference = TwoFactorProjectionReference(knots);
            const double driverA = factorLower_(0, 0), common = factorLower_(1, 0);
            const double covariance = correlations_(1, 0);
            const double determinant = DifferenceOfProducts(correlations_(0, 0), correlations_(1, 1), covariance, covariance);
            const double independent = std::sqrt(std::max(0.0, determinant)) / driverA;
            const auto row = TwoFactorProjectionRow(knots, reference, independent == 0.0);
            // At endpoint correlation with two g buckets the normalized slope direction uses only fixed 0/1 coordinates.
            step->checkDiscountDirectionCondition_ = independent > 0.0 || row.segments_.back().gPiece_ - row.segments_.front().gPiece_ > 1;
            T_ normSq(0.0), cross(0.0);
            for (const auto& segment : row.segments_) {
                normSq += segment.width_ * segment.a_ * segment.a_;
                cross += segment.width_ * segment.a_ * segment.centered_;
            }
            const bool hasFirst = Value(normSq) > 0.0;
            const T_ firstNorm = hasFirst ? T_(Dal::sqrt(normSq)) : T_(0.0);
            const T_ projection = hasFirst ? T_(cross / normSq) : T_(0.0);
            const double first = driverA * reference.scaleA_, scaleB = reference.scaleB_;
            const auto discount = ProjectTwoFactorDiscount(knots, row, projection, first, common, independent, scaleB);
            step->lower_ = Matrix_<T_>(2, 2, T_(0.0));
            step->lower_(0, 0) = first * firstNorm;
            step->lower_(1, 0) = (common * scaleB) * (row.ratio_ + row.amplitude_ * projection) * firstNorm;
            if (hasFirst)
                step->discountNormals_[0] = discount.first_ / firstNorm;
            if (Value(discount.residualSq_) > 0.0) {
                const T_ residualNorm = Dal::sqrt(discount.residualSq_);
                const double sign = Value(row.amplitude_) < 0.0 ? -1.0 : 1.0;
                step->lower_(1, 1) = (scaleB * sign) * row.amplitude_ * residualNorm;
                step->discountNormals_[1] = sign * discount.residual_ / residualNorm;
            } else {
                REQUIRE(Value(discount.residual_) == 0.0, "InvalidCovariance: inconsistent null discount pivot");
            }
        }

        void ComputeStep(double previous, double current, Step_* step) const {
            step->discountNormals_ = Vector_<T_>(NumFactors(), T_(0.0));
            if (NumFactors() == 2)
                ComputeTwoFactorProjection(previous, current, step);
            else {
                const auto covariance = StateDiscountCovariance(previous, current);
                step->lower_ = CovarianceFactor(StateVariance(previous, current));
                for (size_t i = 0; i < NumFactors(); ++i) {
                    T_ residual = covariance[i];
                    for (size_t j = 0; j < i; ++j)
                        residual -= step->lower_(static_cast<int>(i), static_cast<int>(j)) * step->discountNormals_[j];
                    const T_ diagonal = step->lower_(static_cast<int>(i), static_cast<int>(i));
                    if (Value(diagonal) > 0.0)
                        step->discountNormals_[i] = residual / diagonal;
                }
            }
            step->loading_ = BondLoading(previous, current);
            step->a_ = LogDF(current) - LogDF(previous);
            step->a_ += Dot(step->loading_, DiscountedStateMean(previous));
            step->a_ -= 0.5 * Quadratic(step->loading_, StateVariance(0.0, previous));
            step->a_ -= 0.5 * Dot(step->discountNormals_, step->discountNormals_);
            step->advances_ = true;
        }

        void PrepareHybridStep(double from, double to, Step_* step) const {
            REQUIRE(IntervalKnots(from, to).size() == 2, "InvalidGSRTimeline: hybrid grid must include all rate knots");
            const double dt = to - from;
            step->hybridStateVol_.Resize(NumFactors());
            step->hybridNormals_.Resize(NumFactors());
            for (size_t i = 0; i < NumFactors(); ++i) {
                step->hybridStateVol_[i] = G(i, from) * std::sqrt(dt);
                step->hybridNormals_[i] = 0.5 * step->loading_[i] * step->hybridStateVol_[i];
            }
            T_ variance(0.0);
            for (size_t i = 0; i < NumFactors(); ++i)
                for (size_t j = 0; j < NumFactors(); ++j)
                    variance += step->hybridNormals_[i] * correlations_(static_cast<int>(i), static_cast<int>(j)) * step->hybridNormals_[j];
            // The residual bridge variance is one third of the endpoint projection's variance.
            step->hybridBridgeVol_ = Value(variance) > 0.0 ? Dal::sqrt(variance / 3.0) : T_(0.0);
            step->hybridDrift_ = LogDF(from) - LogDF(to) - Dot(step->loading_, DiscountedStateMean(from)) +
                                 0.5 * Quadratic(step->loading_, StateVariance(0.0, from)) + (2.0 / 3.0) * variance;
        }

        template <bool Round_ = false>
        void AdvancePathGeneral(const Step_& step, const double* gaussian, T_* state, T_* logNumeraire) const {
            T_ logDiscount = step.a_;
            for (size_t i = 0; i < NumFactors(); ++i)
                logDiscount -= PathProduct<Round_>(step.loading_[i], state[i]) + PathProduct<Round_>(step.discountNormals_[i], gaussian[i]);
            *logNumeraire -= logDiscount;
            for (size_t i = 0; i < NumFactors(); ++i)
                for (size_t j = 0; j <= i; ++j)
                    state[i] += PathProduct<Round_>(step.lower_(static_cast<int>(i), static_cast<int>(j)), gaussian[j]);
        }

        template <size_t I_> static void AdvanceFactor(const Step_& step, const double* gaussian, T_* state) {
            state[I_] = Accumulate<I_ + 1>(state[I_], [&](size_t j) { return step.lower_(static_cast<int>(I_), static_cast<int>(j)) * gaussian[j]; });
        }

        template <size_t... I_> static void AdvanceFactors(const Step_& step, const double* gaussian, T_* state, std::index_sequence<I_...>) {
            (AdvanceFactor<I_>(step, gaussian, state), ...);
        }

        template <size_t N_> static void AdvanceNumeraire(const Step_& step, const double* gaussian, const T_* state, T_* logNumeraire) {
            if constexpr (std::is_same_v<T_, Number_>) {
                LocalValue_<2 + 3 * N_> result;
                result.inputs_[0] = {logNumeraire, 1.};
                result.inputs_[1] = {&step.a_, -1.};
                double discount = Value(step.a_);
                for (size_t i = 0; i < N_; ++i) {
                    const double loading = Value(step.loading_[i]);
                    const double factor = Value(state[i]);
                    // Match the expression's unary minus even at signed zero.
                    discount += 0. - (loading * factor + Value(step.discountNormals_[i]) * gaussian[i]);
                    result.inputs_[2 + 3 * i] = {&step.loading_[i], factor};
                    result.inputs_[3 + 3 * i] = {&state[i], loading};
                    result.inputs_[4 + 3 * i] = {&step.discountNormals_[i], gaussian[i]};
                }
                result.value_ = Value(*logNumeraire) - discount;
                *logNumeraire = Number_(result);
            } else
                *logNumeraire -= Accumulate<N_>(
                    step.a_, [&](size_t i) { return -(step.loading_[i] * state[i] + step.discountNormals_[i] * gaussian[i]); });
        }

        void AdvancePath(const Step_& step, const double* gaussian, T_* state, T_* logNumeraire) const {
            WithSmallFactorCount<1, 4>(
                NumFactors(),
                [&](auto count) {
                    AdvanceNumeraire<decltype(count)::value>(step, gaussian, state, logNumeraire);
                    AdvanceFactors(step, gaussian, state, std::make_index_sequence<decltype(count)::value>{});
                },
                [&] { AdvancePathGeneral(step, gaussian, state, logNumeraire); });
        }

        [[nodiscard]] T_ BondHJM(const Bond_& bond, const T_* state, const T_* covariance) const {
            T_ exponent = bond.intercept_;
            for (size_t i = 0; i < bond.loading_.size(); ++i)
                exponent -= bond.loading_[i] * state[i];
            const size_t n = NumFactors();
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j < n; ++j)
                    exponent -= 0.5 * covariance[i * n + j] * bond.loading_[i] * bond.loading_[j];
            return Dal::exp(exponent);
        }

        template <class F_> [[nodiscard]] static T_ Observe(const Observation_& request, const F_& price) {
            return std::visit(
                [&](const auto& observation) -> T_ {
                    using O_ = std::decay_t<decltype(observation)>;
                    if constexpr (std::is_same_v<O_, DiscountObservation_>)
                        return price(observation.end_) / price(observation.start_);
                    else if constexpr (std::is_same_v<O_, LiborObservation_>)
                        return (observation.scale_ * price(observation.start_) / price(observation.end_) - 1.0) / observation.accrual_;
                    else {
                        T_ annuity(0.0), floating(0.0);
                        const auto fixedAmount = [&](size_t i) {
                            const auto& coupon = observation.fixed_[i];
                            return coupon.accrual_ * price(coupon.payment_);
                        };
                        size_t first = 0;
                        if constexpr (std::is_same_v<T_, Number_>) {
                            constexpr size_t BLOCK = 4;
                            for (; observation.fixed_.size() - first >= BLOCK; first += BLOCK)
                                annuity = Accumulate<BLOCK>(annuity, [&](size_t i) { return fixedAmount(first + i); });
                        }
                        for (; first < observation.fixed_.size(); ++first)
                            annuity += fixedAmount(first);
                        REQUIRE(Value(annuity) > 0.0, "InvalidGSRObservation: non-positive swap annuity");
                        for (const auto& coupon : observation.floating_)
                            floating = AddCoupon(floating, coupon, price(coupon.fixing_.start_), price(coupon.fixing_.end_), price(coupon.payment_));
                        return floating / annuity;
                    }
                },
                request);
        }

        template <class F_> void WriteObservations(size_t sample, const F_& price, Sample_<T_>* output) const {
            for (size_t slot = 0; slot < observations_[sample].size(); ++slot)
                output->observations_[slot] = Observe(observations_[sample][slot], price);
            for (size_t slot = 0; slot < discountBonds_[sample].size(); ++slot)
                output->discounts_[slot] = price(discountBonds_[sample][slot]);
        }

        void ValidateHybridBatchOutputs(size_t sample, const Vector_<std::pair<size_t, size_t>>& slots, const Sample_<T_>* output) const {
            REQUIRE(output && output->discounts_.size() == discountBonds_[sample].size(),
                    "InvalidGSRObservation: batch discount dimensions do not match");
            for (const auto& slot : slots)
                REQUIRE(slot.first < observations_[sample].size() && slot.second < output->observations_.size(),
                        "InvalidGSRObservation: batch observation slot is outside its prepared or output range");
        }

        template <bool HJM_> [[nodiscard]] T_ BatchBond(const Bond_& bond, const T_* factors) const {
            if constexpr (HJM_)
                return BondHJM(bond, factors, factors + NumFactors());
            else
                return Bond(bond, factors);
        }

        template <bool HJM_>
        bool FillHybridObservationBatchImpl(size_t sample,
                                            const Vector_<std::pair<size_t, size_t>>& slots,
                                            const Vector_<T_>& state,
                                            size_t stateOffset,
                                            Sample_<T_>* output,
                                            size_t scratchPrefix) const {
            if (!UsesHybridObservationBatch(sample))
                return false;
            ValidateHybridBatchOutputs(sample, slots, output);
            const size_t dimension = HJM_ ? NumFactors() * (NumFactors() + 1) : NumFactors();
            REQUIRE(stateOffset <= state.size() && dimension <= state.size() - stateOffset,
                    "InvalidGSRObservation: batch rate state exceeds its vector");
            auto& prices = output->modelScratch_;
            REQUIRE(scratchPrefix <= prices.size(), "InvalidGSRObservation: scratch prefix exceeds its vector");
            REQUIRE(&prices != &state || scratchPrefix >= stateOffset + dimension, "InvalidGSRObservation: scratch prefix overlaps the rate state");
            prices.erase(prices.begin() + scratchPrefix, prices.end());
            prices.reserve(scratchPrefix + bonds_[sample].size());
            // Reserve before obtaining the state pointer: the first Hybrid sample shares this vector.
            const T_* factors = &state[stateOffset];
            for (const auto& bond : bonds_[sample])
                prices.push_back(BatchBond<HJM_>(bond, factors));
            const auto price = [&](const Bond_& bond) -> const T_& { return prices[scratchPrefix + bond.index_]; };
            for (const auto& slot : slots)
                output->observations_[slot.second] = Observe(observations_[sample][slot.first], price);
            for (size_t slot = 0; slot < discountBonds_[sample].size(); ++slot)
                output->discounts_[slot] = price(discountBonds_[sample][slot]);
            return true;
        }

        template <bool Round_, class F_>
        void GeneratePathWithState(const Vector_<>& gaussian, Scenario_<T_>* path, T_* state, size_t statePrefix, const F_& observe) const {
            T_ logNumeraire(0.0);
            const T_ zeroSpot(0.0);
            size_t gaussianSlot = 0;
            for (size_t i = 0; i < productTimeLine_.size(); ++i) {
                const auto& step = steps_[i];
                if (step.advances_) {
                    if constexpr (Round_)
                        AdvancePathGeneral<true>(step, &gaussian[gaussianSlot], state, &logNumeraire);
                    else
                        AdvancePath(step, &gaussian[gaussianSlot], state, &logNumeraire);
                    gaussianSlot += NumFactors();
                }
                observe(i, state);
                auto& sample = (*path)[i];
                sample.spot_ = zeroSpot;
                sample.numeraire_ = Dal::exp(logNumeraire);
                if (reuseBonds_[i]) {
                    auto& prices = sample.modelScratch_;
                    const size_t prefix = i == 0 ? statePrefix : 0;
                    prices.Resize(prefix + bonds_[i].size());
                    for (const auto& bond : bonds_[i])
                        prices[prefix + bond.index_] = Bond<Round_>(bond, state);
                    WriteObservations(i, [&](const Bond_& bond) -> const T_& { return prices[prefix + bond.index_]; }, &sample);
                } else
                    WriteObservations(i, [&](const Bond_& bond) { return Bond<Round_>(bond, state); }, &sample);
            }
        }

        GSR_(const GSRCurveData_& curve,
             const Vector_<String_>& factorNames,
             const Vector_<Date_>& gDates,
             const Matrix_<>& gValues,
             const Vector_<Date_>& hDates,
             const Matrix_<>& hValues,
             const Matrix_<>& correlations,
             bool legacy)
            : evaluationDate_(curve.evaluationDate_), currency_(curve.currency_), nodeDates_(curve.nodeDates_),
              projectionTenors_(curve.projectionTenors_), factorNames_(factorNames), correlations_(correlations), legacy_(legacy) {
            factorLower_ = CovarianceFactor(correlations_);
            factorLowerInverse_ = TryLowerInverse(factorLower_);
            Vector_<> curveTimes;
            for (const auto& date : nodeDates_)
                curveTimes.push_back((date - evaluationDate_) / DAYS_PER_YEAR);
            interpolation_ = std::make_shared<LogDfInterpolation_>(curveTimes, LogDfScheme_("LOG_LINEAR"));
            for (const double value : curve.discountLogDF_)
                discountLogDF_.push_back(T_(value));
            for (size_t row = 0; row < projectionTenors_.size(); ++row) {
                Vector_<T_> values;
                for (size_t col = 0; col < nodeDates_.size(); ++col)
                    values.push_back(T_(curve.projectionLogDF_(static_cast<int>(row), static_cast<int>(col))));
                projectionLogDF_.push_back(std::move(values));
            }
            const auto loadPieces = [&](const Vector_<Date_>& dates, const Matrix_<>& values, Vector_<>* times, Vector_<Vector_<T_>>* pieces) {
                for (const auto& date : dates)
                    times->push_back((date - evaluationDate_) / DAYS_PER_YEAR);
                for (int row = 0; row < values.Rows(); ++row) {
                    Vector_<T_> factor;
                    for (int col = 0; col < values.Cols(); ++col)
                        factor.push_back(T_(values(row, col)));
                    pieces->push_back(std::move(factor));
                }
            };
            loadPieces(gDates, gValues, &gTimes_, &gValues_);
            loadPieces(hDates, hValues, &hTimes_, &hValues_);
            SetParameterPointers();
        }

    public:
        GSR_(const GSR_& other) { *this = other; }
        GSR_& operator=(const GSR_& other) {
            if (this != &other) {
                evaluationDate_ = other.evaluationDate_;
                currency_ = other.currency_;
                nodeDates_ = other.nodeDates_;
                projectionTenors_ = other.projectionTenors_;
                interpolation_ = other.interpolation_;
                discountLogDF_ = other.discountLogDF_;
                projectionLogDF_ = other.projectionLogDF_;
                gTimes_ = other.gTimes_;
                hTimes_ = other.hTimes_;
                factorNames_ = other.factorNames_;
                basisSlots_ = other.basisSlots_;
                correlations_ = other.correlations_;
                factorLower_ = other.factorLower_;
                factorLowerInverse_ = other.factorLowerInverse_;
                gValues_ = other.gValues_;
                hValues_ = other.hValues_;
                legacy_ = other.legacy_;
                productTimeLine_ = other.productTimeLine_;
                steps_ = other.steps_;
                observations_ = other.observations_;
                bonds_ = other.bonds_;
                discountBonds_ = other.discountBonds_;
                reuseBonds_ = other.reuseBonds_;
                SetParameterPointers();
            }
            return *this;
        }
        explicit GSR_(const GSRModelData_& data)
            : GSR_(*data.curve_,
                   {""},
                   data.vol_->gKnotDates_,
                   SingleRow(data.vol_->gValues_),
                   data.vol_->hKnotDates_,
                   SingleRow(data.vol_->hValues_),
                   Matrix_<>(1, 1, 1.0),
                   true) {}
        explicit GSR_(const MultiFactorGSRModelData_& data)
            : GSR_(*data.curve_,
                   data.vol_->factorNames_,
                   data.vol_->gKnotDates_,
                   data.vol_->gValues_,
                   data.vol_->hKnotDates_,
                   data.vol_->hValues_,
                   data.vol_->correlations_,
                   false) {}
        explicit GSR_(const GSRBasisModelData_& data) : GSR_(*data.gaussian_) {
            basisSlots_.Resize(factorNames_.size());
            for (size_t i = 0; i < data.tenors_.size(); ++i) {
                const auto factor = std::find(factorNames_.begin(), factorNames_.end(), data.basisFactors_[i]);
                REQUIRE(factor != factorNames_.end(), "Missing GSR basis factor");
                basisSlots_[factor - factorNames_.begin()] = GSRProjection::Slot(projectionTenors_, data.tenors_[i]);
            }
            SetParameterPointers();
        }

        [[nodiscard]] T_ InitialLogDiscount(double time) const { return LogDF(time); }
        [[nodiscard]] T_ InitialLogProjection(double time, const String_& tenor) const {
            return LogDF(time, Projection(GSRProjection::Slot(projectionTenors_, tenor)));
        }
        [[nodiscard]] Matrix_<T_> GaussianVariance(double time) const { return StateVariance(0.0, time); }
        [[nodiscard]] Vector_<T_> GaussianBondLoading(double expiry, double maturity) const { return BondLoading(expiry, maturity); }
        [[nodiscard]] Vector_<T_> FactorVolatilities(double time) const {
            Vector_<T_> values;
            for (size_t i = 0; i < NumFactors(); ++i)
                values.push_back(G(i, time));
            return values;
        }
        [[nodiscard]] Vector_<T_> ShortRateLoadings(double time) const {
            Vector_<T_> values;
            for (size_t i = 0; i < NumFactors(); ++i)
                values.push_back(H(i, time));
            return values;
        }
        [[nodiscard]] Vector_<> RateKnots(double end) const { return IntervalKnots(0.0, end); }
        [[nodiscard]] T_ ObserveHJM(size_t sample, size_t slot, const Vector_<T_>& state, const Matrix_<T_>& covariance) const {
            REQUIRE(sample < observations_.size() && slot < observations_[sample].size() && state.size() == NumFactors() &&
                        covariance.Rows() == static_cast<int>(NumFactors()) && covariance.Cols() == static_cast<int>(NumFactors()),
                    "InvalidGSRObservation: HJM sample, state or covariance dimensions do not match");
            return ObserveHJMFlat(sample, slot, &state[0], &covariance(0, 0));
        }
        [[nodiscard]] T_ ObserveHJMFlat(size_t sample, size_t slot, const T_* state, const T_* covariance) const {
            REQUIRE(sample < observations_.size() && slot < observations_[sample].size(),
                    "InvalidGSRObservation: HJM sample, state or covariance dimensions do not match");
            return Observe(observations_[sample][slot], [&](const Bond_& bond) { return BondHJM(bond, state, covariance); });
        }
        bool FillHJMObservations(size_t sample, const Vector_<T_>& state, const Matrix_<T_>& covariance, Sample_<T_>* output) const {
            if (!UsesHybridObservationBatch(sample))
                return false;
            REQUIRE(state.size() == NumFactors() && covariance.Rows() == static_cast<int>(NumFactors()) &&
                        covariance.Cols() == static_cast<int>(NumFactors()),
                    "InvalidGSRObservation: HJM state or covariance dimensions do not match");
            REQUIRE(output && output->observations_.size() == observations_[sample].size() &&
                        output->discounts_.size() == discountBonds_[sample].size(),
                    "InvalidGSRObservation: HJM output dimensions do not match");
            auto& prices = output->modelScratch_;
            REQUIRE(&prices != &state, "InvalidGSRObservation: standalone HJM scratch aliases the factor state");
            prices.clear();
            prices.reserve(bonds_[sample].size());
            for (const auto& bond : bonds_[sample])
                prices.push_back(BondHJM(bond, &state[0], &covariance(0, 0)));
            WriteObservations(sample, [&](const Bond_& bond) -> const T_& { return prices[bond.index_]; }, output);
            return true;
        }
        void ResetAnchorsForRecording() {
            if constexpr (!std::is_same_v<T_, double>) {
                discountLogDF_[0] = T_(0.0);
                for (auto& projection : projectionLogDF_)
                    projection[0] = T_(0.0);
                for (size_t factor = 0; factor < basisSlots_.size(); ++factor)
                    if (basisSlots_[factor])
                        std::fill(hValues_[factor].begin(), hValues_[factor].end(), T_(0.));
            }
        }
        [[nodiscard]] const Matrix_<>& FactorCorrelations() const { return correlations_; }
        [[nodiscard]] bool HybridFactorsInvertible() const {
            return NumFactors() == 1 || factorLowerInverse_.Rows() == static_cast<int>(NumFactors());
        }
        void InitHybrid(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions) {
            REQUIRE(basisSlots_.empty(), "InvalidGSRBasis: hybrid stepping does not support tenor basis");
            InitObservations(timeline, definitions, true, !std::is_same_v<T_, Jit::RecordNumber_>);
            double previous = 0.0;
            for (size_t i = 0; i < timeline.size(); ++i) {
                if (timeline[i] > previous)
                    PrepareHybridStep(previous, timeline[i], &steps_[i]);
                previous = timeline[i];
            }
        }
        template <class Factor_ = double>
        void AdvanceHybrid(size_t sample, const Vector_<Factor_>& factors, const Vector_<size_t>& factorSlots, T_* state, T_* logNumeraire) const {
            REQUIRE(sample < steps_.size() && steps_[sample].advances_, "InvalidGSRPath: hybrid step was not prepared");
            REQUIRE(factorSlots.size() == NumFactors() + 1 && factors.size() >= NumFactors() + 1, "InvalidGSRPath: hybrid factor layout mismatch");
            const Step_& step = steps_[sample];
            REQUIRE(step.hybridStateVol_.size() == NumFactors(), "InvalidGSRPath: call InitHybrid before hybrid stepping");
            WithSmallFactorCount<1>(
                NumFactors(),
                [&](auto count) {
                    *logNumeraire +=
                        Accumulate<decltype(count)::value>(step.hybridDrift_ + step.hybridBridgeVol_ * factors[factorSlots.back()], [&](size_t i) {
                            return step.loading_[i] * state[i] + step.hybridNormals_[i] * factors[factorSlots[i]];
                        });
                },
                [&] {
                    T_ increment = step.hybridDrift_ + step.hybridBridgeVol_ * factors[factorSlots.back()];
                    for (size_t i = 0; i < NumFactors(); ++i)
                        increment += step.loading_[i] * state[i] + step.hybridNormals_[i] * factors[factorSlots[i]];
                    *logNumeraire += increment;
                });
            for (size_t i = 0; i < NumFactors(); ++i)
                state[i] += step.hybridStateVol_[i] * factors[factorSlots[i]];
        }
        [[nodiscard]] T_ ObserveHybrid(size_t sample, size_t slot, const T_* state) const {
            REQUIRE(sample < observations_.size() && slot < observations_[sample].size(),
                    "InvalidGSRObservation: hybrid observation was not prepared");
            return Observe(observations_[sample][slot], [&](const Bond_& bond) { return Bond(bond, state); });
        }
        //  Fill one hybrid sample's discount factors from its prepared bonds
        void ObserveHybridDiscounts(size_t sample, const T_* state, Vector_<T_>* discounts) const {
            REQUIRE(sample < discountBonds_.size() && discounts->size() == discountBonds_[sample].size(),
                    "InvalidGSRObservation: discount sample or dimensions do not match");
            for (size_t k = 0; k < discounts->size(); ++k)
                (*discounts)[k] = Bond(discountBonds_[sample][k], state);
        }

        [[nodiscard]] bool UsesHybridObservationBatch(size_t sample) const {
            REQUIRE(sample < reuseBonds_.size(), "InvalidGSRObservation: batch sample was not prepared");
            return reuseBonds_[sample];
        }

        bool FillHybridObservationBatch(size_t sample,
                                        const Vector_<std::pair<size_t, size_t>>& slots,
                                        const Vector_<T_>& state,
                                        size_t stateOffset,
                                        Sample_<T_>* output,
                                        size_t scratchPrefix) const {
            return FillHybridObservationBatchImpl<false>(sample, slots, state, stateOffset, output, scratchPrefix);
        }

        bool FillHybridHJMObservationBatch(size_t sample,
                                           const Vector_<std::pair<size_t, size_t>>& slots,
                                           const Vector_<T_>& state,
                                           size_t stateOffset,
                                           Sample_<T_>* output,
                                           size_t scratchPrefix) const {
            return FillHybridObservationBatchImpl<true>(sample, slots, state, stateOffset, output, scratchPrefix);
        }

        [[nodiscard]] size_t NumAssets() const override { return 0; }
        [[nodiscard]] size_t NumFactors() const override { return factorNames_.size(); }
        [[nodiscard]] const String_& Currency() const { return currency_; }
        [[nodiscard]] bool SupportsBrownianBridge() const override { return true; }
        [[nodiscard]] std::optional<Date_> EvaluationDate() const override { return evaluationDate_; }
        [[nodiscard]] bool SupportsDiscountFactors() const override { return true; }
        [[nodiscard]] size_t MaxObservedIndices() const override { return std::numeric_limits<size_t>::max(); }
        [[nodiscard]] size_t MaxOutputSlotsPerSample() const override { return std::numeric_limits<size_t>::max(); }
        [[nodiscard]] bool NumeraireIsDeterministic() const override {
            for (size_t i = 0; i < gValues_.size(); ++i)
                if (!IsBasisFactor(i) && std::any_of(gValues_[i].begin(), gValues_[i].end(), [](const T_& value) { return Value(value) != 0.; }))
                    return false;
            return true;
        }
        [[nodiscard]] bool SupportsIndex(const Index_& index) const override {
            if (const auto* df = dynamic_cast<const Index::DF_*>(&index))
                return df->ccy_.String() == currency_;
            if (GSRProjection::Named(projectionTenors_)) {
                const auto* term = dynamic_cast<const Index::TermRate_*>(&index);
                return term && std::find(projectionTenors_.begin(), projectionTenors_.end(), TermRoute(term->index_)) != projectionTenors_.end();
            }
            if (const auto* libor = dynamic_cast<const Index::Libor_*>(&index))
                return libor->ccy_.String() == currency_;
            if (const auto* swap = dynamic_cast<const Index::Swap_*>(&index))
                return swap->ccy_.String() == currency_;
            return false;
        }
        [[nodiscard]] bool ValidParameterValue(size_t parameter, double value) const override {
            if (!Model_<T_>::ValidParameterValue(parameter, value))
                return false;
            const size_t curveCount = nodeDates_.size() - 1 + projectionTenors_.size() * (nodeDates_.size() - 1);
            if (parameter < curveCount)
                return true;
            if (parameter < curveCount + NumFactors() * gTimes_.size())
                return value >= 0.0;
            return !legacy_ || value > 0.0;
        }
        [[nodiscard]] const Vector_<T_*>& Parameters() const override { return parameters_; }
        [[nodiscard]] const Vector_<String_>& ParameterLabels() const override { return parameterLabels_; }
        [[nodiscard]] std::unique_ptr<Model_<T_>> Clone() const override { return CloneRateKernel(); }
        [[nodiscard]] std::unique_ptr<GSR_<T_>> CloneRateKernel() const { return std::make_unique<GSR_<T_>>(*this); }
        void Allocate(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions) override {
            this->ValidateTimeline(timeline, definitions);
            productTimeLine_ = timeline;
            steps_.Resize(timeline.size());
            observations_.Resize(timeline.size());
            bonds_.Resize(timeline.size());
            discountBonds_.Resize(timeline.size());
            reuseBonds_.Resize(timeline.size());
        }
        void Init(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions) override { InitObservations(timeline, definitions, true); }
        void InitHJM(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions) {
            REQUIRE(basisSlots_.empty(), "InvalidGSRBasis: HJM stepping does not support tenor basis");
            InitObservations(timeline, definitions, false);
        }

    private:
        void PrepareSampleObservations(
            size_t sample, const Date_& sampleDate, const SampleDef_& definition, const Matrix_<T_>& variance, const Vector_<T_>& mean) {
            const double current = productTimeLine_[sample];
            observations_[sample].clear();
            bonds_[sample].clear();
            reuseBonds_[sample] = false;
            std::map<std::pair<Date_, int>, size_t> bondIndices;
            const auto prepareBond = [&](const Date_& maturity, int basis = -1) {
                const auto [entry, inserted] = bondIndices.try_emplace(std::make_pair(maturity, basis), bonds_[sample].size());
                if (inserted) {
                    bonds_[sample].push_back(PrepareBond(current, maturity, variance, mean, basis));
                    bonds_[sample].back().index_ = entry->second;
                } else
                    reuseBonds_[sample] = true;
                return bonds_[sample][entry->second];
            };
            for (const auto& name : definition.indexNames_)
                observations_[sample].push_back(PrepareObservation(name, sampleDate, prepareBond));
            discountBonds_[sample].clear();
            for (const double maturity : definition.discountMats_) {
                REQUIRE(maturity >= current, "InvalidGSRDiscount: discount maturity precedes its sample");
                discountBonds_[sample].push_back(prepareBond(DateAt(maturity)));
            }
        }

        void InitObservations(const Vector_<>& timeline, const Vector_<SampleDef_>& definitions, bool gaussian, bool computeSteps = true) {
            REQUIRE(timeline == productTimeLine_, "InvalidGSRTimeline: Allocate and Init timelines differ");
            this->ValidateTimeline(timeline, definitions);
            // Anchors are not risk parameters. Recreate their constant tape nodes after NewRecording.
            ResetAnchorsForRecording();
            double previous = 0.0;
            for (size_t i = 0; i < timeline.size(); ++i) {
                const double current = timeline[i];
                const Date_ sampleDate = DateAt(current);
                static_cast<void>(Time(sampleDate));
                if (gaussian && current > previous) {
                    if (computeSteps)
                        ComputeStep(previous, current, &steps_[i]);
                    else {
                        steps_[i] = Step_();
                        steps_[i].loading_ = BondLoading(previous, current);
                        steps_[i].advances_ = true;
                    }
                } else
                    steps_[i] = Step_();
                const auto variance = gaussian ? StateVariance(0.0, current) : Matrix_<T_>(NumFactors(), NumFactors(), T_(0.0));
                const auto mean = gaussian ? DiscountedStateMean(current) : Vector_<T_>(NumFactors(), T_(0.0));
                PrepareSampleObservations(i, sampleDate, definitions[i], variance, mean);
                previous = current;
            }
        }

    public:
        [[nodiscard]] std::optional<std::pair<Date_, Date_>> FirstSingularGaussianStep() const {
            double previous = 0.0;
            for (size_t sample = 0; sample < steps_.size(); ++sample) {
                const auto& step = steps_[sample];
                const double current = productTimeLine_[sample];
                if (step.advances_) {
                    for (int i = 0; i < step.lower_.Rows(); ++i) {
                        const double pivot = Value(step.lower_(i, i));
                        if (!std::isfinite(pivot) || pivot <= 0.0)
                            return std::pair{DateAt(previous), DateAt(current)};
                    }
                }
                previous = current;
            }
            return std::nullopt;
        }

        [[nodiscard]] bool HasPositiveGaussianPivots() const { return !FirstSingularGaussianStep(); }

        struct IllConditionedGaussianStep_ {
            Date_ start_, end_;
            double relativePivot_;
        };

        [[nodiscard]] static double MinimumDiscountDirectionRelativePivot() {
            // Normalization amplifies rounding by the inverse angle between the scaled state rows.
            return 8.0 * std::sqrt(std::numeric_limits<double>::epsilon());
        }

        [[nodiscard]] std::optional<IllConditionedGaussianStep_> FirstIllConditionedGaussianStep() const {
            const double minimum = MinimumDiscountDirectionRelativePivot();
            for (size_t i = 0; i < steps_.size(); ++i) {
                const auto& step = steps_[i];
                if (!step.checkDiscountDirectionCondition_)
                    continue;
                const double second = Value(step.lower_(1, 1));
                if (second <= 0.0)
                    continue;
                const double relative = second / std::hypot(Value(step.lower_(1, 0)), second);
                if (relative < minimum)
                    return IllConditionedGaussianStep_{DateAt(i == 0 ? 0.0 : productTimeLine_[i - 1]), DateAt(productTimeLine_[i]), relative};
            }
            return std::nullopt;
        }

        [[nodiscard]] const Vector_<String_>& FactorNames() const { return factorNames_; }

        [[nodiscard]] size_t SimDim() const override {
            return productTimeLine_.empty() ? 0 : NumFactors() * (productTimeLine_.size() - static_cast<size_t>(productTimeLine_.front() == 0.0));
        }
        void GeneratePath(const Vector_<>& gaussian, Scenario_<T_>* path) const override {
            REQUIRE(gaussian.size() == SimDim() && path && path->size() == productTimeLine_.size(),
                    "InvalidGSRPath: Gaussian or scenario dimension mismatch");
            if (path->empty())
                return;
            GenerateObservedPath(gaussian, path, [](size_t, const T_*) {});
        }

        void GenerateAmcPath(const Vector_<>& gaussian, Scenario_<T_>* path, const Vector_<size_t>& stateSamples, Vector_<T_>* states) const {
            const size_t factors = NumFactors();
            REQUIRE(factors <= 2 && gaussian.size() == SimDim() && path && path->size() == productTimeLine_.size() && states,
                    "InvalidGSRPath: AMC requires one or two factors and a matching scenario");
            REQUIRE(stateSamples.empty() || stateSamples.back() < path->size(), "InvalidGSRPath: AMC state sample outside the timeline");
            states->Resize(stateSamples.size() * factors);
            if (path->empty())
                return;
            size_t slot = 0;
            GenerateObservedPath<std::is_same_v<T_, double>>(gaussian, path, [&](size_t sample, const T_* state) {
                while (slot < stateSamples.size() && stateSamples[slot] == sample) {
                    std::copy_n(state, factors, states->begin() + slot * factors);
                    ++slot;
                }
            });
        }

    private:
        template <bool Round_ = false, class F_> void GenerateObservedPath(const Vector_<>& gaussian, Scenario_<T_>* path, const F_& observe) const {
            const size_t factors = NumFactors();
            if (factors == 1) {
                T_ state(0.0);
                GeneratePathWithState<Round_>(gaussian, path, &state, 0, observe);
            } else {
                auto& state = (*path)[0].modelScratch_;
                state.Resize(factors);
                // First-sample bond caching shares this vector; establish capacity before taking state pointers.
                state.reserve(factors + (reuseBonds_[0] ? bonds_[0].size() : 0));
                std::fill(state.begin(), state.end(), T_(0.0));
                GeneratePathWithState<Round_>(gaussian, path, &state[0], factors, observe);
            }
        }
    };
} // namespace Dal::AAD
