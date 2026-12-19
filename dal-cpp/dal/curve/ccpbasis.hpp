#pragma once

#include <memory>

#include <dal/curve/discount.hpp>
#include <dal/time/daybasis.hpp>

namespace Dal {
    namespace Script {
        class ScriptProductData_;
    }

    struct CcpPeriod_ {
        Date_ start_, end_, payment_;
    };

    struct CcpBasisSwap_ {
        Ccy_ currency_;
        String_ index_;
        double notional_ = 0.;
        DayBasis_ fixedBasis_, fundingBasis_;
        Vector_<CcpPeriod_> periods_;
    };

    template <class T_ = double> struct CcpVenue_ {
        String_ id_, index_;
        T_ fixedRate_{}, fundingSpread_{};
        // Average posted amount in trade currency over each accrual period.
        Vector_<T_> averageMargin_;
        Handle_<Tape::DiscountCurve_<T_>> discount_, projection_;
    };

    template <class T_ = double> struct CcpBasisMarket_ {
        Date_ today_;
        CcpVenue_<T_> receive_, pay_;
    };

    template <class T_ = double> struct CcpBasisResult_ {
        // Both basis equivalents hold the pay-fixed quote constant and use the receive annuity.
        T_ receiveAnnuity_, payAnnuity_;
        T_ quotedBasis_, fundingBasis_, breakEvenBasis_;
        T_ quotePv_, discountPv_, projectionPv_;
        T_ receiveFundingPv_, payFundingPv_;
        T_ grossPv_, netPv_;
    };

    // Receive fixed at the first venue and pay fixed at the second. Rates are annual decimals.
    template <class T_> [[nodiscard]] CcpBasisResult_<T_> ValueCcpBasis(const CcpBasisSwap_& swap, const CcpBasisMarket_<T_>& market);

    // One payment template is bound separately to the two venues.
    [[nodiscard]] Handle_<Script::ScriptProductData_> NewCcpBasisScript(const CcpBasisSwap_& swap);

    class PreparedCcpBasisScript_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;

    public:
        PreparedCcpBasisScript_(const CcpBasisSwap_& swap, const Script::ScriptProductData_& source);
        template <class T_> [[nodiscard]] CcpBasisResult_<T_> Value(const CcpBasisMarket_<T_>& market, bool compiled) const;
    };
} // namespace Dal
