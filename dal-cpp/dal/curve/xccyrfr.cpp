#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <algorithm>
#include <cmath>

#include <dal/curve/compoundedois_internal.hpp>
#include <dal/curve/jointrate.hpp>
#include <dal/curve/xccyrfr_internal.hpp>
#include <dal/math/aad/jitrecord.hpp>

namespace Dal::XccyRfrInternal {
    namespace {
        Date_ PaymentDate(const XccyRfrLeg_& leg, Date_ date) {
            for (int remaining = leg.paymentLag_; remaining > 0;) {
                REQUIRE(date < Date::Maximum(), "RFR payment lag exceeds the supported date range");
                ++date;
                if (CompoundedOisInternal::IsBusiness(leg.calendar_, date))
                    --remaining;
            }
            return date;
        }

        void ValidateDates(const XccyRfrLeg_& leg) {
            REQUIRE(leg.paymentLag_ >= 0 && leg.boundaries_.size() >= 2, "Expected nonnegative payment lag and at least two RFR coupon dates");
            CompoundedOisInternal::ValidateCalendar(leg.calendar_, {});
            for (size_t i = 0; i < leg.boundaries_.size(); ++i) {
                const auto& date = leg.boundaries_[i];
                REQUIRE(date.IsValid() && (!i || leg.boundaries_[i - 1] < date) && CompoundedOisInternal::IsBusiness(leg.calendar_, date),
                        "Expected increasing business dates for " + leg.fixing_.indexName_);
            }
        }

        void Validate(const XccyRfrLeg_& leg) {
            REQUIRE(leg.currency_.String() && std::isfinite(leg.notional_) && leg.notional_ > 0., "Expected RFR currency and positive notional");
            REQUIRE(ValidFixingIdentity(leg.fixing_) && CalibrationInternal::ValidId(leg.fixing_.indexName_),
                    "Expected RFR index and publication time");
            REQUIRE(leg.basis_ == DayBasis_("ACT_360") || leg.basis_ == DayBasis_("ACT_365F"), "Expected ACT/360 or ACT/365F for RFR leg");
            ValidateDates(leg);
        }

        std::optional<double>
        PublishedRate(const CompoundedOisResolvedObservation_& row, const DateTime_& valuation, const MarketFixingSnapshot_& fixings) {
            if (!row.included_ || row.fixingTime_ > valuation)
                return {};
            const auto value = fixings.Find(row.fixingIndex_, row.fixingTime_);
            REQUIRE(value || row.fixingTime_ == valuation, "Missing RFR fixing for " + row.fixingIndex_ + " on " + Date::ToString(row.rateStart_));
            if (value)
                REQUIRE(std::isfinite(*value) && 1. + *value * row.compoundingAccrual_ > 0., "Invalid RFR fixing for " + row.fixingIndex_);
            return value;
        }

        template <class T_> void ValidateMarket(const Plan_& plan, const XccyMarketView_<T_>& cash, const T_& spread) {
            REQUIRE(cash.valuationTime_ == plan.valuation_ && cash.pair_ == plan.trade_.Pair() && cash.cash_ &&
                        cash.cash_->Collateral() == plan.trade_.collateral_ && cash.cash_->Matches(cash),
                    "RFR swap requires the prepared timestamp, currency pair and cash collateral agreement");
            REQUIRE(std::isfinite(AAD::Value(spread)) && std::isfinite(AAD::Value(cash.fxSpot_)) && AAD::Value(cash.fxSpot_) > 0.,
                    "Expected finite RFR spread and positive finite FX spot");
        }

        template <class T_> const Tape::DiscountCurve_<T_>* Projection(const XccyRfrLeg_& leg, const XccyRfrMarket_<T_>& market) {
            const auto found = market.projections_.find(leg.fixing_.indexName_);
            REQUIRE(found != market.projections_.end() && found->second && found->second->ccy_ == leg.currency_,
                    "Missing or wrong currency for RFR projection " + leg.fixing_.indexName_);
            return found->second.get();
        }

        CompoundedOisScriptSpec_ ScheduleSpec(const XccyRfrLeg_& leg) {
            const auto& dates = leg.boundaries_;
            CompoundedOisScriptSpec_ spec;
            spec.ruleId_ = "dal.compounded-ois-cashflows/2";
            spec.observationConvention_ = leg.observation_;
            CompoundedOisInternal::ValidateObservationConvention(spec);
            spec.calendar_ = leg.calendar_;
            spec.observationBasis_ = leg.basis_;
            spec.fixingIndex_ = leg.fixing_.indexName_;
            for (size_t i = 1; i < dates.size(); ++i)
                spec.coupons_.push_back({CalibrationInternal::OrdinalText(i), dates[i - 1], dates[i], PaymentDate(leg, dates[i])});
            return spec;
        }

