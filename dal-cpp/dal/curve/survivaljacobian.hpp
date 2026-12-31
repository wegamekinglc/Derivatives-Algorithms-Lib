#pragma once

#include <dal/curve/discount.hpp>
#include <dal/curve/survival.hpp>
#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/time/date.hpp>

namespace Dal {
    struct CdsSchedule_ {
        Date_ valuationDate_;
        Vector_<Date_> premiumDates_;
        double recovery_ = 0.4;
        bool accrueOnDefault_ = true;
        int settlementDays_ = 0;
    };

    struct CdsQuote_ {
        Date_ maturity_;
        double spread_;
    };

    struct CdsPeriod_ {
        Date_ end_;
        double survival_;
        double defaultProbability_;
        double scheduledAnnuity_;
        double accruedAnnuity_;
        double protectionPv_;
    };

    struct CdsValue_ {
        Vector_<CdsPeriod_> periods_;
        double premiumAnnuity_;
        double protectionPv_;
        double fairSpread_;
        double spreadPv01_;
        double pv_;
    };

    struct CdsHazardJacobian_ {
        Vector_<HazardPillar_> hazards_;
        // Lower-triangular matrix: entry (i, j) = d(hazard_i) / d(spread_j).
        Matrix_<> dHazardDSpread_;
        bool usedCompiledJit_ = false;
    };

    [[nodiscard]] CdsValue_ PriceCreditDefaultSwap(const CdsSchedule_& schedule,
                                                   double notional,
                                                   double spread,
                                                   const Vector_<HazardPillar_>& hazards,
                                                   const DiscountCurve_& discount);

    [[nodiscard]] Vector_<HazardPillar_> BootstrapCdsHazards(const CdsSchedule_& schedule,
                                                             const Vector_<CdsQuote_>& quotes,
                                                             const DiscountCurve_& discount);

    [[nodiscard]] CdsHazardJacobian_ BootstrapCdsHazardJacobian(const CdsSchedule_& schedule,
                                                                const Vector_<CdsQuote_>& quotes,
                                                                const DiscountCurve_& discount);
} // namespace Dal
