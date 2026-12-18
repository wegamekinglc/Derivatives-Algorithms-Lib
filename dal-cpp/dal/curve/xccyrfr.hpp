#pragma once

#include <map>
#include <memory>

#include <dal/curve/compoundedois.hpp>
#include <dal/curve/xccycash.hpp>
#include <dal/time/holidaydata.hpp>

namespace Dal {
    struct XccyRfrLeg_ {
        Ccy_ currency_;
        double notional_;
        FixingIdentity_ fixing_;
        DayBasis_ basis_;
        HolidayCenterData_ calendar_;
        Vector_<Date_> boundaries_;
        int paymentLag_ = 0;
        CompoundedOisObservationConvention_ observation_{CompoundedOisObservationMode_::Value_::None};
    };

    struct XccyRfrSwap_ {
        XccyCashCollateral_ collateral_;
        XccyRfrLeg_ domestic_, foreign_;
        double spread_ = 0.;
        bool spreadOnForeignLeg_ = false;
        bool receiveNonSpreadPaySpread_ = true;
        bool initialNotionalExchange_ = false;
        bool finalNotionalExchange_ = false;
        XccyNotionalMode_ notionalMode_ = XccyNotionalMode_::Value_::FIXED;
        Vector_<DateTime_> fxFixingTimes_ = {};

        [[nodiscard]] CurrencyPair_ Pair() const { return {domestic_.currency_, foreign_.currency_}; }
    };

    template <class T_ = double> struct XccyRfrMarket_ {
        XccyMarketView_<T_> cash_;
        std::map<String_, Handle_<Tape::DiscountCurve_<T_>>> projections_;
    };

    template <class T_> struct XccyRfrPayment_ {
        Date_ date_;
        Ccy_ currency_;
        T_ discountedAmount_;
    };

    template <class T_> struct XccyRfrResult_ {
        Vector_<XccyRfrPayment_<T_>> payments_;
        T_ pv_, spread_, spreadSensitivity_;
        [[nodiscard]] T_ ParSpread() const;
    };

    namespace XccyRfrInternal {
        struct Plan_;
    } // namespace XccyRfrInternal

    namespace Script {
        class PreparedXccyRfrScript_;
    } // namespace Script

    class PreparedXccyRfr_ {
        friend class Script::PreparedXccyRfrScript_;
        std::shared_ptr<const XccyRfrInternal::Plan_> plan_;

    public:
        PreparedXccyRfr_(const XccyRfrSwap_& trade, const DateTime_& valuation, const MarketFixingSnapshot_& fixings);
        [[nodiscard]] const XccyRfrSwap_& Trade() const;
        [[nodiscard]] const Vector_<CompoundedOisResolvedObservation_>& Observations(const Ccy_& currency) const;
        template <class T_> [[nodiscard]] XccyRfrResult_<T_> Evaluate(const XccyRfrMarket_<T_>& market, const T_& spread) const;
        template <class T_> [[nodiscard]] XccyRfrResult_<T_> Evaluate(const XccyRfrMarket_<T_>& market) const {
            return Evaluate(market, T_(Trade().spread_));
        }
    };
} // namespace Dal
