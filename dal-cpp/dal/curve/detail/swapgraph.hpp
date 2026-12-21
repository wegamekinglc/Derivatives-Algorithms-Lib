#pragma once

#include <dal/curve/jointrate.hpp>

namespace Dal::Tape {
    struct SwapGraphStatistics_ {
        size_t builds_ = 0;
        size_t evaluations_ = 0;
        size_t coupons_ = 0;
        size_t nodes_ = 0;
    };
    [[nodiscard]] SwapGraphStatistics_ SwapGraphStatistics();

    struct SwapGraph_ {
        struct Coupon_ {
            size_t previous_, discount_, forecast_;
            double accrual_, basis_;
        };
        struct Output_ {
            size_t fixed_, floating_;
        };
        Vector_<std::pair<Date_, Date_>> discounts_;
        Vector_<Coupon_> coupons_;
        Vector_<Output_> outputs_;

        static SwapGraph_ Build(const Vector_<Handle_<YCInstrument_::Rate_>>& rates, const CollateralType_& collateral);

        template <class T_> struct Evaluated_ {
            Vector_<T_> swapRates_;
            Vector_<T_> annuities_;
        };

        template <class T_> Evaluated_<T_> EvaluateSwapRates(const DiscountCurve_<T_>& curve) const {
            Vector_<T_> discounts, sums;
            discounts.reserve(discounts_.size() + 1);
            discounts.emplace_back(1.0);
            for (const auto& [from, to] : discounts_)
                discounts.push_back(curve(from, to));
            sums.reserve(coupons_.size() + 1);
            sums.emplace_back(0.0);
            for (const auto& c : coupons_) {
                if (c.forecast_) {
                    const T_ fixing = ForwardRateFromDf(discounts[c.forecast_], c.basis_);
                    sums.emplace_back(sums[c.previous_] + fixing * c.accrual_ * discounts[c.discount_]);
                } else
                    sums.emplace_back(sums[c.previous_] + c.accrual_ * discounts[c.discount_]);
            }
            Evaluated_<T_> result;
            result.swapRates_.reserve(outputs_.size());
            result.annuities_.reserve(outputs_.size());
            for (const auto& output : outputs_) {
                const auto& annuity = sums[output.fixed_];
                REQUIRE(AAD::Value(annuity) > 0.0, "Swap pricing requires positive fixed-leg annuity");
                result.swapRates_.emplace_back(sums[output.floating_] / annuity);
                result.annuities_.emplace_back(annuity);
            }
            return result;
        }

        template <class T_> Vector_<T_> Evaluate(const DiscountCurve_<T_>& curve, const Vector_<>& quotes) const {
            auto evaluated = EvaluateSwapRates(curve);
            Vector_<T_> residuals;
            residuals.reserve(evaluated.swapRates_.size());
            for (size_t i = 0; i < evaluated.swapRates_.size(); ++i)
                residuals.emplace_back(evaluated.swapRates_[i] - quotes[i]);
            if constexpr (std::is_same_v<T_, AAD::Number_>)
                CountEvaluation();
            return residuals;
        }

        static void CountEvaluation();
    };
} // namespace Dal::Tape