        Leg_ ResolveObservations(const CompoundedOisScriptSpec_& spec,
                                 const FixingIdentity_& fixing,
                                 const DateTime_& valuation,
                                 const MarketFixingSnapshot_& fixings) {
            Script::ScriptValuationSettings_ settings;
            settings.evaluationDate_ = valuation.Date();
            Leg_ result;
            result.rows_ = CompoundedOisInternal::ResolveSchedule(spec, settings);
            result.history_.reserve(result.rows_.size());
            for (auto& row : result.rows_) {
                row.fixingTime_ = FixingDateTime(row.rateStart_, fixing);
                const auto value = PublishedRate(row, valuation, fixings);
                row.historicalRequired_ = value.has_value();
                result.history_.push_back(value);
                result.projected_ |= row.included_ && !value;
            }
            return result;
        }

        using Notional_ = XccyNotionalMode_::Value_;

        void ValidateResets(const XccyRfrSwap_& trade) {
            const auto& times = trade.fxFixingTimes_;
            if (trade.notionalMode_ == Notional_::FIXED) {
                REQUIRE(times.empty(), "Fixed RFR notionals cannot have FX reset fixings");
                return;
            }
            REQUIRE(trade.notionalMode_ == Notional_::RESETTABLE || trade.notionalMode_ == Notional_::MARK_TO_MARKET, "Invalid RFR notional mode");
            const auto& dates = trade.domestic_.boundaries_;
            REQUIRE(times.size() == dates.size() - 2, "Expected one FX fixing per interior domestic RFR boundary");
            for (size_t i = 0; i < times.size(); ++i) {
                REQUIRE(times[i].IsValid() && times[i].Date() <= dates[i + 1], "FX fixing must be valid and no later than the RFR reset date");
                REQUIRE(!i || times[i - 1] < times[i], "Expected increasing FX fixing times for RFR resets");
            }
        }

        std::optional<double>
        PublishedFx(const String_& key, const DateTime_& time, const DateTime_& valuation, const MarketFixingSnapshot_& fixings) {
            if (time > valuation)
                return {};
            const auto value = fixings.Find(key, time);
            REQUIRE(value || time == valuation, "Missing RFR reset fixing for " + key + " at " + DateTime::ToString(time));
            if (value)
                REQUIRE(std::isfinite(*value) && *value > 0., "Expected a positive finite RFR reset fixing for " + key);
            return value;
        }

        Vector_<Reset_> ResolveResets(const Plan_& plan, const MarketFixingSnapshot_& fixings) {
            const auto& times = plan.trade_.fxFixingTimes_;
            Vector_<Reset_> resets(times.size());
            if (times.empty())
                return resets;
            for (const auto& p : plan.payments_) {
                if (p.date_ < plan.valuation_.Date())
                    continue;
                for (size_t j = 0; j < p.FxCount(); ++j)
                    resets[p.period_ - j - 1].required_ = true;
            }
            const auto key = FxIndexName(plan.trade_.Pair());
            for (size_t i = 0; i < times.size(); ++i)
                if (resets[i].required_)
                    resets[i].history_ = PublishedFx(key, times[i], plan.valuation_, fixings);
            return resets;
        }

        size_t ResetPeriod(const XccyRfrSwap_& trade, bool foreign, size_t coupon) {
            return foreign || trade.notionalMode_ == Notional_::FIXED ? 0 : coupon;
        }

        void AddReset(const XccyRfrSwap_& trade, size_t period, double sign, Vector_<Payment_>* payments) {
            if (period && trade.notionalMode_ == Notional_::MARK_TO_MARKET)
                payments->push_back({trade.domestic_.boundaries_[period], false, -sign, 0., 0, 0, period, true});
        }

