#include <dal/curve/ratecashflowpricing.hpp>
#include <dal/protocol/cashflowexplanation.hpp>

namespace Dal {
    CashflowExplanation_ ExplainCashflows(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
        const auto coupons = ExplainIrsCashflows(trade, market);
        const auto& terms = std::get<IrsTradeTerms_>(trade.terms_).value_;
        const Date_ today = market.valuationTime_.Date();
        CashflowExplanation_ report{trade.instrumentId_, today, trade.currencyOrPair_, terms.discountComponentKey_, {}, 0.0, {}};
        report.rows_.reserve(coupons.size());
        for (const auto& coupon : coupons) {
            report.rows_.emplace_back();
            auto& row = report.rows_.back();
            row.stream_ = coupon.leg_;
            row.period_ = coupon.period_;
            row.paymentDate_ = coupon.paymentDate_;
            row.entitlement_ = "HELD";
            row.paymentState_ = PaymentState(coupon.paymentDate_, today);
            if (coupon.fixingTime_) {
                row.amountDate_ = coupon.fixingTime_->Date();
                row.fixings_.push_back({coupon.indexName_, *coupon.fixingTime_, coupon.rateSource_});
            }
            row.deliveryProbability_ = 1.0;
            row.expectedAmount_ = coupon.amount_;
            row.pv_ = coupon.pv_;
            if (report.pv_ && row.pv_)
                *report.pv_ += *row.pv_;
            else
                report.pv_.reset();
        }
        return report;
    }
} // namespace Dal
