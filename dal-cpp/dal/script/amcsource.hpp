#pragma once

#include <optional>

#include <dal/currency/currency.hpp>
#include <dal/math/cell.hpp>
#include <dal/math/vectors.hpp>

namespace Dal::Script {
    class ScriptProductData_;

    struct AmcFixing_ {
        String_ index_;
        Date_ date_;
    };

    struct AmcCoupon_ {
        size_t stream_;
        Date_ amountDate_, paymentDate_;
        String_ variable_;
        size_t sourceRow_;
        bool containsFixing_ = false;
        Vector_<AmcFixing_> fixings_;
        String_ amountExpression_;
    };

    struct AmcStream_ {
        String_ name_;
        Ccy_ currency_;
        size_t sourceRow_;
    };

    struct AmcExercise_ {
        Date_ date_;
        size_t stream_;
        size_t sourceRow_;
    };

    struct AmcPv_ {
        Date_ date_;
        size_t stream_;
        size_t sourceRow_;
        size_t loweredRow_;
    };

    struct AmcSource_ {
        Vector_<AmcStream_> streams_;
        Vector_<AmcCoupon_> coupons_;
        Vector_<AmcExercise_> exercises_;
        Vector_<AmcPv_> pvs_;
        Vector_<Cell_> dates_;
        Vector_<String_> events_;
        Vector_<std::optional<size_t>> rowCoupons_;
    };

    bool HasAmcSource(const Vector_<Cell_>& dates);
    std::optional<AmcSource_> ParseAmcSource(const ScriptProductData_& data);
    String_ DescribeAmcSource(const AmcSource_& source, const String_& name);
} // namespace Dal::Script
