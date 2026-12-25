//
// Created by wegam on 2026/4/19.
//

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/discount.hpp>
#include <dal/curve/detail/swapgraph.hpp>
#include <dal/curve/jointrate.hpp>
#include <dal/curve/yc.hpp>
#include <dal/curve/ycinstrument.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/protocol/accrualperiod.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/schedules.hpp>

namespace Dal {

    namespace {
        PeriodLength_ PeriodFromMonths(int months) {
            REQUIRE(months == 1 || months == 3 || months == 6 || months == 12, "Unsupported calibration instrument frequency");
            return PeriodLength_(String::FromInt(months) + "M");
        }

        const DiscountCurve_& ResolveDiscountCurve(const YieldCurve_& yc,
                                                   const Handle_<YieldCurve_>& fallback,
                                                   const CollateralType_& collateral) {
            const YieldCurve_& primary = yc;
            if (primary.StrictRouting() || primary.HasDiscount(collateral))
                return primary.Discount(collateral);
            REQUIRE(fallback, "Instrument pricing requires a discount curve context");
            REQUIRE(fallback->HasDiscount(collateral), "Fallback pricing context does not contain requested discount curve");
            return fallback->Discount(collateral);
        }

        const DiscountCurve_& ResolveForecastCurve(const YieldCurve_& yc,
                                                   const Handle_<YieldCurve_>& fallback,
                                                   const RateIndexConvention_& convention) {
            if (!convention.useProjectionCurve_)
                return ResolveDiscountCurve(yc, fallback, convention.collateral_);
            if (yc.StrictRouting() || yc.HasForward(convention.forecastTenor_))
                return yc.Forward(convention.forecastTenor_, convention.collateral_);
            REQUIRE(fallback, "Instrument pricing requires a forecast curve context");
            REQUIRE(fallback->HasForward(convention.forecastTenor_), "Fallback pricing context does not contain requested forward curve");
            return fallback->Forward(convention.forecastTenor_, convention.collateral_);
        }

        struct CouponPeriod_ {
            SchedulePeriod_ schedule_;
            AccrualPeriod_ accrual_;
        };

        // Fixed/float coupon-period pair shared by the three Swap_ factories.
        pair<Vector_<CouponPeriod_>, Vector_<CouponPeriod_>> BuildFixedAndFloatPeriods(const Date_& start,
                                                                                       const Date_& maturity,
                                                                                       const RateLegConvention_& fixedLegConvention,
                                                                                       const RateLegConvention_& floatLegConvention,
                                                                                       const RateIndexConvention_& floatIndexConvention) {
            return {BuildLegPeriods<CouponPeriod_>(start, maturity, fixedLegConvention, 0, Holidays::None()),
                    BuildLegPeriods<CouponPeriod_>(start,
                                                   maturity,
                                                   floatLegConvention,
                                                   floatIndexConvention.fixingLag_,
                                                   floatIndexConvention.fixingHolidays_)};
        }

        class DepositRate_ : public YCInstrument_::Rate_ {
            SchedulePeriod_ period_;
            RateIndexConvention_ convention_;
            Handle_<YieldCurve_> fallback_;
        public:
            DepositRate_(const Date_& start,
                         const Date_& maturity,
                         const RateIndexConvention_& convention,
                         const Handle_<YieldCurve_>& fallback)
                : period_(BuildSinglePeriodSchedule(start, maturity, convention, CouponMonths(start, maturity))),
                  convention_(convention),
                  fallback_(fallback) {}

            double operator()(const YieldCurve_& yc) const override {
                const DiscountCurve_& forecast = ResolveForecastCurve(yc, fallback_, convention_);
                return Tape::DepositRateFromCurves(forecast, period_, convention_.dayBasis_);
            }
        };

