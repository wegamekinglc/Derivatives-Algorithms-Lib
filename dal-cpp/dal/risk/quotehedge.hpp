#pragma once

#include <limits>

#include <dal/currency/currency.hpp>
#include <dal/math/matrix/matrixs.hpp>

namespace Dal {
    // Signed change in reporting currency for a one basis point increase in each quote.
    template <class T_ = double> struct QuoteDv01_ {
        Ccy_ currency_;
        Vector_<String_> quotes_;
        Vector_<T_> dv01_;
    };

    template <class T_ = double> struct QuoteHedge_ {
        String_ id_;
        QuoteDv01_<T_> unit_;
        double lower_ = -std::numeric_limits<double>::infinity();
        double upper_ = std::numeric_limits<double>::infinity();
    };

    template <class T_ = double> struct HedgeQuantity_ {
        String_ id_;
        T_ quantity_;
        bool atLower_, atUpper_;
    };

    template <class T_ = double> struct QuoteHedgeResult_ {
        Vector_<HedgeQuantity_<T_>> positions_;
        QuoteDv01_<T_> residual_;
        Vector_<T_> weighted_;
        T_ objective_;
        bool stable_;
    };

    // Minimize the squared norm of weighted residual DV01. Each column of weights follows portfolio quote order.
    template <class T_>
    [[nodiscard]] QuoteHedgeResult_<T_>
    HedgeQuoteRisk(const QuoteDv01_<T_>& portfolio, const Vector_<QuoteHedge_<T_>>& hedges, const Matrix_<>& weights);
} // namespace Dal
