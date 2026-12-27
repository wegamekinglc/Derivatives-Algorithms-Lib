#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <future>
#include <limits>
#include <optional>
#include <set>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <vector>

#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/jointrate.hpp>
#include <dal/curve/overnightintervals_internal.hpp>
#include <dal/curve/passivediscountcurve_internal.hpp>
#include <dal/curve/quoteriskaggregation.hpp>
#include <dal/curve/quoteriskmapping.hpp>
#include <dal/curve/quoteriskprovenance_internal.hpp>
#include <dal/curve/ratecashflowpricing.hpp>
#include <dal/curve/ratecashflowpricing_internal.hpp>
#include <dal/curve/rateparameterjacobian.hpp>
#include <dal/curve/ratestructuraljacobian_internal.hpp>
#include <dal/curve/ratetradeobjective_internal.hpp>
#include <dal/curve/xccycalibration_internal.hpp>
#include <dal/curve/xccyfxspotrefit.hpp>
#include <dal/curve/xccyinstrument.hpp>
#include <dal/curve/xccypricing.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/curve/ycpwlf.hpp>
#include <dal/curve/yczerorate.hpp>
#include <dal/math/aad/structuraljacobiannative.hpp>
#include <dal/math/matrix/matrixarithmetic.hpp>
#include <dal/time/dateincrement.hpp>

namespace Dal {
#include <dal/auto/MG_RateInstrumentType_enum.inc>

    namespace {
        static_assert(std::variant_size_v<RateTradeTerms_> == 7);

        struct CouponPeriod_ {
            SchedulePeriod_ schedule_;
            AccrualPeriod_ accrual_;
        };

        Vector_<CouponPeriod_>
        BuildCouponPeriods(const RateTradeDefinition_& trade, const RateLegConvention_& leg, int fixingLag, const Holidays_& fixingHolidays) {
            REQUIRE(fixingLag >= 0, "Rate pricing requires a non-negative fixing lag");
            RateCashflowPricingInternal::RecordRateCashflowLegBuild();
            const auto* irs = std::get_if<IrsTradeTerms_>(&trade.terms_);
            const auto generation = irs ? irs->generation_ : DateGeneration_(DateGeneration_::Value_::Forward);
            return BuildLegPeriods<CouponPeriod_>(trade.startDate_, trade.maturityDate_, leg, fixingLag, fixingHolidays, generation);
        }

        class PreparedCashflows_ {
            struct Leg_ {
                const RateLegConvention_* convention_ = nullptr;
                Vector_<CouponPeriod_> periods_;
                std::exception_ptr error_;
            };
            std::array<Leg_, 2> legs_;

        public:
            explicit PreparedCashflows_(const RateTradeDefinition_& trade) {
                int index = 0;
                const auto prepare = [&](const RateLegConvention_& convention, int fixingLag, const Holidays_& holidays) {
                    auto& leg = legs_[index++];
                    leg.convention_ = &convention;
                    try {
                        leg.periods_ = BuildCouponPeriods(trade, convention, fixingLag, holidays);
                    } catch (const std::exception&) {
                        // Replay at the original leg-consumption boundary to retain failure precedence.
                        leg.error_ = std::current_exception();
                    }
                };
                std::visit(
                    [&](const auto& terms) {
                        using terms_t = std::decay_t<decltype(terms)>;
                        if constexpr (std::is_same_v<terms_t, IrsTradeTerms_> || std::is_same_v<terms_t, OisTradeTerms_>) {
                            prepare(terms.value_.floatLeg_, terms.value_.floatIndex_.fixingLag_, terms.value_.floatIndex_.fixingHolidays_);
                            prepare(terms.value_.fixedLeg_, 0, Holidays::None());
                        } else if constexpr (std::is_same_v<terms_t, BasisTradeTerms_>) {
                            prepare(terms.spreadLeg_, terms.spreadIndex_.fixingLag_, terms.spreadIndex_.fixingHolidays_);
                            prepare(terms.referenceLeg_, terms.referenceIndex_.fixingLag_, terms.referenceIndex_.fixingHolidays_);
                        }
                    },
                    trade.terms_);
            }

            const Vector_<CouponPeriod_>& Leg(const RateLegConvention_& convention) const {
                for (const auto& leg : legs_) {
                    if (leg.convention_ != &convention)
                        continue;
                    if (leg.error_)
                        std::rethrow_exception(leg.error_);
                    return leg.periods_;
                }
                THROW("Prepared rate trade does not own the requested leg");
            }
        };

        using PreparedCashflowMap_ = std::map<const RateTradeDefinition_*, PreparedCashflows_>;

        // Owned by one valuation request. Each leg is prepared at its original validation
        // boundary, then read unchanged by diagnostics, passive pricing and active sweeps.
        // Only date/accrual geometry is retained; no curve values or tape objects are cached.
        class RequestCashflows_ {
            struct Leg_ {
                const RateLegConvention_* convention_ = nullptr;
                Vector_<CouponPeriod_> periods_;
            };
            std::array<Leg_, 2> legs_;
            const PreparedCashflows_* prepared_ = nullptr;

        public:
            RequestCashflows_() = default;
            explicit RequestCashflows_(const PreparedCashflows_* prepared) : prepared_(prepared) {}

            const Vector_<CouponPeriod_>&
            Leg(const RateTradeDefinition_& trade, const RateLegConvention_& convention, int fixingLag, const Holidays_& fixingHolidays) {
                if (prepared_)
                    return prepared_->Leg(convention);
                for (const auto& leg : legs_)
                    if (leg.convention_ == &convention)
                        return leg.periods_;
                for (auto& leg : legs_) {
                    if (!leg.convention_) {
                        leg.periods_ = BuildCouponPeriods(trade, convention, fixingLag, fixingHolidays);
                        leg.convention_ = &convention;
                        return leg.periods_;
                    }
                }
                THROW("Rate cashflow request exceeds the supported two-leg structure");
            }
        };

        bool UsesCouponLegs(const RateTradeDefinition_& trade) {
            return std::holds_alternative<IrsTradeTerms_>(trade.terms_) || std::holds_alternative<OisTradeTerms_>(trade.terms_) ||
                   std::holds_alternative<BasisTradeTerms_>(trade.terms_);
        }

        RatePricingTradeResult_
        PriceRateTradePrepared(const RateTradeDefinition_& trade, const RatePricingMarket_& market, RequestCashflows_* cashflows);

        Date_ FixingDate(const Date_& accrualStart, const RateIndexConvention_& index) {
            if (index.fixingLag_ == 0)
                return accrualStart;
            REQUIRE(index.fixingLag_ > 0, "Rate pricing requires a non-negative fixing lag");
            return Date::NBusDays(index.fixingLag_, index.fixingHolidays_)->BackFrom(accrualStart);
        }

        DateTime_ FixingTime(const Date_& accrualStart, const RateIndexConvention_& index, const FixingIdentity_& identity) {
            REQUIRE(ValidFixingIdentity(identity), "Floating rate pricing requires an explicit valid fixing identity");
            return FixingDateTime(FixingDate(accrualStart, index), identity);
        }

        // Only the target curve registers active parameters.
        template <class T_> struct CurveRef_ {
            const Tape::DiscountCurve_<T_>* active_ = nullptr;
            const Tape::DiscountCurve_<double>* passive_ = nullptr;

            T_ operator()(const Date_& from, const Date_& to) const { return active_ ? (*active_)(from, to) : T_((*passive_)(from, to)); }
        };

        template <class T_> struct RateMarketView_ {
            const RatePricingMarket_* market_ = nullptr;
            const String_* activeKey_ = nullptr;
            const Tape::DiscountCurve_<T_>* activeCurve_ = nullptr;
            const std::map<const DiscountCurve_*, std::shared_ptr<Tape::DiscountCurve_<T_>>>* activeCurves_ = nullptr;
        };

        template <class T_> CurveRef_<T_> Curve(const RateMarketView_<T_>& view, const String_& key) {
            if (view.activeKey_ && key == *view.activeKey_) {
                REQUIRE(view.activeCurve_, "Rate pricing active curve component is missing for " + key);
                return {view.activeCurve_, nullptr};
            }
            const auto found = view.market_->curveComponents_.find(key);
            REQUIRE(found != view.market_->curveComponents_.end() && found->second, "Rate pricing market is missing curve component " + key);
            if (view.activeCurves_) {
                const auto active = view.activeCurves_->find(found->second.get());
                if (active != view.activeCurves_->end())
                    return {active->second.get(), nullptr};
            }
            return {nullptr, &*found->second};
        }

        template <class T_> T_ Discount(const CurveRef_<T_>& curve, const DateTime_& valuationTime, const Date_& paymentDate) {
            static constexpr const char* POSITIVE_DISCOUNT_FACTORS = "Rate pricing requires positive finite discount factors";
            if (curve.active_)
                return Tape::DiscountFromValuation(*curve.active_, valuationTime, paymentDate, POSITIVE_DISCOUNT_FACTORS);
            return T_(Tape::DiscountFromValuation(*curve.passive_, valuationTime, paymentDate, POSITIVE_DISCOUNT_FACTORS));
        }

        void AddUnique(const String_& value, Vector_<String_>* values) {
            if (std::find(values->begin(), values->end(), value) == values->end())
                values->push_back(value);
        }

        void AddUnique(const FixingRequest_& value, Vector_<FixingRequest_>* values) {
            if (std::find_if(values->begin(), values->end(), [&](const auto& item) { return SameFixingRequest(item, value); }) == values->end())
                values->push_back(value);
        }

        template <class T_>
        T_ ForwardRate(
            const CurveRef_<T_>& forecast, const Date_& start, const Date_& maturity, const DayBasis_& basis, const DayBasis::Context_* context) {
            const double accrual = basis(start, maturity, context);
            const T_ df = forecast(start, maturity);
            const double dfValue = AAD::Value(df);
            REQUIRE(std::isfinite(accrual) && accrual > 0.0 && std::isfinite(dfValue) && dfValue > 0.0,
                    "Floating rate pricing requires positive finite accrual and forecast discount factor");
            return Tape::ForwardRateFromDf(df, accrual);
        }

        template <class T_, bool Explain = false>
        std::conditional_t<Explain, std::optional<T_>, T_> ResolveRate(const SchedulePeriod_& period,
                                                                       const RateIndexConvention_& index,
                                                                       const FixingIdentity_& identity,
                                                                       const CurveRef_<T_>& forecast,
                                                                       const RatePricingMarket_& market,
                                                                       RatePricingTradeResult_* result,
                                                                       IrsCashflow_* row = nullptr) {
            // The stored fixing date is leg preparation's ApplyLag backward from the accrual
            // start -- identical to FixingDate for the non-negative lags the leg builder requires.
            REQUIRE(ValidFixingIdentity(identity), "Floating rate pricing requires an explicit valid fixing identity");
            const DateTime_ fixingTime = FixingDateTime(period.fixingDate_, identity);
            const FixingRequest_ request{identity.indexName_, fixingTime};
            if constexpr (Explain) {
                row->indexName_ = identity.indexName_;
                row->fixingTime_ = fixingTime;
            }
            const auto projected = [&]() {
                if constexpr (Explain)
                    row->rateSource_ = "PROJECTED";
                return ForwardRate(forecast, period.accrualStart_, period.accrualEnd_, index.dayBasis_, period.dayCountContext_.get());
            };
            if (fixingTime > market.valuationTime_)
                return projected();
            const auto supplied = market.fixings_ ? market.fixings_->Find(identity.indexName_, fixingTime) : std::optional<double>();
            if (fixingTime == market.valuationTime_ && !supplied)
                return projected();
            AddUnique(request, &result->requiredHistoricalFixings_);
            if (!supplied) {
                AddUnique(request, &result->missingHistoricalFixings_);
                if constexpr (Explain) {
                    row->rateSource_ = "MISSING_HISTORICAL_FIXING";
                    return std::nullopt;
                }
                THROW("Missing historical fixing " + identity.indexName_);
            }
            REQUIRE(std::isfinite(*supplied), "Historical rate fixing must be finite");
            if constexpr (Explain)
                row->rateSource_ = "FIXING";
            return T_(*supplied);
        }

        SchedulePeriod_ SinglePeriod(const RateTradeDefinition_& trade, const RateIndexConvention_& index) {
            auto result = BuildSinglePeriodSchedule(trade.startDate_, trade.maturityDate_, index,
                                                    SinglePeriodCouponMonths(index, trade.startDate_, trade.maturityDate_));
            result.fixingDate_ = FixingDate(result.accrualStart_, index);
            result.paymentDate_ = result.accrualEnd_;
            return result;
        }

        void AddFloatingPlan(const RateTradeDefinition_& trade,
                             const DateTime_& valuationTime,
                             const RateLegConvention_& leg,
                             const RateIndexConvention_& index,
                             const FixingIdentity_& identity,
                             bool dailyObservations,
                             RateCashflowPlan_* result,
                             RequestCashflows_* cashflows) {
            for (const auto& period : cashflows->Leg(trade, leg, index.fixingLag_, index.fixingHolidays_)) {
                if (period.schedule_.paymentDate_ < valuationTime.Date())
                    continue;
                const auto addObservation = [&](const DateTime_& time) {
                    if (time < valuationTime)
                        AddUnique({identity.indexName_, time}, &result->requiredHistoricalFixings_);
                };
                if (dailyObservations) {
                    const auto first = Holidays::PrevBus(index.fixingHolidays_, period.schedule_.accrualStart_);
                    if (FixingTime(first, index, identity) >= valuationTime)
                        continue;
                    OvernightInternal::ForEach(period.schedule_.accrualStart_, period.schedule_.accrualEnd_, index,
                                               [&](const auto& row) { addObservation(FixingDateTime(row.rateStart_, identity)); });
                } else {
                    addObservation(FixingTime(period.schedule_.accrualStart_, index, identity));
                }
            }
        }

        // #lizard forgives -- explicit instrument-family validation is the public contract boundary.
        bool TermsMatchFamily(const RateTradeDefinition_& trade) {
            return (trade.instrumentType_ == RateInstrumentType_::Value_::DEPOSIT && std::holds_alternative<DepositTradeTerms_>(trade.terms_)) ||
                   (trade.instrumentType_ == RateInstrumentType_::Value_::FRA && std::holds_alternative<FraTradeTerms_>(trade.terms_)) ||
                   (trade.instrumentType_ == RateInstrumentType_::Value_::FUTURE && std::holds_alternative<FutureTradeTerms_>(trade.terms_)) ||
                   (trade.instrumentType_ == RateInstrumentType_::Value_::OIS && std::holds_alternative<OisTradeTerms_>(trade.terms_)) ||
                   (trade.instrumentType_ == RateInstrumentType_::Value_::IRS && std::holds_alternative<IrsTradeTerms_>(trade.terms_)) ||
                   (trade.instrumentType_ == RateInstrumentType_::Value_::BASIS_SWAP && std::holds_alternative<BasisTradeTerms_>(trade.terms_)) ||
                   (trade.instrumentType_ == RateInstrumentType_::Value_::XCCY && std::holds_alternative<XccyTradeTerms_>(trade.terms_));
        }

        void ValidateTermMatch(const RateTradeDefinition_& trade) {
            REQUIRE(TermsMatchFamily(trade), "Rate instrument type does not match its immutable terms alternative");
        }

        void ValidateRateTradeDates(const RateTradeDefinition_& trade, const DateTime_& valuationTime) {
            REQUIRE(trade.tradeDate_.IsValid() && trade.startDate_.IsValid() && trade.maturityDate_.IsValid() &&
                        trade.startDate_ < trade.maturityDate_,
                    "Rate trade dates must be valid and start before maturity");
            REQUIRE(valuationTime.IsValid(), "Rate cashflow plan requires a valid valuation time");
        }

        bool IsFamilyAadEnabled(const RateTradeDefinition_& trade) {
            return RateCashflowPricingInternal::IsAadEnabledRateFamily(trade.instrumentType_) && TermsMatchFamily(trade);
        }

        // Curve components the trade's pricing actually reads, in deterministic terms order — the
        // single enumeration shared by the cashflow plan and the AAD stage's dependency gate.
        void AppendDependencyKeys(const RateTradeTerms_& terms, Vector_<String_>* result) {
            std::visit(
                [&](const auto& value) {
                    using terms_t = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<terms_t, DepositTradeTerms_>) {
                        AddUnique(value.discountComponentKey_, result);
                    } else if constexpr (std::is_same_v<terms_t, FraTradeTerms_>) {
                        AddUnique(value.forecastComponentKey_, result);
                        AddUnique(value.discountComponentKey_, result);
                    } else if constexpr (std::is_same_v<terms_t, FutureTradeTerms_>) {
                        AddUnique(value.forecastComponentKey_, result);
                    } else if constexpr (std::is_same_v<terms_t, OisTradeTerms_> || std::is_same_v<terms_t, IrsTradeTerms_>) {
                        AddUnique(value.value_.forecastComponentKey_, result);
                        AddUnique(value.value_.discountComponentKey_, result);
                    } else if constexpr (std::is_same_v<terms_t, BasisTradeTerms_>) {
                        AddUnique(value.spreadForecastComponentKey_, result);
                        AddUnique(value.referenceForecastComponentKey_, result);
                        AddUnique(value.discountComponentKey_, result);
                    }
                },
                terms);
        }

        Vector_<String_> AadDependencyKeys(const RateTradeDefinition_& trade) {
            Vector_<String_> result;
            AppendDependencyKeys(trade.terms_, &result);
            return result;
        }