        class ForwardRate_ : public YCInstrument_::Rate_ {
            SchedulePeriod_ period_;
            double convexityAdjustment_;
            RateIndexConvention_ convention_;
            Handle_<YieldCurve_> fallback_;
        public:
            ForwardRate_(const Date_& start,
                         const Date_& maturity,
                         double convexityAdjustment,
                         const RateIndexConvention_& convention,
                         const Handle_<YieldCurve_>& fallback)
                : period_(BuildSinglePeriodSchedule(start, maturity, convention, SinglePeriodCouponMonths(convention, start, maturity))),
                  convexityAdjustment_(convexityAdjustment),
                  convention_(convention),
                  fallback_(fallback) {}

            double operator()(const YieldCurve_& yc) const override {
                const DiscountCurve_& forecast = ResolveForecastCurve(yc, fallback_, convention_);
                return Tape::ForwardRateFromCurves(forecast, period_, convention_.dayBasis_, convexityAdjustment_);
            }
        };

        struct SwapRate_ final : YCInstrument_::Rate_ {
            Date_ tradeDate_;
            Vector_<CouponPeriod_> fixedPeriods_;
            Vector_<CouponPeriod_> floatPeriods_;
            RateIndexConvention_ floatIndexConvention_;
            Handle_<YieldCurve_> fallback_;

            SwapRate_(const Date_& tradeDate,
                      const Vector_<CouponPeriod_>& fixedPeriods,
                      const Vector_<CouponPeriod_>& floatPeriods,
                      const RateIndexConvention_& floatIndexConvention,
                      const Handle_<YieldCurve_>& fallback)
                : tradeDate_(tradeDate),
                  fixedPeriods_(fixedPeriods),
                  floatPeriods_(floatPeriods),
                  floatIndexConvention_(floatIndexConvention),
                  fallback_(fallback) {}

            double operator()(const YieldCurve_& yc) const override {
                const DiscountCurve_& discount = ResolveDiscountCurve(yc, fallback_, floatIndexConvention_.collateral_);
                const DiscountCurve_& forecast = ResolveForecastCurve(yc, fallback_, floatIndexConvention_);
                return Tape::SwapRateFromCurves(discount,
                                                forecast,
                                                tradeDate_,
                                                fixedPeriods_,
                                                floatPeriods_,
                                                floatIndexConvention_.dayBasis_);
            }
        };

        struct BasisCashflows_ {
            Date_ tradeDate_;
            RateIndexConvention_ spread_, reference_;
            Vector_<CouponPeriod_> spreadPeriods_, referencePeriods_;

            explicit BasisCashflows_(const BasisSwap_& swap)
                : tradeDate_(swap.TradeDate()), spread_(swap.SpreadIndexConvention()), reference_(swap.ReferenceIndexConvention()) {
                const auto [start, end] = swap.TimeSpan();
                spreadPeriods_ = BuildLegPeriods<CouponPeriod_>(start, end, swap.SpreadLegConvention(), spread_.fixingLag_, spread_.fixingHolidays_);
                referencePeriods_ =
                    BuildLegPeriods<CouponPeriod_>(start, end, swap.ReferenceLegConvention(), reference_.fixingLag_, reference_.fixingHolidays_);
            }

            template <class T_>
            T_ Rate(const Tape::DiscountCurve_<T_>& discount,
                    const Tape::DiscountCurve_<T_>& spreadForecast,
                    const Tape::DiscountCurve_<T_>& referenceForecast) const {
                T_ spreadPv(0.), annuity(0.), referencePv(0.);
                for (const auto& period : spreadPeriods_) {
                    const auto& s = period.schedule_;
                    const T_ rate = Tape::ForwardRate(spreadForecast, s.accrualStart_, s.accrualEnd_, spread_.dayBasis_, s.dayCountContext_);
                    const T_ df = discount(tradeDate_, s.paymentDate_);
                    spreadPv += rate * static_cast<double>(period.accrual_.dcf_) * df;
                    annuity += static_cast<double>(period.accrual_.dcf_) * df;
                }
                REQUIRE(AAD::Value(annuity) > 0., "Basis swap pricing requires positive spread-leg annuity");
                for (const auto& period : referencePeriods_) {
                    const auto& s = period.schedule_;
                    const T_ rate = Tape::ForwardRate(referenceForecast, s.accrualStart_, s.accrualEnd_, reference_.dayBasis_, s.dayCountContext_);
                    referencePv += rate * static_cast<double>(period.accrual_.dcf_) * discount(tradeDate_, s.paymentDate_);
                }
                return (referencePv - spreadPv) / annuity;
            }
        };

