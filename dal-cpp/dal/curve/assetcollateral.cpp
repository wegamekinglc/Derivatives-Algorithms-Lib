#include <dal/platform/platform.hpp>

#include <cmath>
#include <type_traits>

#include <dal/curve/assetcollateral.hpp>
#include <dal/indice/index/termrate.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/storage/archive.hpp>

namespace Dal {
#include <dal/auto/MG_AssetCollateralCurve_v1_Read.inc>
#include <dal/auto/MG_AssetCollateralCurve_v1_Write.inc>

    Storable_* AssetCollateralCurve_v1::Reader_::Build() const {
        return new Tape::AssetCollateralCurve_<>(name_, {Ccy_(currency_), agreement_, asset_, gearing_}, assetRate_, directRate_);
    }

    AssetCollateral_::AssetCollateral_(const Ccy_& currency, const String_& agreement, const String_& asset, double gearing)
        : currency_(currency), agreement_(agreement), asset_(asset), gearing_(gearing) {
        REQUIRE(currency_.String(), "Asset collateral requires a currency");
        REQUIRE(IsTermIdentifier(agreement_), "Asset collateral requires an uppercase agreement identifier");
        REQUIRE(IsTermIdentifier(asset_), "Asset collateral requires an uppercase asset identifier");
        REQUIRE(std::isfinite(gearing_) && gearing_ >= 0., "Asset collateral gearing must be finite and nonnegative");
    }

    bool AssetCollateral_::operator==(const AssetCollateral_& other) const {
        return currency_ == other.currency_ && agreement_ == other.agreement_ && asset_ == other.asset_ && gearing_ == other.gearing_;
    }

    namespace Tape {
        template <class T_>
        AssetCollateralCurve_<T_>::AssetCollateralCurve_(const String_& name,
                                                        const AssetCollateral_& terms,
                                                        const Curve_& assetRate,
                                                        const Curve_& directRate,
                                                        const T_& gearing)
            : DiscountCurve_<T_>(name, terms.currency_.String()), terms_(terms), assetRate_(assetRate), directRate_(directRate), gearing_(gearing) {
            REQUIRE(assetRate_ && assetRate_->ccy_ == terms.currency_, "Expected asset collateral rate curve in the agreement currency");
            REQUIRE(directRate_ && directRate_->ccy_ == terms.currency_, "Expected direct remuneration curve in the agreement currency");
            REQUIRE(AAD::Value(gearing_) == terms.gearing_, "Active gearing must match the collateral agreement");
        }

        template <class T_> T_ AssetCollateralCurve_<T_>::operator()(const Date_& from, const Date_& to) const {
            using std::exp;
            using std::log;
            REQUIRE(from.IsValid() && to.IsValid(), "Asset collateral requires valid discount dates");
            if (from == to)
                return T_(1.);
            const T_ asset = (*assetRate_)(from, to);
            const T_ direct = (*directRate_)(from, to);
            REQUIRE(AAD::Value(asset) > 0. && std::isfinite(AAD::Value(asset)), "Invalid asset collateral discount factor");
            REQUIRE(AAD::Value(direct) > 0. && std::isfinite(AAD::Value(direct)), "Invalid direct remuneration discount factor");
            // Keep the gearing derivative even at zero collateral.
            const T_ factor = exp(gearing_ * log(asset) + log(direct));
            REQUIRE(AAD::Value(factor) > 0. && std::isfinite(AAD::Value(factor)), "Invalid effective asset collateral discount factor");
            return factor;
        }

        template <class T_> void AssetCollateralCurve_<T_>::Poll(Vector_<const YCComponent_*>* all) const {
            all->push_back(this);
            assetRate_->Poll(all);
            if (assetRate_ != directRate_)
                directRate_->Poll(all);
        }

        template <class T_> void AssetCollateralCurve_<T_>::Poll(YCComponent_::substitutions_t* all) const {
            for (const auto& curve : {assetRate_, directRate_}) {
                (*all)[curve.get()] = handle_cast<YCComponent_>(curve);
                curve->Poll(all);
            }
        }

        template <class T_>
        std::unique_ptr<YCComponent_> AssetCollateralCurve_<T_>::Clone(const String_& name, const YCComponent_::substitutions_t& changes) const {
            const auto replace = [&](const Curve_& curve) {
                const auto it = changes.find(curve.get());
                return it == changes.end() ? curve : handle_cast<DiscountCurve_<T_>>(it->second);
            };
            return std::make_unique<AssetCollateralCurve_<T_>>(name, terms_, replace(assetRate_), replace(directRate_), gearing_);
        }

        template <class T_> void AssetCollateralCurve_<T_>::Write(Archive::Store_& dst) const {
            if constexpr (std::is_same_v<T_, double>)
                AssetCollateralCurve_v1::XWrite(dst, this->name_, terms_.currency_.String(), terms_.agreement_, terms_.asset_, terms_.gearing_,
                                                assetRate_, directRate_);
            else
                THROW("Cannot serialize an active asset collateral curve");
        }

        template class AssetCollateralCurve_<double>;
        template class AssetCollateralCurve_<AAD::Number_>;
    } // namespace Tape
} // namespace Dal
