#pragma once

#include <dal/curve/discount.hpp>
#include <dal/time/date.hpp>

/*IF--------------------------------------------------------------------------
storable AssetCollateralCurve
    Effective discount curve under a single collateral asset
version 1
manual
&members
name is ?string
currency is string
agreement is string
asset is string
gearing is number
assetRate is handle DiscountCurve
directRate is handle DiscountCurve
-IF-------------------------------------------------------------------------*/

namespace Dal {
    struct AssetCollateral_ {
        const Ccy_ currency_;
        const String_ agreement_, asset_;
        const double gearing_;

        AssetCollateral_(const Ccy_& currency, const String_& agreement, const String_& asset, double gearing);
        [[nodiscard]] bool operator==(const AssetCollateral_& other) const;
    };

    namespace Tape {
        template <class T_ = double> class AssetCollateralCurve_ final : public DiscountCurve_<T_> {
            using Curve_ = Handle_<DiscountCurve_<T_>>;
            AssetCollateral_ terms_;
            Curve_ assetRate_, directRate_;
            T_ gearing_;

        public:
            AssetCollateralCurve_(const String_& name, const AssetCollateral_& terms, const Curve_& assetRate, const Curve_& directRate)
                : AssetCollateralCurve_(name, terms, assetRate, directRate, T_(terms.gearing_)) {}
            AssetCollateralCurve_(const String_& name,
                                  const AssetCollateral_& terms,
                                  const Curve_& assetRate,
                                  const Curve_& directRate,
                                  const T_& gearing);
            [[nodiscard]] const AssetCollateral_& Terms() const { return terms_; }
            T_ operator()(const Date_& from, const Date_& to) const override;
            void Poll(Vector_<const YCComponent_*>* all) const override;
            void Poll(YCComponent_::substitutions_t* all) const override;
            [[nodiscard]] std::unique_ptr<YCComponent_> Clone(const String_& name, const YCComponent_::substitutions_t& changes) const override;
            void Write(Archive::Store_& dst) const override;
        };
    } // namespace Tape
} // namespace Dal