        class BasisSwapRate_ : public YCInstrument_::Rate_ {
            BasisCashflows_ flows_;
            Handle_<YieldCurve_> fallback_;

        public:
            BasisSwapRate_(const BasisSwap_& swap, const Handle_<YieldCurve_>& fallback) : flows_(swap), fallback_(fallback) {}

            double operator()(const YieldCurve_& yc) const override {
                const auto& discount = ResolveDiscountCurve(yc, fallback_, flows_.spread_.collateral_);
                const auto& spread = ResolveForecastCurve(yc, fallback_, flows_.spread_);
                return flows_.Rate(discount, spread, ResolveForecastCurve(yc, fallback_, flows_.reference_));
            }
        };

        template <class T_> class JointBasisSwapRate_ : public Tape::JointRate_<T_> {
            BasisCashflows_ flows_;

        public:
            explicit JointBasisSwapRate_(const BasisSwap_& swap) : flows_(swap) {}

            T_ operator()(const Tape::JointCurveBlock_<T_>& block) const override {
                return flows_.Rate(block.Discount(flows_.spread_.collateral_), Tape::ForecastCurve(block, flows_.spread_),
                                   Tape::ForecastCurve(block, flows_.reference_));
            }
        };

    } // namespace

    namespace {
        thread_local Tape::SwapGraphStatistics_ swapGraphStatistics;

        size_t EligibleCoupons(const Vector_<Handle_<YCInstrument_::Rate_>>& rates, const CollateralType_& collateral) {
            size_t count = 0;
            for (const auto& rate : rates) {
                const auto* swap = dynamic_cast<const Dal::SwapRate_*>(rate.get());
                if (!swap || swap->floatIndexConvention_.collateral_ != collateral || swap->floatIndexConvention_.useProjectionCurve_)
                    return {};
                count += swap->fixedPeriods_.size() + swap->floatPeriods_.size();
                if (count > 32768)
                    return {};
            }
            return count;
        }

        struct SwapGraphBuilder_ {
            Tape::SwapGraph_ graph_;
            std::map<std::pair<Date_, Date_>, size_t> discounts_;
            std::map<std::tuple<size_t, size_t, size_t, double, double>, size_t> nodes_;

            size_t Discount(const Date_& from, const Date_& to) {
                const auto [entry, added] = discounts_.try_emplace({from, to}, discounts_.size() + 1);
                if (added)
                    graph_.discounts_.push_back(entry->first);
                return entry->second;
            }

            size_t Leg(const SwapRate_& swap, const Vector_<CouponPeriod_>& periods, bool floating) {
                size_t previous = 0;
                for (const auto& period : periods) {
                    const auto& s = period.schedule_;
                    const size_t discount = Discount(swap.tradeDate_, s.paymentDate_);
                    const size_t forecast = floating ? Discount(s.accrualStart_, s.accrualEnd_) : 0;
                    const double accrual = period.accrual_.dcf_;
                    const double basis =
                        floating ? swap.floatIndexConvention_.dayBasis_(s.accrualStart_, s.accrualEnd_, s.dayCountContext_.get()) : 0.0;
                    if (!std::isfinite(accrual) || !std::isfinite(basis))
                        return size_t(0);
                    // Include the previous sum to preserve the original coupon order, including stubs.
                    const auto [node, added] = nodes_.try_emplace({previous, discount, forecast, accrual, basis}, nodes_.size() + 1);
                    if (added)
                        graph_.coupons_.push_back({previous, discount, forecast, accrual, basis});
                    previous = node->second;
                }
                return previous;
            }
        };
    } // namespace