        Leg_ PrepareLeg(const Plan_& plan, bool foreign, const MarketFixingSnapshot_& fixings, Vector_<Payment_>* payments) {
            const auto& trade = plan.trade_;
            const auto& leg = plan.Terms(foreign);
            const auto& dates = leg.boundaries_;
            const bool spread = trade.spreadOnForeignLeg_ == foreign;
            const double sign = spread == trade.receiveNonSpreadPaySpread_ ? -1. : 1.;
            const auto spec = ScheduleSpec(leg);
            auto result = ResolveObservations(spec, leg.fixing_, plan.valuation_, fixings);
            if (trade.initialNotionalExchange_)
                payments->push_back({dates.front(), foreign, -sign, 0., 0, 0});
            size_t first = 0;
            for (size_t i = 0; i < spec.coupons_.size(); ++i) {
                size_t last = first;
                while (last < result.rows_.size() && result.rows_[last].couponRow_ == i)
                    ++last;
                const auto& coupon = spec.coupons_[i];
                const double tau = spread ? leg.basis_(coupon.start_, coupon.end_, nullptr) : 0.;
                const size_t period = ResetPeriod(trade, foreign, i);
                AddReset(trade, period, sign, payments);
                payments->push_back({coupon.payment_, foreign, sign, tau, first, last, period});
                first = last;
            }
            if (trade.finalNotionalExchange_)
                payments->push_back({dates.back(), foreign, sign, 0., 0, 0, ResetPeriod(trade, foreign, dates.size() - 2)});
            return result;
        }
    } // namespace

    Plan_::Plan_(const XccyRfrSwap_& trade, const DateTime_& valuation, const MarketFixingSnapshot_& fixings) : trade_(trade), valuation_(valuation) {
        REQUIRE(valuation.IsValid() && std::isfinite(trade.spread_), "Expected RFR valuation timestamp and finite spread");
        Validate(trade.domestic_);
        Validate(trade.foreign_);
        ValidateResets(trade);
        REQUIRE(!(trade.domestic_.currency_ == trade.foreign_.currency_) && trade.domestic_.fixing_.indexName_ != trade.foreign_.fixing_.indexName_,
                "Expected distinct RFR currencies and fixing keys");
        const auto& domestic = trade.domestic_.boundaries_;
        const auto& foreign = trade.foreign_.boundaries_;
        REQUIRE(domestic.front() == foreign.front() && domestic.back() == foreign.back(), "RFR legs require common start and maturity");
        domestic_ = PrepareLeg(*this, false, fixings, &payments_);
        foreign_ = PrepareLeg(*this, true, fixings, &payments_);
        resets_ = ResolveResets(*this, fixings);
        std::stable_sort(payments_.begin(), payments_.end(), [](const auto& a, const auto& b) { return a.date_ < b.date_; });
    }

    template <class T_> Inputs_<T_>::Inputs_(const Plan_& plan, const XccyRfrMarket_<T_>& market, const T_& spread) : plan_(plan), market_(market) {
        ValidateMarket(plan, market.cash_, spread);
        for (bool foreign : {false, true})
            if (plan.Leg(foreign).projected_)
                projections_[foreign] = Projection(plan.Terms(foreign), market);
        fx_.Resize(plan.resets_.size());
        for (size_t i = 0; i < plan.resets_.size(); ++i) {
            const auto& reset = plan.resets_[i];
            if (reset.required_)
                fx_[i] = reset.history_ ? T_(*reset.history_) : XccyFxForward(market.cash_, plan.trade_.fxFixingTimes_[i].Date());
        }
    }

    template <class T_> T_ Inputs_<T_>::DomesticNotional(size_t period) const {
        return period ? plan_.trade_.foreign_.notional_ * Fx(period) : T_(plan_.trade_.domestic_.notional_);
    }

    template <class T_> T_ Inputs_<T_>::Rate(bool foreign, size_t i) const {
        const auto& leg = plan_.Leg(foreign);
        if (leg.history_[i])
            return T_(*leg.history_[i]);
        const auto& row = leg.rows_[i];
        const T_ df = (*projections_[foreign])(row.rateStart_, row.rateEnd_);
        REQUIRE(AAD::Value(df) > 0. && std::isfinite(AAD::Value(df)), "Invalid forecast discount for " + row.fixingIndex_);
        const T_ rate = Tape::ForwardRateFromDf(df, row.rateAccrual_);
        REQUIRE(std::isfinite(AAD::Value(rate)) && 1. + AAD::Value(rate) * row.compoundingAccrual_ > 0., "Invalid RFR compounding factor");
        return rate;
    }

    template <class T_> T_ Inputs_<T_>::Discount(bool foreign, const Date_& date) const {
        const auto& cash = market_.cash_;
        const auto& block = foreign ? *cash.foreign_ : *cash.domestic_;
        return Tape::DiscountFromValuation(block.Discount(CollateralType_::Value_::OIS), plan_.valuation_, date, "Invalid RFR payment discount");
    }

