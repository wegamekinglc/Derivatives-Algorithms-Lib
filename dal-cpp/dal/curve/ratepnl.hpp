#pragma once

#include <dal/curve/eventcalibration.hpp>
#include <dal/curve/termcurves.hpp>

namespace Dal {
    struct EventRateSnapshot_ {
        PreparedEventCurve_ discount_, spread_;
        Vector_<EventRatePeriod_> periods_;
        Vector_<> quotes_;

        [[nodiscard]] Date_ Date() const;
    };

    struct TermPnlRoutes_ {
        TermCollateral_ collateral_;
        TermIndex_ base_, term_;
    };

    struct TermPnlPosition_ {
        String_ id_;
        TermCoupon_ coupon_;
        double quantity_ = 1.;
        // Amounts cover the signed position. An entry cost (including zero) identifies a new trade.
        std::optional<double> entryCost_, openingMark_, closingMark_;
    };

    struct RatePnlBucket_ {
        String_ id_;
        double synthetic_, moveBp_, dv01_, contribution_;
    };

    struct TermPnlResult_ {
        double opening_ = 0., closing_ = 0., settledCash_ = 0., entryCost_ = 0., total_ = 0.;
        double theta_ = 0., interpolation_ = 0., fixing_ = 0., delta_ = 0., capture_ = 0., newTrades_ = 0., residual_ = 0.;
        Vector_<RatePnlBucket_> buckets_;
    };

    // Two end-of-day marks, with today's observations published. Risk uses an independent AADET recording.
    [[nodiscard]] TermPnlResult_ ExplainTermPnl(const TermPnlRoutes_& routes,
                                                const EventRateSnapshot_& opening,
                                                const EventRateSnapshot_& closing,
                                                const Vector_<TermPnlPosition_>& positions,
                                                const Handle_<MarketFixingSnapshot_>& fixings,
                                                bool compiled = true);
} // namespace Dal