    Tape::SwapGraphStatistics_ Tape::SwapGraphStatistics() { return swapGraphStatistics; }

    void Tape::SwapGraph_::CountEvaluation() { ++swapGraphStatistics.evaluations_; }

    Tape::SwapGraph_ Tape::SwapGraph_::Build(const Vector_<Handle_<YCInstrument_::Rate_>>& rates, const CollateralType_& collateral) {
        const auto count = EligibleCoupons(rates, collateral);
        if (count == 0)
            return {};
        SwapGraphBuilder_ builder;
        auto& graph = builder.graph_;
        for (const auto& rate : rates) {
            const auto& swap = static_cast<const Dal::SwapRate_&>(*rate);
            const auto fixed = builder.Leg(swap, swap.fixedPeriods_, false);
            const auto floating = builder.Leg(swap, swap.floatPeriods_, true);
            if (!fixed || !floating)
                return {};
            graph.outputs_.push_back({fixed, floating});
        }
        if (builder.nodes_.size() == count)
            return {};
        ++swapGraphStatistics.builds_;
        swapGraphStatistics.coupons_ += count;
        swapGraphStatistics.nodes_ += builder.nodes_.size();
        return std::move(builder.graph_);
    }

    namespace Tape {
        // Curve-source policies for the templated rates: where the forecast and discount curves come
        // from. The single-curve source reads forecast == discount == ctx.curve_ (Phase A, guaranteed
        // by EligibleForAnalyticJacobian); the joint-block source routes through the projection block.
        template <class T_>
        struct YCCtxSource_ {
            using ctx_t = YCCtx_<T_>;
            using base_t = Rate_<T_>;

            static const DiscountCurve_<T_>& Discount(const YCCtx_<T_>& ctx, const RateIndexConvention_&) { return ctx.curve_; }
            static const DiscountCurve_<T_>& Forecast(const YCCtx_<T_>& ctx, const RateIndexConvention_&) { return ctx.curve_; }
        };

        template <class T_>
        struct JointBlockSource_ {
            using ctx_t = JointCurveBlock_<T_>;
            using base_t = JointRate_<T_>;

            static const DiscountCurve_<T_>& Discount(const JointCurveBlock_<T_>& block, const RateIndexConvention_& convention) {
                return block.Discount(convention.collateral_);
            }
            static const DiscountCurve_<T_>& Forecast(const JointCurveBlock_<T_>& block, const RateIndexConvention_& convention) {
                return ForecastCurve(block, convention);
            }
        };

        template <class T_, class Src_>
        class DepositRate_ : public Src_::base_t {
            SchedulePeriod_ period_;
            RateIndexConvention_ convention_;
        public:
            DepositRate_(const Date_& start, const Date_& maturity, const RateIndexConvention_& convention)
                : period_(BuildSinglePeriodSchedule(start, maturity, convention, CouponMonths(start, maturity))), convention_(convention) {}

            T_ operator()(const typename Src_::ctx_t& ctx) const override {
                return DepositRateFromCurves(Src_::Forecast(ctx, convention_), period_, convention_.dayBasis_);
            }
        };

        template <class T_, class Src_>
        class ForwardRate_ : public Src_::base_t {
            SchedulePeriod_ period_;
            double convexityAdjustment_;
            RateIndexConvention_ convention_;
        public:
            ForwardRate_(const Date_& start,
                          const Date_& maturity,
                          double convexityAdjustment,
                          const RateIndexConvention_& convention)
                : period_(BuildSinglePeriodSchedule(start, maturity, convention, SinglePeriodCouponMonths(convention, start, maturity))),
                  convexityAdjustment_(convexityAdjustment),
                  convention_(convention) {}

            T_ operator()(const typename Src_::ctx_t& ctx) const override {
                return ForwardRateFromCurves(Src_::Forecast(ctx, convention_), period_, convention_.dayBasis_, convexityAdjustment_);
            }
        };

