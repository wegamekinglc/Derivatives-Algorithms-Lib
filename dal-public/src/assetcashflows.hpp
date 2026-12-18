#pragma once

#include <optional>

#include <dal/curve/discount.hpp>
#include <dal/time/datetime.hpp>

namespace Dal {
    struct CdsSchedule_ {
        Date_ valuationDate_;
        Vector_<Date_> premiumDates_;
        double recovery_ = 0.4;
        bool accrueOnDefault_ = true;
        int settlementDays_ = 0;
    };

    struct HazardPillar_ {
        Date_ through_;
        double hazard_;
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

    CdsValue_ PriceCreditDefaultSwap(const CdsSchedule_& schedule,
                                    double notional,
                                    double spread,
                                    const Vector_<HazardPillar_>& hazards,
                                    const DiscountCurve_& discount);

    Vector_<HazardPillar_> BootstrapCdsHazards(const CdsSchedule_& schedule, const Vector_<CdsQuote_>& quotes, const DiscountCurve_& discount);

    struct CpiMonth_ {
        Date_ month_;
        DateTime_ publication_;
        std::optional<double> fixing_;
        std::optional<double> forecast_;
    };

    struct ZeroCouponInflationSwap_ {
        Date_ start_;
        Date_ end_;
        Date_ payment_;
        int lagMonths_;
        bool interpolate_;
        double years_;
        double notional_;
        double fixedRate_;
    };

    struct CpiContribution_ {
        Date_ month_;
        bool published_;
        double level_;
        double sensitivity_;
    };

    struct InflationSwapValue_ {
        double startIndex_;
        double endIndex_;
        double fairRate_;
        double fixedRatePv01_;
        double pv_;
        Vector_<CpiContribution_> months_;
    };

    InflationSwapValue_ PriceZeroCouponInflationSwap(const ZeroCouponInflationSwap_& deal,
                                                    const DateTime_& valuation,
                                                    const Vector_<CpiMonth_>& months,
                                                    const DiscountCurve_& discount);

    struct DividendEvent_ {
        Date_ exDate_;
        Date_ payment_;
        double cash_;
        double fraction_ = 0.0;
    };

    struct DividendJump_ {
        Date_ exDate_;
        Date_ payment_;
        double cash_;
        double fraction_;
        double before_;
        double after_;
        double cashSensitivity_;
        double fractionSensitivity_;
    };

    struct DividendForwardValue_ {
        double forward_;
        double pv_;
        double delta_;
        Vector_<DividendJump_> events_;
    };

    DividendForwardValue_ PriceDividendForward(const Date_& valuationDate,
                                              const Date_& maturity,
                                              double spot,
                                              double strike,
                                              const Vector_<DividendEvent_>& dividends,
                                              const DiscountCurve_& discount);
} // namespace Dal
