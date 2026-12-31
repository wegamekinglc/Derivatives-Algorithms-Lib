#pragma once

#include <optional>

#include <dal/curve/discount.hpp>
#include <dal/curve/survival.hpp>
#include <dal/curve/survivaljacobian.hpp>
#include <dal/time/datetime.hpp>

namespace Dal {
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