        template <class T_, class Src_>
        class SwapRate_ : public Src_::base_t {
            Date_ tradeDate_;
            Vector_<CouponPeriod_> fixedPeriods_;
            Vector_<CouponPeriod_> floatPeriods_;
            RateIndexConvention_ floatIndexConvention_;
        public:
            SwapRate_(const Date_& tradeDate,
                       const Vector_<CouponPeriod_>& fixedPeriods,
                       const Vector_<CouponPeriod_>& floatPeriods,
                       const RateIndexConvention_& floatIndexConvention)
                : tradeDate_(tradeDate),
                  fixedPeriods_(fixedPeriods),
                  floatPeriods_(floatPeriods),
                  floatIndexConvention_(floatIndexConvention) {}

            T_ operator()(const typename Src_::ctx_t& ctx) const override {
                return SwapRateFromCurves(Src_::Discount(ctx, floatIndexConvention_),
                                          Src_::Forecast(ctx, floatIndexConvention_),
                                          tradeDate_,
                                          fixedPeriods_,
                                          floatPeriods_,
                                          floatIndexConvention_.dayBasis_);
            }
        };

        template <class T_> using DepositRateProj_ = DepositRate_<T_, JointBlockSource_<T_>>;
        template <class T_> using ForwardRateProj_ = ForwardRate_<T_, JointBlockSource_<T_>>;
        template <class T_> using SwapRateProj_ = SwapRate_<T_, JointBlockSource_<T_>>;
    } // namespace Tape

    Deposit_::Deposit_(const Date_& today, const Date_& maturity, double marketRate, const DayBasis_& basis)
        : Deposit_(today, today, maturity, marketRate, RateIndexConvention_{0, 0, false, PeriodLength_("3M"), basis}) {}

    Deposit_::Deposit_(const Date_& tradeDate,
                       const Date_& start,
                       const Date_& maturity,
                       double marketRate,
                       const RateIndexConvention_& convention)
        : tradeDate_(tradeDate), start_(start), maturity_(maturity), marketRate_(marketRate), convention_(convention) {}

    Deposit_::~Deposit_() = default;

    String_ Deposit_::Name() const { return "Deposit"; }

    pair<Date_, Date_> Deposit_::TimeSpan() const { return {start_, maturity_}; }

    Handle_<YCInstrument_::Rate_> Deposit_::Precompute(const Handle_<YieldCurve_>& funding_yc) const {
        return Handle_<Rate_>(new DepositRate_(start_, maturity_, convention_, funding_yc));
    }

    template <class T_> Handle_<Tape::Rate_<T_>> Deposit_::PrecomputeT() const {
        return Handle_<Tape::Rate_<T_>>(new Tape::DepositRate_<T_, Tape::YCCtxSource_<T_>>(start_, maturity_, convention_));
    }

    template <class T_> Handle_<Tape::JointRate_<T_>> Deposit_::PrecomputeProjectionT() const {
        return Handle_<Tape::JointRate_<T_>>(new Tape::DepositRateProj_<T_>(start_, maturity_, convention_));
    }

    FRA_::FRA_(const Date_& tradeDate,
               const Date_& start,
               const Date_& maturity,
               double marketRate,
               const RateIndexConvention_& convention)
        : tradeDate_(tradeDate), start_(start), maturity_(maturity), marketRate_(marketRate), convention_(convention) {}

    FRA_::~FRA_() = default;

    String_ FRA_::Name() const { return "FRA"; }

    pair<Date_, Date_> FRA_::TimeSpan() const { return {start_, maturity_}; }

    Handle_<YCInstrument_::Rate_> FRA_::Precompute(const Handle_<YieldCurve_>& funding_yc) const {
        return Handle_<Rate_>(new ForwardRate_(start_, maturity_, 0.0, convention_, funding_yc));
    }

    template <class T_> Handle_<Tape::Rate_<T_>> FRA_::PrecomputeT() const {
        return Handle_<Tape::Rate_<T_>>(new Tape::ForwardRate_<T_, Tape::YCCtxSource_<T_>>(start_, maturity_, 0.0, convention_));
    }

