#include <dal/platform/platform.hpp>

#include <dal/calibration/validation_internal.hpp>
#include <dal/curve/termcurves.hpp>

namespace Dal {
    namespace {
        double Validate(const TermCoupon_& coupon) {
            REQUIRE(coupon.fixing_.IsValid() && coupon.fixing_ <= coupon.start_, "Expected fixing on or before accrual start");
            REQUIRE(coupon.payment_.IsValid() && coupon.payment_ >= coupon.end_, "Expected payment on or after accrual end");
            REQUIRE(std::isfinite(coupon.notional_) && coupon.notional_ > 0. && std::isfinite(coupon.strike_), "Invalid term coupon economics");
            const auto validateIndex = [&](const TermIndex_& index) {
                (void)coupon.collateral_.ProjectionRoute(index);
                (void)Index::TermRate_(index, coupon.start_, coupon.end_, coupon.basis_);
            };
            validateIndex(coupon.receive_);
            if (coupon.pay_)
                validateIndex(*coupon.pay_);
            return coupon.basis_(coupon.start_, coupon.end_, nullptr);
        }

        String_ Expression(const TermCoupon_& coupon, double accrual) {
            const auto fix = [&](const TermIndex_& index) {
                const Index::TermRate_ rate(index, coupon.start_, coupon.end_, coupon.basis_);
                return "FIX(" + rate.Name() + "," + Date::ToString(coupon.fixing_) + ")";
            };
            auto net = fix(coupon.receive_);
            if (coupon.pay_)
                net += "-" + fix(*coupon.pay_);
            return "PAY PAYS N*(" + CalibrationInternal::NumberText(accrual) + "*(" + net + "-K))";
        }
    } // namespace

    double TermCurveBook_::Price(const TermCoupon_& coupon, const Script::ScriptValuationSettings_& valuation) const {
        const double accrual = Validate(coupon);
        REQUIRE(valuation.evaluationDate_ && valuation.evaluationDate_->IsValid() && valuation.fixings_, "Expected explicit date and fixings");
        REQUIRE(valuation.todayFixingPolicy_.String(), "Expected a term fixing policy");
        const auto today = *valuation.evaluationDate_;
        REQUIRE(today <= coupon.payment_, "Expected an unsettled term coupon");
        const bool past =
            coupon.fixing_ < today || (coupon.fixing_ == today && valuation.todayFixingPolicy_ == TodayFixingPolicy_::Value_::REQUIREHISTORICAL);
        const auto rate = [&](const TermIndex_& index) {
            if (past)
                return valuation.fixings_->Require(index.FixingKey(), DateTime_(coupon.fixing_, 0.), "Term coupon");
            return Forward(coupon.collateral_, Index::TermRate_(index, coupon.start_, coupon.end_, coupon.basis_));
        };
        const double net = rate(coupon.receive_) - (coupon.pay_ ? rate(*coupon.pay_) : 0.) - coupon.strike_;
        const double pv = coupon.notional_ * accrual * net * Discount(coupon.collateral_, today, coupon.payment_);
        REQUIRE(std::isfinite(pv), "Invalid term coupon PV");
        return pv;
    }

    Handle_<CalibrationInstrument_> NewTermCouponScriptInstrument(const String_& id, const TermCoupon_& coupon) {
        using namespace CalibrationInternal;
        const auto expression = Expression(coupon, Validate(coupon));
        ScriptInstrumentDefinitionSpec_ spec;
        auto& header = spec.header_;
        header.payCurrency_ = header.resultCurrency_ = header.collateralCurrency_ = coupon.collateral_.currency_;
        header.collateralType_ = coupon.collateral_.type_;
        header.conventionSet_ = "dal.term-rates/1";
        header.discountRoute_ = coupon.collateral_.DiscountRoute();
        const auto price = CalibrationValueUnit_::Parse("Price:" + String_(header.payCurrency_.String()));
        const auto unit = CalibrationValueUnit_::Parse(coupon.pay_ ? "BasisSpread" : "Rate");
        spec.source_.rows_ = {{ScriptSourceRowKind_::Value_::Definition, "N", NumberText(coupon.notional_)},
                              {ScriptSourceRowKind_::Value_::Definition, "K", NumberText(coupon.strike_)},
                              {ScriptSourceRowKind_::Value_::Event, Date::ToString(coupon.payment_), expression}};
        spec.parameters_ = {{"N", ScriptParameterType_::Value_::Real, price, ScriptParameterRole_::Value_::Notional, true, 0., {}, false, true},
                            {"K", ScriptParameterType_::Value_::Real, unit, ScriptParameterRole_::Value_::Coupon, true}};
        const auto kind = coupon.pay_ ? CalibrationMeasureKind_::Value_::ParAffineSpread : CalibrationMeasureKind_::Value_::ParAffineRate;
        spec.measures_ = {{"Price", CalibrationMeasureKind_::Value_::Price, "PAY", {}, price},
                          {coupon.pay_ ? "BasisSpread" : "ParRate", kind, "PAY", String_("K"), unit, -1, 1.e-12}};
        return NewScriptCalibrationInstrument({id, NewScriptInstrumentDefinition(spec), {}, coupon.payment_});
    }
} // namespace Dal
