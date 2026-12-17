#pragma once

#include <optional>

#include <dal/currency/currency.hpp>
#include <dal/math/vectors.hpp>
#include <dal/time/datetime.hpp>

namespace Dal {
    struct RateTradeDefinition_;
    struct RatePricingMarket_;

    struct CashflowObservation_ {
        String_ index_;
        DateTime_ time_;
        String_ source_;
    };

    struct ExplainedCashflow_ {
        String_ stream_;
        std::optional<size_t> sourceRow_;
        std::optional<int> period_;
        std::optional<Date_> amountDate_;
        Date_ paymentDate_;
        String_ entitlement_;
        String_ paymentState_;
        Vector_<CashflowObservation_> fixings_;
        std::optional<double> deliveryProbability_;
        std::optional<double> expectedAmount_;
        std::optional<double> pv_;
    };

    struct ExplainedExercise_ {
        Date_ date_;
        String_ stream_;
        size_t sourceRow_;
        double probability_;
    };

    struct CashflowExplanation_ {
        String_ instrumentId_;
        Date_ valuationDate_;
        Ccy_ currency_;
        String_ discountSource_;
        Vector_<ExplainedCashflow_> rows_;
        std::optional<double> pv_;
        Vector_<ExplainedExercise_> pendingExercises_;
    };

    [[nodiscard]] inline String_ PaymentState(const Date_& payment, const Date_& today) {
        if (payment < today)
            return "PAST";
        return payment == today ? "DUE_TODAY" : "FUTURE";
    }

    [[nodiscard]] CashflowExplanation_ ExplainCashflows(const RateTradeDefinition_& trade, const RatePricingMarket_& market);
} // namespace Dal