    template <class T_> Handle_<Tape::JointRate_<T_>> FRA_::PrecomputeProjectionT() const {
        return Handle_<Tape::JointRate_<T_>>(new Tape::ForwardRateProj_<T_>(start_, maturity_, 0.0, convention_));
    }

    Future_::Future_(const Date_& tradeDate,
                     const Date_& start,
                     const Date_& maturity,
                     double marketRate,
                     const RateIndexConvention_& convention,
                     double convexityAdjustment)
        : tradeDate_(tradeDate),
          start_(start),
          maturity_(maturity),
          marketRate_(marketRate),
          convexityAdjustment_(convexityAdjustment),
          convention_(convention) {}

    Future_::~Future_() = default;

    String_ Future_::Name() const { return "Future"; }

    pair<Date_, Date_> Future_::TimeSpan() const { return {start_, maturity_}; }

    Handle_<YCInstrument_::Rate_> Future_::Precompute(const Handle_<YieldCurve_>& funding_yc) const {
        return Handle_<Rate_>(new ForwardRate_(start_, maturity_, convexityAdjustment_, convention_, funding_yc));
    }

    template <class T_> Handle_<Tape::Rate_<T_>> Future_::PrecomputeT() const {
        return Handle_<Tape::Rate_<T_>>(new Tape::ForwardRate_<T_, Tape::YCCtxSource_<T_>>(start_, maturity_, convexityAdjustment_, convention_));
    }

    template <class T_> Handle_<Tape::JointRate_<T_>> Future_::PrecomputeProjectionT() const {
        return Handle_<Tape::JointRate_<T_>>(new Tape::ForwardRateProj_<T_>(start_, maturity_, convexityAdjustment_, convention_));
    }

    Swap_::Swap_(const Date_& today, const Date_& maturity, double marketRate, int freqMonths, const DayBasis_& basis)
        : Swap_(today,
                today,
                maturity,
                marketRate,
                RateLegConvention_{0, PeriodFromMonths(freqMonths), basis},
                RateIndexConvention_{0, 0, false, PeriodFromMonths(freqMonths), basis},
                RateLegConvention_{0, PeriodFromMonths(freqMonths), basis}) {}

    Swap_::Swap_(const Date_& tradeDate,
                 const Date_& start,
                 const Date_& maturity,
                 double marketRate,
                 const RateLegConvention_& fixedLegConvention,
                 const RateIndexConvention_& floatIndexConvention,
                 const RateLegConvention_& floatLegConvention)
        : tradeDate_(tradeDate),
          start_(start),
          maturity_(maturity),
          marketRate_(marketRate),
          fixedLegConvention_(fixedLegConvention),
          floatIndexConvention_(floatIndexConvention),
          floatLegConvention_(floatLegConvention) {}

    Swap_::~Swap_() = default;

    String_ Swap_::Name() const { return "Swap"; }

    pair<Date_, Date_> Swap_::TimeSpan() const { return {start_, maturity_}; }

    Handle_<YCInstrument_::Rate_> Swap_::Precompute(const Handle_<YieldCurve_>& funding_yc) const {
        const auto [fixedPeriods, floatPeriods] =
            BuildFixedAndFloatPeriods(start_, maturity_, fixedLegConvention_, floatLegConvention_, floatIndexConvention_);
        return Handle_<Rate_>(new SwapRate_(tradeDate_, fixedPeriods, floatPeriods, floatIndexConvention_, funding_yc));
    }

    template <class T_> Handle_<Tape::Rate_<T_>> Swap_::PrecomputeT() const {
        const auto [fixedPeriods, floatPeriods] =
            BuildFixedAndFloatPeriods(start_, maturity_, fixedLegConvention_, floatLegConvention_, floatIndexConvention_);
        return Handle_<Tape::Rate_<T_>>(
            new Tape::SwapRate_<T_, Tape::YCCtxSource_<T_>>(tradeDate_, fixedPeriods, floatPeriods, floatIndexConvention_));
    }

