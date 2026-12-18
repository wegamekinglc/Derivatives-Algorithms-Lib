#pragma once

#include <dal/curve/compoundedois.hpp>
#include <dal/curve/xccyrfr.hpp>

namespace Dal::XccyRfrInternal {
    struct Leg_ {
        Vector_<CompoundedOisResolvedObservation_> rows_;
        Vector_<std::optional<double>> history_;
        bool projected_ = false;
    };

    struct Payment_ {
        Date_ date_;
        bool foreign_;
        double sign_, spreadAccrual_;
        size_t first_, last_;
    };

    struct Plan_ {
        const XccyRfrSwap_ trade_;
        const DateTime_ valuation_;
        Leg_ domestic_, foreign_;
        Vector_<Payment_> payments_;

        Plan_(const XccyRfrSwap_& trade, const DateTime_& valuation, const MarketFixingSnapshot_& fixings);
        const XccyRfrLeg_& Terms(bool foreign) const { return foreign ? trade_.foreign_ : trade_.domestic_; }
        const Leg_& Leg(bool foreign) const { return foreign ? foreign_ : domestic_; }
    };

    String_ Statement(const Plan_& plan, const Payment_& payment);

    template <class T_> class Inputs_ {
        const Plan_& plan_;
        const XccyRfrMarket_<T_>& market_;
        const Tape::DiscountCurve_<T_>* projections_[2] = {};

    public:
        Inputs_(const Plan_& plan, const XccyRfrMarket_<T_>& market, const T_& spread);
        T_ Rate(bool foreign, size_t row) const;
        T_ Discount(bool foreign, const Date_& payment) const;
        void Add(const Payment_& payment, const T_& pv, const T_& valueFactor, XccyRfrResult_<T_>* result) const;
    };
} // namespace Dal::XccyRfrInternal
