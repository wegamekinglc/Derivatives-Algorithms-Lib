#include <dal-public/src/assetcashflowsinternal.hpp>

namespace Dal {
    namespace {
        void ValidateForward(const Date_& valuationDate, const Date_& maturity, double spot, double strike) {
            REQUIRE(valuationDate.IsValid() && maturity >= valuationDate, "Invalid equity forward dates");
            REQUIRE(std::isfinite(spot) && spot > 0. && std::isfinite(strike), "Invalid equity spot or forward strike");
        }

        void ValidateDividend(const DividendEvent_& dividend, const Date_& previous) {
            REQUIRE(dividend.exDate_ > previous && dividend.payment_ >= dividend.exDate_, "Invalid or unordered dividend dates");
            REQUIRE(std::isfinite(dividend.cash_) && dividend.cash_ >= 0. && dividend.fraction_ >= 0. && dividend.fraction_ < 1., "Invalid dividend");
        }
    } // namespace

    DividendForwardValue_ PriceDividendForward(const Date_& valuationDate,
                                              const Date_& maturity,
                                              double spot,
                                              double strike,
                                              const Vector_<DividendEvent_>& dividends,
                                              const DiscountCurve_& discount) {
        ValidateForward(valuationDate, maturity, spot, strike);
        DividendForwardValue_ result{};
        double prepaid = spot;
        Date_ previous;
        for (const auto& dividend : dividends) {
            ValidateDividend(dividend, previous);
            previous = dividend.exDate_;
            if (dividend.exDate_ <= valuationDate || dividend.exDate_ > maturity)
                continue;
            const double exDf = AssetCashflows::Discount(discount, valuationDate, dividend.exDate_);
            const double payDf = AssetCashflows::Discount(discount, valuationDate, dividend.payment_);
            const double after = prepaid * (1. - dividend.fraction_) - dividend.cash_ * payDf;
            REQUIRE(after > 0. && std::isfinite(prepaid / exDf), "Invalid equity level at dividend jump");
            result.events_.push_back({dividend.exDate_, dividend.payment_, dividend.cash_, dividend.fraction_, prepaid / exDf, after / exDf,
                                      -payDf, -prepaid});
            prepaid = after;
        }
        const double df = AssetCashflows::Discount(discount, valuationDate, maturity);
        result.forward_ = prepaid / df;
        result.pv_ = prepaid - strike * df;
        REQUIRE(std::isfinite(result.forward_) && std::isfinite(result.pv_), "Non-finite dividend forward value");

        // Each later proportional jump scales both sensitivities of an earlier event.
        result.delta_ = 1.;
        for (auto event = result.events_.rbegin(); event != result.events_.rend(); ++event) {
            event->cashSensitivity_ *= result.delta_;
            event->fractionSensitivity_ *= result.delta_;
            result.delta_ *= 1. - event->fraction_;
        }
        return result;
    }
} // namespace Dal
