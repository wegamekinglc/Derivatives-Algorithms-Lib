#pragma once

#include <memory>

#include <dal/curve/eventcurve.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/matrix/squarematrix.hpp>

namespace Dal {
    class LinearSolvePullback_;
    // Single ACT/360 period. Term quotes observe both discount and spread layers.
    struct EventRatePeriod_ {
        String_ id_;
        Date_ start_, end_;
        bool projectTerm_ = false;
    };

    template <class T_ = double> struct EventCurveRates_ {
        Vector_<T_> discount_, spread_;
    };

    class PreparedEventCalibration_ {
        size_t discountCount_;
        Vector_<String_> quoteIds_;
        Vector_<> accruals_;
        SquareMatrix_<> weights_;
        std::shared_ptr<const LinearSolvePullback_> factorized_;
        double reciprocalCondition_;

    public:
        PreparedEventCalibration_(const PreparedEventCurve_& discount, const PreparedEventCurve_& spread, const Vector_<EventRatePeriod_>& periods);

        [[nodiscard]] const Vector_<String_>& QuoteIds() const { return quoteIds_; }
        [[nodiscard]] double ReciprocalCondition() const { return reciprocalCondition_; }
        [[nodiscard]] EventCurveRates_<> Fit(const Vector_<>& quotes) const;
        [[nodiscard]] EventCurveRates_<AAD::Number_> Record(AAD::RecordingScope_* recording, const Vector_<AAD::Number_>& quotes) const;
    };
} // namespace Dal
