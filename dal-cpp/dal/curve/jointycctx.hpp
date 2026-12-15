#pragma once

#include <map>
#include <dal/curve/discount.hpp>
#include <dal/protocol/collateraltype.hpp>
#include <dal/time/periodlength.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace CurveRouting {
        template <class Discounts_> const auto& Discount(const Discounts_& discounts, const CollateralType_& collateral, bool strict) {
            REQUIRE(!strict || collateral.String(), "Strict routing requires a discount collateral key");
            auto found = discounts.find(collateral);
            if (found == discounts.end()) {
                REQUIRE(!strict, String_("Missing discount curve for collateral ") + collateral.String());
                found = discounts.find(CollateralType_(CollateralType_::Value_::OIS));
                REQUIRE(found != discounts.end(), "Cannot route collateral without an OIS discount curve");
            }
            REQUIRE(found->second, "Empty discount curve binding");
            return *found->second;
        }

        template <class Discounts_, class Forwards_>
        const auto&
        Forward(const Discounts_& discounts, const Forwards_& forwards, const PeriodLength_& tenor, const CollateralType_& collateral, bool strict) {
            REQUIRE(!strict || tenor.String(), "Strict routing requires a projection tenor key");
            const auto found = forwards.find(tenor);
            if (found == forwards.end()) {
                REQUIRE(!strict, String_("Missing projection curve for tenor ") + tenor.String());
                return Discount(discounts, collateral, false);
            }
            if (strict)
                Discount(discounts, collateral, true);
            REQUIRE(found->second, "Empty projection curve binding");
            return *found->second;
        }
    } // namespace CurveRouting

    namespace Tape {
        template <class T_>
        struct JointCurveBlock_ {
            std::map<CollateralType_, const DiscountCurve_<T_>*> discountCurves;
            std::map<PeriodLength_, const DiscountCurve_<T_>*> forwardCurves;
            bool strictRouting_ = false;

            const DiscountCurve_<T_>& Discount(const CollateralType_& collateral) const {
                return CurveRouting::Discount(discountCurves, collateral, strictRouting_);
            }

            const DiscountCurve_<T_>& Forward(const PeriodLength_& tenor, const CollateralType_& collateral) const {
                return CurveRouting::Forward(discountCurves, forwardCurves, tenor, collateral, strictRouting_);
            }
        };
    } // namespace Tape
} // namespace Dal