    template <class T_> Handle_<Tape::JointRate_<T_>> Swap_::PrecomputeProjectionT() const {
        const auto [fixedPeriods, floatPeriods] =
            BuildFixedAndFloatPeriods(start_, maturity_, fixedLegConvention_, floatLegConvention_, floatIndexConvention_);
        return Handle_<Tape::JointRate_<T_>>(new Tape::SwapRateProj_<T_>(tradeDate_, fixedPeriods, floatPeriods, floatIndexConvention_));
    }

    template Handle_<Tape::Rate_<Dal::AAD::Number_>> Deposit_::PrecomputeT<Dal::AAD::Number_>() const;
    template Handle_<Tape::Rate_<Dal::AAD::Number_>> FRA_::PrecomputeT<Dal::AAD::Number_>() const;
    template Handle_<Tape::Rate_<Dal::AAD::Number_>> Future_::PrecomputeT<Dal::AAD::Number_>() const;
    template Handle_<Tape::Rate_<Dal::AAD::Number_>> Swap_::PrecomputeT<Dal::AAD::Number_>() const;

    template Handle_<Tape::JointRate_<Dal::AAD::Number_>> Deposit_::PrecomputeProjectionT<Dal::AAD::Number_>() const;
    template Handle_<Tape::JointRate_<Dal::AAD::Number_>> FRA_::PrecomputeProjectionT<Dal::AAD::Number_>() const;
    template Handle_<Tape::JointRate_<Dal::AAD::Number_>> Future_::PrecomputeProjectionT<Dal::AAD::Number_>() const;
    template Handle_<Tape::JointRate_<Dal::AAD::Number_>> Swap_::PrecomputeProjectionT<Dal::AAD::Number_>() const;

    // Double instantiation exists so cross-family characterization tests can price through the
    // templated families in plain double arithmetic.
    template Handle_<Tape::Rate_<double>> Deposit_::PrecomputeT<double>() const;
    template Handle_<Tape::Rate_<double>> FRA_::PrecomputeT<double>() const;
    template Handle_<Tape::Rate_<double>> Future_::PrecomputeT<double>() const;
    template Handle_<Tape::Rate_<double>> Swap_::PrecomputeT<double>() const;

    template Handle_<Tape::JointRate_<double>> Deposit_::PrecomputeProjectionT<double>() const;
    template Handle_<Tape::JointRate_<double>> FRA_::PrecomputeProjectionT<double>() const;
    template Handle_<Tape::JointRate_<double>> Future_::PrecomputeProjectionT<double>() const;
    template Handle_<Tape::JointRate_<double>> Swap_::PrecomputeProjectionT<double>() const;

    template Handle_<Tape::Rate_<Dal::AAD::Jit::RecordNumber_>> Deposit_::PrecomputeT<Dal::AAD::Jit::RecordNumber_>() const;
    template Handle_<Tape::Rate_<Dal::AAD::Jit::RecordNumber_>> FRA_::PrecomputeT<Dal::AAD::Jit::RecordNumber_>() const;
    template Handle_<Tape::Rate_<Dal::AAD::Jit::RecordNumber_>> Future_::PrecomputeT<Dal::AAD::Jit::RecordNumber_>() const;
    template Handle_<Tape::Rate_<Dal::AAD::Jit::RecordNumber_>> Swap_::PrecomputeT<Dal::AAD::Jit::RecordNumber_>() const;

    template Handle_<Tape::JointRate_<Dal::AAD::Jit::RecordNumber_>> Deposit_::PrecomputeProjectionT<Dal::AAD::Jit::RecordNumber_>() const;
    template Handle_<Tape::JointRate_<Dal::AAD::Jit::RecordNumber_>> FRA_::PrecomputeProjectionT<Dal::AAD::Jit::RecordNumber_>() const;
    template Handle_<Tape::JointRate_<Dal::AAD::Jit::RecordNumber_>> Future_::PrecomputeProjectionT<Dal::AAD::Jit::RecordNumber_>() const;
    template Handle_<Tape::JointRate_<Dal::AAD::Jit::RecordNumber_>> Swap_::PrecomputeProjectionT<Dal::AAD::Jit::RecordNumber_>() const;

