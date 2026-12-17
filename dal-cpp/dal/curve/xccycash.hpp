#pragma once

#include <dal/curve/xccypricing.hpp>

namespace Dal {
    template <class T_ = double> class XccyCashCurveBook_;

    template <class T_> class XccyCashRoutes_ {
        friend class XccyCashCurveBook_<T_>;
        XccyCashCollateral_ collateral_;
        Date_ scheduleDate_;
        std::map<Ccy_, Tape::JointCurveBlock_<T_>> blocks_;
        Vector_<Handle_<Tape::DiscountCurve_<T_>>> curves_;

        [[nodiscard]] const Tape::JointCurveBlock_<T_>& Block(const Ccy_& currency) const {
            const auto found = blocks_.find(currency);
            REQUIRE(found != blocks_.end(), "Missing XCCY cash curve for " + collateral_.Agreement() + " in " + currency.String());
            return found->second;
        }

    public:
        explicit XccyCashRoutes_(const XccyCashCollateral_& collateral) : collateral_(collateral) {}
        [[nodiscard]] const XccyCashCollateral_& Collateral() const { return collateral_; }
        [[nodiscard]] bool Matches(const XccyMarketView_<T_>& view) const {
            const auto domestic = blocks_.find(view.pair_.domestic_);
            const auto foreign = blocks_.find(view.pair_.foreign_);
            return (!scheduleDate_.IsValid() || view.valuationTime_.Date() == scheduleDate_) && !view.basis_ &&
                   view.collateralCurrency_ == collateral_.Currency() && domestic != blocks_.end() && foreign != blocks_.end() &&
                   view.domestic_ == &domestic->second && view.foreign_ == &foreign->second;
        }
    };

    template <class T_> bool MatchesXccyCollateral(const CrossCurrencySwapConfig_& config, const XccyMarketView_<T_>& market) {
        if (config.cashCollateral_)
            return market.cash_ && market.cash_->Collateral() == *config.cashCollateral_ && market.cash_->Matches(market);
        return !market.cash_ && market.collateralCurrency_ == config.pair_.domestic_;
    }

    template <class T_> class XccyCashCurveBook_ {
        using Curve_ = Handle_<Tape::DiscountCurve_<T_>>;
        std::map<std::pair<Ccy_, String_>, XccyCashRoutes_<T_>> routes_;

        [[nodiscard]] const XccyCashRoutes_<T_>& Find(const XccyCashCollateral_& csa) const {
            const auto found = routes_.find({csa.Currency(), csa.Agreement()});
            REQUIRE(found != routes_.end(), "Unknown XCCY cash agreement " + csa.Agreement());
            return found->second;
        }

        void InsertDiscount(const XccyCashCollateral_& csa, const Curve_& curve) {
            REQUIRE(curve && curve->ccy_.String(), "Expected an effective discount curve with a currency");
            auto& routes = routes_.try_emplace(std::make_pair(csa.Currency(), csa.Agreement()), csa).first->second;
            auto& block = routes.blocks_[curve->ccy_];
            REQUIRE(block.discountCurves.empty(), "Duplicate XCCY cash discount curve for " + csa.Agreement());
            routes.curves_.push_back(curve);
            block.discountCurves.emplace(CollateralType_::Value_::OIS, curve.get());
            block.strictRouting_ = true;
        }

    public:
        void AddDiscount(const XccyCashCollateral_& csa, const Curve_& curve) {
            REQUIRE(!csa.IsScheduled(), "Use Scheduled to bind the discount curves for an XCCY cash schedule");
            InsertDiscount(csa, curve);
        }

        [[nodiscard]] XccyCashCurveBook_ Scheduled(const XccyCashSchedule_& schedule, const CurrencyPair_& pair, const Date_& valuation) const;

        void AddProjection(const XccyCashCollateral_& csa, const PeriodLength_& tenor, const Curve_& curve) {
            REQUIRE(curve && curve->ccy_.String() && tenor.String(), "Expected a projection curve with a currency and tenor");
            auto found = routes_.find({csa.Currency(), csa.Agreement()});
            REQUIRE(found != routes_.end(), "Missing XCCY cash agreement " + csa.Agreement());
            auto& routes = found->second;
            auto block = routes.blocks_.find(curve->ccy_);
            REQUIRE(block != routes.blocks_.end(), "Register the XCCY cash discount curve before projections");
            auto& forwards = block->second.forwardCurves;
            REQUIRE(forwards.count(tenor) == 0, "Duplicate XCCY cash projection for " + csa.Agreement());
            routes.curves_.push_back(curve);
            forwards.emplace(tenor, curve.get());
        }

        // Views borrow the two blocks from this book. Effective discounts already include the FX basis.
        [[nodiscard]] XccyMarketView_<T_>
        Bind(const XccyCashCollateral_& csa, const CurrencyPair_& pair, const DateTime_& valuation, const T_& spot) const& {
            const auto& routes = Find(csa);
            REQUIRE(!routes.scheduleDate_.IsValid() || routes.scheduleDate_ == valuation.Date(),
                    "Rebuild the XCCY cash schedule for this valuation date");
            return {valuation, pair, csa.Currency(), spot, &routes.Block(pair.domestic_), &routes.Block(pair.foreign_), nullptr, &routes};
        }
        XccyMarketView_<T_> Bind(const XccyCashCollateral_&, const CurrencyPair_&, const DateTime_&, const T_&) const&& = delete;
    };
} // namespace Dal
