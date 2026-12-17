#pragma once

#include <memory>

#include <dal/curve/assetcollateral.hpp>
#include <dal/script/event.hpp>

/*IF--------------------------------------------------------------------------
storable AssetCollateralScript
    Script source together with its single-asset collateral terms
version 1
manual
&members
name is ?string
currency is string
agreement is string
asset is string
gearing is number
source is handle ScriptProductData
-IF-------------------------------------------------------------------------*/

namespace Dal::Script {
    class AssetCollateralScript_ final : public Storable_ {
    public:
        const AssetCollateral_ terms_;
        const Handle_<ScriptProductData_> source_;

        AssetCollateralScript_(const String_& name, const AssetCollateral_& terms, const Handle_<ScriptProductData_>& source);
        void Write(Archive::Store_& dst) const override;
    };

    class PreparedAssetCollateralScript_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;

    public:
        PreparedAssetCollateralScript_(const AssetCollateralScript_& contract,
                                       const Tape::AssetCollateralCurve_<>& discount,
                                       const ScriptValuationSettings_& valuation);
        [[nodiscard]] double Price(bool compiled) const;
        template <class T_> [[nodiscard]] T_ Price(const Tape::AssetCollateralCurve_<T_>& discount, bool compiled) const;
    };
} // namespace Dal::Script