    namespace Tape {
        template <class T_>
        Handle_<JointRate_<T_>> ProjectionRateAt(const YCInstrument_& inst) {
            auto rate = VisitRate(
                inst, [](const Deposit_& d) { return d.PrecomputeProjectionT<T_>(); }, [](const FRA_& f) { return f.PrecomputeProjectionT<T_>(); },
                [](const Future_& fu) { return fu.PrecomputeProjectionT<T_>(); }, [](const Swap_& s) { return s.PrecomputeProjectionT<T_>(); });
            if (!rate) {
                if (const auto* basis = dynamic_cast<const BasisSwap_*>(&inst))
                    rate.reset(new JointBasisSwapRate_<T_>(*basis));
            }
            return rate;
        }

        template Handle_<JointRate_<Dal::AAD::Number_>> ProjectionRateAt<Dal::AAD::Number_>(const YCInstrument_&);
        template Handle_<JointRate_<double>> ProjectionRateAt<double>(const YCInstrument_&);
        template Handle_<JointRate_<Dal::AAD::Jit::RecordNumber_>> ProjectionRateAt<Dal::AAD::Jit::RecordNumber_>(const YCInstrument_&);
    } // namespace Tape

    OISSwap_::OISSwap_(const Date_& tradeDate,
                       const Date_& start,
                       const Date_& maturity,
                       double marketRate,
                       const RateLegConvention_& fixedLegConvention,
                       const RateIndexConvention_& overnightConvention,
                       const RateLegConvention_& floatLegConvention)
        : Swap_(tradeDate, start, maturity, marketRate, fixedLegConvention, overnightConvention, floatLegConvention) {}

    OISSwap_::~OISSwap_() = default;

    String_ OISSwap_::Name() const { return "OISSwap"; }

    BasisSwap_::BasisSwap_(const Date_& tradeDate,
                           const Date_& start,
                           const Date_& maturity,
                           double marketRate,
                           const RateIndexConvention_& spreadIndexConvention,
                           const RateLegConvention_& spreadLegConvention,
                           const RateIndexConvention_& referenceIndexConvention,
                           const RateLegConvention_& referenceLegConvention)
        : tradeDate_(tradeDate),
          start_(start),
          maturity_(maturity),
          marketRate_(marketRate),
          spreadIndexConvention_(spreadIndexConvention),
          spreadLegConvention_(spreadLegConvention),
          referenceIndexConvention_(referenceIndexConvention),
          referenceLegConvention_(referenceLegConvention) {}

    BasisSwap_::~BasisSwap_() = default;

    String_ BasisSwap_::Name() const { return "BasisSwap"; }

    pair<Date_, Date_> BasisSwap_::TimeSpan() const { return {start_, maturity_}; }

    Handle_<YCInstrument_::Rate_> BasisSwap_::Precompute(const Handle_<YieldCurve_>& funding_yc) const {
        return Handle_<Rate_>(new BasisSwapRate_(*this, funding_yc));
    }

    STIR_::STIR_(const Date_& today,
                 const Date_& start,
                 const Date_& maturity,
                 double marketRate,
                 const DayBasis_& basis)
        : STIR_(today, start, maturity, marketRate, RateIndexConvention_{0, 0, false, PeriodLength_("3M"), basis}) {}

    STIR_::STIR_(const Date_& tradeDate,
                 const Date_& start,
                 const Date_& maturity,
                 double marketRate,
                 const RateIndexConvention_& convention)
        : FRA_(tradeDate, start, maturity, marketRate, convention) {}

    STIR_::~STIR_() = default;

    String_ STIR_::Name() const { return "STIR"; }

} // namespace Dal
