#pragma once

#include <optional>

#include <dal/math/vectors.hpp>
#include <dal/platform/platform.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

/*IF--------------------------------------------------------------------------
enumeration InsideThresholdPolicy
    Minimum transfer amount policy when exposure falls back inside thresholds
switchable
alternative RespectMta
alternative ZeroInsideThreshold
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
enumeration CollateralRoundingMode
    Rounding rule applied to triggered collateral transfers
switchable
alternative None
alternative Nearest
alternative Up
alternative Down
-IF-------------------------------------------------------------------------*/

namespace Dal {
#include <dal/auto/MG_CollateralRoundingMode_enum.hpp>
#include <dal/auto/MG_InsideThresholdPolicy_enum.hpp>

    namespace Xva {
        // Reporting currency per one unit of CSA collateral currency (e.g. EUR per USD).
        struct CollateralFxSpec_ {
            double spot_ = 1.0;
            double foreignFlatRate_ = 0.0;
            double volatility_ = 0.0;
            // Optional correlation with each domestic GSR factor (empty = independent).
            Vector_<> rateCorrelations_;
            int seedOffset_ = 100003;

            void Validate() const;
        };

        struct CsaTerms_ {
            String_ nettingSetId_;
            String_ collateralCcy_;
            double counterpartyThreshold_ = 0.0;
            double ownThreshold_ = 0.0;
            double counterpartyMta_ = 0.0;
            double ownMta_ = 0.0;
            double independentAmount_ = 0.0;
            double initialBalance_ = 0.0;
            double roundingIncrement_ = 0.0;
            CollateralRoundingMode_ roundingMode_ = CollateralRoundingMode_::Value_::None;
            InsideThresholdPolicy_ insideThresholdPolicy_ = InsideThresholdPolicy_::Value_::RespectMta;
            bool waiveMtaOnMaturityRelease_ = true;
            bool clampEffectiveDateToValuation_ = true;
            PaymentBoundary_ marginCallBoundary_ = PaymentBoundary_::Value_::PostPayment;
            int mporDays_ = 0;
            std::optional<Date_> finalMaturityDate_;
            std::optional<CollateralFxSpec_> fxSpec_;

            void Validate() const;

            [[nodiscard]] static CsaTerms_ Symmetric(const String_& nettingSetId,
                                                     double threshold,
                                                     double mta,
                                                     int mporDays = 0,
                                                     double independentAmount = 0.0);
        };

        struct CsaScheduleMap_ {
            // For each observation date index o:
            Vector_<bool> isMarginCallObs_;
            Vector_<bool> isPostMaturityCall_;
            // Observation index of the latest margin call date <= t_o - mporDays (or nullopt if before first call).
            Vector_<std::optional<size_t>> effectiveCallObsIndex_;
        };

        [[nodiscard]] double TargetCollateralBalance(double mtmInCsaCcy, const CsaTerms_& terms);

        [[nodiscard]] double AdvanceCollateralBalance(double mtmInCsaCcy,
                                                      double previousBalanceInCsaCcy,
                                                      const CsaTerms_& terms,
                                                      bool isPostMaturityRelease = false);

        [[nodiscard]] Date_ InferNettingSetFinalMaturity(const Vector_<XvaTrade_>& trades, const Vector_<size_t>& tradeIndices);

        [[nodiscard]] CsaScheduleMap_ BuildCsaScheduleMap(const ExposureClockGrid_& clockGrid,
                                                          const CsaTerms_& terms,
                                                          const std::optional<Date_>& inferredFinalMaturity = std::nullopt);

        // Evaluates one path's CSA settled balances (in CSA currency) and MPOR-frozen effective collateral
        // (converted back to reporting currency at close-out FX).
        // If fxRatesAtObs is null, reporting currency == CSA currency (FX == 1.0).
        void EvaluatePathCollateral(const CsaTerms_& terms,
                                    const CsaScheduleMap_& schedule,
                                    const double* marginMtmAtObs,
                                    const double* fxRatesAtObs,
                                    size_t numObs,
                                    Vector_<>* settledBalanceCsa,
                                    Vector_<>* effectiveCollateralRep);

        // Simulates correlated GBM FX spot paths for a foreign cash CSA on the observation dates of a GSR chunk.
        // Output layout: flat [localPath * numObs + obsIdx].
        void SimulateCollateralFxChunk(const GsrPathEngine_& engine,
                                       const GsrPathChunk_& chunk,
                                       const Vector_<Date_>& observationDates,
                                       const CollateralFxSpec_& fxSpec,
                                       Vector_<>* fxRatesOut);
    } // namespace Xva
} // namespace Dal
