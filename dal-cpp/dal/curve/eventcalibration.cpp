#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

#include <dal/curve/compoundedoisnumerics_internal.hpp>
#include <dal/curve/eventcalibration.hpp>
#include <dal/math/aad/linearsolve.hpp>
#include <dal/math/aad/reverseevent.hpp>
#include <dal/math/matrix/linearsolvediagnostics.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        Vector_<String_> QuoteNames(const Vector_<EventRatePeriod_>& periods) {
            std::set<String_> seen;
            Vector_<String_> result;
            result.reserve(periods.size());
            for (const auto& period : periods) {
                const auto& id = period.id_;
                REQUIRE(id.find_first_not_of(" \t\n\r\v\f") != String_::npos, "Expected a nonblank event quote identifier");
                REQUIRE(seen.insert(id).second, "Duplicate event quote " + id);
                REQUIRE(period.start_.IsValid() && period.start_ < period.end_, "Expected a positive accrual period for " + id);
                result.push_back(id);
            }
            return result;
        }

        void RequireCoverage(const SquareMatrix_<>& weights, const Vector_<String_>& ids, int offset, const String_& layer) {
            for (const auto& id : ids) {
                const auto column = weights.Col(offset++);
                REQUIRE(std::any_of(column.begin(), column.end(), [](double x) { return x > 0.; }),
                        "No quote observes " + layer + " parameter " + id);
            }
        }

        template <class T_> Matrix_<T_> LogFactors(const Vector_<T_>& quotes, const Vector_<>& accruals, const Vector_<String_>& ids) {
            REQUIRE(quotes.size() == ids.size(), "Expected one quote per event rate period");
            Matrix_<T_> rhs(static_cast<int>(quotes.size()), 1);
            for (int i = 0; i < rhs.Rows(); ++i) {
                const T_ amount = quotes[i] * accruals[i];
                REQUIRE(std::isfinite(AAD::Value(amount)) && AAD::Value(amount) > -1., "Expected a positive finite accrual factor for " + ids[i]);
                rhs(i, 0) = CompoundedOisInternal::LogOnePlus(amount);
            }
            return rhs;
        }

        template <class T_> EventCurveRates_<T_> Rates(const Matrix_<T_>& solution, size_t discountCount) {
            const auto split = solution.begin() + discountCount;
            return {{solution.begin(), split}, {split, solution.end()}};
        }
    } // namespace

    PreparedEventCalibration_::PreparedEventCalibration_(const PreparedEventCurve_& discount,
                                                         const PreparedEventCurve_& spread,
                                                         const Vector_<EventRatePeriod_>& periods)
        : discountCount_(discount.ParameterIds().size()), quoteIds_(QuoteNames(periods)) {
        REQUIRE(periods.size() == discountCount_ + spread.ParameterIds().size(), "Expected one event rate quote per parameter");
        REQUIRE(periods.size() <= static_cast<size_t>(std::numeric_limits<int>::max()), "Too many event calibration periods");
        const int n = static_cast<int>(periods.size());
        weights_ = SquareMatrix_<>(n);
        accruals_.reserve(periods.size());
        for (int i = 0; i < n; ++i) {
            const auto& period = periods[i];
            accruals_.push_back((period.end_ - period.start_) / 360.);
            auto weights = discount.IntegralWeights(period.start_, period.end_);
            if (period.projectTerm_)
                weights.Append(spread.IntegralWeights(period.start_, period.end_));
            std::copy(weights.begin(), weights.end(), weights_.Row(i).begin());
        }
        RequireCoverage(weights_, discount.ParameterIds(), 0, "discount");
        RequireCoverage(weights_, spread.ParameterIds(), static_cast<int>(discountCount_), "spread");
        const DiagnosedLinearSolve_ check(weights_, Matrix_<>(n, 1));
        reciprocalCondition_ = check.Diagnostics().reciprocalConditionInfinity_;
        REQUIRE(reciprocalCondition_ > 1.e-12, "Ill-conditioned event curve calibration equations");
        factorized_ = std::make_shared<const LinearSolvePullback_>(check.Solve());
    }

    EventCurveRates_<> PreparedEventCalibration_::Fit(const Vector_<>& quotes) const {
        const auto rhs = LogFactors(quotes, accruals_, quoteIds_);
        return Rates(factorized_->SolveRhs(rhs), discountCount_);
    }

    EventCurveRates_<AAD::Number_> PreparedEventCalibration_::Record(AAD::RecordingScope_* recording, const Vector_<AAD::Number_>& quotes) const {
        const AAD::NativeInputSlots_ slots(AAD::NativeRecordedOperation_::Begin(recording));
        for (const auto& quote : quotes)
            AAD::NativeRecordedOperation_::ValidateInput(slots, quote);
        const auto rhs = LogFactors(quotes, accruals_, quoteIds_);
        return Rates(AAD::LinearSolve(recording, weights_, rhs), discountCount_);
    }
} // namespace Dal