        // Each family's actual PV denomination: the trade currency, or the domestic currency a
        // XCCY swap's PV takes from covered-interest parity inside PriceXccyContract. The
        // passthrough RatePricingTradeResult_.currency_ (market.resultCurrency_) is never it.
        Ccy_ ActualPvCurrency(const RateTradeDefinition_& trade) {
            if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_))
                return terms->config_.pair_.domestic_;
            return trade.currencyOrPair_;
        }

        IrsCashflow_ IrsCashflow(const RateTradeDefinition_& trade, const CouponPeriod_& period, int number, bool fixed, double df) {
            const auto& dates = period.schedule_;
            IrsCashflow_ row;
            row.instrumentId_ = trade.instrumentId_;
            row.currency_ = trade.currencyOrPair_;
            row.leg_ = fixed ? "FIXED" : "FLOAT";
            row.period_ = number;
            row.unadjustedStart_ = dates.unadjustedStart_;
            row.unadjustedEnd_ = dates.unadjustedEnd_;
            row.accrualStart_ = dates.accrualStart_;
            row.accrualEnd_ = dates.accrualEnd_;
            row.paymentDate_ = dates.paymentDate_;
            row.isStub_ = dates.isStub_;
            row.accrualFactor_ = period.accrual_.dcf_;
            row.discountFactor_ = df;
            return row;
        }

        void SetCoupon(double rate, double amount, IrsCashflow_* row) {
            row->rate_ = rate;
            row->amount_ = amount;
            row->pv_ = amount * row->discountFactor_;
            REQUIRE(std::isfinite(amount) && std::isfinite(*row->pv_), "IRS coupon amount and PV must be finite");
        }

        template <class T_, bool Explain = false>
        T_ PriceFixedFloat(const RateTradeDefinition_& trade,
                           const FixedFloatTradeTerms_& terms,
                           bool overnight,
                           const RateMarketView_<T_>& view,
                           RatePricingTradeResult_* result,
                           RequestCashflows_* cashflows,
                           Vector_<IrsCashflow_>* rows = nullptr) {
            REQUIRE(std::isfinite(terms.notional_) && terms.notional_ > 0.0, "Swap notional must be positive and finite");
            REQUIRE(std::isfinite(terms.contractRate_), "Swap contract rate must be finite");
            const auto& market = *view.market_;
            const auto discount = Curve(view, terms.discountComponentKey_);
            const auto forecast = Curve(view, terms.forecastComponentKey_);
            T_ fixedPv(0.0);
            const auto& fixedLeg = cashflows->Leg(trade, terms.fixedLeg_, 0, Holidays::None());
            for (int i = 0; i < fixedLeg.size(); ++i) {
                const auto& period = fixedLeg[i];
                const T_ df = Discount(discount, market.valuationTime_, period.schedule_.paymentDate_);
                const double amount = terms.notional_ * terms.contractRate_ * period.accrual_.dcf_;
                fixedPv += amount * df;
                if constexpr (Explain) {
                    if (df == 0.0)
                        continue;
                    auto row = IrsCashflow(trade, period, i + 1, true, df);
                    row.rateSource_ = "CONTRACT";
                    SetCoupon(terms.contractRate_, terms.payFixed_ ? -amount : amount, &row);
                    rows->push_back(std::move(row));
                }
            }
            T_ floatPv(0.0);
            const auto& floatLeg = cashflows->Leg(trade, terms.floatLeg_, terms.floatIndex_.fixingLag_, terms.floatIndex_.fixingHolidays_);
            for (int i = 0; i < floatLeg.size(); ++i) {
                const auto& period = floatLeg[i];
                const T_ df = Discount(discount, market.valuationTime_, period.schedule_.paymentDate_);
                if (AAD::Value(df) == 0.0)
                    continue;
                T_ couponRate(0.0);
                if constexpr (Explain) {
                    rows->push_back(IrsCashflow(trade, period, i + 1, false, df));
                    auto& row = rows->back();
                    const auto rate =
                        ResolveRate<T_, true>(period.schedule_, terms.floatIndex_, terms.fixingIdentity_, forecast, market, result, &row);
                    if (!rate)
                        continue;
                    couponRate = *rate;
                } else if (!overnight) {
                    couponRate = ResolveRate(period.schedule_, terms.floatIndex_, terms.fixingIdentity_, forecast, market, result);
                } else {
                    T_ compound(1.0);
                    OvernightInternal::ForEach(period.schedule_.accrualStart_, period.schedule_.accrualEnd_, terms.floatIndex_, [&](const auto& row) {
                        SchedulePeriod_ daily;
                        daily.accrualStart_ = daily.fixingDate_ = row.rateStart_;
                        daily.accrualEnd_ = row.rateEnd_;
                        daily.paymentDate_ = period.schedule_.paymentDate_;
                        const double accrual = terms.floatIndex_.dayBasis_(row.start_, row.end_, nullptr);
                        compound *= 1.0 + ResolveRate(daily, terms.floatIndex_, terms.fixingIdentity_, forecast, market, result) * accrual;
                        REQUIRE(std::isfinite(AAD::Value(compound)) && AAD::Value(compound) > 0., "Invalid overnight growth factor");
                    });
                    couponRate = (compound - 1.0) / period.accrual_.dcf_;
                }
                const auto amount = terms.notional_ * couponRate * period.accrual_.dcf_;
                floatPv += amount * df;
                if constexpr (Explain) {
                    SetCoupon(couponRate, terms.payFixed_ ? amount : -amount, &rows->back());
                }
            }
            const T_ payFixedPv = floatPv - fixedPv;
            if (terms.payFixed_)
                return payFixedPv;
            return -payFixedPv;
        }

        template <class T_>
        T_ PriceBasis(const RateTradeDefinition_& trade,
                      const BasisTradeTerms_& terms,
                      const RateMarketView_<T_>& view,
                      RatePricingTradeResult_* result,
                      RequestCashflows_* cashflows) {
            REQUIRE(std::isfinite(terms.notional_) && terms.notional_ > 0.0, "Basis swap notional must be positive and finite");
            REQUIRE(std::isfinite(terms.contractSpread_), "Basis swap contract spread must be finite");
            const auto& market = *view.market_;
            const auto discount = Curve(view, terms.discountComponentKey_);
            const auto spreadForecast = Curve(view, terms.spreadForecastComponentKey_);
            const auto referenceForecast = Curve(view, terms.referenceForecastComponentKey_);
            T_ spreadPv(0.0);
            for (const auto& period : cashflows->Leg(trade, terms.spreadLeg_, terms.spreadIndex_.fixingLag_, terms.spreadIndex_.fixingHolidays_)) {
                const T_ df = Discount(discount, market.valuationTime_, period.schedule_.paymentDate_);
                if (AAD::Value(df) == 0.0)
                    continue;
                const T_ rate = ResolveRate(period.schedule_, terms.spreadIndex_, terms.spreadFixingIdentity_, spreadForecast, market, result);
                spreadPv += terms.notional_ * (rate + terms.contractSpread_) * period.accrual_.dcf_ * df;
            }
            T_ referencePv(0.0);
            for (const auto& period :
                 cashflows->Leg(trade, terms.referenceLeg_, terms.referenceIndex_.fixingLag_, terms.referenceIndex_.fixingHolidays_)) {
                const T_ df = Discount(discount, market.valuationTime_, period.schedule_.paymentDate_);
                if (AAD::Value(df) == 0.0)
                    continue;
                const T_ rate =
                    ResolveRate(period.schedule_, terms.referenceIndex_, terms.referenceFixingIdentity_, referenceForecast, market, result);
                referencePv += terms.notional_ * rate * period.accrual_.dcf_ * df;
            }
            const T_ receiveReference = referencePv - spreadPv;
            if (terms.receiveReferencePaySpread_)
                return receiveReference;
            return -receiveReference;
        }

        Tape::JointCurveBlock_<double> JointBlock(const CurveBlock_& block) {
            Tape::JointCurveBlock_<double> result;
            result.strictRouting_ = block.StrictRouting();
            for (const auto& [key, curve] : block.DiscountCurves())
                result.discountCurves[key] = curve.get();
            for (const auto& [key, curve] : block.ForwardCurves())
                result.forwardCurves[key] = curve.get();
            return result;
        }

        const MarketFixingSnapshot_& XccyFixings(const RatePricingMarket_& market, const CrossCurrencyMarket_& nativeMarket) {
            static const MarketFixingSnapshot_ empty;
            const Handle_<MarketFixingSnapshot_>& fixings = market.fixings_ ? market.fixings_ : nativeMarket.Fixings();
            return fixings ? *fixings : empty;
        }

        // Same accounting contract as ResolveRate: every strictly-past observation the plan needs is
        // recorded as required, and the first missing one fails validation on the stable token.
        void AccountXccyHistoricalFixings(const XccyCashflowPlan_& plan,
                                          const DateTime_& valuationTime,
                                          const MarketFixingSnapshot_& fixings,
                                          RatePricingTradeResult_* result) {
            for (const auto& request : RequiredHistoricalFixings(plan, valuationTime)) {
                AddUnique(request, &result->requiredHistoricalFixings_);
                if (!fixings.Find(request.indexName_, request.fixingTime_)) {
                    AddUnique(request, &result->missingHistoricalFixings_);
                    THROW("Missing historical fixing " + request.indexName_);
                }
            }
        }

        void ValidateXccyPosition(const XccyTradeTerms_& terms) {
            REQUIRE(std::isfinite(terms.positionCount_) && terms.positionCount_ > 0.0, "XCCY position count must be positive and finite");
        }

        const CrossCurrencyMarket_& ValidateXccyTradeMarket(const XccyTradeTerms_& terms, const RatePricingMarket_& market) {
            REQUIRE(terms.spreadOnForeignLeg_ == terms.config_.convention_.spreadOnForeignLeg_,
                    "XCCY spread-leg pricing terms must match the cashflow convention");
            REQUIRE(market.xccyMarket_, "XCCY pricing requires an immutable cross-currency market");
            const auto& nativeMarket = *market.xccyMarket_;
            REQUIRE(nativeMarket.ValuationTime() == market.valuationTime_, "XCCY market valuation time does not match the pricing request");
            REQUIRE(nativeMarket.DomesticCcy() == terms.config_.pair_.domestic_ && nativeMarket.ForeignCcy() == terms.config_.pair_.foreign_,
                    "XCCY market currencies do not match the trade");
            return nativeMarket;
        }

        double PriceXccy(const RateTradeDefinition_& trade,
                         const XccyTradeTerms_& terms,
                         const RatePricingMarket_& market,
                         RatePricingTradeResult_* result) {
            ValidateXccyPosition(terms);
            if (trade.maturityDate_ < market.valuationTime_.Date())
                return 0.0;
            const auto& nativeMarket = ValidateXccyTradeMarket(terms, market);
            const auto domestic = JointBlock(nativeMarket.DomesticBlock());
            const auto foreign = JointBlock(nativeMarket.ForeignBlock());
            XccyMarketView_<double> view;
            view.valuationTime_ = market.valuationTime_;
            view.pair_ = terms.config_.pair_;
            view.collateralCurrency_ = nativeMarket.CollateralCurrency();
            view.fxSpot_ = nativeMarket.FxSpot();
            view.domestic_ = &domestic;
            view.foreign_ = &foreign;
            view.basis_ = nativeMarket.BasisCurve();
            const auto plan = BuildXccyCashflowPlan(trade.startDate_, trade.maturityDate_, terms.config_);
            const MarketFixingSnapshot_& fixings = XccyFixings(market, nativeMarket);
            AccountXccyHistoricalFixings(plan, market.valuationTime_, fixings, result);
            return terms.positionCount_ *
                   PriceXccyContract(plan, view, fixings, terms.contractSpread_, terms.spreadOnForeignLeg_, terms.receiveNonSpreadPaySpread_);
        }

        // #lizard forgives -- family-specific pricing branches preserve the audited formula mapping.
        template <class T_>
        T_ Price(const RateTradeDefinition_& trade, const RateMarketView_<T_>& view, RatePricingTradeResult_* result, RequestCashflows_* cashflows) {
            const auto& market = *view.market_;
            if (const auto* terms = std::get_if<DepositTradeTerms_>(&trade.terms_)) {
                REQUIRE(std::isfinite(terms->notional_) && terms->notional_ > 0.0, "Deposit notional must be positive and finite");
                REQUIRE(std::isfinite(terms->contractRate_), "Deposit contract rate must be finite");
                const auto discount = Curve(view, terms->discountComponentKey_);
                const double accrual = terms->index_.dayBasis_(trade.startDate_, trade.maturityDate_, nullptr);
                REQUIRE(std::isfinite(accrual) && accrual > 0.0, "Deposit accrual must be positive and finite");
                const T_ start = trade.startDate_ < market.valuationTime_.Date()
                                     ? T_(0.0)
                                     : T_(-terms->notional_ * Discount(discount, market.valuationTime_, trade.startDate_));
                const T_ maturity = trade.maturityDate_ < market.valuationTime_.Date()
                                        ? T_(0.0)
                                        : T_(terms->notional_ * (1.0 + terms->contractRate_ * accrual) *
                                             Discount(discount, market.valuationTime_, trade.maturityDate_));
                if (terms->lend_)
                    return start + maturity;
                return -(start + maturity);
            }
            if (const auto* terms = std::get_if<FraTradeTerms_>(&trade.terms_)) {
                REQUIRE(std::isfinite(terms->notional_) && terms->notional_ > 0.0, "FRA notional must be positive and finite");
                REQUIRE(std::isfinite(terms->contractRate_), "FRA contract rate must be finite");
                auto period = SinglePeriod(trade, terms->index_);
                const Date_ payment = terms->settleAtStart_ ? period.accrualStart_ : period.accrualEnd_;
                if (payment < market.valuationTime_.Date())
                    return T_(0.0);
                const auto forecast = Curve(view, terms->forecastComponentKey_);
                const auto discount = Curve(view, terms->discountComponentKey_);
                const T_ rate = ResolveRate(period, terms->index_, terms->fixingIdentity_, forecast, market, result);
                const double accrual = terms->index_.dayBasis_(period.accrualStart_, period.accrualEnd_, period.dayCountContext_.get());
                T_ payoff = terms->notional_ * accrual * (rate - terms->contractRate_);
                if (terms->settleAtStart_) {
                    const T_ denominator = 1.0 + accrual * rate;
                    REQUIRE(AAD::Value(denominator) > 0.0, "Start-settled FRA denominator must be positive");
                    payoff /= denominator;
                }
                payoff *= Discount(discount, market.valuationTime_, payment);
                if (terms->receiveFloating_)
                    return payoff;
                return -payoff;
            }
            if (const auto* terms = std::get_if<FutureTradeTerms_>(&trade.terms_)) {
                REQUIRE(std::isfinite(terms->contractCount_) && terms->contractCount_ > 0.0, "Future contract count must be positive and finite");
                REQUIRE(std::isfinite(terms->referencePrice_) && std::isfinite(terms->contractValuePerPricePoint_) &&
                            terms->contractValuePerPricePoint_ > 0.0 && std::isfinite(terms->convexityAdjustment_),
                        "Future pricing terms must be finite and point value must be positive");
                if (trade.maturityDate_ < market.valuationTime_.Date())
                    return T_(0.0);
                auto period = SinglePeriod(trade, terms->index_);
                const auto forecast = Curve(view, terms->forecastComponentKey_);
                const T_ forward = ResolveRate(period, terms->index_, terms->fixingIdentity_, forecast, market, result);
                const T_ modelPrice = 100.0 * (1.0 - forward + terms->convexityAdjustment_);
                const T_ pv = terms->contractCount_ * terms->contractValuePerPricePoint_ * (modelPrice - terms->referencePrice_);
                if (terms->long_)
                    return pv;
                return -pv;
            }
            if (const auto* terms = std::get_if<OisTradeTerms_>(&trade.terms_))
                return PriceFixedFloat(trade, terms->value_, true, view, result, cashflows);
            if (const auto* terms = std::get_if<IrsTradeTerms_>(&trade.terms_))
                return PriceFixedFloat(trade, terms->value_, false, view, result, cashflows);
            if (const auto* terms = std::get_if<BasisTradeTerms_>(&trade.terms_))
                return PriceBasis(trade, *terms, view, result, cashflows);
            if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_))
                return T_(PriceXccy(trade, *terms, market, result));
            THROW("Rate trade terms alternative is unsupported");
        }

        // Passive entry: every CurveRef_ resolves from the market's double curves.
        double
        Price(const RateTradeDefinition_& trade, const RatePricingMarket_& market, RatePricingTradeResult_* result, RequestCashflows_* cashflows) {
            const RateMarketView_<double> view{&market, nullptr, nullptr};
            return Price(trade, view, result, cashflows);
        }

        // Explicit instantiations: every kernel compiles for the passive double path and the AAD path.
        template double Discount(const CurveRef_<double>&, const DateTime_&, const Date_&);
        template AAD::Number_ Discount(const CurveRef_<AAD::Number_>&, const DateTime_&, const Date_&);
        template double ForwardRate(const CurveRef_<double>&, const Date_&, const Date_&, const DayBasis_&, const DayBasis::Context_*);
        template AAD::Number_ ForwardRate(const CurveRef_<AAD::Number_>&, const Date_&, const Date_&, const DayBasis_&, const DayBasis::Context_*);
        template double ResolveRate(const SchedulePeriod_&,
                                    const RateIndexConvention_&,
                                    const FixingIdentity_&,
                                    const CurveRef_<double>&,
                                    const RatePricingMarket_&,
                                    RatePricingTradeResult_*,
                                    IrsCashflow_*);
        template AAD::Number_ ResolveRate(const SchedulePeriod_&,
                                          const RateIndexConvention_&,
                                          const FixingIdentity_&,
                                          const CurveRef_<AAD::Number_>&,
                                          const RatePricingMarket_&,
                                          RatePricingTradeResult_*,
                                          IrsCashflow_*);
        template double PriceFixedFloat(const RateTradeDefinition_&,
                                        const FixedFloatTradeTerms_&,
                                        bool,
                                        const RateMarketView_<double>&,
                                        RatePricingTradeResult_*,
                                        RequestCashflows_*,
                                        Vector_<IrsCashflow_>*);
        template AAD::Number_ PriceFixedFloat(const RateTradeDefinition_&,
                                              const FixedFloatTradeTerms_&,
                                              bool,
                                              const RateMarketView_<AAD::Number_>&,
                                              RatePricingTradeResult_*,
                                              RequestCashflows_*,
                                              Vector_<IrsCashflow_>*);
        template double PriceBasis(
            const RateTradeDefinition_&, const BasisTradeTerms_&, const RateMarketView_<double>&, RatePricingTradeResult_*, RequestCashflows_*);
        template AAD::Number_ PriceBasis(
            const RateTradeDefinition_&, const BasisTradeTerms_&, const RateMarketView_<AAD::Number_>&, RatePricingTradeResult_*, RequestCashflows_*);
        template double Price(const RateTradeDefinition_&, const RateMarketView_<double>&, RatePricingTradeResult_*, RequestCashflows_*);
        template AAD::Number_ Price(const RateTradeDefinition_&, const RateMarketView_<AAD::Number_>&, RatePricingTradeResult_*, RequestCashflows_*);

        using NodeSensitivityPreparation_ = CurveParameterState_;

        NodeSensitivityPreparation_ PrepareNodeSensitivityCurve(const RateCashflowPricingInternal::NodeSensitivityCurve_& classifiedCurve,
                                                                const Date_& valuationDate) {
            return std::visit(
                [&](const auto& curve) -> NodeSensitivityPreparation_ {
                    if constexpr (std::is_same_v<std::decay_t<decltype(curve)>, std::monostate>) {
                        THROW("Node sensitivity curve representation is unsupported");
                    } else {
                        REQUIRE(curve, "Node sensitivity curve classification is empty");
                        return InspectCurveParameters(*curve, valuationDate);
                    }
                },
                classifiedCurve);
        }

        void AddUniqueCurve(const DiscountCurve_* curve, Vector_<const DiscountCurve_*>* curves) {
            if (curve && std::find(curves->begin(), curves->end(), curve) == curves->end())
                curves->push_back(curve);
        }

        // XCCY addressing (design decision point 1): the curves a trade consumes are the
        // collateral/tenor-selected slots of the domestic/foreign blocks plus the basis curve —
        // never mere block membership. Slots are located by routing the same JointCurveBlock_
        // logic the pricing kernel uses.
        Vector_<const DiscountCurve_*> ConsumedXccyCurves(const XccyTradeTerms_& terms, const CrossCurrencyMarket_& nativeMarket) {
            const auto domestic = JointBlock(nativeMarket.DomesticBlock());
            const auto foreign = JointBlock(nativeMarket.ForeignBlock());
            const auto& convention = terms.config_.convention_;
            Vector_<const DiscountCurve_*> result;
            AddUniqueCurve(&domestic.Discount(convention.domesticIndex_.collateral_), &result);
            AddUniqueCurve(&Tape::ForecastCurve(domestic, convention.domesticIndex_), &result);
            AddUniqueCurve(&foreign.Discount(convention.foreignIndex_.collateral_), &result);
            AddUniqueCurve(&Tape::ForecastCurve(foreign, convention.foreignIndex_), &result);
            AddUniqueCurve(nativeMarket.BasisCurve(), &result);
            return result;
        }

        // A key can register the consumed curve directly or the handle captured at calibration.
        // Both routes address the same frozen parameters during the sensitivity sweep.
        // Without an XCCY market — or against a block the config cannot route — no key can be
        // established, so the dependency gate reports every request as not consumed.
        struct XccyConsumedCurves_ {
            bool resolved_ = false;
            Vector_<const DiscountCurve_*> curves_;
        };

        // One routing walk shared by dependency-key emission and stage addressing: the consumed
        // curves in deterministic order (domestic discount, domestic forecast, foreign discount,
        // foreign forecast, basis). Unresolvable requests report no consumed curve.
        XccyConsumedCurves_ ResolveXccyConsumedCurves(const XccyTradeTerms_& terms, const RatePricingMarket_& market) {
            XccyConsumedCurves_ result;
            if (!market.xccyMarket_)
                return result;
            try {
                result.curves_ = ConsumedXccyCurves(terms, *market.xccyMarket_);
            } catch (const std::exception&) {
                return XccyConsumedCurves_();
            }
            result.resolved_ = true;
            return result;
        }

        Vector_<String_> DependencyKeysForConsumedCurves(const Vector_<const DiscountCurve_*>& curves, const RatePricingMarket_& market) {
            Vector_<String_> result;
            if (!market.xccyMarket_ || market.curveComponents_.empty())
                return result;
            for (const auto* curve : curves)
                for (const auto& [key, handle] : market.curveComponents_)
                    if (handle && XccyCalibrationInternal::ResolveComponent(*market.xccyMarket_, handle.get()) == curve)
                        AddUnique(key, &result);
            return result;
        }

        Vector_<AAD::Number_> ConstantActiveParameters(const Vector_<>& parameters) {
            Vector_<AAD::Number_> result(parameters.size());
            for (int i = 0; i < static_cast<int>(parameters.size()); ++i)
                result[i] = AAD::Number_(parameters[i]);
            return result;
        }

        // The AAD sweep of one single-currency (trade, component) cell: register the target's
        // parameters, rebuild only that component active, price on the heterogeneous view, and
        // harvest the gradient. Shared verbatim by the single-trade entry point and the batch.
        RateTradeNodeSensitivityResult_ RunSingleNodeSensitivityStage(const RateTradeDefinition_& trade,
                                                                      const RatePricingMarket_& market,
                                                                      const String_& componentKey,
                                                                      const NodeSensitivityPreparation_& target,
                                                                      RequestCashflows_* cashflows) {
            using namespace RateCashflowPricingInternal;
            return RunNodeSensitivityAADStage(target.expectedParameterCount_, [&]() {
                Vector_<AAD::Number_> parameters = RegisterCurveParameters(target.passiveParameters_);
                AAD::NewRecording(*AAD::Tape());
                const auto activeCurve = BuildDiscountCurveUniqueT<AAD::Number_>(target.definition_, parameters, target.passiveBase_);
                // Fixing failures were already gated by the passive price; this diagnostics result is stage scratch.
                RatePricingTradeResult_ activeDiagnostics;
                const RateMarketView_<AAD::Number_> view{&market, &componentKey, activeCurve.get()};
                AAD::Number_ pv = Price(trade, view, &activeDiagnostics, cashflows);
                AAD::Adjoint(pv) = 1.0;
                AAD::PropagateToStart(*AAD::Tape());
                NodeSensitivityCandidate_ candidate;
                candidate.pv_ = AAD::Value(pv);
                candidate.gradient_ = Vector_<>(parameters.size());
                for (int i = 0; i < static_cast<int>(parameters.size()); ++i)
                    candidate.gradient_[i] = AAD::AdjointValue(parameters[i]);
                return candidate;
            });
        }

        // Per-trade XCCY state hoisted out of the (trade, component) inner loop: the consumed-curve
        // walk, its classification, the passive validation, and every preparation are computed once
        // per trade and replayed per cell in the single-trade gate order.
        struct XccyNodeSensitivityHoist_ {
            XccyConsumedCurves_ consumed_;
            Vector_<String_> dependencyKeys_;
            const DiscountCurve_* classificationFailureCurve_ = nullptr;
            std::map<const DiscountCurve_*, RateCashflowPricingInternal::NodeSensitivityCurve_> classified_;
            std::optional<bool> passiveOk_;
            bool preparationAttempted_ = false;
            bool preparationOk_ = true;
            std::map<const DiscountCurve_*, NodeSensitivityPreparation_> prepared_;
            std::optional<XccyCashflowPlan_> plan_;
            bool expired_ = false;
        };

        // The AAD sweep of one XCCY (trade, component) cell, on the hoisted per-trade state.
        // Active-typed assembly (frozen P0 contract 8): the uniformly typed XCCY view cannot hold
        // double curves, so every consumed curve is rebuilt as AAD::Number_ — only the addressed
        // component's parameters are registered, the others stay constant-typed, and fxSpot_ is an
        // unregistered constant scalar (P0 ships rate axes only, no FX delta).
        // Active-typed assembly (frozen P0 contract 8): every consumed curve is rebuilt as
        // AAD::Number_ -- only the addressed component's parameters registered, the others
        // constant-typed -- and the uniformly typed domestic/foreign blocks are filled by pointer
        // identity against the consumed-curve preparations. fxSpot_ is an unregistered constant
        // scalar (P0 ships rate axes only, no FX delta).
        struct XccyActiveAssembly_ {
            std::map<const DiscountCurve_*, std::shared_ptr<Tape::DiscountCurve_<AAD::Number_>>> active_;
            Tape::JointCurveBlock_<AAD::Number_> domestic_, foreign_;
            XccyMarketView_<AAD::Number_> view_;
        };

        // Fills a caller-owned assembly: view_ points into the caller's domestic_/foreign_
        // members, so the struct must not be moved or copied after assembly.
        void FillXccyActiveView(const XccyTradeTerms_& terms,
                                const RatePricingMarket_& market,
                                const CrossCurrencyMarket_& nativeMarket,
                                XccyActiveAssembly_* assembly) {
            const auto fillTypedBlock = [](const std::map<const DiscountCurve_*, std::shared_ptr<Tape::DiscountCurve_<AAD::Number_>>>& activeCurves,
                                           const CurveBlock_& source, Tape::JointCurveBlock_<AAD::Number_>* typed) {
                typed->strictRouting_ = source.StrictRouting();
                for (const auto& [collateral, handle] : source.DiscountCurves()) {
                    const auto found = activeCurves.find(handle.get());
                    if (found != activeCurves.end())
                        typed->discountCurves[collateral] = found->second.get();
                }
                for (const auto& [tenor, handle] : source.ForwardCurves()) {
                    const auto found = activeCurves.find(handle.get());
                    if (found != activeCurves.end())
                        typed->forwardCurves[tenor] = found->second.get();
                }
            };

            fillTypedBlock(assembly->active_, nativeMarket.DomesticBlock(), &assembly->domestic_);
            fillTypedBlock(assembly->active_, nativeMarket.ForeignBlock(), &assembly->foreign_);
            assembly->view_.valuationTime_ = market.valuationTime_;
            assembly->view_.pair_ = terms.config_.pair_;
            assembly->view_.collateralCurrency_ = nativeMarket.CollateralCurrency();
            assembly->view_.fxSpot_ = AAD::Number_(nativeMarket.FxSpot());
            assembly->view_.domestic_ = &assembly->domestic_;
            assembly->view_.foreign_ = &assembly->foreign_;
            if (const DiscountCurve_* basisCurve = nativeMarket.BasisCurve())
                assembly->view_.basis_ = assembly->active_.at(basisCurve).get();
        }

        bool XccyCashflowsSettled(const XccyCashflowPlan_& plan, const Date_& valuationDate) {
            if (plan.maturity_ < valuationDate)
                return true;
            const auto& convention = plan.config_.convention_;
            if (convention.finalNotionalExchange_ || (convention.initialNotionalExchange_ && plan.start_ >= valuationDate))
                return false;
            const auto stillPayable = [&](const XccyCouponPeriod_& period) { return period.schedule_.paymentDate_ >= valuationDate; };
            if (std::any_of(plan.domesticPeriods_.begin(), plan.domesticPeriods_.end(), stillPayable) ||
                std::any_of(plan.foreignPeriods_.begin(), plan.foreignPeriods_.end(), stillPayable))
                return false;
            return plan.config_.notionalMode_ != XccyNotionalMode_::Value_::MARK_TO_MARKET ||
                   std::none_of(plan.resets_.begin(), plan.resets_.end(), [&](const auto& reset) { return reset.effectiveDate_ >= valuationDate; });
        }

        // On an exceptional pricing path, replay the passive pricer to distinguish a
        // contract or market error from an error specific to AAD.
        void CheckXccyPassivePrice(const RateTradeDefinition_& trade,
                                   const XccyTradeTerms_& terms,
                                   const RatePricingMarket_& market,
                                   XccyFxSpotDeltaResult_* result) {
            try {
                RatePricingTradeResult_ diagnostics;
                (void)PriceXccy(trade, terms, market, &diagnostics);
            } catch (const std::exception& error) {
                result->status_ = "TRADE_VALIDATION_FAILED";
                result->error_ = error.what();
            }
        }

        // #lizard forgives -- the row boundary owns validation, recording and failure projection.
        XccyFxSpotDeltaResult_ XccyFxSpotDeltaOnTape(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
            XccyFxSpotDeltaResult_ result;
            result.instrumentId_ = trade.instrumentId_;
            const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_);
            if (terms) {
                result.pair_ = terms->config_.pair_;
                result.pvCurrency_ = result.pair_->domestic_;
                result.deltaUnit_ = result.pair_->foreign_;
                const char* domestic = result.pvCurrency_.String();
                const char* foreign = result.deltaUnit_.String();
                if (domestic && foreign)
                    result.spotUnit_ = String_(domestic) + "/" + foreign;
            }
            if (trade.instrumentType_ != RateInstrumentType_::Value_::XCCY || !terms) {
                result.status_ = "UNSUPPORTED_TRADE_TYPE";
                result.error_ = "FX spot delta requires a rate trade with XCCY family and terms";
                return result;
            }

            result.status_ = "TRADE_VALIDATION_FAILED";
            bool evaluatingContract = false;
            try {
                ValidateRateTradeDates(trade, market.valuationTime_);
                ValidateXccyPosition(*terms);
                const auto plan = BuildXccyCashflowPlan(trade.startDate_, trade.maturityDate_, terms->config_);
                if (XccyCashflowsSettled(plan, market.valuationTime_.Date())) {
                    result.pv_ = 0.0;
                    result.delta_ = 0.0;
                    result.status_ = "OK";
                    return result;
                }
                const auto& nativeMarket = ValidateXccyTradeMarket(*terms, market);
                const auto& fixings = XccyFixings(market, nativeMarket);
                for (const auto& request : RequiredHistoricalFixings(plan, market.valuationTime_)) {
                    if (!fixings.Find(request.indexName_, request.fixingTime_)) {
                        result.status_ = "MISSING_HISTORICAL_FIXING";
                        result.error_ = "Missing historical fixing " + request.indexName_ + " at " + DateTime::ToString(request.fixingTime_);
                        return result;
                    }
                }
                XccyActiveAssembly_ assembly;
                for (const auto* curve : ConsumedXccyCurves(*terms, nativeMarket))
                    assembly.active_.emplace(curve, std::make_shared<Tape::PassiveDiscountCurve_<AAD::Number_>>(*curve));

                result.status_ = "AAD_EVALUATION_FAILED";
                AAD::RecordingScope_ recording;
                recording.EnablePassiveConstants();
                FillXccyActiveView(*terms, market, nativeMarket, &assembly);
                auto& spot = assembly.view_.fxSpot_;
                recording.RegisterInput(spot, nativeMarket.FxSpot());
                recording.StartRecording();
                evaluatingContract = true;
                AAD::Number_ pv = terms->positionCount_ * PriceXccyContract(plan, assembly.view_, fixings, terms->contractSpread_,
                                                                            terms->spreadOnForeignLeg_, terms->receiveNonSpreadPaySpread_);
                evaluatingContract = false;
                const double value = AAD::Value(pv);
                REQUIRE(std::isfinite(value), "XCCY FX spot delta requires a finite PV");
                recording.FinishRecording();
                AAD::Adjoint(pv) = 1.0;
                recording.Reverse();
                const double delta = AAD::AdjointValue(spot);
                REQUIRE(std::isfinite(delta), "XCCY FX spot delta requires a finite spot derivative");
                recording.Close();
                result.pv_ = value;
                result.delta_ = delta;
                result.status_ = "OK";
            } catch (const std::exception& error) {
                result.error_ = error.what();
                if (evaluatingContract)
                    CheckXccyPassivePrice(trade, *terms, market, &result);
            }
            return result;
        }

        template <class F_> auto RunXccyFxSpotRisk(F_&& evaluate) {
            // A scalar recording must preserve an existing caller graph or vector adjoint mode.
            if (AAD::Tape()->multi_ || AAD::HasCallerRecording())
                return std::async(std::launch::async, std::forward<F_>(evaluate)).get();
            return evaluate();
        }

        void AssembleXccyActiveView(const XccyTradeTerms_& terms,
                                    const RatePricingMarket_& market,
                                    const CrossCurrencyMarket_& nativeMarket,
                                    const DiscountCurve_* targetCurve,
                                    const XccyNodeSensitivityHoist_& hoist,
                                    const Vector_<AAD::Number_>& targetParameters,
                                    XccyActiveAssembly_* assembly) {
            for (const auto& [curve, preparation] : hoist.prepared_)
                assembly->active_.emplace(curve,
                                          BuildDiscountCurveUniqueT<AAD::Number_>(
                                              preparation.definition_,
                                              curve == targetCurve ? targetParameters : ConstantActiveParameters(preparation.passiveParameters_),
                                              preparation.passiveBase_));
            FillXccyActiveView(terms, market, nativeMarket, assembly);
        }

        using JointNodePreparations_ = std::map<const DiscountCurve_*, const NodeSensitivityPreparation_*>;
        using ActiveCurveMap_ = std::map<const DiscountCurve_*, std::shared_ptr<Tape::DiscountCurve_<AAD::Number_>>>;

        bool IsExactJointCurve(const DiscountCurve_& curve) {
            const std::type_info& actualType = typeid(curve);
            return std::visit(
                [&actualType](const auto& typed) -> bool {
                    if constexpr (std::is_same_v<std::decay_t<decltype(typed)>, std::monostate>)
                        return false;
                    else
                        return actualType == typeid(std::remove_pointer_t<std::decay_t<decltype(typed)>>);
                },
                RateCashflowPricingInternal::ClassifyNodeSensitivityCurve(curve));
        }

        struct JointCurveClosure_ {
            bool complete_ = true;
            Vector_<const DiscountCurve_*> roots_;
            std::map<const DiscountCurve_*, const DiscountCurve_*> bases_;
        };

        JointCurveClosure_ BuildJointCurveClosure(const Vector_<const DiscountCurve_*>& roots) {
            JointCurveClosure_ result;
            result.roots_ = roots;
            for (const auto* root : roots) {
                std::set<const DiscountCurve_*> path;
                const auto* curve = root;
                if (!curve)
                    result.complete_ = false;
                while (curve) {
                    if (!path.insert(curve).second || !IsExactJointCurve(*curve)) {
                        result.complete_ = false;
                        break;
                    }
                    if (result.bases_.count(curve))
                        break;
                    const auto* base = RateCashflowPricingInternal::NodeSensitivityBase(*curve);
                    result.bases_.emplace(curve, base);
                    curve = base;
                }
            }
            return result;
        }

        bool CurveDependsOn(const DiscountCurve_* curve, const DiscountCurve_* target) {
            std::set<const DiscountCurve_*> visited;
            while (curve) {
                if (curve == target)
                    return true;
                REQUIRE(visited.insert(curve).second, "QUOTE_RISK_CYCLIC_CURVE_GRAPH");
                curve = RateCashflowPricingInternal::NodeSensitivityBase(*curve);
            }
            return false;
        }

        void BuildJointActiveCurve(const DiscountCurve_* curve,
                                   const DiscountCurve_* target,
                                   const Vector_<AAD::Number_>& targetParameters,
                                   const JointNodePreparations_& preparations,
                                   ActiveCurveMap_* active) {
            if (active->count(curve))
                return;
            const auto& prepared = *preparations.at(curve);
            const auto parameters = curve == target ? targetParameters : ConstantActiveParameters(prepared.passiveParameters_);
            const auto* base = prepared.passiveBase_.get();
            if (curve != target && preparations.count(base)) {
                BuildJointActiveCurve(base, target, targetParameters, preparations, active);
                const Handle_<Tape::DiscountCurve_<AAD::Number_>> activeBase(active->at(base));
                active->emplace(curve,
                                BuildDiscountCurveT<AAD::Number_, Tape::DiscountCurve_<AAD::Number_>>(prepared.definition_, parameters, activeBase));
            } else {
                active->emplace(curve, BuildDiscountCurveT<AAD::Number_>(prepared.definition_, parameters, prepared.passiveBase_));
            }
        }

        AAD::Number_ PriceJointActive(const RateTradeDefinition_& trade,
                                      const RatePricingMarket_& market,
                                      const ActiveCurveMap_& active,
                                      const XccyNodeSensitivityHoist_* xccyHoist,
                                      RequestCashflows_* cashflows) {
            if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_)) {
                REQUIRE(xccyHoist && market.xccyMarket_, "Joint quote risk requires prepared XCCY pricing");
                if (xccyHoist->expired_)
                    return AAD::Number_(0.0);
                XccyActiveAssembly_ assembly;
                assembly.active_ = active;
                for (const auto& [curve, preparation] : xccyHoist->prepared_)
                    if (!assembly.active_.count(curve))
                        assembly.active_.emplace(curve, BuildDiscountCurveT<AAD::Number_>(preparation.definition_,
                                                                                          ConstantActiveParameters(preparation.passiveParameters_),
                                                                                          preparation.passiveBase_));
                FillXccyActiveView(*terms, market, *market.xccyMarket_, &assembly);
                return terms->positionCount_ * PriceXccyContract(*xccyHoist->plan_, assembly.view_, XccyFixings(market, *market.xccyMarket_),
                                                                 terms->contractSpread_, terms->spreadOnForeignLeg_,
                                                                 terms->receiveNonSpreadPaySpread_);
            }
            RatePricingTradeResult_ diagnostics;
            const RateMarketView_<AAD::Number_> view{&market, nullptr, nullptr, &active};
            return Price(trade, view, &diagnostics, cashflows);
        }

        RateTradeNodeSensitivityResult_ RunJointNodeSensitivityStage(const RateTradeDefinition_& trade,
                                                                     const RatePricingMarket_& market,
                                                                     const DiscountCurve_* target,
                                                                     const JointNodePreparations_& preparations,
                                                                     const XccyNodeSensitivityHoist_* xccyHoist,
                                                                     RequestCashflows_* cashflows) {
            using namespace RateCashflowPricingInternal;
            const auto& prepared = *preparations.at(target);
            return RunNodeSensitivityAADStage(prepared.expectedParameterCount_, [&]() {
                const auto parameters = RegisterCurveParameters(prepared.passiveParameters_);
                AAD::NewRecording(*AAD::Tape());
                ActiveCurveMap_ active;
                for (const auto& [curve, preparation] : preparations)
                    BuildJointActiveCurve(curve, target, parameters, preparations, &active);
                AAD::Number_ pv = PriceJointActive(trade, market, active, xccyHoist, cashflows);
                if (const auto hook = g_jointNodeSensitivityRecordedPvHook.load(std::memory_order_relaxed))
                    hook(target);
                AAD::Adjoint(pv) = 1.0;
                AAD::PropagateToStart(*AAD::Tape());
                NodeSensitivityCandidate_ candidate;
                candidate.pv_ = AAD::Value(pv);
                candidate.gradient_ = Vector_<>(parameters.size());
                for (int index = 0; index < static_cast<int>(parameters.size()); ++index)
                    candidate.gradient_[index] = AAD::AdjointValue(parameters[index]);
                return candidate;
            });
        }

        RateTradeNodeSensitivityResult_ RunXccyNodeSensitivityStage(const XccyTradeTerms_& terms,
                                                                    const RatePricingMarket_& market,
                                                                    const DiscountCurve_* targetCurve,
                                                                    const XccyNodeSensitivityHoist_& hoist) {
            using namespace RateCashflowPricingInternal;
            const auto& nativeMarket = *market.xccyMarket_;
            return RunNodeSensitivityAADStage(hoist.prepared_.at(targetCurve).expectedParameterCount_, [&]() {
                const Vector_<AAD::Number_> targetParameters = RegisterCurveParameters(hoist.prepared_.at(targetCurve).passiveParameters_);
                AAD::NewRecording(*AAD::Tape());
                NodeSensitivityCandidate_ candidate;
                if (hoist.expired_) {
                    candidate.pv_ = 0.0;
                    candidate.gradient_ = Vector_<>(targetParameters.size(), 0.0);
                    return candidate;
                }
                XccyActiveAssembly_ assembly;
                AssembleXccyActiveView(terms, market, nativeMarket, targetCurve, hoist, targetParameters, &assembly);
                const MarketFixingSnapshot_& fixings = XccyFixings(market, nativeMarket);
                AAD::Number_ pv = terms.positionCount_ * PriceXccyContract(*hoist.plan_, assembly.view_, fixings, terms.contractSpread_,
                                                                           terms.spreadOnForeignLeg_, terms.receiveNonSpreadPaySpread_);
                AAD::Adjoint(pv) = 1.0;
                AAD::PropagateToStart(*AAD::Tape());
                candidate.pv_ = AAD::Value(pv);
                candidate.gradient_ = Vector_<>(targetParameters.size());
                for (int i = 0; i < static_cast<int>(targetParameters.size()); ++i)
                    candidate.gradient_[i] = AAD::AdjointValue(targetParameters[i]);
                return candidate;
            });
        }

        struct DfQueryRecord_ {
            AAD::Number_ node_;
            double dfVal_ = 0.0;
            Date_ from_;
            Date_ to_;
        };

        struct DfAdjointWeight_ {
            Date_ from_;
            Date_ to_;
            double weight_ = 0.0;
        };

        class AdjointProxyCurve_ final : public Tape::DiscountCurve_<AAD::Number_> {
            const Dal::DiscountCurve_* backing_;
            std::vector<DfQueryRecord_>* queries_;

        public:
            AdjointProxyCurve_(const Dal::DiscountCurve_* backing, std::vector<DfQueryRecord_>* queries)
                : Tape::DiscountCurve_<AAD::Number_>(backing->Name(), backing->ccy_.String()), backing_(backing), queries_(queries) {}

            AAD::Number_ operator()(const Date_& from, const Date_& to) const override {
                const double df = (*backing_)(from, to);
                if (from == to)
                    return AAD::Number_(df);
                AAD::Number_ node(df);
                AAD::PutOnTape(node);
                queries_->push_back({node, df, from, to});
                return node;
            }

            void Poll(Vector_<const YCComponent_*>* all) const override { backing_->Poll(all); }
            void Poll(std::map<const YCComponent_*, Handle_<YCComponent_>>* all) const override { backing_->Poll(all); }
            [[nodiscard]] std::unique_ptr<YCComponent_> Clone(const String_& newName, const substitutions_t& baseChanges) const override {
                return backing_->Clone(newName, baseChanges);
            }
            void Write(Archive::Store_& dst) const override { backing_->Write(dst); }
        };

        class CurveLogDfAdjoint_ {
            enum class Kind_ { PWC, LOG_LINEAR, CACHED_TAPE };
            const NodeSensitivityPreparation_* prep_ = nullptr;
            Kind_ kind_ = Kind_::CACHED_TAPE;
            Vector_<Date_> pwcKnots_;
            Vector_<> pwcDt_;
            Date_ logDfAnchor_;
            DayBasis_ logDfDayCount_;
            Vector_<> logDfYf_;
            std::unordered_map<uint64_t, Vector_<>> pairSens_;

            static uint64_t PairKey(const Date_& from, const Date_& to) noexcept {
                return (static_cast<uint64_t>(static_cast<uint32_t>(Date::ToExcel(from))) << 32) | static_cast<uint32_t>(Date::ToExcel(to));
            }

            void AddPwcIntegralTo(const Date_& date, double coeff, Vector_<>* grad) const {
                const int n = static_cast<int>(pwcKnots_.size());
                const int iGE = static_cast<int>(LowerBound(pwcKnots_, date) - pwcKnots_.begin());
                if (iGE <= 0) {
                    (*grad)[0] += coeff * (-static_cast<double>(pwcKnots_.front() - date) / DAYS_PER_YEAR);
                    return;
                }
                if (iGE < n && pwcKnots_[iGE] == date) {
                    for (int j = 0; j < iGE; ++j)
                        (*grad)[j] += coeff * pwcDt_[j];
                    return;
                }
                const int iLT = iGE - 1;
                for (int j = 0; j < iLT; ++j)
                    (*grad)[j] += coeff * pwcDt_[j];
                (*grad)[iLT] += coeff * (static_cast<double>(date - pwcKnots_[iLT]) / DAYS_PER_YEAR);
            }

            void AddLogLinearExtrapolated(double y, double w, Vector_<>* grad) const {
                const int n = static_cast<int>(logDfYf_.size());
                const double excess = (y - logDfYf_[n - 1]) / (logDfYf_[n - 1] - logDfYf_[n - 2]);
                if (n >= 3)
                    (*grad)[n - 3] += w * (-excess);
                (*grad)[n - 2] += w * (1.0 + excess);
            }

            void AddLogLinearAt(const Date_& date, double w, Vector_<>* grad) const {
                if (date == logDfAnchor_)
                    return;
                const double y = logDfDayCount_(logDfAnchor_, date, nullptr);
                if (y > logDfYf_.back()) {
                    AddLogLinearExtrapolated(y, w, grad);
                    return;
                }
                const auto it = std::lower_bound(logDfYf_.begin(), logDfYf_.end(), y);
                if (it == logDfYf_.begin())
                    return;
                const int hi = static_cast<int>(it - logDfYf_.begin());
                if (*it == y) {
                    (*grad)[hi - 1] += w;
                    return;
                }
                const int lo = hi - 1;
                const double t = (y - logDfYf_[lo]) / (logDfYf_[hi] - logDfYf_[lo]);
                if (lo >= 1)
                    (*grad)[lo - 1] += w * (1.0 - t);
                (*grad)[hi - 1] += w * t;
            }

            const Vector_<>& CachedPairSens(const Date_& from, const Date_& to) {
                const uint64_t key = PairKey(from, to);
                if (const auto found = pairSens_.find(key); found != pairSens_.end())
                    return found->second;
                Vector_<> sens(prep_->expectedParameterCount_, 0.0);
                if (from != to) {
                    TapeGuard_ guard(AAD::Tape());
                    Vector_<AAD::Number_> params = RegisterCurveParameters(prep_->passiveParameters_);
                    AAD::NewRecording(*AAD::Tape());
                    const auto selfCurve = BuildDiscountCurveUniqueT<AAD::Number_>(prep_->definition_, params, Handle_<DiscountCurve_>());
                    AAD::Number_ df = (*selfCurve)(from, to);
                    const double dfVal = AAD::Value(df);
                    if (!df.IsPassive() && std::isfinite(dfVal) && dfVal > 0.0) {
                        AAD::Adjoint(df) = 1.0 / dfVal;
                        AAD::PropagateToStart(*AAD::Tape());
                        for (int i = 0; i < prep_->expectedParameterCount_; ++i)
                            sens[i] = AAD::AdjointValue(params[i]);
                    }
                    guard.Close();
                }
                return pairSens_.emplace(key, std::move(sens)).first->second;
            }

        public:
            CurveLogDfAdjoint_(const DiscountCurve_* target, const NodeSensitivityPreparation_* prep) : prep_(prep) {
                if (const auto* pwc = dynamic_cast<const Tape::DiscountPWC_<double>*>(target)) {
                    kind_ = Kind_::PWC;
                    pwcKnots_ = pwc->KnotDates();
                    const int n = static_cast<int>(pwcKnots_.size());
                    pwcDt_.Resize(n > 1 ? n - 1 : 0);
                    for (int j = 0; j + 1 < n; ++j)
                        pwcDt_[j] = static_cast<double>(pwcKnots_[j + 1] - pwcKnots_[j]) / DAYS_PER_YEAR;
                    return;
                }
                if (const auto* logDf = dynamic_cast<const Tape::DiscountLogDF_<double>*>(target);
                    logDf && logDf->Scheme() == LogDfScheme_::Value_::LOG_LINEAR) {
                    kind_ = Kind_::LOG_LINEAR;
                    const auto& dates = logDf->NodeDates();
                    logDfAnchor_ = dates.front();
                    logDfDayCount_ = logDf->DayCount();
                    logDfYf_.Resize(dates.size());
                    for (int i = 0; i < static_cast<int>(dates.size()); ++i)
                        logDfYf_[i] = logDfDayCount_(logDfAnchor_, dates[i], nullptr);
                }
            }

            void AddLogDfAdjoint(const Date_& from, const Date_& to, double w, Vector_<>* grad) {
                if (w == 0.0 || from == to)
                    return;
                if (kind_ == Kind_::PWC) {
                    AddPwcIntegralTo(to, -w, grad);
                    AddPwcIntegralTo(from, w, grad);
                    return;
                }
                if (kind_ == Kind_::LOG_LINEAR) {
                    AddLogLinearAt(to, w, grad);
                    AddLogLinearAt(from, -w, grad);
                    return;
                }
                const auto& sens = CachedPairSens(from, to);
                for (int i = 0; i < static_cast<int>(sens.size()); ++i)
                    (*grad)[i] += w * sens[i];
            }
        };

        bool CanUseProxySweep() {
            return RateCashflowPricingInternal::g_nodeSensitivityTapeSizeSink.load(std::memory_order_relaxed) == nullptr &&
                   RateCashflowPricingInternal::g_jointNodeSensitivityRecordedPvHook.load(std::memory_order_relaxed) == nullptr;
        }

        double AccumulateIrsFixedLeg(const RateTradeDefinition_& trade,
                                     const FixedFloatTradeTerms_& terms,
                                     const RatePricingMarket_& market,
                                     const DiscountCurve_& discCurve,
                                     bool discActive,
                                     RequestCashflows_* cashflows,
                                     CurveLogDfAdjoint_* targetSens,
                                     Vector_<>* grad) {
            const double sign = terms.payFixed_ ? -1.0 : 1.0;
            const Date_ valDate = market.valuationTime_.Date();
            double pv = 0.0;
            for (const auto& period : cashflows->Leg(trade, terms.fixedLeg_, 0, Holidays::None())) {
                const double df = Tape::DiscountFromValuation(discCurve, market.valuationTime_, period.schedule_.paymentDate_,
                                                              "Rate pricing requires positive finite discount factors");
                if (df == 0.0)
                    continue;
                const double cf = sign * terms.notional_ * terms.contractRate_ * period.accrual_.dcf_ * df;
                pv += cf;
                if (discActive && period.schedule_.paymentDate_ != valDate)
                    targetSens->AddLogDfAdjoint(valDate, period.schedule_.paymentDate_, cf, grad);
            }
            return pv;
        }

        std::optional<double> TryHistoricalIrsFixing(const SchedulePeriod_& sched,
                                                     const FixedFloatTradeTerms_& terms,
                                                     const RatePricingMarket_& market) {
            REQUIRE(ValidFixingIdentity(terms.fixingIdentity_), "Floating rate pricing requires an explicit valid fixing identity");
            const DateTime_ fixingTime = FixingDateTime(sched.fixingDate_, terms.fixingIdentity_);
            if (fixingTime > market.valuationTime_)
                return std::nullopt;
            const auto supplied = market.fixings_ ? market.fixings_->Find(terms.fixingIdentity_.indexName_, fixingTime) : std::optional<double>();
            if (fixingTime == market.valuationTime_ && !supplied)
                return std::nullopt;
            REQUIRE(supplied.has_value() && std::isfinite(*supplied), "Historical rate fixing must be finite");
            return *supplied;
        }

        double ResolveIrsPeriodRate(const CouponPeriod_& period,
                                    const FixedFloatTradeTerms_& terms,
                                    const RatePricingMarket_& market,
                                    const DiscountCurve_& fwdCurve,
                                    double sign,
                                    double df,
                                    bool fwdActive,
                                    CurveLogDfAdjoint_* targetSens,
                                    Vector_<>* grad) {
            const auto& sched = period.schedule_;
            if (const auto fixed = TryHistoricalIrsFixing(sched, terms, market))
                return *fixed;
            const double accrual = terms.floatIndex_.dayBasis_(sched.accrualStart_, sched.accrualEnd_, sched.dayCountContext_.get());
            const double fwdDf = fwdCurve(sched.accrualStart_, sched.accrualEnd_);
            REQUIRE(std::isfinite(accrual) && accrual > 0.0 && std::isfinite(fwdDf) && fwdDf > 0.0,
                    "Floating rate pricing requires positive finite accrual and forecast discount factor");
            if (fwdActive && sched.accrualStart_ != sched.accrualEnd_)
                targetSens->AddLogDfAdjoint(sched.accrualStart_, sched.accrualEnd_,
                                            -sign * terms.notional_ * period.accrual_.dcf_ * df / (accrual * fwdDf), grad);
            return (1.0 / fwdDf - 1.0) / accrual;
        }

        double AccumulateIrsFloatLeg(const RateTradeDefinition_& trade,
                                     const FixedFloatTradeTerms_& terms,
                                     const RatePricingMarket_& market,
                                     const DiscountCurve_& discCurve,
                                     const DiscountCurve_& fwdCurve,
                                     bool discActive,
                                     bool fwdActive,
                                     RequestCashflows_* cashflows,
                                     CurveLogDfAdjoint_* targetSens,
                                     Vector_<>* grad) {
            const double sign = terms.payFixed_ ? 1.0 : -1.0;
            const Date_ valDate = market.valuationTime_.Date();
            double pv = 0.0;
            for (const auto& period : cashflows->Leg(trade, terms.floatLeg_, terms.floatIndex_.fixingLag_, terms.floatIndex_.fixingHolidays_)) {
                const double df = Tape::DiscountFromValuation(discCurve, market.valuationTime_, period.schedule_.paymentDate_,
                                                              "Rate pricing requires positive finite discount factors");
                if (df == 0.0)
                    continue;
                const double rate = ResolveIrsPeriodRate(period, terms, market, fwdCurve, sign, df, fwdActive, targetSens, grad);
                const double cf = sign * terms.notional_ * rate * period.accrual_.dcf_ * df;
                pv += cf;
                if (discActive && period.schedule_.paymentDate_ != valDate)
                    targetSens->AddLogDfAdjoint(valDate, period.schedule_.paymentDate_, cf, grad);
            }
            return pv;
        }

        RateTradeNodeSensitivityResult_ RunDirectIrsSensitivity(const RateTradeDefinition_& trade,
                                                                const IrsTradeTerms_& irs,
                                                                const RatePricingMarket_& market,
                                                                const DiscountCurve_* targetCurve,
                                                                const String_* componentKey,
                                                                const NodeSensitivityPreparation_& targetPrep,
                                                                RequestCashflows_* cashflows,
                                                                CurveLogDfAdjoint_* targetSens) {
            using namespace RateCashflowPricingInternal;
            ++g_nodeSensitivitySweepCount;
            try {
                const auto& terms = irs.value_;
                REQUIRE(std::isfinite(terms.notional_) && terms.notional_ > 0.0, "Swap notional must be positive and finite");
                REQUIRE(std::isfinite(terms.contractRate_), "Swap contract rate must be finite");
                const auto discIt = market.curveComponents_.find(terms.discountComponentKey_);
                const auto fwdIt = market.curveComponents_.find(terms.forecastComponentKey_);
                REQUIRE(discIt != market.curveComponents_.end() && discIt->second && fwdIt != market.curveComponents_.end() && fwdIt->second,
                        "Rate pricing market is missing curve component");
                const DiscountCurve_* discCurve = discIt->second.get();
                const DiscountCurve_* fwdCurve = fwdIt->second.get();
                const bool discActive = componentKey ? (terms.discountComponentKey_ == *componentKey) : CurveDependsOn(discCurve, targetCurve);
                const bool fwdActive = componentKey ? (terms.forecastComponentKey_ == *componentKey) : CurveDependsOn(fwdCurve, targetCurve);
                Vector_<> grad(targetPrep.expectedParameterCount_, 0.0);
                double pv = AccumulateIrsFixedLeg(trade, terms, market, *discCurve, discActive, cashflows, targetSens, &grad);
                pv += AccumulateIrsFloatLeg(trade, terms, market, *discCurve, *fwdCurve, discActive, fwdActive, cashflows, targetSens, &grad);
                return FinalizeNodeSensitivityCandidate({pv, std::move(grad)}, targetPrep.expectedParameterCount_);
            } catch (const std::exception&) {
                return NodeSensitivityFailure("AAD_EVALUATION_FAILED");
            }
        }

        template <class EvalFn_>
        RateTradeNodeSensitivityResult_ RunProxySensitivityStage(int expectedParameterCount,
                                                                 std::vector<DfQueryRecord_>* queries,
                                                                 std::vector<DfAdjointWeight_>* weights,
                                                                 CurveLogDfAdjoint_* targetSens,
                                                                 EvalFn_&& evaluate) {
            using namespace RateCashflowPricingInternal;
            ++g_nodeSensitivitySweepCount;
            try {
                double pvVal = 0.0;
                queries->clear();
                weights->clear();
                {
                    TapeGuard_ guard(AAD::Tape());
                    AAD::NewRecording(*AAD::Tape());
                    AAD::Number_ pv = std::forward<EvalFn_>(evaluate)();
                    pvVal = AAD::Value(pv);
                    if (!pv.IsPassive()) {
                        AAD::Adjoint(pv) = 1.0;
                        AAD::PropagateToStart(*AAD::Tape());
                        weights->reserve(queries->size());
                        for (const auto& q : *queries) {
                            const double adj = AAD::AdjointValue(q.node_);
                            if (adj != 0.0)
                                weights->push_back({q.from_, q.to_, adj * q.dfVal_});
                        }
                    }
                    guard.Close();
                }
                Vector_<> grad(expectedParameterCount, 0.0);
                for (const auto& w : *weights)
                    targetSens->AddLogDfAdjoint(w.from_, w.to_, w.weight_, &grad);
                return FinalizeNodeSensitivityCandidate({pvVal, std::move(grad)}, expectedParameterCount);
            } catch (const std::exception&) {
                return NodeSensitivityFailure("AAD_EVALUATION_FAILED");
            }
        }

        // The six-gate sweep engine shared by the single-trade entry point and the batch: per-key
        // classification gates and per-curve preparations are memoized across every cell of one
        // sweeper instance, and per-trade passive validation is memoized per trade object, so a
        // T x K batch costs one passive PV per trade and one preparation per curve (frozen P0
        // contract 2; P0 stays serial — nothing here dispatches onto the thread pool).
        class NodeSensitivitySweeper_ {
        public:
            explicit NodeSensitivitySweeper_(const RatePricingMarket_& market, const PreparedCashflowMap_* preparedCashflows = nullptr)
                : market_(market), preparedCashflows_(preparedCashflows) {}

            RateTradeNodeSensitivityResult_ Sweep(const RateTradeDefinition_& trade, const String_& componentKey, bool jointCoordinates = false) {
                using namespace RateCashflowPricingInternal;
                if (!IsFamilyAadEnabled(trade))
                    return NodeSensitivityFailure("TRADE_FAMILY_NOT_AAD_ENABLED");
                if (std::holds_alternative<XccyTradeTerms_>(trade.terms_))
                    return SweepXccy(trade, *std::get_if<XccyTradeTerms_>(&trade.terms_), componentKey, jointCoordinates);
                return SweepSingleCurrency(trade, componentKey, jointCoordinates);
            }

            bool
            ConsumesComponent(const RateTradeDefinition_& trade, const Vector_<String_>& dependencies, const String_& key, bool jointCoordinates) {
                if (!jointCoordinates)
                    return std::find(dependencies.begin(), dependencies.end(), key) != dependencies.end();
                const auto& gate = GateForKey(key);
                if (!gate.available_)
                    return true;
                const bool xccy = std::holds_alternative<XccyTradeTerms_>(trade.terms_);
                const auto* curve = xccy ? gate.xccyCurve_ : gate.curve_;
                if (xccy && trade.maturityDate_ < market_.valuationTime_.Date()) {
                    const auto& roots = HoistXccy(trade, std::get<XccyTradeTerms_>(trade.terms_), true).consumed_.curves_;
                    return std::any_of(roots.begin(), roots.end(), [&](const auto* root) { return CurveDependsOn(root, curve); });
                }
                const auto& closure = JointClosureFor(trade);
                return !closure.complete_ || closure.bases_.count(curve);
            }

            const RatePricingTradeResult_& PassivePrice(const RateTradeDefinition_& trade) {
                const auto found = passivePrices_.find(&trade);
                if (found != passivePrices_.end())
                    return found->second;
                ++RateCashflowPricingInternal::g_nodeSensitivityPassivePriceCount;
                return passivePrices_.emplace(&trade, PriceRateTradePrepared(trade, market_, CashflowsFor(trade))).first->second;
            }

            // Axis source for aggregation: the preparation of a component key, or nullptr when the
            // key is unavailable, unrepresentable, or failed preparation (meta-table-only then).
            const NodeSensitivityPreparation_* PreparationForKey(const String_& key) {
                const auto& gate = GateForKey(key);
                if (!gate.available_ || !gate.representable_)
                    return nullptr;
                return PreparationFor(gate.curve_, gate.classification_);
            }

        private:
            RequestCashflows_* CashflowsFor(const RateTradeDefinition_& trade) {
                if (!UsesCouponLegs(trade))
                    return nullptr;
                if (preparedCashflows_) {
                    const auto prepared = preparedCashflows_->find(&trade);
                    if (prepared != preparedCashflows_->end())
                        return &cashflows_.try_emplace(&trade, &prepared->second).first->second;
                }
                return &cashflows_.try_emplace(&trade).first->second;
            }

            const JointCurveClosure_& JointClosureFor(const RateTradeDefinition_& trade) {
                const auto found = jointClosures_.find(&trade);
                if (found != jointClosures_.end())
                    return found->second;
                Vector_<const DiscountCurve_*> roots;
                if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_))
                    roots = HoistXccy(trade, *terms, true).consumed_.curves_;
                else
                    for (const auto& key : DependencyKeysFor(trade)) {
                        const auto component = market_.curveComponents_.find(key);
                        roots.push_back(component == market_.curveComponents_.end() ? nullptr : component->second.get());
                    }
                return jointClosures_.emplace(&trade, BuildJointCurveClosure(roots)).first->second;
            }

            bool PrepareJointPath(const JointCurveClosure_& closure,
                                  const DiscountCurve_* root,
                                  const DiscountCurve_* target,
                                  JointNodePreparations_* preparations) {
                for (const auto* curve = root; curve && !preparations->count(curve); curve = closure.bases_.at(curve)) {
                    const auto* preparation = PreparationFor(curve, RateCashflowPricingInternal::ClassifyNodeSensitivityCurve(*curve), true);
                    if (!preparation)
                        return false;
                    preparations->emplace(curve, preparation);
                    if (curve == target)
                        break;
                }
                return true;
            }

            JointNodePreparations_ JointPreparations(const JointCurveClosure_& closure, const DiscountCurve_* target, bool xccy) {
                JointNodePreparations_ result;
                for (const auto* root : closure.roots_) {
                    const bool depends = CurveDependsOn(root, target);
                    if (!xccy && !depends)
                        continue;
                    if (!PrepareJointPath(closure, root, depends ? target : root, &result))
                        return {};
                }
                return result;
            }

            struct ComponentGate_ {
                bool available_ = false;
                bool representable_ = false;
                const DiscountCurve_* curve_ = nullptr;
                const DiscountCurve_* xccyCurve_ = nullptr;
                RateCashflowPricingInternal::NodeSensitivityCurve_ classification_;
            };

            const ComponentGate_& GateForKey(const String_& key) {
                const auto found = gates_.find(key);
                if (found != gates_.end())
                    return found->second;
                ComponentGate_ gate;
                const auto component = market_.curveComponents_.find(key);
                gate.available_ = component != market_.curveComponents_.end() && component->second;
                if (gate.available_) {
                    gate.curve_ = component->second.get();
                    gate.xccyCurve_ =
                        market_.xccyMarket_ ? XccyCalibrationInternal::ResolveComponent(*market_.xccyMarket_, gate.curve_) : gate.curve_;
                    gate.classification_ = RateCashflowPricingInternal::ClassifyNodeSensitivityCurve(*component->second);
                    gate.representable_ = !std::holds_alternative<std::monostate>(gate.classification_);
                }
                return gates_.emplace(key, gate).first->second;
            }

            const NodeSensitivityPreparation_* PreparationFor(const DiscountCurve_* curve,
                                                              const RateCashflowPricingInternal::NodeSensitivityCurve_& classification,
                                                              bool jointCoordinates = false) {
                auto& preparations = jointCoordinates ? jointPrepared_ : prepared_;
                auto& failures = jointCoordinates ? jointPreparationFailures_ : preparationFailures_;
                if (failures.count(curve))
                    return nullptr;
                const auto found = preparations.find(curve);
                if (found != preparations.end())
                    return &found->second;
                try {
                    RateCashflowPricingInternal::ObserveJointPreparationAttempt(curve, jointCoordinates);
                    Date_ anchor = market_.valuationTime_.Date();
                    if (jointCoordinates)
                        std::visit(
                            [&](const auto& typed) {
                                using curve_t = std::decay_t<decltype(typed)>;
                                if constexpr (std::is_same_v<curve_t, const Tape::DiscountPWC_<double>*> ||
                                              std::is_same_v<curve_t, const Tape::DiscountPWLF_<double>*>)
                                    anchor = std::min(anchor, typed->KnotDates().front().AddDays(-1));
                            },
                            classification);
                    NodeSensitivityPreparation_ preparation = PrepareNodeSensitivityCurve(classification, anchor);
                    ++RateCashflowPricingInternal::g_nodeSensitivityPreparationCount;
                    return &preparations.emplace(curve, std::move(preparation)).first->second;
                } catch (const std::exception&) {
                    failures.insert(curve);
                    return nullptr;
                }
            }

            // One passive PV per trade object: the TRADE_VALIDATION_FAILED gate is hoisted out of
            // the (trade, component) inner loop. Lazily priced on first need so trades whose every
            // cell fails an earlier gate are never priced at all.
            bool PassiveOk(const RateTradeDefinition_& trade) {
                const auto& passive = PassivePrice(trade);
                return passive.succeeded_ && std::isfinite(passive.pv_);
            }

            String_ DependencyFailure(const Vector_<String_>& keys) {
                for (const auto& key : keys) {
                    const auto& gate = GateForKey(key);
                    if (!gate.available_)
                        return "CURVE_COMPONENT_UNAVAILABLE";
                    if (!gate.representable_)
                        return "CURVE_REPRESENTATION_NOT_AAD_ENABLED";
                }
                return {};
            }

            RateTradeNodeSensitivityResult_ DispatchJointStage(const RateTradeDefinition_& trade,
                                                               const DiscountCurve_* target,
                                                               const JointNodePreparations_& preparations,
                                                               const XccyNodeSensitivityHoist_* hoist) {
                if (!CanUseProxySweep())
                    return RunJointNodeSensitivityStage(trade, market_, target, preparations, hoist, hoist ? nullptr : CashflowsFor(trade));
                const auto* targetPrep = preparations.at(target);
                CurveLogDfAdjoint_* sens = LogDfAdjointFor(target, *targetPrep);
                if (!hoist)
                    if (const auto* irs = std::get_if<IrsTradeTerms_>(&trade.terms_))
                        return RunDirectIrsSensitivity(trade, *irs, market_, target, nullptr, *targetPrep, CashflowsFor(trade), sens);
                return SweepJointProxy(trade, target, *targetPrep, preparations, hoist, sens);
            }

            RateTradeNodeSensitivityResult_
            SweepJoint(const RateTradeDefinition_& trade, const String_& key, const XccyNodeSensitivityHoist_* hoist = nullptr) {
                const auto& closure = JointClosureFor(trade);
                if (!closure.complete_)
                    return RateCashflowPricingInternal::NodeSensitivityFailure("AAD_EVALUATION_FAILED");
                // ConsumesComponent admits missing keys so they reach this graceful failure;
                // a blunt .at() here would throw out of the batch's per-entry isolation.
                const auto& gate = GateForKey(key);
                if (!gate.available_)
                    return RateCashflowPricingInternal::NodeSensitivityFailure("CURVE_COMPONENT_UNAVAILABLE");
                const auto* target = hoist ? gate.xccyCurve_ : gate.curve_;
                const auto preparations = JointPreparations(closure, target, hoist != nullptr);
                if (!preparations.count(target))
                    return RateCashflowPricingInternal::NodeSensitivityFailure("AAD_EVALUATION_FAILED");
                return DispatchJointStage(trade, target, preparations, hoist);
            }

            RateTradeNodeSensitivityResult_ SweepJointProxy(const RateTradeDefinition_& trade,
                                                            const DiscountCurve_* target,
                                                            const NodeSensitivityPreparation_& targetPrep,
                                                            const JointNodePreparations_& preparations,
                                                            const XccyNodeSensitivityHoist_* hoist,
                                                            CurveLogDfAdjoint_* sens) {
                return RunProxySensitivityStage(targetPrep.expectedParameterCount_, &proxyQueries_, &proxyWeights_, sens, [&]() -> AAD::Number_ {
                    ActiveCurveMap_ active;
                    for (const auto& [curve, preparation] : preparations) {
                        static_cast<void>(preparation);
                        if (CurveDependsOn(curve, target))
                            active.emplace(curve, std::make_shared<AdjointProxyCurve_>(curve, &proxyQueries_));
                        else
                            active.emplace(curve, PassiveAadCurveFor(curve));
                    }
                    if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_)) {
                        REQUIRE(hoist && market_.xccyMarket_, "Joint quote risk requires prepared XCCY pricing");
                        if (hoist->expired_)
                            return AAD::Number_(0.0);
                        XccyActiveAssembly_ assembly;
                        assembly.active_ = std::move(active);
                        for (const auto* curve : hoist->consumed_.curves_)
                            if (!assembly.active_.count(curve))
                                assembly.active_.emplace(curve, PassiveAadCurveFor(curve));
                        FillXccyActiveView(*terms, market_, *market_.xccyMarket_, &assembly);
                        return terms->positionCount_ * PriceXccyContract(*hoist->plan_, assembly.view_, XccyFixings(market_, *market_.xccyMarket_),
                                                                         terms->contractSpread_, terms->spreadOnForeignLeg_,
                                                                         terms->receiveNonSpreadPaySpread_);
                    }
                    RatePricingTradeResult_ diagnostics;
                    const RateMarketView_<AAD::Number_> view{&market_, nullptr, nullptr, &active};
                    return Price(trade, view, &diagnostics, CashflowsFor(trade));
                });
            }

            RateTradeNodeSensitivityResult_
            SweepSingleCurrency(const RateTradeDefinition_& trade, const String_& componentKey, bool jointCoordinates) {
                using namespace RateCashflowPricingInternal;
                const Vector_<String_>& dependencyKeys = DependencyKeysFor(trade);
                if (!ConsumesComponent(trade, dependencyKeys, componentKey, jointCoordinates))
                    return NodeSensitivityFailure("TRADE_DOES_NOT_DEPEND_ON_COMPONENT");

                // Availability and representation are gated for every component the trade depends
                // on, in dependency order; only the requested target is prepared and registered.
                const auto dependencyFailure = DependencyFailure(dependencyKeys);
                if (!dependencyFailure.empty())
                    return NodeSensitivityFailure(dependencyFailure);
                if (!PassiveOk(trade))
                    return NodeSensitivityFailure("TRADE_VALIDATION_FAILED");
                if (jointCoordinates)
                    return SweepJoint(trade, componentKey);
                const NodeSensitivityPreparation_* target = PreparationForKey(componentKey);
                if (!target)
                    return NodeSensitivityFailure("AAD_EVALUATION_FAILED");
                if (CanUseProxySweep()) {
                    const DiscountCurve_* targetCurve = GateForKey(componentKey).curve_;
                    CurveLogDfAdjoint_* sens = LogDfAdjointFor(targetCurve, *target);
                    if (const auto* irs = std::get_if<IrsTradeTerms_>(&trade.terms_))
                        return RunDirectIrsSensitivity(trade, *irs, market_, targetCurve, &componentKey, *target, CashflowsFor(trade), sens);
                    return RunProxySensitivityStage(target->expectedParameterCount_, &proxyQueries_, &proxyWeights_, sens, [&]() {
                        AdjointProxyCurve_ proxy(targetCurve, &proxyQueries_);
                        RatePricingTradeResult_ diagnostics;
                        const RateMarketView_<AAD::Number_> view{&market_, &componentKey, &proxy};
                        return Price(trade, view, &diagnostics, CashflowsFor(trade));
                    });
                }
                return RunSingleNodeSensitivityStage(trade, market_, componentKey, *target, CashflowsFor(trade));
            }

            void PrepareXccyConsumedCurves(XccyNodeSensitivityHoist_* hoist) {
                for (const auto& [curve, classification] : hoist->classified_) {
                    if (const NodeSensitivityPreparation_* preparation = PreparationFor(curve, classification))
                        hoist->prepared_[curve] = *preparation;
                    else {
                        hoist->preparationOk_ = false;
                        break;
                    }
                }
                hoist->preparationAttempted_ = true;
            }

            const XccyNodeSensitivityHoist_&
            HoistXccy(const RateTradeDefinition_& trade, const XccyTradeTerms_& terms, bool jointCoordinates = false) {
                auto& hoists = xccyHoists_[jointCoordinates];
                const auto found = hoists.find(&trade);
                if (found != hoists.end())
                    return found->second;
                XccyNodeSensitivityHoist_ hoist;
                hoist.expired_ = trade.maturityDate_ < market_.valuationTime_.Date();
                hoist.consumed_ = ResolveXccyConsumedCurves(terms, market_);
                hoist.dependencyKeys_ = DependencyKeysForConsumedCurves(hoist.consumed_.curves_, market_);
                // Classification walk over the consumed curves only — unused in-block members are
                // never classified. The addressed component keeps the representation token; any
                // other consumed curve that cannot be classified is an assembly failure instead
                // (frozen P0 contract 7: that token stays a representation failure).
                for (const auto* curve : hoist.consumed_.curves_) {
                    auto classification = RateCashflowPricingInternal::ClassifyNodeSensitivityCurve(*curve);
                    if (std::holds_alternative<std::monostate>(classification)) {
                        hoist.classificationFailureCurve_ = curve;
                        break;
                    }
                    hoist.classified_[curve] = classification;
                }
                if (!hoist.classificationFailureCurve_ && (!jointCoordinates || hoist.expired_))
                    PrepareXccyConsumedCurves(&hoist);
                try {
                    hoist.plan_ = BuildXccyCashflowPlan(trade.startDate_, trade.maturityDate_, terms.config_);
                } catch (const std::exception&) {
                    hoist.plan_.reset();
                }
                return hoists.emplace(&trade, std::move(hoist)).first->second;
            }

            RateTradeNodeSensitivityResult_ UnresolvedXccyFailure(const RateTradeDefinition_& trade) {
                // Expired trades price to zero without resolving the market and keep the dependency token.
                return RateCashflowPricingInternal::NodeSensitivityFailure(PassiveOk(trade) ? "TRADE_DOES_NOT_DEPEND_ON_COMPONENT"
                                                                                            : "TRADE_VALIDATION_FAILED");
            }

            static bool XccyPreparationReady(const XccyNodeSensitivityHoist_& hoist) {
                return hoist.preparationAttempted_ && hoist.preparationOk_ && hoist.plan_;
            }

            RateTradeNodeSensitivityResult_ DispatchXccyStage(const XccyTradeTerms_& terms,
                                                              const DiscountCurve_* targetCurve,
                                                              const XccyNodeSensitivityHoist_& hoist) {
                if (!CanUseProxySweep())
                    return RunXccyNodeSensitivityStage(terms, market_, targetCurve, hoist);
                const auto& targetPrep = hoist.prepared_.at(targetCurve);
                CurveLogDfAdjoint_* sens = LogDfAdjointFor(targetCurve, targetPrep);
                return RunProxySensitivityStage(targetPrep.expectedParameterCount_, &proxyQueries_, &proxyWeights_, sens, [&]() -> AAD::Number_ {
                    if (hoist.expired_)
                        return AAD::Number_(0.0);
                    XccyActiveAssembly_ assembly;
                    for (const auto& [curve, preparation] : hoist.prepared_) {
                        static_cast<void>(preparation);
                        assembly.active_.emplace(
                            curve, curve == targetCurve ? std::make_shared<AdjointProxyCurve_>(curve, &proxyQueries_) : PassiveAadCurveFor(curve));
                    }
                    FillXccyActiveView(terms, market_, *market_.xccyMarket_, &assembly);
                    return terms.positionCount_ * PriceXccyContract(*hoist.plan_, assembly.view_, XccyFixings(market_, *market_.xccyMarket_),
                                                                     terms.contractSpread_, terms.spreadOnForeignLeg_,
                                                                     terms.receiveNonSpreadPaySpread_);
                });
            }

            RateTradeNodeSensitivityResult_
            SweepXccyGated(const RateTradeDefinition_& trade,
                           const XccyTradeTerms_& terms,
                           const String_& componentKey,
                           bool jointCoordinates,
                           const XccyNodeSensitivityHoist_& hoist,
                           const DiscountCurve_* targetCurve) {
                using namespace RateCashflowPricingInternal;
                if (jointCoordinates && !hoist.expired_)
                    return hoist.plan_ ? SweepJoint(trade, componentKey, &hoist) : NodeSensitivityFailure("AAD_EVALUATION_FAILED");
                if (!XccyPreparationReady(hoist))
                    return NodeSensitivityFailure("AAD_EVALUATION_FAILED");
                if (jointCoordinates && !hoist.prepared_.count(targetCurve)) {
                    const auto* target = PreparationForKey(componentKey);
                    return target ? RateTradeNodeSensitivityResult_{true, 0.0, Vector_<>(target->expectedParameterCount_, 0.0), String_()}
                                  : NodeSensitivityFailure("AAD_EVALUATION_FAILED");
                }
                return DispatchXccyStage(terms, targetCurve, hoist);
            }

            RateTradeNodeSensitivityResult_
            SweepXccy(const RateTradeDefinition_& trade, const XccyTradeTerms_& terms, const String_& componentKey, bool jointCoordinates) {
                using namespace RateCashflowPricingInternal;
                const XccyNodeSensitivityHoist_& hoist = HoistXccy(trade, terms, jointCoordinates);
                if (!hoist.consumed_.resolved_)
                    return UnresolvedXccyFailure(trade);
                if (!ConsumesComponent(trade, hoist.dependencyKeys_, componentKey, jointCoordinates))
                    return NodeSensitivityFailure("TRADE_DOES_NOT_DEPEND_ON_COMPONENT");
                REQUIRE(market_.xccyMarket_, "XCCY node sensitivity requires an immutable cross-currency market");
                // Same unknown-key gate as SweepJoint: ConsumesComponent admits missing keys in
                // joint coordinates, and the batch must answer rather than throw.
                const auto& gate = GateForKey(componentKey);
                if (!gate.available_)
                    return NodeSensitivityFailure("CURVE_COMPONENT_UNAVAILABLE");
                const auto* targetCurve = gate.xccyCurve_;
                if (hoist.classificationFailureCurve_)
                    return NodeSensitivityFailure(hoist.classificationFailureCurve_ == targetCurve ? "CURVE_REPRESENTATION_NOT_AAD_ENABLED"
                                                                                                   : "AAD_EVALUATION_FAILED");
                if (!PassiveOk(trade))
                    return NodeSensitivityFailure("TRADE_VALIDATION_FAILED");
                return SweepXccyGated(trade, terms, componentKey, jointCoordinates, hoist, targetCurve);
            }

            const std::shared_ptr<Tape::DiscountCurve_<AAD::Number_>>& PassiveAadCurveFor(const DiscountCurve_* curve) {
                auto [it, inserted] = passiveAadCurves_.try_emplace(curve);
                if (inserted)
                    it->second = std::make_shared<Tape::PassiveDiscountCurve_<AAD::Number_>>(*curve);
                return it->second;
            }

            CurveLogDfAdjoint_* LogDfAdjointFor(const DiscountCurve_* curve, const NodeSensitivityPreparation_& prep) {
                auto [it, inserted] = logDfAdjoints_.try_emplace(curve, curve, &prep);
                return &it->second;
            }

            const Vector_<String_>& DependencyKeysFor(const RateTradeDefinition_& trade) {
                const auto found = dependencyKeys_.find(&trade);
                if (found != dependencyKeys_.end())
                    return found->second;
                return dependencyKeys_.emplace(&trade, AadDependencyKeys(trade)).first->second;
            }

            const RatePricingMarket_& market_;
            std::map<String_, ComponentGate_> gates_;
            std::map<const DiscountCurve_*, NodeSensitivityPreparation_> prepared_;
            std::set<const DiscountCurve_*> preparationFailures_;
            std::map<const RateTradeDefinition_*, RatePricingTradeResult_> passivePrices_;
            // Keep the existing passive-result layout for single-period portfolios.
            // Only trades that use coupon legs own an entry in this separate cache.
            std::map<const RateTradeDefinition_*, RequestCashflows_> cashflows_;
            const PreparedCashflowMap_* preparedCashflows_ = nullptr;
            std::map<const RateTradeDefinition_*, Vector_<String_>> dependencyKeys_;
            // Joint and standalone coordinates require different hoist preparation.
            std::array<std::map<const RateTradeDefinition_*, XccyNodeSensitivityHoist_>, 2> xccyHoists_;
            std::map<const RateTradeDefinition_*, JointCurveClosure_> jointClosures_;
            std::map<const DiscountCurve_*, NodeSensitivityPreparation_> jointPrepared_;
            std::set<const DiscountCurve_*> jointPreparationFailures_;
            std::map<const DiscountCurve_*, std::shared_ptr<Tape::DiscountCurve_<AAD::Number_>>> passiveAadCurves_;
            std::map<const DiscountCurve_*, CurveLogDfAdjoint_> logDfAdjoints_;
            std::vector<DfQueryRecord_> proxyQueries_;
            std::vector<DfAdjointWeight_> proxyWeights_;
        };
        // #lizard forgives -- one plan builder keeps family-specific cashflow admission atomic.
        RateCashflowPlan_
        BuildRateCashflowPlanPrepared(const RateTradeDefinition_& trade, const DateTime_& valuationTime, RequestCashflows_* cashflows) {
            ValidateTermMatch(trade);
            ValidateRateTradeDates(trade, valuationTime);
            RateCashflowPlan_ result;
            result.trade_ = trade;
            AppendDependencyKeys(trade.terms_, &result.dependencyComponentKeys_);
            std::visit(
                [&](const auto& terms) {
                    using terms_t = std::decay_t<decltype(terms)>;
                    if constexpr (std::is_same_v<terms_t, DepositTradeTerms_>) {
                        // No fixing requests: the single accrual span is pure discounting.
                    } else if constexpr (std::is_same_v<terms_t, FraTradeTerms_>) {
                        const auto period = SinglePeriod(trade, terms.index_);
                        const Date_ payment = terms.settleAtStart_ ? period.accrualStart_ : period.accrualEnd_;
                        const DateTime_ fixingTime = FixingTime(period.accrualStart_, terms.index_, terms.fixingIdentity_);
                        if (payment >= valuationTime.Date() && fixingTime < valuationTime)
                            AddUnique({terms.fixingIdentity_.indexName_, fixingTime}, &result.requiredHistoricalFixings_);
                    } else if constexpr (std::is_same_v<terms_t, FutureTradeTerms_>) {
                        const auto period = SinglePeriod(trade, terms.index_);
                        const DateTime_ fixingTime = FixingTime(period.accrualStart_, terms.index_, terms.fixingIdentity_);
                        if (trade.maturityDate_ >= valuationTime.Date() && fixingTime < valuationTime)
                            AddUnique({terms.fixingIdentity_.indexName_, fixingTime}, &result.requiredHistoricalFixings_);
                    } else if constexpr (std::is_same_v<terms_t, OisTradeTerms_> || std::is_same_v<terms_t, IrsTradeTerms_>) {
                        AddFloatingPlan(trade, valuationTime, terms.value_.floatLeg_, terms.value_.floatIndex_, terms.value_.fixingIdentity_,
                                        std::is_same_v<terms_t, OisTradeTerms_>, &result, cashflows);
                    } else if constexpr (std::is_same_v<terms_t, BasisTradeTerms_>) {
                        AddFloatingPlan(trade, valuationTime, terms.spreadLeg_, terms.spreadIndex_, terms.spreadFixingIdentity_, false, &result,
                                        cashflows);
                        AddFloatingPlan(trade, valuationTime, terms.referenceLeg_, terms.referenceIndex_, terms.referenceFixingIdentity_, false,
                                        &result, cashflows);
                    } else if constexpr (std::is_same_v<terms_t, XccyTradeTerms_>) {
                        const auto plan = BuildXccyCashflowPlan(trade.startDate_, trade.maturityDate_, terms.config_);
                        result.requiredHistoricalFixings_ = RequiredHistoricalFixings(plan, valuationTime);
                    }
                },
                trade.terms_);
            return result;
        }

        RateCashflowPlan_
        BuildRateCashflowPlanPrepared(const RateTradeDefinition_& trade, const RatePricingMarket_& market, RequestCashflows_* cashflows) {
            RateCashflowPlan_ result = BuildRateCashflowPlanPrepared(trade, market.valuationTime_, cashflows);
            if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_)) {
                const auto consumed = ResolveXccyConsumedCurves(*terms, market);
                for (const auto& key : DependencyKeysForConsumedCurves(consumed.curves_, market))
                    AddUnique(key, &result.dependencyComponentKeys_);
            }
            return result;
        }

        RatePricingTradeResult_
        PriceRateTradePrepared(const RateTradeDefinition_& trade, const RatePricingMarket_& market, RequestCashflows_* cashflows) {
            RatePricingTradeResult_ result;
            result.instrumentId_ = trade.instrumentId_;
            result.instrumentType_ = trade.instrumentType_;
            result.currency_ = market.resultCurrency_;
            try {
                const auto plan = BuildRateCashflowPlanPrepared(trade, market, cashflows);
                result.requiredHistoricalFixings_ = plan.requiredHistoricalFixings_;
                result.dependencyComponentKeys_ = plan.dependencyComponentKeys_;
                result.pv_ = Price(trade, market, &result, cashflows);
                REQUIRE(std::isfinite(result.pv_), "Rate trade PV must be finite");
                result.succeeded_ = true;
            } catch (const std::exception& exc) {
                result.error_ = exc.what();
            }
            return result;
        }
    } // namespace

    struct PreparedRateTrades_::Data_ {
        Vector_<RateTradeDefinition_> trades_;
        PreparedCashflowMap_ cashflows_;

        explicit Data_(Vector_<RateTradeDefinition_> trades) : trades_(std::move(trades)) {
            for (const auto& trade : trades_)
                if (UsesCouponLegs(trade) && TermsMatchFamily(trade) && trade.tradeDate_.IsValid() && trade.startDate_.IsValid() &&
                    trade.maturityDate_.IsValid() && trade.startDate_ < trade.maturityDate_)
                    cashflows_.try_emplace(&trade, trade);
        }
    };

    PreparedRateTrades_::PreparedRateTrades_(Vector_<RateTradeDefinition_> trades) : data_(std::make_shared<Data_>(std::move(trades))) {}

    int PreparedRateTrades_::Size() const { return data_ ? static_cast<int>(data_->trades_.size()) : 0; }

    Vector_<RatePricingTradeResult_> PreparedRateTrades_::Price(const RatePricingMarket_& market) const {
        Vector_<RatePricingTradeResult_> result;
        if (!data_)
            return result;
        result.reserve(data_->trades_.size());
        for (const auto& trade : data_->trades_) {
            const auto prepared = data_->cashflows_.find(&trade);
            RequestCashflows_ cashflows(prepared == data_->cashflows_.end() ? nullptr : &prepared->second);
            result.push_back(PriceRateTradePrepared(trade, market, &cashflows));
        }
        return result;
    }

    RateCashflowPlan_ BuildRateCashflowPlan(const RateTradeDefinition_& trade, const DateTime_& valuationTime) {
        RequestCashflows_ cashflows;
        return BuildRateCashflowPlanPrepared(trade, valuationTime, &cashflows);
    }

    RateCashflowPlan_ BuildRateCashflowPlan(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
        RequestCashflows_ cashflows;
        return BuildRateCashflowPlanPrepared(trade, market, &cashflows);
    }

    namespace {
        using RateStructuralRecord_ = RateStructuralJacobianInternal::Canonical_;

        bool IsXccyRow(const RateTradeDefinition_& trade) { return std::holds_alternative<XccyTradeTerms_>(trade.terms_); }

        // Resolve a staged market once, before checking registration, capturing aliases or selecting active parameters.
        std::optional<RatePricingMarket_> FrozenJacobianMarket(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market) {
            std::optional<RatePricingMarket_> result;
            if (!market.xccyMarket_ || std::none_of(trades.begin(), trades.end(), IsXccyRow))
                return result;
            for (const auto& [key, handle] : market.curveComponents_) {
                if (!handle)
                    continue;
                const auto* resolved = XccyCalibrationInternal::ResolveComponent(*market.xccyMarket_, handle.get());
                if (resolved != handle.get()) {
                    if (!result)
                        result = market;
                    result->curveComponents_.at(key) = Handle_<DiscountCurve_>(std::shared_ptr<const DiscountCurve_>(market.xccyMarket_, resolved));
                }
            }
            return result;
        }

        // Only mixed portfolios with remapped handles need two component tables.
        struct RateJacobianMarkets_ {
            const RatePricingMarket_& original_;
            const std::optional<RatePricingMarket_> frozen_;
            const bool split_;

            RateJacobianMarkets_(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market)
                : original_(market), frozen_(FrozenJacobianMarket(trades, market)),
                  split_(frozen_ && !std::all_of(trades.begin(), trades.end(), IsXccyRow)) {}

            const RatePricingMarket_& Primary() const { return frozen_ && !split_ ? *frozen_ : original_; }
            const RatePricingMarket_& For(const RateTradeDefinition_& trade) const { return frozen_ && IsXccyRow(trade) ? *frozen_ : original_; }
            bool SeparateXccy(const RateTradeDefinition_& trade) const { return split_ && IsXccyRow(trade); }
        };

        struct RateStructuralCapture_ {
            std::map<const DiscountCurve_*, CurveParameterState_> states_;
            std::map<const DiscountCurve_*, size_t> ordinals_;
            RateStructuralJacobianInternal::Canonical_ record_;

            explicit RateStructuralCapture_(std::string* bytes) : record_(bytes) {}

            const CurveParameterState_& State(const DiscountCurve_* curve, const Date_& valuationDate) {
                if (!states_.count(curve))
                    states_.emplace(curve, InspectCurveParameters(*curve, valuationDate));
                return states_.at(curve);
            }

            const CurveParameterState_* RepresentedState(const DiscountCurve_* curve, const Date_& valuationDate) {
                try {
                    return &State(curve, valuationDate);
                } catch (const Exception_&) {
                    return nullptr;
                }
            }
        };

        bool
        RateStructuralParametersRepresented(const JointCurveClosure_& closure, const RatePricingMarket_& market, RateStructuralCapture_* capture) {
            return std::all_of(closure.bases_.begin(), closure.bases_.end(),
                               [&](const auto& entry) { return capture->RepresentedState(entry.first, market.valuationTime_.Date()) != nullptr; });
        }

        Vector_<const DiscountCurve_*> RegisterRateStructuralGraph(const JointCurveClosure_& closure, RateStructuralCapture_* capture) {
            Vector_<const DiscountCurve_*> added;
            for (const auto* root : closure.roots_)
                for (const auto* curve = root; curve && !capture->ordinals_.count(curve); curve = closure.bases_.at(curve)) {
                    capture->ordinals_.emplace(curve, capture->ordinals_.size());
                    added.push_back(curve);
                }
            return added;
        }

        void AppendRateStructuralAliases(const DiscountCurve_* curve, const RatePricingMarket_& market, RateStructuralRecord_* record) {
            Vector_<String_> aliases;
            for (const auto& entry : market.curveComponents_)
                if (entry.second.get() == curve)
                    aliases.push_back(entry.first);
            record->Add(aliases.size());
            for (const auto& alias : aliases)
                record->Add(alias);
        }

        void AppendRateStructuralGraph(const JointCurveClosure_& closure, const RatePricingMarket_& market, RateStructuralCapture_* capture) {
            const auto added = RegisterRateStructuralGraph(closure, capture);
            capture->record_.Add(closure.roots_.size());
            for (const auto* root : closure.roots_)
                capture->record_.Add(capture->ordinals_.at(root));
            capture->record_.Add(added.size());
            for (const auto* curve : added) {
                const auto* base = closure.bases_.at(curve);
                capture->record_.Fields(capture->ordinals_.at(curve), base != nullptr);
                if (base)
                    capture->record_.Add(capture->ordinals_.at(base));
                RateStructuralJacobianInternal::AppendCurveDefinition(capture->State(curve, market.valuationTime_.Date()), &capture->record_);
                AppendRateStructuralAliases(curve, market, &capture->record_);
            }
        }

        Vector_<const DiscountCurve_*> RateStructuralInputCurves(const RatePricingMarket_& market,
                                                                 const Vector_<RateCurveParameterCoordinate_>& axis,
                                                                 RateStructuralJacobianDescriptor_::Data_* data,
                                                                 RateStructuralCapture_* capture) {
            Vector_<const DiscountCurve_*> result;
            std::set<std::pair<const DiscountCurve_*, size_t>> distinct;
            for (const auto& coordinate : axis) {
                const auto found = market.curveComponents_.find(coordinate.componentKey_);
                REQUIRE(found != market.curveComponents_.end() && found->second,
                        "RateStructuralJacobian: input component is unavailable: " + coordinate.componentKey_);
                const auto* curve = found->second.get();
                REQUIRE(distinct.emplace(curve, coordinate.parameterOrdinal_).second,
                        "RateStructuralJacobian: duplicate physical input coordinate: " + coordinate.componentKey_);
                if (!IsExactJointCurve(*curve)) {
                    data->reason_ = "RATE_STRUCTURAL_UNSUPPORTED_INPUT_CURVE";
                    continue;
                }
                const auto* state = capture->RepresentedState(curve, market.valuationTime_.Date());
                if (!state) {
                    data->reason_ = "RATE_STRUCTURAL_UNREPRESENTABLE_CURVE_PARAMETERS";
                    continue;
                }
                REQUIRE(coordinate.parameterOrdinal_ < static_cast<size_t>(state->expectedParameterCount_),
                        "RateStructuralJacobian: input parameter ordinal is outside component: " + coordinate.componentKey_);
                result.push_back(curve);
                capture->record_.Fields(coordinate.componentKey_, coordinate.parameterOrdinal_);
            }
            if (!data->reason_.empty())
                return {};
            const auto closure = BuildJointCurveClosure(result);
            if (!closure.complete_) {
                data->reason_ = "RATE_STRUCTURAL_INCOMPLETE_INPUT_GRAPH";
                return {};
            }
            if (!RateStructuralParametersRepresented(closure, market, capture)) {
                data->reason_ = "RATE_STRUCTURAL_UNREPRESENTABLE_CURVE_PARAMETERS";
                return {};
            }
            AppendRateStructuralGraph(closure, market, capture);
            return result;
        }

        std::optional<Vector_<const DiscountCurve_*>> RateStructuralRoots(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
            if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_)) {
                const auto consumed = ResolveXccyConsumedCurves(*terms, market);
                if (!consumed.resolved_)
                    return {};
                return consumed.curves_;
            }
            Vector_<const DiscountCurve_*> roots;
            for (const auto& key : AadDependencyKeys(trade)) {
                const auto found = market.curveComponents_.find(key);
                roots.push_back(found == market.curveComponents_.end() ? nullptr : found->second.get());
            }
            return roots;
        }

        bool RateStructuralRootsRegistered(const Vector_<const DiscountCurve_*>& roots, const RatePricingMarket_& market) {
            return std::all_of(roots.begin(), roots.end(), [&](const auto* root) {
                return std::any_of(market.curveComponents_.begin(), market.curveComponents_.end(),
                                   [&](const auto& entry) { return entry.second.get() == root; });
            });
        }

        void AppendRateStructuralPeriod(const SchedulePeriod_& period, RateStructuralRecord_* record) {
            record->Fields(period.unadjustedStart_, period.unadjustedEnd_, period.accrualStart_, period.accrualEnd_, period.fixingDate_,
                           period.paymentDate_, period.isStub_);
        }

        void AppendRateStructuralCoupon(const CouponPeriod_& period, RateStructuralRecord_* record) {
            AppendRateStructuralPeriod(period.schedule_, record);
            const auto& accrual = period.accrual_;
            record->Fields(accrual.startDate_, accrual.endDate_, accrual.notional_, accrual.couponBasis_.String(), accrual.dcf_, accrual.isStub_);
        }

        void AppendRateStructuralObservation(const String_& name,
                                             const DateTime_& time,
                                             const DateTime_& valuation,
                                             const MarketFixingSnapshot_* fixings,
                                             RateStructuralRecord_* record) {
            record->Fields(name, time, time < valuation, time == valuation);
            const auto value = time <= valuation && fixings ? fixings->Find(name, time) : std::optional<double>();
            record->Add(value.has_value());
            if (value)
                record->Add(*value);
        }

        struct RateStructuralGeometry_ {
            const RateTradeDefinition_& trade_;
            const RatePricingMarket_& market_;
            RequestCashflows_* cashflows_;
            RateStructuralCapture_* capture_;

            void FixedLeg(const RateLegConvention_& leg) const {
                const auto& periods = cashflows_->Leg(trade_, leg, 0, Holidays::None());
                capture_->record_.Add(periods.size());
                for (const auto& period : periods)
                    AppendRateStructuralCoupon(period, &capture_->record_);
            }

            void
            FloatingLeg(const RateLegConvention_& leg, const RateIndexConvention_& index, const FixingIdentity_& identity, bool overnight) const {
                const auto& periods = cashflows_->Leg(trade_, leg, index.fixingLag_, index.fixingHolidays_);
                capture_->record_.Add(periods.size());
                for (const auto& period : periods) {
                    AppendRateStructuralCoupon(period, &capture_->record_);
                    if (overnight) {
                        OvernightInternal::ForEach(period.schedule_.accrualStart_, period.schedule_.accrualEnd_, index, [&](const auto& row) {
                            capture_->record_.Fields(true, row.start_, row.end_, row.rateEnd_, index.dayBasis_(row.start_, row.end_, nullptr),
                                                     index.dayBasis_(row.rateStart_, row.rateEnd_, nullptr));
                            Observation(identity.indexName_, FixingDateTime(row.rateStart_, identity));
                        });
                        capture_->record_.Add(false);
                    } else {
                        capture_->record_.Add(size_t{1});
                        Observation(identity.indexName_, FixingDateTime(period.schedule_.fixingDate_, identity));
                        capture_->record_.Add(
                            index.dayBasis_(period.schedule_.accrualStart_, period.schedule_.accrualEnd_, period.schedule_.dayCountContext_.get()));
                    }
                }
            }

            void Observation(const String_& name, const DateTime_& time) const {
                AppendRateStructuralObservation(name, time, market_.valuationTime_, market_.fixings_.get(), &capture_->record_);
            }

            SchedulePeriod_ Single(const RateIndexConvention_& index, const FixingIdentity_& identity) const {
                const auto period = SinglePeriod(trade_, index);
                AppendRateStructuralPeriod(period, &capture_->record_);
                capture_->record_.Add(index.dayBasis_(period.accrualStart_, period.accrualEnd_, period.dayCountContext_.get()));
                Observation(identity.indexName_, FixingTime(period.accrualStart_, index, identity));
                return period;
            }
        };

        void AppendRateStructuralGeometry(const DepositTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            geometry.capture_->record_.Add(terms.index_.dayBasis_(geometry.trade_.startDate_, geometry.trade_.maturityDate_, nullptr));
        }

        void AppendRateStructuralGeometry(const FraTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            const auto period = geometry.Single(terms.index_, terms.fixingIdentity_);
            geometry.capture_->record_.Add(terms.settleAtStart_ ? period.accrualStart_ : period.accrualEnd_);
        }

        void AppendRateStructuralGeometry(const FutureTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            geometry.Single(terms.index_, terms.fixingIdentity_);
        }

        void AppendRateStructuralGeometry(const OisTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            geometry.FixedLeg(terms.value_.fixedLeg_);
            geometry.FloatingLeg(terms.value_.floatLeg_, terms.value_.floatIndex_, terms.value_.fixingIdentity_, true);
        }

        void AppendRateStructuralGeometry(const IrsTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            geometry.FixedLeg(terms.value_.fixedLeg_);
            geometry.FloatingLeg(terms.value_.floatLeg_, terms.value_.floatIndex_, terms.value_.fixingIdentity_, false);
        }

        void AppendRateStructuralGeometry(const BasisTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            geometry.FloatingLeg(terms.spreadLeg_, terms.spreadIndex_, terms.spreadFixingIdentity_, false);
            geometry.FloatingLeg(terms.referenceLeg_, terms.referenceIndex_, terms.referenceFixingIdentity_, false);
        }

        void AppendRateStructuralXccyPeriods(const Vector_<XccyCouponPeriod_>& periods,
                                             const DateTime_& valuation,
                                             const MarketFixingSnapshot_& fixings,
                                             RateStructuralRecord_* record) {
            record->Add(periods.size());
            for (const auto& period : periods) {
                AppendRateStructuralPeriod(period.schedule_, record);
                const auto& accrual = period.accrual_;
                record->Fields(accrual.startDate_, accrual.endDate_, accrual.notional_, accrual.couponBasis_.String(), accrual.dcf_, accrual.isStub_);
                AppendRateStructuralObservation(period.rateIndexName_, period.rateFixingTime_, valuation, &fixings, record);
            }
        }

        void AppendRateStructuralXccyRoutes(const XccyTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            const auto& native = *geometry.market_.xccyMarket_;
            const auto domestic = JointBlock(native.DomesticBlock());
            const auto foreign = JointBlock(native.ForeignBlock());
            const auto& convention = terms.config_.convention_;
            const Vector_<const DiscountCurve_*> routes = {&domestic.Discount(convention.domesticIndex_.collateral_),
                                                           &Tape::ForecastCurve(domestic, convention.domesticIndex_),
                                                           &foreign.Discount(convention.foreignIndex_.collateral_),
                                                           &Tape::ForecastCurve(foreign, convention.foreignIndex_), native.BasisCurve()};
            for (const auto* curve : routes) {
                geometry.capture_->record_.Add(curve != nullptr);
                if (curve)
                    geometry.capture_->record_.Add(geometry.capture_->ordinals_.at(curve));
            }
        }

        void AppendRateStructuralGeometry(const XccyTradeTerms_& terms, const RateStructuralGeometry_& geometry) {
            const auto& native = *geometry.market_.xccyMarket_;
            auto* record = &geometry.capture_->record_;
            record->Fields(native.ValuationTime(), native.DomesticCcy().String(), native.ForeignCcy().String(), native.CollateralCurrency().String());
            AppendRateStructuralXccyRoutes(terms, geometry);
            const auto plan = BuildXccyCashflowPlan(geometry.trade_.startDate_, geometry.trade_.maturityDate_, terms.config_);
            const auto& fixings = XccyFixings(geometry.market_, native);
            AppendRateStructuralXccyPeriods(plan.domesticPeriods_, geometry.market_.valuationTime_, fixings, record);
            AppendRateStructuralXccyPeriods(plan.foreignPeriods_, geometry.market_.valuationTime_, fixings, record);
            record->Add(plan.resets_.size());
            for (const auto& reset : plan.resets_) {
                record->Fields(reset.effectiveDate_, reset.domesticPeriodIndex_);
                AppendRateStructuralObservation(FxIndexName(terms.config_.pair_), reset.fxFixingTime_, geometry.market_.valuationTime_, &fixings,
                                                record);
                AppendRateStructuralObservation(FxIndexName(terms.config_.pair_.Reversed()), reset.fxFixingTime_, geometry.market_.valuationTime_,
                                                &fixings, record);
            }
        }

        bool CaptureRateStructuralRow(const RateTradeDefinition_& trade,
                                      const RatePricingMarket_& market,
                                      const Vector_<const DiscountCurve_*>& inputs,
                                      size_t row,
                                      RateStructuralJacobianDescriptor_::Data_* data,
                                      RateStructuralCapture_* capture) {
            RequestCashflows_ cashflows;
            BuildRateCashflowPlanPrepared(trade, market, &cashflows);
            const auto roots = RateStructuralRoots(trade, market);
            if (!roots) {
                data->reason_ = "RATE_STRUCTURAL_UNRESOLVED_ROUTE";
                return false;
            }
            if (std::holds_alternative<XccyTradeTerms_>(trade.terms_) && !RateStructuralRootsRegistered(*roots, market)) {
                data->reason_ = "RATE_STRUCTURAL_UNREGISTERED_CONSUMED_CURVE";
                return false;
            }
            const auto closure = BuildJointCurveClosure(*roots);
            if (!closure.complete_) {
                data->reason_ = "RATE_STRUCTURAL_INCOMPLETE_CURVE_GRAPH";
                return false;
            }
            if (!RateStructuralParametersRepresented(closure, market, capture)) {
                data->reason_ = "RATE_STRUCTURAL_UNREPRESENTABLE_CURVE_PARAMETERS";
                return false;
            }
            for (size_t column = 0; column < inputs.size(); ++column)
                if (closure.bases_.count(inputs[column]))
                    data->supports_[row].push_back(column);
            RateStructuralJacobianInternal::AppendTrade(trade, &capture->record_);
            AppendRateStructuralGraph(closure, market, capture);
            const RateStructuralGeometry_ geometry{trade, market, &cashflows, capture};
            std::visit([&](const auto& terms) { AppendRateStructuralGeometry(terms, geometry); }, trade.terms_);
            return true;
        }
    } // namespace

    RateStructuralJacobianDescriptor_ CaptureRateStructuralJacobian(const Vector_<RateTradeDefinition_>& trades,
                                                                    const RatePricingMarket_& market,
                                                                    const Vector_<RateCurveParameterCoordinate_>& inputAxis) {
        REQUIRE(inputAxis.size() <= static_cast<size_t>(std::numeric_limits<int>::max()) &&
                    trades.size() <= static_cast<size_t>(std::numeric_limits<int>::max()),
                "RateStructuralJacobian: axis counts must fit Matrix dimensions");
        REQUIRE(market.valuationTime_.IsValid(), "RateStructuralJacobian: valuation time must be valid");
        auto data = std::make_shared<RateStructuralJacobianDescriptor_::Data_>();
        data->inputs_ = inputAxis.size();
        data->inputAxis_ = inputAxis;
        data->outputAxis_.reserve(trades.size());
        for (const auto& trade : trades)
            data->outputAxis_.push_back(trade.instrumentId_);
        data->supports_.Resize(trades.size());
        RateStructuralCapture_ capture(&data->canonical_);
        capture.record_.Fields(size_t{1}, market.valuationTime_, market.resultCurrency_.String(), inputAxis.size(), trades.size());
        const RateJacobianMarkets_ markets(trades, market);
        const auto inputs = RateStructuralInputCurves(markets.Primary(), inputAxis, data.get(), &capture);
        Vector_<const DiscountCurve_*> frozenInputs;
        if (markets.split_)
            frozenInputs = RateStructuralInputCurves(*markets.frozen_, inputAxis, data.get(), &capture);
        if (!data->reason_.empty())
            return RateStructuralJacobianDescriptor_(std::move(data));
        for (size_t row = 0; row < trades.size(); ++row) {
            const auto& selected = markets.SeparateXccy(trades[row]) ? frozenInputs : inputs;
            if (!CaptureRateStructuralRow(trades[row], markets.For(trades[row]), selected, row, data.get(), &capture))
                break;
        }
        return RateStructuralJacobianDescriptor_(std::move(data));
    }

    namespace {
        struct RateJacobianPreparation_ {
            Vector_<> inputValues_;
            std::map<const DiscountCurve_*, CurveParameterState_> curves_;
            std::map<const DiscountCurve_*, Vector_<std::pair<size_t, size_t>>> selected_;
        };

        void AddRateJacobianCurve(const DiscountCurve_* curve, const RatePricingMarket_& market, RateJacobianPreparation_* preparation) {
            if (preparation->curves_.count(curve))
                return;
            REQUIRE(curve && IsExactJointCurve(*curve), "RateJacobian: active curve representation is unsupported");
            auto state = InspectCurveParameters(*curve, market.valuationTime_.Date());
            REQUIRE(std::all_of(state.passiveParameters_.begin(), state.passiveParameters_.end(), [](double x) { return std::isfinite(x); }),
                    "RateJacobian: curve parameters must be finite: " + curve->Name());
            preparation->curves_.emplace(curve, std::move(state));
        }

        Vector_<const DiscountCurve_*> SelectRateJacobianInputs(const RatePricingMarket_& market,
                                                                const Vector_<RateCurveParameterCoordinate_>& axis,
                                                                RateJacobianPreparation_* result) {
            Vector_<const DiscountCurve_*> roots;
            std::set<std::pair<const DiscountCurve_*, size_t>> distinct;
            for (size_t column = 0; column < axis.size(); ++column) {
                const auto& coordinate = axis[column];
                const auto found = market.curveComponents_.find(coordinate.componentKey_);
                REQUIRE(found != market.curveComponents_.end() && found->second,
                        "RateJacobian: input component is unavailable: " + coordinate.componentKey_);
                const auto* curve = found->second.get();
                REQUIRE(distinct.emplace(curve, coordinate.parameterOrdinal_).second,
                        "RateJacobian: duplicate physical input coordinate: " + coordinate.componentKey_);
                AddRateJacobianCurve(curve, market, result);
                const auto& state = result->curves_.at(curve);
                REQUIRE(coordinate.parameterOrdinal_ < static_cast<size_t>(state.expectedParameterCount_),
                        "RateJacobian: input parameter ordinal is outside component: " + coordinate.componentKey_);
                result->inputValues_.push_back(state.passiveParameters_[coordinate.parameterOrdinal_]);
                result->selected_[curve].emplace_back(coordinate.parameterOrdinal_, column);
                AddUniqueCurve(curve, &roots);
            }
            return roots;
        }

        RateJacobianPreparation_ PrepareRateJacobian(const Vector_<RateTradeDefinition_>& trades,
                                                     const RatePricingMarket_& market,
                                                     const Vector_<RateCurveParameterCoordinate_>& axis,
                                                     const String_& operation = "RateJacobian",
                                                     const RateJacobianMarkets_* routes = nullptr) {
            RateJacobianPreparation_ result;
            auto roots = SelectRateJacobianInputs(market, axis, &result);
            for (size_t row = 0; row < trades.size(); ++row) {
                const auto& trade = trades[row];
                if (routes && &routes->For(trade) != &market)
                    continue;
                const auto context = [&] {
                    if (operation == "RateJacobian")
                        return trade.instrumentId_;
                    return String_("trade[" + String_(std::to_string(row)) + "] " + trade.instrumentId_);
                };
                REQUIRE(TermsMatchFamily(trade), operation + ": instrument family and terms disagree: " + context());
                const auto consumed = RateStructuralRoots(trade, market);
                REQUIRE(consumed && RateStructuralRootsRegistered(*consumed, market),
                        operation + ": consumed curve routing is unavailable: " + context());
                for (const auto* curve : *consumed)
                    AddUniqueCurve(curve, &roots);
            }
            const auto closure = BuildJointCurveClosure(roots);
            REQUIRE(closure.complete_, "RateJacobian: active curve graph is incomplete or cyclic");
            for (const auto& [curve, base] : closure.bases_)
                AddRateJacobianCurve(curve, market, &result);
            return result;
        }

        void BuildRateJacobianActiveCurve(const DiscountCurve_* curve,
                                          const RateJacobianPreparation_& preparation,
                                          const Vector_<AAD::Number_>& inputs,
                                          ActiveCurveMap_* active) {
            if (active->count(curve))
                return;
            const auto& state = preparation.curves_.at(curve);
            auto parameters = ConstantActiveParameters(state.passiveParameters_);
            const auto selected = preparation.selected_.find(curve);
            if (selected != preparation.selected_.end())
                for (const auto& [ordinal, column] : selected->second)
                    parameters[ordinal] = inputs[column];
            if (const auto* base = state.passiveBase_.get()) {
                BuildRateJacobianActiveCurve(base, preparation, inputs, active);
                const Handle_<Tape::DiscountCurve_<AAD::Number_>> activeBase(active->at(base));
                active->emplace(curve,
                                BuildDiscountCurveT<AAD::Number_, Tape::DiscountCurve_<AAD::Number_>>(state.definition_, parameters, activeBase));
            } else {
                active->emplace(curve, BuildDiscountCurveT<AAD::Number_>(state.definition_, parameters, state.passiveBase_));
            }
        }

        Vector_<AAD::Number_> RegisterRateJacobianInputs(AAD::RecordingScope_* recording, const Vector_<>& values) {
            Vector_<AAD::Number_> inputs(values.size());
            for (size_t column = 0; column < values.size(); ++column)
                recording->RegisterInput(inputs[column], values[column]);
            return inputs;
        }

        ActiveCurveMap_ RateJacobianActiveCurves(const RateJacobianPreparation_& preparation, const Vector_<AAD::Number_>& inputs) {
            ActiveCurveMap_ active;
            for (const auto& [curve, state] : preparation.curves_)
                BuildRateJacobianActiveCurve(curve, preparation, inputs, &active);
            return active;
        }

        // In a mixed portfolio each input moves both routes by the same increment from their own pricing points.
        Vector_<AAD::Number_> FrozenJacobianInputs(const Vector_<AAD::Number_>& inputs, const Vector_<>& live, const Vector_<>& frozen) {
            auto shifted = inputs;
            for (size_t i = 0; i < inputs.size(); ++i)
                if (live[i] != frozen[i])
                    shifted[i] = (inputs[i] - live[i]) + frozen[i];
            return shifted;
        }

        Vector_<RatePricingTradeResult_> ValidateRateJacobianPrices(const Vector_<RateTradeDefinition_>& trades,
                                                                    const RatePricingMarket_& market,
                                                                    Vector_<RequestCashflows_>* cashflows) {
            Vector_<RatePricingTradeResult_> prices;
            prices.reserve(trades.size());
            for (size_t row = 0; row < trades.size(); ++row) {
                auto price = PriceRateTradePrepared(trades[row], market, &(*cashflows)[row]);
                REQUIRE(price.succeeded_,
                        "RateJacobian: trade[" + String_(std::to_string(row)) + "] " + trades[row].instrumentId_ + ": " + price.error_);
                price.currency_ = ActualPvCurrency(trades[row]);
                prices.push_back(std::move(price));
            }
            return prices;
        }

        AAD::Number_ PriceRateJacobianOutput(const RateTradeDefinition_& trade,
                                             const RatePricingMarket_& market,
                                             const ActiveCurveMap_& active,
                                             RequestCashflows_* cashflows) {
            if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_)) {
                XccyNodeSensitivityHoist_ hoist;
                hoist.expired_ = trade.maturityDate_ < market.valuationTime_.Date();
                hoist.plan_ = BuildXccyCashflowPlan(trade.startDate_, trade.maturityDate_, terms->config_);
                return PriceJointActive(trade, market, active, &hoist, nullptr);
            }
            return PriceJointActive(trade, market, active, nullptr, cashflows);
        }

        AAD::StructuralJacobianPlan_ DenseRateJacobianPlan(size_t inputs, size_t outputs, const RateJacobianExecutionSettings_& settings) {
            try {
                return AAD::PlanDenseJacobian(inputs, outputs, {settings.numericPayloadBudgetBytes_});
            } catch (const Exception_& error) {
                THROW(String_("RateJacobian: ") + String_(error.what()));
            }
        }

        void ValidateRateJacobianSettings(const AAD::StructuralJacobianPlan_& numeric, const RateJacobianExecutionSettings_& settings) {
            REQUIRE(settings.vectorAdjoints_ || settings.adjointWidth_ == 1, "RateJacobian: scalar adjoint width must be one");
            REQUIRE(settings.adjointWidth_ > 0 && settings.adjointWidth_ <= AAD::ADJ_SIZE, "RateJacobian: adjoint width is outside native range");
            REQUIRE(!settings.numericPayloadBudgetBytes_ || numeric.NumericPayloadBytes() <= *settings.numericPayloadBudgetBytes_,
                    "RateJacobian: numeric payload exceeds numericPayloadBudgetBytes");
        }

        RateTradeParameterJacobianResult_ RunRateJacobian(const Vector_<RateTradeDefinition_>& trades,
                                                          const RatePricingMarket_& market,
                                                          const Vector_<RateCurveParameterCoordinate_>& axis,
                                                          const AAD::StructuralJacobianPlan_& numeric,
                                                          const RateJacobianExecutionSettings_& settings) {
            ValidateRateJacobianSettings(numeric, settings);
            const auto mode = AAD::SetNumResultsForAAD(settings.vectorAdjoints_, settings.adjointWidth_);
            const RateJacobianMarkets_ markets(trades, market);
            const auto preparation = PrepareRateJacobian(trades, markets.Primary(), axis, "RateJacobian", &markets);
            std::optional<RateJacobianPreparation_> frozen;
            if (markets.split_)
                frozen = PrepareRateJacobian(trades, *markets.frozen_, axis, "RateJacobian", &markets);
            Vector_<RequestCashflows_> cashflows(trades.size());
            RateTradeParameterJacobianResult_ result;
            result.prices_ = ValidateRateJacobianPrices(trades, market, &cashflows);
            result.inputAxis_ = axis;
            for (const auto& trade : trades)
                result.outputAxis_.push_back(trade.instrumentId_);
            AAD::RecordingScope_ recording;
            const auto inputs = RegisterRateJacobianInputs(&recording, preparation.inputValues_);
            recording.StartRecording();
            const auto bindings = AAD::BindStructuralJacobianInputs(&recording, inputs);
            const auto active = RateJacobianActiveCurves(preparation, inputs);
            ActiveCurveMap_ frozenActive;
            if (frozen)
                frozenActive = RateJacobianActiveCurves(*frozen, FrozenJacobianInputs(inputs, preparation.inputValues_, frozen->inputValues_));
            Vector_<AAD::Number_> outputs;
            outputs.reserve(trades.size());
            for (size_t row = 0; row < trades.size(); ++row) {
                const auto& curves = markets.SeparateXccy(trades[row]) ? frozenActive : active;
                outputs.push_back(PriceRateJacobianOutput(trades[row], market, curves, &cashflows[row]));
                result.prices_[row].pv_ = AAD::Value(outputs.back());
            }
            recording.FinishRecording();
            result.jacobian_ = AAD::ExecuteStructuralJacobian(&recording, bindings, numeric, inputs, outputs);
            for (int row = 0; row < result.jacobian_.Rows(); ++row)
                for (int column = 0; column < result.jacobian_.Cols(); ++column)
                    REQUIRE(std::isfinite(result.jacobian_(row, column)), "RateJacobian: returned derivative must be finite");
            result.reverseDirections_ = numeric.ColorCount();
            result.reverseSweeps_ = (numeric.ColorCount() + settings.adjointWidth_ - 1) / settings.adjointWidth_;
            return result;
        }
    } // namespace

    namespace {
        String_ RateObjectiveTradeContext(const RateTradeDefinition_& trade, size_t row) {
            return "RateTradeObjective: trade[" + String_(std::to_string(row)) + "] " + trade.instrumentId_ + ": ";
        }

        struct RateTradeObjectiveData_ {
            Vector_<RateTradeDefinition_> trades_;
            RatePricingMarket_ market_;
            RateJacobianPreparation_ preparation_;
            Vector_<PreparedCashflows_> cashflows_;
            std::map<size_t, XccyNodeSensitivityHoist_> xccy_;
            Vector_<> weights_;
            Ccy_ currency_;
            size_t inputs_ = 0;

            AAD::Number_ Evaluate(const Vector_<AAD::Number_>& inputs) const {
                REQUIRE(inputs.size() == inputs_, "RateTradeObjective: objective input count must match the captured axis and tail");
                const auto active = RateJacobianActiveCurves(preparation_, inputs);
                AAD::Number_ value(0.0);
                for (size_t row = 0; row < trades_.size(); ++row) {
                    try {
                        RequestCashflows_ cashflows(&cashflows_[row]);
                        const auto xccy = xccy_.find(row);
                        const auto price = PriceJointActive(trades_[row], market_, active, xccy == xccy_.end() ? nullptr : &xccy->second, &cashflows);
                        REQUIRE(std::isfinite(AAD::Value(price)), "trade PV must be finite");
                        value += weights_[row] * price;
                    } catch (const std::exception& error) {
                        THROW(RateObjectiveTradeContext(trades_[row], row) + String_(error.what()));
                    }
                }
                return value;
            }
        };

        Vector_<> RateObjectiveWeights(const Vector_<>& weights, size_t trades) {
            REQUIRE(weights.empty() || weights.size() == trades, "RateTradeObjective: weights must match trade count");
            REQUIRE(std::all_of(weights.begin(), weights.end(), [](double weight) { return std::isfinite(weight); }),
                    "RateTradeObjective: weights must be finite");
            return weights.empty() ? Vector_<>(trades, 1.0) : weights;
        }

        void ValidateRateObjectiveXccy(const RateTradeDefinition_& trade, const XccyTradeTerms_& terms, const RatePricingMarket_& market) {
            ValidateXccyPosition(terms);
            (void)ValidateXccyTradeMarket(terms, market);
            (void)CrossCurrencySwap_(trade.tradeDate_, trade.startDate_, trade.maturityDate_, terms.contractSpread_, terms.config_);
        }

        void PrepareRateObjectiveGeometry(RateTradeObjectiveData_* data) {
            data->cashflows_.reserve(data->trades_.size());
            for (size_t row = 0; row < data->trades_.size(); ++row) {
                const auto& trade = data->trades_[row];
                try {
                    data->cashflows_.emplace_back(trade);
                    if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_)) {
                        ValidateRateObjectiveXccy(trade, *terms, data->market_);
                        XccyNodeSensitivityHoist_ hoist;
                        hoist.expired_ = trade.maturityDate_ < data->market_.valuationTime_.Date();
                        hoist.plan_ = BuildXccyCashflowPlan(trade.startDate_, trade.maturityDate_, terms->config_);
                        data->xccy_.emplace(row, std::move(hoist));
                    }
                } catch (const std::exception& error) {
                    THROW(RateObjectiveTradeContext(trade, row) + String_(error.what()));
                }
            }
        }

        Handle_<MarketFixingSnapshot_> MergeRateObjectiveFixings(const Handle_<MarketFixingSnapshot_>& saved,
                                                                 const MarketFixingSnapshot_& supplement) {
            auto values = saved ? saved->Values() : MarketFixingSnapshot_::values_t{};
            for (const auto& [name, history] : supplement.Values())
                for (const auto& [time, value] : history) {
                    const auto [found, inserted] = values[name].emplace(time, value);
                    REQUIRE(inserted || found->second == value,
                            "RateTradeObjective: fixing conflicts with saved calibration observation: " + name + " at " + DateTime::ToString(time));
                }
            return Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_(values));
        }

        Vector_<FixingRequest_> MissingRateObjectiveFixings(const RateTradeObjectiveData_& data, const Handle_<MarketFixingSnapshot_>& saved) {
            Vector_<FixingRequest_> missing;
            for (size_t row = 0; row < data.trades_.size(); ++row) {
                try {
                    RequestCashflows_ scratch(&data.cashflows_[row]);
                    const auto plan = BuildRateCashflowPlanPrepared(data.trades_[row], data.market_, &scratch);
                    for (const auto& request : plan.requiredHistoricalFixings_)
                        if (!saved || !saved->Find(request.indexName_, request.fixingTime_))
                            AddUnique(request, &missing);
                } catch (const std::exception& error) {
                    THROW(RateObjectiveTradeContext(data.trades_[row], row) + String_(error.what()));
                }
            }
            return missing;
        }

        Handle_<MarketFixingSnapshot_> CaptureRateObjectiveFixings(const RateTradeObjectiveData_& data,
                                                                   const Handle_<MarketFixingSnapshot_>& supplied) {
            auto saved = data.market_.fixings_;
            if (!saved && data.market_.xccyMarket_)
                saved = data.market_.xccyMarket_->Fixings();
            const auto supplement = supplied ? supplied : SnapshotGlobalFixings(MissingRateObjectiveFixings(data, saved));
            return MergeRateObjectiveFixings(saved, *supplement);
        }

        void
        ValidateRateObjectiveCurveCurrency(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const Ccy_& currency, size_t row) {
            if (std::holds_alternative<XccyTradeTerms_>(trade.terms_))
                return;
            const auto roots = RateStructuralRoots(trade, market);
            REQUIRE(roots, "RateTradeObjective: consumed curve routing must be available");
            for (const auto* root : *roots)
                for (const auto* curve = root; curve; curve = RateCashflowPricingInternal::NodeSensitivityBase(*curve))
                    REQUIRE(curve->ccy_ == currency, "RateTradeObjective: trade[" + String_(std::to_string(row)) + "] " + trade.instrumentId_ +
                                                         ": consumed curve currency must match actual PV currency");
        }

        Ccy_ RateObjectiveCurrency(const RateTradeObjectiveData_& data) {
            Vector_<RequestCashflows_> cashflows;
            for (const auto& prepared : data.cashflows_)
                cashflows.emplace_back(&prepared);
            const auto prices = ValidateRateJacobianPrices(data.trades_, data.market_, &cashflows);
            const auto currency = prices.front().currency_;
            REQUIRE(currency.Switch() != Ccy_::Value_::_NOT_SET, "RateTradeObjective: actual PV currency must be specified");
            for (size_t row = 0; row < prices.size(); ++row) {
                REQUIRE(prices[row].currency_ == currency, "RateTradeObjective: trade[" + String_(std::to_string(row)) + "] " +
                                                               data.trades_[row].instrumentId_ + ": actual PV currencies must match");
                ValidateRateObjectiveCurveCurrency(data.trades_[row], data.market_, currency, row);
            }
            return currency;
        }
    } // namespace

    RateCashflowPricingInternal::RateTradeObjective_
    RateCashflowPricingInternal::NewRateTradeObjective(const Vector_<RateTradeDefinition_>& trades,
                                                       const RatePricingMarket_& market,
                                                       const Vector_<RateCurveParameterCoordinate_>& inputAxis,
                                                       const RateTradeObjectiveSettings_& settings) {
        AAD::RequireRecordingModeChangeAllowed();
        REQUIRE(!trades.empty(), "RateTradeObjective: portfolio must not be empty");
        REQUIRE(inputAxis.size() <= static_cast<size_t>(std::numeric_limits<int>::max()) &&
                    settings.trailingInputs_ <= static_cast<size_t>(std::numeric_limits<int>::max()) - inputAxis.size(),
                "RateTradeObjective: objective input count exceeds integer range");
        auto data = std::make_shared<RateTradeObjectiveData_>();
        data->trades_ = trades;
        data->market_ = market;
        if (market.xccyMarket_)
            data->market_.xccyMarket_ = std::make_shared<CrossCurrencyMarket_>(*market.xccyMarket_);
        data->weights_ = RateObjectiveWeights(settings.weights_, trades.size());
        data->inputs_ = inputAxis.size() + settings.trailingInputs_;
        data->preparation_ = PrepareRateJacobian(data->trades_, data->market_, inputAxis, "RateTradeObjective");
        PrepareRateObjectiveGeometry(data.get());
        data->market_.fixings_ = CaptureRateObjectiveFixings(*data, settings.fixings_);
        data->currency_ = RateObjectiveCurrency(*data);
        const std::shared_ptr<const RateTradeObjectiveData_> fixed = data;
        return {data->currency_, [fixed](AAD::RecordingScope_*, const Vector_<AAD::Number_>& inputs) { return fixed->Evaluate(inputs); }};
    }

    RateTradeParameterJacobianResult_ RateTradeParameterJacobian(const Vector_<RateTradeDefinition_>& trades,
                                                                 const RatePricingMarket_& market,
                                                                 const Vector_<RateCurveParameterCoordinate_>& inputAxis,
                                                                 const RateJacobianExecutionSettings_& settings) {
        const auto numeric = DenseRateJacobianPlan(inputAxis.size(), trades.size(), settings);
        return RunRateJacobian(trades, market, inputAxis, numeric, settings);
    }

    RateTradeParameterJacobianResult_ RateTradeParameterJacobian(const Vector_<RateTradeDefinition_>& trades,
                                                                 const RatePricingMarket_& market,
                                                                 const Vector_<RateCurveParameterCoordinate_>& inputAxis,
                                                                 const RateStructuralJacobianPlan_& cachedPlan,
                                                                 const RateJacobianExecutionSettings_& settings) {
        const auto current = CaptureRateStructuralJacobian(trades, market, inputAxis);
        if (!current.Available() || !SameRateStructuralJacobianStructure(cachedPlan.Descriptor(), current))
            return RateTradeParameterJacobian(trades, market, inputAxis, settings);
        return RunRateJacobian(trades, market, inputAxis, cachedPlan.NumericPlan(), settings);
    }

    RateTradeParameterJacobianResult_ ExecuteRateStructuralJacobian(const Vector_<RateTradeDefinition_>& trades,
                                                                    const RatePricingMarket_& market,
                                                                    const RateStructuralJacobianPlan_& plan,
                                                                    const RateJacobianExecutionSettings_& settings) {
        ValidateRateJacobianSettings(plan.NumericPlan(), settings);
        const auto& axis = plan.Descriptor().InputAxis();
        const auto current = CaptureRateStructuralJacobian(trades, market, axis);
        REQUIRE(current.Available(), "RateJacobian: compressed dependency proof is unavailable: " + current.Reason());
        REQUIRE(SameRateStructuralJacobianStructure(plan.Descriptor(), current), "RateJacobian: compressed structural plan is stale");
        return RunRateJacobian(trades, market, axis, plan.NumericPlan(), settings);
    }

    Vector_<IrsCashflow_> ExplainIrsCashflows(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
        REQUIRE(trade.instrumentType_ == RateInstrumentType_::Value_::IRS, "ExplainIrsCashflows requires an IRS trade");
        REQUIRE(trade.currencyOrPair_.String(), "ExplainIrsCashflows requires a trade currency");
        RequestCashflows_ cashflows;
        RatePricingTradeResult_ result;
        result.requiredHistoricalFixings_ = BuildRateCashflowPlanPrepared(trade, market, &cashflows).requiredHistoricalFixings_;
        Vector_<IrsCashflow_> rows;
        const RateMarketView_<double> view{&market};
        const auto& terms = std::get<IrsTradeTerms_>(trade.terms_).value_;
        const double pv = PriceFixedFloat<double, true>(trade, terms, false, view, &result, &cashflows, &rows);
        REQUIRE(std::isfinite(pv), "Rate trade PV must be finite");
        return rows;
    }

    RatePricingTradeResult_ PriceRateTrade(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
        if (!UsesCouponLegs(trade))
            return PriceRateTradePrepared(trade, market, nullptr);
        RequestCashflows_ cashflows;
        return PriceRateTradePrepared(trade, market, &cashflows);
    }

    Vector_<RatePricingTradeResult_> PriceRateTrades(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market) {
        Vector_<RatePricingTradeResult_> result;
        result.reserve(trades.size());
        for (const auto& trade : trades)
            result.push_back(PriceRateTrade(trade, market));
        return result;
    }

    XccyFxSpotDeltaResult_ XccyFxSpotDelta(const RateTradeDefinition_& trade, const RatePricingMarket_& market) {
        return RunXccyFxSpotRisk([&] { return XccyFxSpotDeltaOnTape(trade, market); });
    }

    Vector_<XccyFxSpotDeltaResult_> XccyFxSpotDeltaBatch(const Vector_<RateTradeDefinition_>& trades, const RatePricingMarket_& market) {
        if (trades.empty())
            return {};
        return RunXccyFxSpotRisk([&] {
            Vector_<XccyFxSpotDeltaResult_> result;
            result.reserve(trades.size());
            for (const auto& trade : trades)
                result.push_back(XccyFxSpotDeltaOnTape(trade, market));
            return result;
        });
    }

    namespace {
        RatePricingMarket_ SpotPricingMarket(const CrossCurrencyMarket_& market) {
            return {market.ValuationTime(), market.DomesticCcy(), {}, std::make_shared<CrossCurrencyMarket_>(market), market.Fixings()};
        }

        struct SpotRefit_ {
            RatePricingMarket_ market_;
            XccyFxSpotRefitSide_ diagnostics_;

            XccyFxSpotRefitSide_ Price(const RateTradeDefinition_& trade, bool eligible) const {
                auto side = diagnostics_;
                if (!market_.xccyMarket_)
                    return side;
                if (!eligible) {
                    side.status_ = "NOT_PRICED";
                    return side;
                }
                const auto price = PriceRateTrade(trade, market_);
                if (price.succeeded_) {
                    side.pv_ = price.pv_;
                    side.status_ = "OK";
                } else {
                    side.status_ = "PRICING_FAILED";
                    side.error_ = price.error_;
                }
                return side;
            }
        };

        SpotRefit_ RefitSpot(const XccyBasisRefitInputs_& inputs, double spot) {
            SpotRefit_ result;
            try {
                const auto fit = XccyCalibrationInternal::RefitBasis(inputs, spot);
                result.market_ = SpotPricingMarket(fit.market_);
                result.diagnostics_.maxAbsResidual_ = fit.diagnostics_.maxAbsResidual_;
            } catch (const Underdetermined::ConvergenceError_& error) {
                result.diagnostics_.status_ = "NOT_CONVERGED";
                result.diagnostics_.error_ = error.what();
            } catch (const Exception_& error) {
                result.diagnostics_.status_ = "CALIBRATION_FAILED";
                result.diagnostics_.error_ = error.what();
            }
            return result;
        }

        XccyFxSpotRefitDeltaResult_
        RefitSpotRow(const RateTradeDefinition_& trade, const RatePricingMarket_& base, const SpotRefit_& up, const SpotRefit_& down, double step) {
            XccyFxSpotRefitDeltaResult_ row;
            row.fixed_ = XccyFxSpotDeltaOnTape(trade, base);
            row.up_ = up.Price(trade, row.fixed_.delta_.has_value());
            row.down_ = down.Price(trade, row.fixed_.delta_.has_value());
            if (!row.fixed_.delta_)
                row.status_ = row.fixed_.status_;
            else if (!row.up_.pv_ || !row.down_.pv_)
                row.status_ = "REFIT_FAILED";
            else {
                const double delta = (*row.up_.pv_ - *row.down_.pv_) / (2.0 * step);
                const double difference = delta - *row.fixed_.delta_;
                if (std::isfinite(delta) && std::isfinite(difference)) {
                    row.refitDelta_ = delta;
                    row.difference_ = difference;
                    row.status_ = "OK";
                } else {
                    row.status_ = "NON_FINITE_DELTA";
                }
            }
            return row;
        }
    } // namespace

    Vector_<XccyFxSpotRefitDeltaResult_>
    XccyFxSpotRefitDeltaBatch(const Vector_<RateTradeDefinition_>& trades, const CrossCurrencyCalibrationResult_& base, double step) {
        const auto& inputs = base.RefitInputs();
        const double spot = inputs.spec_.fxSpot_;
        REQUIRE(std::isfinite(spot + step) && spot + step > spot && spot - step > 0.0 && spot - step < spot,
                "FX spot step must produce distinct positive finite spots");
        if (trades.empty())
            return {};
        return RunXccyFxSpotRisk([&] {
            const auto fixed = SpotPricingMarket(inputs.market_);
            const auto up = RefitSpot(inputs, spot + step);
            const auto down = RefitSpot(inputs, spot - step);
            Vector_<XccyFxSpotRefitDeltaResult_> rows;
            rows.reserve(trades.size());
            for (const auto& trade : trades)
                rows.push_back(RefitSpotRow(trade, fixed, up, down, step));
            return rows;
        });
    }

    // #lizard forgives -- backend eligibility and diagnostics must remain aligned in one boundary.
    RateTradeNodeSensitivityResult_
    RateTradeNodeSensitivities(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const String_& componentKey) {
        NodeSensitivitySweeper_ sweeper(market);
        return sweeper.Sweep(trade, componentKey);
    }

    namespace {
        Vector_<size_t> FirstComponentIndices(const Vector_<String_>& keys) {
            Vector_<size_t> first;
            first.reserve(keys.size());
            std::map<String_, size_t> seen;
            for (const auto& key : keys)
                first.push_back(seen.emplace(key, first.size()).first->second);
            return first;
        }

        Vector_<RateTradeNodeSensitivityCell_> SweepBatchCells(NodeSensitivitySweeper_& sweeper,
                                                               const Vector_<RateTradeDefinition_>& trades,
                                                               const Vector_<String_>& componentKeys,
                                                               bool jointCoordinates = false) {
            Vector_<RateTradeNodeSensitivityCell_> cells;
            cells.reserve(trades.size() * componentKeys.size());
            const auto first = FirstComponentIndices(componentKeys);
            for (const auto& trade : trades) {
                const auto start = cells.size();
                for (size_t i = 0; i < componentKeys.size(); ++i) {
                    const auto& key = componentKeys[i];
                    auto result = first[i] == i ? sweeper.Sweep(trade, key, jointCoordinates) : cells[start + first[i]].result_;
                    cells.push_back({trade.instrumentId_, key, std::move(result)});
                }
            }
            return cells;
        }

        void AggregateTrade(const RateTradeDefinition_& trade,
                            const Vector_<String_>& keys,
                            const Vector_<size_t>& first,
                            NodeSensitivitySweeper_* sweeper,
                            Vector_<Vector_<>>* sums,
                            RatePortfolioNodeRisk_* result) {
            const auto start = result->meta_.size();
            const Ccy_ currency = ActualPvCurrency(trade);
            bool pvCounted = false;
            for (size_t i = 0; i < keys.size(); ++i) {
                if (first[i] != i) {
                    // Preserve the original key spelling and one metadata row per request.
                    result->meta_.push_back(result->meta_[start + first[i]]);
                    result->meta_.back().componentKey_ = keys[i];
                    continue;
                }
                auto cell = sweeper->Sweep(trade, keys[i]);
                result->meta_.push_back({trade.instrumentId_, keys[i], cell.eligible_, std::move(cell.reason_), currency, cell.pv_});
                if (!cell.eligible_)
                    continue;
                if (!pvCounted) {
                    result->pvByActualPvCcy_[currency.String()] += cell.pv_;
                    pvCounted = true;
                }
                auto& sum = (*sums)[i];
                if (sum.empty())
                    sum.Resize(cell.gradient_.size());
                REQUIRE(sum.size() == cell.gradient_.size(), "Inconsistent gradient width in portfolio aggregation");
                for (size_t node = 0; node < sum.size(); ++node)
                    sum[node] += cell.gradient_[node];
            }
        }

        // One dense Report_ over the component's node axis: count and order from
        // BuildCurveParameterLayout, header rows from DescribeCurveFreeParameters, values the
        // summed gradient (all zeros when no eligible cell contributed).
        RatePortfolioNodeRiskComponent_
        AggregateComponentTensor(const String_& key, const NodeSensitivityPreparation_& preparation, const Vector_<>& summedGradient) {
            const Vector_<CurveFreeParameter_> freeParameters = DescribeCurveFreeParameters(preparation.definition_);
            REQUIRE(static_cast<int>(freeParameters.size()) == preparation.expectedParameterCount_,
                    "Aggregation node axis disagrees with BuildCurveParameterLayout for " + key);
            REQUIRE(static_cast<int>(summedGradient.size()) == preparation.expectedParameterCount_,
                    "Aggregation gradient width disagrees with BuildCurveParameterLayout for " + key);
            Report::Axis_ axis;
            axis.name_ = "node";
            axis.size_ = preparation.expectedParameterCount_;
            axis.labels_ = {"date", "component"};
            auto values = std::make_shared<Report_>(key, Vector_<Report::Axis_>{axis});
            for (int node = 0; node < preparation.expectedParameterCount_; ++node)
                values->AddHeaderRow("node", node, {Cell_(freeParameters[node].date_), Cell_(freeParameters[node].component_.String())});
            values->SetAll(summedGradient);
            RatePortfolioNodeRiskComponent_ component;
            component.componentKey_ = key;
            component.values_ = std::move(values);
            return component;
        }

    } // namespace

    Vector_<RateTradeNodeSensitivityCell_> PreparedRateTrades_::NodeSensitivities(const RatePricingMarket_& market,
                                                                                  const Vector_<String_>& componentKeys) const {
        if (!data_)
            return {};
        NodeSensitivitySweeper_ sweeper(market, &data_->cashflows_);
        return SweepBatchCells(sweeper, data_->trades_, componentKeys);
    }

    Vector_<RateTradeNodeSensitivityCell_> RateTradeNodeSensitivitiesBatch(const Vector_<RateTradeDefinition_>& trades,
                                                                           const RatePricingMarket_& market,
                                                                           const Vector_<String_>& componentKeys) {
        NodeSensitivitySweeper_ sweeper(market);
        return SweepBatchCells(sweeper, trades, componentKeys);
    }

    Vector_<RateTradeNodeSensitivityCell_> RateCashflowPricingInternal::JointNodeSensitivitiesBatch(const Vector_<RateTradeDefinition_>& trades,
                                                                                                    const RatePricingMarket_& market,
                                                                                                    const Vector_<String_>& componentKeys) {
        NodeSensitivitySweeper_ sweeper(market);
        return SweepBatchCells(sweeper, trades, componentKeys, true);
    }

    RatePortfolioNodeRisk_ AggregateRatePortfolioNodeRisk(const Vector_<RateTradeDefinition_>& trades,
                                                          const RatePricingMarket_& market,
                                                          const Vector_<String_>& componentKeys) {
        RatePortfolioNodeRisk_ result;
        NodeSensitivitySweeper_ sweeper(market);
        const auto first = FirstComponentIndices(componentKeys);
        Vector_<Vector_<>> sums(componentKeys.size());
        result.meta_.reserve(trades.size() * componentKeys.size());
        for (const auto& trade : trades)
            AggregateTrade(trade, componentKeys, first, &sweeper, &sums, &result);

        for (size_t i = 0; i < componentKeys.size(); ++i) {
            if (first[i] != i)
                continue;
            const auto& key = componentKeys[i];
            const auto* preparation = sweeper.PreparationForKey(key);
            if (!preparation)
                continue;
            if (sums[i].empty())
                sums[i].Resize(preparation->expectedParameterCount_);
            result.components_.push_back(AggregateComponentTensor(key, *preparation, sums[i]));
        }
        return result;
    }

    namespace {
        struct PreparedQuoteRiskBlock_ {
            String_ componentKey_;
            int offset_ = 0;
            int parameterCount_ = 0;
        };

        struct PreparedQuoteRiskProvenance_ {
            int index_ = 0;
            const RateQuoteRiskProvenance_* provenance_ = nullptr;
            bool active_ = false;
            Vector_<PreparedQuoteRiskBlock_> blocks_;
            int parameterCount_ = 0;
        };

        void AppendProvenanceFailure(const RateQuoteRiskProvenance_& provenance,
                                     const String_& reason,
                                     const String_& componentKey,
                                     const String_& expected,
                                     const String_& actual,
                                     RatePortfolioQuoteRisk_* result) {
            result->provenanceFailures_.push_back({provenance.CalibrationId(), reason, componentKey, expected, actual});
        }

        void ValidateQuoteRiskRanges(const Vector_<RateQuoteRiskRange_>& ranges, int width) {
            REQUIRE(!ranges.empty(), "QUOTE_RISK_PROVENANCE_AXIS_INVALID");
            int nextOffset = 0;
            for (const auto& range : ranges) {
                REQUIRE(range.offset_ == nextOffset && range.size_ > 0, "QUOTE_RISK_PROVENANCE_AXIS_INVALID");
                nextOffset += range.size_;
            }
            REQUIRE(nextOffset == width, "QUOTE_RISK_PROVENANCE_AXIS_INVALID");
        }

        void ValidateQuoteRiskShape(const RateQuoteRiskProvenance_& provenance) {
            const auto& axis = provenance.Axis();
            ValidateQuoteRiskRanges(axis.parameterRanges_, static_cast<int>(axis.parameters_.size()));
            ValidateQuoteRiskRanges(axis.residualRanges_, static_cast<int>(axis.quotes_.size()));
            if (provenance.StagedMapping())
                return; // Stage factors and their physical axes are checked at capture.
            REQUIRE(provenance.EffectiveInverse().Rows() == static_cast<int>(axis.parameters_.size()) &&
                        provenance.EffectiveInverse().Cols() == static_cast<int>(axis.quotes_.size()),
                    "QUOTE_RISK_PROVENANCE_INVERSE_SHAPE_INVALID");
            REQUIRE(std::isfinite(provenance.Tolerance()) && provenance.Tolerance() > 0.0, "QUOTE_RISK_TOLERANCE_INVALID");
        }

        Vector_<PreparedQuoteRiskProvenance_> PrepareQuoteRiskProvenances(const Vector_<RateQuoteRiskProvenance_>& provenances,
                                                                          const RatePricingMarket_& market,
                                                                          RatePortfolioQuoteRisk_* result) {
            Vector_<PreparedQuoteRiskProvenance_> prepared;
            prepared.reserve(provenances.size());
            std::set<String_> calibrationIds;
            for (int index = 0; index < static_cast<int>(provenances.size()); ++index) {
                const auto& provenance = provenances[index];
                ++RateCashflowPricingInternal::g_quoteRiskProvenancePreparationCount;
                REQUIRE(calibrationIds.insert(provenance.CalibrationId()).second, "QUOTE_RISK_DUPLICATE_CALIBRATION_ID");
                PreparedQuoteRiskProvenance_ entry{index, &provenance, false, {}, 0};
                if (provenance.Available()) {
                    ValidateQuoteRiskShape(provenance);
                    REQUIRE(provenance.State().components_.size() == provenance.Axis().parameterRanges_.size(),
                            "QUOTE_RISK_PROVENANCE_STATE_INVALID");
                }
                if (!SupportsLiveQuoteRiskState(provenance)) {
                    AppendProvenanceFailure(provenance, "QUOTE_RISK_STATE_SCHEME_NOT_SUPPORTED", String_(), provenance.State().fingerprint_,
                                            "UNSUPPORTED_SCHEME:" + provenance.State().scheme_, result);
                    prepared.push_back(entry);
                    continue;
                }
                if (!provenance.Available()) {
                    AppendProvenanceFailure(provenance, provenance.Reason(), String_(), String_(), String_(), result);
                    prepared.push_back(entry);
                    continue;
                }
                const auto& parameterRanges = provenance.Axis().parameterRanges_;
                bool stateMatches = true;
                for (int rangeIndex = 0; rangeIndex < static_cast<int>(parameterRanges.size()); ++rangeIndex) {
                    const auto& parameterRange = parameterRanges[rangeIndex];
                    const auto binding = provenance.ComponentKeyByParameterBlock().find(parameterRange.blockKey_);
                    REQUIRE(binding != provenance.ComponentKeyByParameterBlock().end(), "QUOTE_RISK_PROVENANCE_BINDING_INVALID");
                    const auto& expected = provenance.State().components_[rangeIndex];
                    REQUIRE(expected.componentKey_ == binding->second, "QUOTE_RISK_PROVENANCE_STATE_INVALID");
                    const auto actual = CurrentRateQuoteRiskComponentState(binding->second, market, provenance.State().scheme_);
                    if (actual.fingerprint_ != expected.fingerprint_) {
                        AppendProvenanceFailure(provenance, "QUOTE_RISK_CALIBRATION_STATE_MISMATCH", binding->second, expected.fingerprint_,
                                                actual.fingerprint_.empty() ? String_("MISSING") : actual.fingerprint_, result);
                        stateMatches = false;
                        break;
                    }
                    const auto* staged = provenance.StagedMapping();
                    if (staged && market.curveComponents_.at(binding->second) != staged->stages_[rangeIndex].curve_) {
                        AppendProvenanceFailure(provenance, "QUOTE_RISK_BOUND_MARKET_COMPONENT_MISMATCH", binding->second, expected.fingerprint_,
                                                "DIFFERENT_HANDLE", result);
                        stateMatches = false;
                        break;
                    }
                    entry.blocks_.push_back({binding->second, parameterRange.offset_, parameterRange.size_});
                }
                if (!stateMatches) {
                    prepared.push_back(entry);
                    continue;
                }
                entry.active_ = true;
                entry.parameterCount_ = static_cast<int>(provenance.Axis().parameters_.size());
                prepared.push_back(entry);
            }
            return prepared;
        }

        Vector_<>& EnsureQuoteRiskGradient(int provenanceIndex,
                                           const String_& currency,
                                           int parameterCount,
                                           std::map<std::pair<int, String_>, Vector_<>>* sums) {
            auto [found, inserted] = sums->try_emplace({provenanceIndex, currency});
            if (inserted)
                found->second = Vector_<>(parameterCount, 0.0);
            REQUIRE(static_cast<int>(found->second.size()) == parameterCount, "QUOTE_RISK_GRADIENT_WIDTH_MISMATCH");
            return found->second;
        }

        // A non-finite running aggregate is a provenance-level failure, not a thrown exception:
        // the contributing trade drops out with a meta row and the poisoned (provenance,
        // currency) sum is withheld from bucket assembly.
        bool AddQuoteRiskGradient(int provenanceIndex,
                                  const String_& currency,
                                  const Vector_<>& gradient,
                                  std::map<std::pair<int, String_>, Vector_<>>* sums) {
            Vector_<>& sum = EnsureQuoteRiskGradient(provenanceIndex, currency, static_cast<int>(gradient.size()), sums);
            for (int i = 0; i < static_cast<int>(gradient.size()); ++i) {
                if (!std::isfinite(gradient[i]))
                    return false;
                sum[i] += gradient[i];
                if (!std::isfinite(sum[i]))
                    return false;
            }
            return true;
        }

        void AppendQuoteRiskMeta(const RateTradeDefinition_& trade,
                                 const PreparedQuoteRiskProvenance_& prepared,
                                 const Ccy_& actualPvCcy,
                                 double pv,
                                 bool eligible,
                                 bool structuralZero,
                                 const String_& failingComponentKey,
                                 const String_& originalReason,
                                 RatePortfolioQuoteRisk_* result) {
            RatePortfolioQuoteRiskMetaEntry_ meta;
            meta.instrumentId_ = trade.instrumentId_;
            meta.calibrationId_ = prepared.provenance_->CalibrationId();
            meta.eligible_ = eligible;
            meta.structuralZero_ = structuralZero;
            meta.reason_ = eligible ? String_() : String_("QUOTE_RISK_TRADE_PROVENANCE_INCOMPLETE");
            meta.failingComponentKey_ = eligible ? String_() : failingComponentKey;
            meta.originalNodeRiskReason_ = originalReason;
            meta.actualPvCcy_ = actualPvCcy;
            meta.pv_ = pv;
            result->meta_.push_back(std::move(meta));
        }

        void AppendQuoteRiskBuckets(const PreparedQuoteRiskProvenance_& prepared,
                                    const String_& currency,
                                    const Vector_<>& gradient,
                                    RatePortfolioQuoteRisk_* result) {
            const auto& provenance = *prepared.provenance_;
            const auto append = [&](int i, double sensitivity, double dv01) {
                const auto& quote = provenance.Axis().quotes_[i];
                RateQuoteRiskBucket_ bucket;
                bucket.calibrationId_ = provenance.CalibrationId();
                bucket.axisFingerprint_ = provenance.Axis().fingerprint_;
                bucket.quoteKey_ = quote.blockKey_ + ":" + String::FromInt(quote.blockOrdinal_);
                bucket.quoteName_ = quote.displayName_;
                bucket.residualBlock_ = quote.blockKey_;
                bucket.quoteOrdinal_ = quote.blockOrdinal_;
                bucket.actualPvCcy_ = Ccy_(currency);
                bucket.dPvDDecimalQuote_ = sensitivity;
                bucket.dv01_ = dv01;
                result->buckets_.push_back(std::move(bucket));
            };
            if (const auto* staged = provenance.StagedMapping()) {
                const auto response = MapStagedQuoteRisk(*staged, gradient);
                if (!response.unavailableReason_.empty()) {
                    AppendProvenanceFailure(provenance, response.unavailableReason_, {}, {}, {}, result);
                    return;
                }
                for (int i = 0; i < static_cast<int>(response.sensitivities_.size()); ++i)
                    append(i, response.sensitivities_[i], 1.e-4 * response.sensitivities_[i]);
            } else {
                RateQuoteRiskInternal::ForEachQuoteAdjoint(provenance, gradient, append);
            }
        }

        bool UsablePassivePrice(const RatePricingTradeResult_& passive) { return passive.succeeded_ && std::isfinite(passive.pv_); }

        RateTradeNodeSensitivityResult_
        QuoteRiskSweep(const RateTradeDefinition_& trade, const String_& key, int width, bool jointCoordinates, NodeSensitivitySweeper_* sweeper) {
            using namespace RateCashflowPricingInternal;
            try {
                auto cell = sweeper->Sweep(trade, key, jointCoordinates);
                if (!cell.eligible_)
                    return cell;
                if (jointCoordinates)
                    if (const auto hook = g_quoteRiskRecordedSweepHook.load(std::memory_order_relaxed))
                        hook(key, &cell);
                return FinalizeNodeSensitivityCandidate({cell.pv_, std::move(cell.gradient_)}, width);
            } catch (const std::exception&) {
                return NodeSensitivityFailure("AAD_EVALUATION_FAILED");
            }
        }

        void ProcessQuoteRiskTradeProvenance(const RateTradeDefinition_& trade,
                                             const RatePricingTradeResult_& passive,
                                             const PreparedQuoteRiskProvenance_& item,
                                             const Ccy_& actualPvCcy,
                                             NodeSensitivitySweeper_* sweeper,
                                             std::map<std::pair<int, String_>, Vector_<>>* gradientSums,
                                             std::set<std::pair<int, String_>>* failedGradientSums,
                                             RatePortfolioQuoteRisk_* result) {
            if (!item.active_)
                return;
            const auto* staged = item.provenance_->StagedMapping();
            if (staged && trade.instrumentType_ == RateInstrumentType_::Value_::XCCY) {
                AppendQuoteRiskMeta(trade, item, actualPvCcy, passive.pv_, false, false, {}, "STAGED_MULTI_CURVE_XCCY_TRADE_UNSUPPORTED", result);
                return;
            }
            const bool dependencyPlanAvailable = passive.succeeded_ || !passive.dependencyComponentKeys_.empty();
            Vector_<> gradient(item.parameterCount_, 0.0);
            bool structuralZero = true;
            const bool jointCoordinates = staged || item.provenance_->Kind() == "JOINT_MULTI_CURVE";
            for (const auto& block : item.blocks_) {
                const bool consumesComponent =
                    sweeper->ConsumesComponent(trade, passive.dependencyComponentKeys_, block.componentKey_, jointCoordinates);
                if (dependencyPlanAvailable && !consumesComponent)
                    continue;
                structuralZero = false;
                const String_* forcedFailure = RateCashflowPricingInternal::g_quoteRiskForcedSweepFailureComponent.load(std::memory_order_relaxed);
                if (forcedFailure && *forcedFailure == block.componentKey_) {
                    AppendQuoteRiskMeta(trade, item, actualPvCcy, passive.pv_, false, false, block.componentKey_,
                                        "QUOTE_RISK_TEST_FORCED_SWEEP_FAILURE", result);
                    return;
                }
                if (!UsablePassivePrice(passive)) {
                    const auto failed = sweeper->Sweep(trade, block.componentKey_, jointCoordinates);
                    AppendQuoteRiskMeta(trade, item, actualPvCcy, 0.0, false, false, block.componentKey_,
                                        failed.reason_.empty() ? String_("TRADE_VALIDATION_FAILED") : failed.reason_, result);
                    return;
                }
                const auto cell = QuoteRiskSweep(trade, block.componentKey_, block.parameterCount_, jointCoordinates, sweeper);
                if (!cell.eligible_) {
                    AppendQuoteRiskMeta(trade, item, actualPvCcy, passive.pv_, false, false, block.componentKey_, cell.reason_, result);
                    return;
                }
                std::copy(cell.gradient_.begin(), cell.gradient_.end(), gradient.begin() + block.offset_);
            }
            const std::pair<int, String_> sumKey{item.index_, actualPvCcy.String()};
            if (failedGradientSums->count(sumKey) || !AddQuoteRiskGradient(item.index_, actualPvCcy.String(), gradient, gradientSums)) {
                if (failedGradientSums->insert(sumKey).second)
                    AppendProvenanceFailure(*item.provenance_, "QUOTE_RISK_NON_FINITE_GRADIENT", String_(), String_(), String_(), result);
                AppendQuoteRiskMeta(trade, item, actualPvCcy, passive.pv_, false, structuralZero, String_(), "QUOTE_RISK_NON_FINITE_GRADIENT",
                                    result);
                return;
            }
            AppendQuoteRiskMeta(trade, item, actualPvCcy, passive.pv_, true, structuralZero, String_(), String_(), result);
        }

        void ProcessPricedQuoteRiskTrade(const RateTradeDefinition_& trade,
                                         const RatePricingTradeResult_& passive,
                                         const Vector_<PreparedQuoteRiskProvenance_>& prepared,
                                         NodeSensitivitySweeper_* sweeper,
                                         std::map<std::pair<int, String_>, Vector_<>>* gradientSums,
                                         std::set<std::pair<int, String_>>* failedGradientSums,
                                         RatePortfolioQuoteRisk_* result) {
            const Ccy_ actualPvCcy = ActualPvCurrency(trade);
            if (UsablePassivePrice(passive))
                result->pvByActualPvCcy_[actualPvCcy.String()] += passive.pv_;
            for (const auto& item : prepared)
                ProcessQuoteRiskTradeProvenance(trade, passive, item, actualPvCcy, sweeper, gradientSums, failedGradientSums, result);
        }

        bool ConsumesInvalidCurve(const String_& key, const RatePricingMarket_& market, const std::set<String_>& invalidKeys) {
            if (invalidKeys.count(key))
                return true;
            const auto found = market.curveComponents_.find(key);
            if (found == market.curveComponents_.end())
                return false;
            for (const auto& invalidKey : invalidKeys) {
                const auto bad = market.curveComponents_.find(invalidKey);
                if (bad != market.curveComponents_.end() && CurveDependsOn(found->second.get(), bad->second.get()))
                    return true;
            }
            return false;
        }

        std::optional<RatePricingTradeResult_>
        InvalidQuoteRiskSourcePrice(const RateTradeDefinition_& trade, const RatePricingMarket_& market, const std::set<String_>& invalidKeys) {
            if (invalidKeys.empty())
                return std::nullopt;
            RatePricingTradeResult_ invalid;
            invalid.error_ = "QUOTE_RISK_CALIBRATION_STATE_MISMATCH";
            try {
                invalid.dependencyComponentKeys_ = BuildRateCashflowPlan(trade, market).dependencyComponentKeys_;
                for (const auto& key : invalid.dependencyComponentKeys_)
                    if (ConsumesInvalidCurve(key, market, invalidKeys))
                        return invalid;
                if (const auto* terms = std::get_if<XccyTradeTerms_>(&trade.terms_)) {
                    const auto consumed = ResolveXccyConsumedCurves(*terms, market);
                    const auto closure = BuildJointCurveClosure(consumed.curves_);
                    if (!closure.complete_)
                        return invalid;
                    for (const auto& key : invalidKeys) {
                        const auto found = market.curveComponents_.find(key);
                        if (found != market.curveComponents_.end() && closure.bases_.count(found->second.get()))
                            return invalid;
                    }
                }
            } catch (const std::exception&) {
                return invalid;
            }
            return std::nullopt;
        }

        void ProcessQuoteRiskTrade(const RateTradeDefinition_& trade,
                                   bool hasActiveProvenance,
                                   const Vector_<PreparedQuoteRiskProvenance_>& prepared,
                                   const RatePricingMarket_& market,
                                   const std::set<String_>& invalidKeys,
                                   NodeSensitivitySweeper_* sweeper,
                                   std::map<std::pair<int, String_>, Vector_<>>* gradientSums,
                                   std::set<std::pair<int, String_>>* failedGradientSums,
                                   RatePortfolioQuoteRisk_* result) {
            if (const auto invalid = InvalidQuoteRiskSourcePrice(trade, market, invalidKeys)) {
                ProcessPricedQuoteRiskTrade(trade, *invalid, prepared, sweeper, gradientSums, failedGradientSums, result);
                return;
            }
            if (hasActiveProvenance) {
                ProcessPricedQuoteRiskTrade(trade, sweeper->PassivePrice(trade), prepared, sweeper, gradientSums, failedGradientSums, result);
                return;
            }
            ProcessPricedQuoteRiskTrade(trade, PriceRateTrade(trade, market), prepared, sweeper, gradientSums, failedGradientSums, result);
        }

        void AppendAllQuoteRiskBuckets(const Vector_<PreparedQuoteRiskProvenance_>& prepared,
                                       const std::map<std::pair<int, String_>, Vector_<>>& gradientSums,
                                       const std::set<std::pair<int, String_>>& failedGradientSums,
                                       RatePortfolioQuoteRisk_* result) {
            for (const auto& item : prepared) {
                if (!item.active_)
                    continue;
                for (const auto& [key, gradient] : gradientSums)
                    if (key.first == item.index_ && !failedGradientSums.count(key))
                        AppendQuoteRiskBuckets(item, key.second, gradient, result);
            }
        }
    } // namespace

    RatePortfolioQuoteRisk_ AggregateRatePortfolioQuoteRisk(const Vector_<RateTradeDefinition_>& trades,
                                                            const RatePricingMarket_& market,
                                                            const Vector_<RateQuoteRiskProvenance_>& provenances) {
        const bool sharedDiscount = std::any_of(provenances.begin(), provenances.end(), [](const auto& provenance) {
            const auto* record = provenance.StagedMapping();
            return record && record->mode_ == StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT;
        });
        // Quote-risk sweeps seed scalar adjoints even when the caller has an empty vector tape.
        if (sharedDiscount && (AAD::Tape()->multi_ || AAD::HasCallerRecording()))
            return std::async(std::launch::async, [&] { return AggregateRatePortfolioQuoteRisk(trades, market, provenances); }).get();
        RatePortfolioQuoteRisk_ result;
        const auto prepared = PrepareQuoteRiskProvenances(provenances, market, &result);
        std::set<String_> invalidKeys;
        for (const auto& failure : result.provenanceFailures_)
            if (failure.actualStateFingerprint_ == "INVALID")
                invalidKeys.insert(failure.componentKey_);
        const bool hasActiveProvenance = std::any_of(prepared.begin(), prepared.end(), [](const auto& item) { return item.active_; });
        NodeSensitivitySweeper_ sweeper(market);
        std::map<std::pair<int, String_>, Vector_<>> gradientSums;
        std::set<std::pair<int, String_>> failedGradientSums;

        for (const auto& trade : trades)
            ProcessQuoteRiskTrade(trade, hasActiveProvenance, prepared, market, invalidKeys, &sweeper, &gradientSums, &failedGradientSums, &result);
        AppendAllQuoteRiskBuckets(prepared, gradientSums, failedGradientSums, &result);
        return result;
    }

    Vector_<String_> RateNodeSensitivityAxisLabels(const RatePricingMarket_& market, const String_& componentKey) {
        NodeSensitivitySweeper_ sweeper(market);
        const auto* preparation = sweeper.PreparationForKey(componentKey);
        if (!preparation)
            return {};
        Vector_<String_> result;
        for (const auto& parameter : DescribeCurveFreeParameters(preparation->definition_))
            result.push_back(Date::ToString(parameter.date_) + ":" + parameter.component_.String());
        return result;
    }
} // namespace Dal
