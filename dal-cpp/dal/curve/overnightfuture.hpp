#pragma once

#include <dal/curve/discount.hpp>
#include <dal/indice/fixingsnapshot.hpp>
#include <dal/script/event.hpp>
#include <dal/time/daybasis.hpp>

/*IF--------------------------------------------------------------------------
enumeration OvernightFutureMethod
    Overnight futures settlement rate
switchable
alternative Arithmetic
alternative Compound
-IF-------------------------------------------------------------------------*/

namespace Dal {
#include <dal/auto/MG_OvernightFutureMethod_enum.hpp>

    struct OvernightFutureObservation_ {
        Date_ rateStart_, rateEnd_;
        DateTime_ publication_;
    };

    struct OvernightFutureSpec_ {
        String_ index_;
        Ccy_ currency_;
        OvernightFutureMethod_ method_;
        DayBasis_ basis_;
        Date_ start_, end_, settlement_;
        Vector_<OvernightFutureObservation_> observations_;
        double contracts_ = 0., pointValue_ = 0., referencePrice_ = 0.;
    };

    template <class T_> struct OvernightFutureValue_ {
        T_ price_, margin_;
    };

    template <class T_> struct OvernightFutureHullWhite_ {
        T_ meanReversion_{}, volatility_{};
    };

    template <class T_> struct OvernightFutureModelValue_ {
        T_ price_, margin_, adjustment_;
    };

    class PreparedOvernightFuture_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;
        friend class PreparedOvernightFutureScript_;

    public:
        PreparedOvernightFuture_(const OvernightFutureSpec_& spec, const DateTime_& valuation, const MarketFixingSnapshot_& history);
        template <class T_>
        [[nodiscard]] OvernightFutureValue_<T_> Evaluate(const Tape::DiscountCurve_<T_>& curve, const T_& adjustment = T_(0.)) const;
        template <class T_>
        [[nodiscard]] OvernightFutureModelValue_<T_> EvaluateHullWhite(const Tape::DiscountCurve_<T_>& curve,
                                                                       const OvernightFutureHullWhite_<T_>& model) const;
        [[nodiscard]] Handle_<Script::ScriptProductData_> Export(const DiscountCurve_& curve, double adjustment = 0.) const;
        [[nodiscard]] Handle_<Script::ScriptProductData_> ExportHullWhite(const DiscountCurve_& curve,
                                                                          const OvernightFutureHullWhite_<double>& model) const;
    };

    class PreparedOvernightFutureScript_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;

    public:
        PreparedOvernightFutureScript_(const PreparedOvernightFuture_& future, const Script::ScriptProductData_& source);
        template <class T_>
        [[nodiscard]] OvernightFutureValue_<T_> Evaluate(const Tape::DiscountCurve_<T_>& curve, bool compiled, const T_& adjustment = T_(0.)) const;
        template <class T_>
        [[nodiscard]] OvernightFutureModelValue_<T_>
        EvaluateHullWhite(const Tape::DiscountCurve_<T_>& curve, bool compiled, const OvernightFutureHullWhite_<T_>& model) const;
    };
} // namespace Dal
