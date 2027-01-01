#pragma once

#include <map>
#include <optional>

#include <dal/curve/discount.hpp>
#include <dal/math/vectors.hpp>
#include <dal/platform/platform.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

/*IF--------------------------------------------------------------------------
enumeration FundingStoppingRule
    Survival horizon stopping condition for FVA, ColVA, MVA, and KVA
switchable
alternative NoDefault
alternative CounterpartyDefault
alternative OwnDefault
alternative FirstToDefault
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
enumeration MvaModelMode
    Initial margin trajectory model for MVA calculation
switchable
alternative StaticScalarScale
alternative SensitivitySimmProxy
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
enumeration KvaCapitalMode
    Regulatory or economic capital trajectory model for KVA calculation
switchable
alternative ExposureProfileProxy
alternative CustomProfile
-IF-------------------------------------------------------------------------*/

namespace Dal {
#include <dal/auto/MG_FundingStoppingRule_enum.hpp>
#include <dal/auto/MG_KvaCapitalMode_enum.hpp>
#include <dal/auto/MG_MvaModelMode_enum.hpp>

    namespace Xva {
        // Piecewise-constant (right-continuous through each pillar) annualized spread or hurdle rate curve.
        struct SpreadCurve_ {
            Date_ valuationDate_;
            Vector_<Date_> pillarDates_;
            Vector_<> rates_;

            void Validate() const;
            [[nodiscard]] double Rate(const Date_& date) const;
            [[nodiscard]] bool IsIdenticallyZero(double tol = 1e-15) const;

            [[nodiscard]] static SpreadCurve_ Flat(const Date_& valuationDate, double flatRate);
        };

        // Extracts implied piecewise-flat collateral remuneration spread (r_coll - r_rf) on a date grid
        // from a DAL collateral discount curve (e.g. AssetCollateralCurve_) vs risk-free discount curve.
        [[nodiscard]] SpreadCurve_ BuildColvaSpreadCurve(const Date_& valuationDate,
                                                         const Vector_<Date_>& grid,
                                                         const DiscountCurve_& collateralDiscount,
                                                         const DiscountCurve_& riskFreeDiscount);

        struct FvaConfig_ {
            bool enabled_ = false;
            SpreadCurve_ borrowingSpread_;
            SpreadCurve_ lendingSpread_;
            FundingStoppingRule_ stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;
            // Double-counting guard: set true if base trade PV already discounts uncollateralized flows on funding curve.
            bool baseDiscountIncludesFunding_ = false;
            bool allowDoubleCountOverride_ = false;

            void Validate() const;
        };

        struct ColvaConfig_ {
            bool enabled_ = false;
            // Spread = c_remuneration - r_riskfree (applied to discounted collateral balance).
            SpreadCurve_ defaultSpread_;
            std::map<String_, SpreadCurve_> spreadByNettingSet_;
            FundingStoppingRule_ stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;
            // Double-counting guard: set true if base trade PV already discounts on the CSA collateral curve (e.g. OIS).
            bool baseDiscountIsCollateralCurve_ = false;
            bool allowDoubleCountOverride_ = false;

            void Validate() const;
        };

        struct MvaConfig_ {
            bool enabled_ = false;
            SpreadCurve_ imFundingSpread_;
            FundingStoppingRule_ stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;
            MvaModelMode_ mode_ = MvaModelMode_::Value_::StaticScalarScale;
            // StaticScalarScale: IM(t) = max(staticImFloor_, imScaleFactor_ * (usePfe ? PFE(t) : EE(t))).
            double imScaleFactor_ = 0.0;
            bool usePfeForStaticScale_ = true;
            double staticImFloor_ = 0.0;
            // SensitivitySimmProxy: IM(t) = simmRiskWeight_ * |DV01(t)| * sqrt(mporDays / 10).
            // If sensitivityDv01Profile_ is empty, linearly decays |initialDv01_| to 0 across the observation horizon.
            double initialDv01_ = 0.0;
            double simmRiskWeight_ = 0.0;
            int mporDays_ = 10;
            Vector_<> sensitivityDv01Profile_;

            void Validate(size_t numObs) const;
        };

        struct KvaConfig_ {
            bool enabled_ = false;
            SpreadCurve_ hurdleRate_;
            FundingStoppingRule_ stoppingRule_ = FundingStoppingRule_::Value_::FirstToDefault;
            KvaCapitalMode_ mode_ = KvaCapitalMode_::Value_::ExposureProfileProxy;
            // ExposureProfileProxy: K(t) = capitalRatio_ * alphaMultiplier_ * rwaWeight_ * EE(t).
            double capitalRatio_ = 0.08;
            double alphaMultiplier_ = 1.4;
            double rwaWeight_ = 0.50;
            // CustomProfile: explicit capital trajectory K(t) aligned with observationDates_.
            Vector_<> customCapitalProfile_;

            void Validate(size_t numObs) const;
        };

        struct FundingCapitalConfig_ {
            FvaConfig_ fva_;
            ColvaConfig_ colva_;
            MvaConfig_ mva_;
            KvaConfig_ kva_;
        };

        struct FullXvaSummary_ {
            XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
            double baseRiskFreePv_ = 0.0;
            double cva_ = 0.0;
            double dva_ = 0.0;
            double fca_ = 0.0;
            double fba_ = 0.0;
            double fva_ = 0.0;
            double colva_ = 0.0;
            double mva_ = 0.0;
            double kva_ = 0.0;
            Vector_<> fcaPeriodContributions_;
            Vector_<> fbaPeriodContributions_;
            Vector_<> colvaPeriodContributions_;
            Vector_<> mvaPeriodContributions_;
            Vector_<> kvaPeriodContributions_;
            Vector_<> imProfile_;
            Vector_<> capitalProfile_;

            [[nodiscard]] double TotalXvaValueImpact() const noexcept {
                const double raw = cva_ + dva_ + fva_ + colva_ + mva_ + kva_;
                return signConvention_ == XvaSignConvention_::Value_::ValueImpact ? raw : -raw;
            }

            [[nodiscard]] double AdjustedPortfolioValue() const noexcept { return baseRiskFreePv_ + TotalXvaValueImpact(); }
        };

        [[nodiscard]] FullXvaSummary_ EvaluateFundingAndCapitalXva(const PortfolioXvaResult_& creditResult,
                                                                   const XvaEvaluationConfig_& creditConfig,
                                                                   const FundingCapitalConfig_& fcConfig,
                                                                   double baseRiskFreePv = 0.0);
    } // namespace Xva
} // namespace Dal