    template <class T_> void Inputs_<T_>::Add(const Payment_& payment, const T_& pv, const T_& valueFactor, XccyRfrResult_<T_>* result) const {
        const auto& leg = plan_.Terms(payment.foreign_);
        result->payments_.push_back({payment.date_, leg.currency_, pv});
        result->pv_ += pv;
        if (payment.spreadAccrual_ > 0.) {
            if (payment.period_)
                result->spreadSensitivity_ += DomesticNotional(payment.period_) * (payment.sign_ * payment.spreadAccrual_) * valueFactor;
            else
                result->spreadSensitivity_ += (payment.sign_ * leg.notional_ * payment.spreadAccrual_) * valueFactor;
        }
        REQUIRE(std::isfinite(AAD::Value(result->pv_)) && std::isfinite(AAD::Value(result->spreadSensitivity_)), "Nonfinite RFR price or annuity");
    }

    template class Inputs_<double>;
    template class Inputs_<AAD::Number_>;
    template class Inputs_<AAD::Jit::RecordNumber_>;
} // namespace Dal::XccyRfrInternal

namespace Dal {
    PreparedXccyRfr_::PreparedXccyRfr_(const XccyRfrSwap_& trade, const DateTime_& valuation, const MarketFixingSnapshot_& fixings)
        : plan_(std::make_shared<const XccyRfrInternal::Plan_>(trade, valuation, fixings)) {}

    const XccyRfrSwap_& PreparedXccyRfr_::Trade() const { return plan_->trade_; }

    const Vector_<CompoundedOisResolvedObservation_>& PreparedXccyRfr_::Observations(const Ccy_& currency) const {
        if (currency == Trade().domestic_.currency_)
            return plan_->domestic_.rows_;
        REQUIRE(currency == Trade().foreign_.currency_, "Expected an RFR payment currency");
        return plan_->foreign_.rows_;
    }

    template <class T_> T_ XccyRfrResult_<T_>::ParSpread() const {
        REQUIRE(AAD::Value(spreadSensitivity_) != 0., "RFR par spread requires a remaining spread coupon");
        const T_ par = spread_ - pv_ / spreadSensitivity_;
        REQUIRE(std::isfinite(AAD::Value(par)), "Nonfinite RFR par spread");
        return par;
    }

    namespace {
        template <class T_>
        T_ PaymentPv(const XccyRfrInternal::Plan_& plan,
                     const XccyRfrInternal::Inputs_<T_>& inputs,
                     const XccyRfrInternal::Payment_& p,
                     const T_& amount,
                     const T_& factor) {
            if (!p.period_)
                return (p.sign_ * plan.Terms(p.foreign_).notional_) * amount * factor;
            const T_ current = inputs.DomesticNotional(p.period_);
            if (p.reset_)
                return p.sign_ * (current - inputs.DomesticNotional(p.period_ - 1)) * factor;
            return p.sign_ * current * amount * factor;
        }
    } // namespace

    template <class T_> XccyRfrResult_<T_> PreparedXccyRfr_::Evaluate(const XccyRfrMarket_<T_>& market, const T_& spread) const {
        const XccyRfrInternal::Inputs_<T_> inputs(*plan_, market, spread);
        XccyRfrResult_<T_> result{{}, T_(0.), spread, T_(0.)};
        for (const auto& p : plan_->payments_) {
            if (p.date_ < plan_->valuation_.Date())
                continue;
            const auto& rows = plan_->Leg(p.foreign_).rows_;
            T_ amount(1.);
            for (size_t i = p.first_; i < p.last_; ++i)
                amount *= 1. + rows[i].compoundingAccrual_ * inputs.Rate(p.foreign_, i);
            if (p.first_ != p.last_)
                amount = amount - 1. + spread * p.spreadAccrual_;
            T_ factor = inputs.Discount(p.foreign_, p.date_);
            if (p.foreign_)
                factor *= market.cash_.fxSpot_;
            const T_ pv = PaymentPv(*plan_, inputs, p, amount, factor);
            inputs.Add(p, pv, factor, &result);
        }
        return result;
    }

    template struct XccyRfrResult_<double>;
    template struct XccyRfrResult_<AAD::Number_>;
    template struct XccyRfrResult_<AAD::Jit::RecordNumber_>;
    template XccyRfrResult_<double> PreparedXccyRfr_::Evaluate(const XccyRfrMarket_<double>&, const double&) const;
    template XccyRfrResult_<AAD::Number_> PreparedXccyRfr_::Evaluate(const XccyRfrMarket_<AAD::Number_>&, const AAD::Number_&) const;
    template XccyRfrResult_<AAD::Jit::RecordNumber_>
    PreparedXccyRfr_::Evaluate(const XccyRfrMarket_<AAD::Jit::RecordNumber_>&, const AAD::Jit::RecordNumber_&) const;
} // namespace Dal
