#include <dal/platform/platform.hpp>

#include <dal/calibration/validation_internal.hpp>
#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/oistradescript.hpp>
#include <dal/curve/overnightintervals_internal.hpp>

namespace Dal {
    namespace {
        struct Period_ {
            SchedulePeriod_ schedule_;
            AccrualPeriod_ accrual_;
        };

        const FixedFloatTradeTerms_& Terms(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
            const auto* ois = std::get_if<OisTradeTerms_>(&trade.terms_);
            REQUIRE(ois && trade.instrumentType_ == RateInstrumentType_::Value_::OIS, "Expected an overnight swap trade");
            REQUIRE(trade.tradeDate_.IsValid() && market.valuationTime_.IsValid(), "Invalid OIS trade or valuation date");
            REQUIRE(trade.startDate_.IsValid() && trade.maturityDate_.IsValid() && trade.startDate_ < trade.maturityDate_, "Invalid OIS dates");
            REQUIRE(trade.currencyOrPair_ == market.resultCurrency_, "Expected an OIS market in the trade currency");
            REQUIRE(ValidFixingIdentity(ois->value_.fixingIdentity_), "Expected a valid overnight fixing identity");
            return ois->value_;
        }

        MarketFixingSnapshot_::values_t History(const RatePricingMarket_& market, const FixingIdentity_& identity) {
            // Script tables key observations by date. Select the exact native timestamp before mapping it to midnight.
            MarketFixingSnapshot_::values_t values;
            if (!market.fixings_)
                return values;
            const auto& histories = market.fixings_->Values();
            const auto found = histories.find(identity.indexName_);
            if (found != histories.end())
                for (const auto& [time, rate] : found->second)
                    if (time <= market.valuationTime_ && time == FixingDateTime(time.Date(), identity))
                        values[identity.indexName_][DateTime_(time.Date())] = rate;
            return values;
        }

        Script::ScriptValuationSettings_ Valuation(const RatePricingMarket_& market, const FixingIdentity_& identity) {
            Script::ScriptValuationSettings_ result;
            const auto today = market.valuationTime_.Date();
            const auto publication = FixingDateTime(today, identity);
            result.evaluationDate_ = today;
            result.fixings_.reset(new MarketFixingSnapshot_(History(market, identity)));
            if (publication < market.valuationTime_ || result.fixings_->Find(identity.indexName_, DateTime_(today)))
                result.todayFixingPolicy_ = TodayFixingPolicy_::Value_::REQUIREHISTORICAL;
            return result;
        }

        HolidayCenterData_ Calendar(const Holidays_& holidays, const Date_& first, const Date_& last) {
            HolidayCenterData_ result("OIS-FIXING", {});
            for (auto day = first;; ++day) {
                if (Date::IsWeekEnd(day)) {
                    if (holidays.IsWorkWeekends(day))
                        result.workWeekends_.push_back(day);
                } else if (holidays.IsHoliday(day)) {
                    result.holidays_.push_back(day);
                }
                if (day == last)
                    return result;
            }
        }

        void Floating(const RateTradeDefinition_& trade, const FixedFloatTradeTerms_& terms, CompoundedOisScriptSpec_* result) {
            const auto& index = terms.floatIndex_;
            const auto periods =
                BuildLegPeriods<Period_>(trade.startDate_, trade.maturityDate_, terms.floatLeg_, index.fixingLag_, index.fixingHolidays_);
            REQUIRE(!periods.empty(), "Expected overnight coupons");
            auto first = periods.front().schedule_.accrualStart_;
            auto last = periods.back().schedule_.accrualEnd_;
            for (const auto& period : periods) {
                const auto& s = period.schedule_;
                const auto id = "coupon-" + CalibrationInternal::OrdinalText(result->coupons_.size());
                result->coupons_.push_back({id, s.accrualStart_, s.accrualEnd_, s.paymentDate_});
                OvernightInternal::ForEach(s.accrualStart_, s.accrualEnd_, index, [&](const auto& interval) {
                    first = std::min(first, interval.rateStart_);
                    last = std::max(last, interval.rateEnd_);
                    if (index.fixingLag_ == 0)
                        result->observations_.push_back({interval.start_, interval.end_, DateTime_(interval.rateStart_),
                                                         index.dayBasis_(interval.start_, interval.end_, nullptr), id, interval.rateStart_,
                                                         interval.rateEnd_});
                });
            }
            result->calendar_ = Calendar(index.fixingHolidays_, first, last);
            if (index.fixingLag_ > 0) {
                result->ruleId_ = "dal.compounded-ois-cashflows/2";
                result->observationConvention_ =
                    CompoundedOisObservationConvention_{CompoundedOisObservationMode_::Value_::Lookback, index.fixingLag_, 0};
            }
        }

        CompoundedOisScriptSpec_ Contract(const RateTradeDefinition_& trade, const FixedFloatTradeTerms_& terms) {
            CompoundedOisScriptSpec_ result;
            result.instrumentId_ = trade.instrumentId_;
            result.direction_ = terms.payFixed_ ? "PayFixed" : "ReceiveFixed";
            result.currency_ = result.collateralCurrency_ = trade.currencyOrPair_;
            result.collateralType_ = terms.floatIndex_.collateral_;
            result.discountRoute_ = "DF." + terms.discountComponentKey_;
            result.projectionRoute_ = "ON." + terms.forecastComponentKey_;
            result.notional_ = terms.notional_;
            result.coupon_ = terms.contractRate_;
            result.fixingIndex_ = terms.fixingIdentity_.indexName_;
            result.observationBasis_ = terms.floatIndex_.dayBasis_;
            result.fixedBasis_ = terms.fixedLeg_.dayBasis_;
            const auto fixed = BuildLegPeriods<Period_>(trade.startDate_, trade.maturityDate_, terms.fixedLeg_, 0, Holidays::None());
            for (const auto& period : fixed) {
                const auto& s = period.schedule_;
                result.fixedLeg_.push_back({s.accrualStart_, s.accrualEnd_, s.paymentDate_, period.accrual_.dcf_});
            }
            Floating(trade, terms, &result);
            return result;
        }

        Handle_<DiscountCurve_> Component(const RatePricingMarket_& market, const String_& key) {
            const auto found = market.curveComponents_.find(key);
            REQUIRE(!key.empty() && found != market.curveComponents_.end() && found->second, "Missing OIS curve component " + key);
            REQUIRE(found->second->ccy_ == market.resultCurrency_, "Expected a same-currency OIS curve");
            return found->second;
        }

        void SetCandidate(const DiscountCurve_& curve, CurveScriptEvaluationRequest_* result) {
            auto& g = result->geometry_;
            g.today_ = *result->valuation_.evaluationDate_;
            const auto state = InspectCurveParameters(curve, g.today_);
            const auto& def = state.definition_;
            REQUIRE(def.anchorDate_ == g.today_, "Expected the OIS target anchor to match the valuation date");
            g.curveName_ = def.name_;
            g.ccy_ = def.ccy_;
            g.parameterization_ = def.parameterization_;
            g.logDfScheme_ = def.logDfScheme_;
            g.liborBasis_ = def.dayCount_;
            g.baseCurve_ = state.passiveBase_;
            g.knotDates_ = def.nodeDates_;
            if (def.parameterization_ == CurveParameterization_::Value_::ZERO_RATE)
                g.knotDates_.erase(g.knotDates_.begin());
            result->parameters_ = state.passiveParameters_;
        }
    } // namespace

    CurveScriptEvaluationRequest_
    MakeOisTradeScriptRequest(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const String_& activeComponent) {
        const auto& terms = Terms(trade, market);
        const bool discount = activeComponent == terms.discountComponentKey_;
        const bool forecast = activeComponent == terms.forecastComponentKey_;
        REQUIRE(discount || forecast, "Expected the OIS discount or forecast component");
        const auto df = Component(market, terms.discountComponentKey_);
        const auto on = Component(market, terms.forecastComponentKey_);
        CurveScriptEvaluationRequest_ result;
        result.valuation_ = Valuation(market, terms.fixingIdentity_);
        const auto contract = Contract(trade, terms);
        result.compoundedOis_ = PrepareCompoundedOis(contract, result.valuation_);
        SetCandidate(discount ? *df : *on, &result);
        result.geometry_.calibrateDiscountCurve_ = discount;
        const auto collateral = contract.collateralType_;
        result.market_.routes_ = {{contract.discountRoute_, false, collateral, {}},
                                  {contract.projectionRoute_, true, collateral, {}, true, discount && forecast}};
        if (!discount) {
            result.geometry_.targetOvernightRoute_ = contract.projectionRoute_;
            result.market_.discountCurves_[collateral] = df;
        }
        if (!forecast)
            result.market_.overnightCurves_[CalibrationInternal::Bytes(contract.projectionRoute_)] = on;
        return result;
    }
} // namespace Dal
