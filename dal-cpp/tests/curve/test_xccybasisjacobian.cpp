#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/piecewiseconstant.hpp>
#include <dal/curve/piecewiselinear.hpp>
#include <dal/curve/ratecashflowpricing_internal.hpp>
#include <dal/curve/rateparameterjacobian.hpp>
#include <dal/curve/xccycalibration.hpp>
#include <dal/curve/xccyfxspotrefit.hpp>
#include <dal/curve/xccypricing.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/curve/ycimp.hpp>
#include <dal/curve/ycpwlf.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/platform.hpp>
#include <dal/protocol/collateraltype.hpp>
#include <dal/storage/_repository.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/daybasis.hpp>
#include <dal/time/periodlength.hpp>
#include <limits>
#include <string>

using namespace Dal;

namespace {
    Handle_<DiscountCurve_> MakeFlatCurve(const String_& name, const String_& ccy, const Date_& today, double rate) {
        const Vector_<Date_> knots = {
            Date::AddMonths(today, 6),
            Date::AddMonths(today, 12),
            Date::AddMonths(today, 24),
            Date::AddMonths(today, 36),
        };
        const Vector_<> values(knots.size(), rate);
        return Handle_<DiscountCurve_>(NewDiscountPWLF(name, ccy, PiecewiseLinear_(knots, values, values)));
    }

    Handle_<CurveBlock_> MakeBlock(const String_& name, const String_& ccy, const Date_& today, double rate) {
        return Handle_<CurveBlock_>(new CurveBlock_(MakeFlatCurve(name, ccy, today, rate)));
    }

    CrossCurrencySwapConfig_ MtmConfig() {
        RateIndexConvention_ index;
        index.useProjectionCurve_ = true;
        index.forecastTenor_ = PeriodLength_("3M");
        index.dayBasis_ = DayBasis_("ACT_365F");
        index.collateral_ = CollateralType_(CollateralType_::Value_::OIS);

        RateLegConvention_ leg;
        leg.paymentFrequency_ = PeriodLength_("3M");
        leg.dayBasis_ = DayBasis_("ACT_365F");

        CrossCurrencySwapConfig_ result;
        result.pair_ = CurrencyPair_(Ccy_("USD"), Ccy_("EUR"));
        result.domesticNotional_ = 110.0;
        result.foreignNotional_ = 100.0;
        result.convention_.initialNotionalExchange_ = true;
        result.convention_.finalNotionalExchange_ = true;
        result.convention_.spreadOnForeignLeg_ = true;
        result.convention_.domesticIndex_ = index;
        result.convention_.foreignIndex_ = index;
        result.convention_.domesticLeg_ = leg;
        result.convention_.foreignLeg_ = leg;
        result.notionalMode_ = XccyNotionalMode_::Value_::MARK_TO_MARKET;
        result.fxReset_.fixingLag_ = 0;
        result.fxReset_.fixingHour_ = 11;
        result.fxReset_.fixingMinute_ = 0;
        result.domesticRateFixing_ = {"USD-XCCY-JAC", 11, 0};
        result.foreignRateFixing_ = {"EUR-XCCY-JAC", 11, 0};
        return result;
    }

    Handle_<CrossCurrencySwap_> QuoteSwap(const Date_& tradeDate,
                                          const Date_& start,
                                          const Date_& maturity,
                                          const CrossCurrencySwapConfig_& config,
                                          const CrossCurrencyMarket_& market) {
        const CrossCurrencySwap_ prototype(tradeDate, start, maturity, 0.0, config);
        const double quote = (*prototype.Precompute())(market);
        return Handle_<CrossCurrencySwap_>(new CrossCurrencySwap_(tradeDate, start, maturity, quote, config));
    }

    struct Fixture_ {
        CrossCurrencyCalibrationSpec_ spec_;
        MarketFixingSnapshot_::values_t fixingValues_;
        Vector_<> trueParameters_;
    };

    String_ EscapeRegex(const String_& value) {
        static const String_ specials("\\.^$|()[]{}*+?");
        String_ result;
        for (const char ch : value) {
            if (specials.find(ch) != String_::npos)
                result.push_back('\\');
            result.push_back(ch);
        }
        return result;
    }

    class ScopedGlobalFixingHistoryRestore_ {
        Vector_<pair<String_, FixHistory_>> saved_;

    public:
        explicit ScopedGlobalFixingHistoryRestore_(const MarketFixingSnapshot_::values_t& values) {
            for (const auto& indexHistory : values)
                saved_.push_back({indexHistory.first, Global::Fixings_().History(indexHistory.first)});
        }

        ~ScopedGlobalFixingHistoryRestore_() {
            for (const auto& saved : saved_) {
                if (saved.second.vals_.empty())
                    (void)ObjectAccess_::Erase(EscapeRegex(String_("##GLOBAL##FixingsFor:") + saved.first + String_("~")));
                else
                    XGLOBAL::StoreFixings(saved.first, saved.second, false);
            }
        }
    };

    void StoreGlobalFixings(const MarketFixingSnapshot_::values_t& values) {
        for (const auto& indexHistory : values) {
            FixHistory_ history;
            for (const auto& fixing : indexHistory.second)
                history.vals_.push_back(fixing);
            XGLOBAL::StoreFixings(indexHistory.first, history, false);
        }
    }

    void AssertCapturedFixingsAndReplaceGlobals(const Handle_<MarketFixingSnapshot_>& snapshot, const MarketFixingSnapshot_::values_t& expected) {
        for (const auto& indexHistory : expected) {
            for (const auto& fixing : indexHistory.second)
                ASSERT_NEAR(snapshot->Require(indexHistory.first, fixing.first, "captured calibration fixing"), fixing.second, 1.0e-12);

            FixHistory_ replacement;
            for (const auto& fixing : indexHistory.second)
                replacement.vals_.push_back({fixing.first, fixing.second + 0.10});
            XGLOBAL::StoreFixings(indexHistory.first, replacement, false);
        }
    }

    void AssertSnapshotFixings(const Handle_<MarketFixingSnapshot_>& snapshot, const MarketFixingSnapshot_::values_t& expected) {
        for (const auto& indexHistory : expected)
            for (const auto& fixing : indexHistory.second)
                ASSERT_NEAR(snapshot->Require(indexHistory.first, fixing.first, "immutable calibration fixing"), fixing.second, 1.0e-12);
    }

    Fixture_ MakeFixture() {
        Fixture_ result;
        const Date_ valuationDate(2025, 1, 16);
        const DateTime_ valuationTime(valuationDate, 9, 0);
        const Ccy_ collateral("USD");
        const auto domestic = MakeBlock("usd_jac", "USD", valuationDate, 0.02);
        const auto foreign = MakeBlock("eur_jac", "EUR", valuationDate, 0.01);
        const auto config = MtmConfig();

        const Date_ startedDate(2024, 10, 15);
        const DateTime_ historicalFixing(Date::AddMonths(startedDate, 3), 11, 0);
        result.fixingValues_[config.domesticRateFixing_.indexName_][historicalFixing] = 0.04;
        result.fixingValues_[config.foreignRateFixing_.indexName_][historicalFixing] = 0.03;
        result.fixingValues_[FxIndexName(config.pair_)][historicalFixing] = 1.20;
        const Handle_<MarketFixingSnapshot_> fixings(new MarketFixingSnapshot_(result.fixingValues_));

        const Date_ futureStart = Date::AddMonths(valuationDate, 1);
        const Vector_<Date_> knotDates = {
            Date::AddMonths(startedDate, 12),
            Date::AddMonths(futureStart, 12),
            Date::AddMonths(futureStart, 18),
        };
        // Swap maturities sit 12M beyond their knots: a piecewise-constant forward applies to
        // the right of its knot, so a maturity at the last knot would leave that forward
        // unconstrained and the residual Jacobian rank-deficient.
        const Vector_<Date_> maturities = {
            Date::AddMonths(startedDate, 24),
            Date::AddMonths(futureStart, 24),
            Date::AddMonths(futureStart, 30),
        };
        result.trueParameters_ = {0.0010, 0.0020, 0.0030};
        CrossCurrencyMarket_ quoteMarket(domestic, foreign, 1.10, valuationTime, collateral, fixings);
        quoteMarket.SetBasisCurve(
            Handle_<DiscountCurve_>(NewDiscountPWC("known_jac_basis", "USD", PiecewiseConstant_(knotDates, result.trueParameters_))));

        result.spec_.today_ = valuationDate;
        result.spec_.valuationTime_ = valuationTime;
        result.spec_.collateralCurrency_ = collateral;
        result.spec_.fixings_ = fixings;
        result.spec_.basisPair_ = config.pair_;
        result.spec_.domesticCurveBlock_ = domestic;
        result.spec_.foreignCurveBlock_ = foreign;
        result.spec_.fxSpot_ = 1.10;
        result.spec_.knotDates_ = knotDates;
        result.spec_.initialGuess_ = 0.0;
        result.spec_.tolerance_ = 1.0e-10;
        result.spec_.instruments_ = {
            QuoteSwap(startedDate, startedDate, maturities[0], config, quoteMarket),
            QuoteSwap(valuationDate, futureStart, maturities[1], config, quoteMarket),
            QuoteSwap(valuationDate, futureStart, maturities[2], config, quoteMarket),
        };
        return result;
    }

    Fixture_ MakeLadderFixture(int instrumentCount, int maturityOffsetMonths = 0) {
        Fixture_ result;
        const Date_ valuationDate(2025, 1, 16);
        const DateTime_ valuationTime(valuationDate, 9, 0);
        const Ccy_ collateral("USD");
        const auto domestic = MakeBlock("usd_ladder", "USD", valuationDate, 0.02);
        const auto foreign = MakeBlock("eur_ladder", "EUR", valuationDate, 0.01);
        const auto config = MtmConfig();
        const Handle_<MarketFixingSnapshot_> fixings(new MarketFixingSnapshot_());

        result.trueParameters_.reserve(instrumentCount);
        result.spec_.knotDates_.reserve(instrumentCount);
        for (int i = 0; i < instrumentCount; ++i) {
            result.spec_.knotDates_.push_back(Date::AddMonths(valuationDate, 24 * (i + 1)));
            result.trueParameters_.push_back(0.0020);
        }

        CrossCurrencyMarket_ quoteMarket(domestic, foreign, 1.10, valuationTime, collateral, fixings);
        quoteMarket.SetBasisCurve(Handle_<DiscountCurve_>(
            NewDiscountPWC("known_ladder_basis", "USD", PiecewiseConstant_(result.spec_.knotDates_, result.trueParameters_))));

        result.spec_.today_ = valuationDate;
        result.spec_.valuationTime_ = valuationTime;
        result.spec_.collateralCurrency_ = collateral;
        result.spec_.fixings_ = fixings;
        result.spec_.basisPair_ = config.pair_;
        result.spec_.domesticCurveBlock_ = domestic;
        result.spec_.foreignCurveBlock_ = foreign;
        result.spec_.fxSpot_ = 1.10;
        result.spec_.initialGuess_ = result.trueParameters_.front();
        result.spec_.tolerance_ = 1.0e-10;
        result.spec_.maxEvaluations_ = 500;
        for (int i = 0; i < instrumentCount; ++i) {
            const Date_ maturity = Date::AddMonths(valuationDate, 24 * (i + 1) + maturityOffsetMonths);
            result.spec_.instruments_.push_back(QuoteSwap(valuationDate, valuationDate, maturity, config, quoteMarket));
        }
        return result;
    }

    Vector_<> Parameters(const CrossCurrencyCalibrationResult_& result, const CurrencyPair_& pair) {
        const auto* basis = dynamic_cast<const Tape::DiscountPWC_<double>*>(result.basisCurves_.at(pair).get());
        REQUIRE(basis, "Expected a PWC basis curve in staged XCCY sensitivity fixture");
        return basis->FRight();
    }

    CrossCurrencyCalibrationSpec_ BumpQuote(const CrossCurrencyCalibrationSpec_& spec, int instrumentIndex, double bump) {
        CrossCurrencyCalibrationSpec_ result = spec;
        const auto& original = spec.instruments_[instrumentIndex];
        const auto span = original->TimeSpan();
        result.instruments_[instrumentIndex] = Handle_<CrossCurrencySwap_>(
            new CrossCurrencySwap_(span.first, span.first, span.second, original->MarketRate() + bump, original->Config()));
        return result;
    }

    Vector_<> Residuals(const CrossCurrencyCalibrationSpec_& spec, const Vector_<>& parameters) {
        CrossCurrencyMarket_ market(spec.domesticCurveBlock_, spec.foreignCurveBlock_, spec.fxSpot_, spec.valuationTime_, spec.collateralCurrency_,
                                    spec.fixings_);
        market.SetBasisCurve(Handle_<DiscountCurve_>(
            NewDiscountPWC("bumped_jac_basis", spec.basisPair_.domestic_.String(), PiecewiseConstant_(spec.knotDates_, parameters))));
        Vector_<> result;
        for (const auto& instrument : spec.instruments_)
            result.push_back((*instrument->Precompute())(market)-instrument->MarketRate());
        return result;
    }

    Matrix_<> CentralJacobian(const CrossCurrencyCalibrationSpec_& spec, const Vector_<>& parameters) {
        constexpr double h = 1.0e-6;
        Matrix_<> result(static_cast<int>(spec.instruments_.size()), static_cast<int>(parameters.size()));
        for (int column = 0; column < static_cast<int>(parameters.size()); ++column) {
            auto up = parameters;
            auto down = parameters;
            up[column] += h;
            down[column] -= h;
            const Vector_<> upResiduals = Residuals(spec, up);
            const Vector_<> downResiduals = Residuals(spec, down);
            for (int row = 0; row < static_cast<int>(spec.instruments_.size()); ++row)
                result(row, column) = (upResiduals[row] - downResiduals[row]) / (2.0 * h);
        }
        return result;
    }

    void AssertCalibrationFailsWith(const CrossCurrencyCalibrationSpec_& spec, const std::string& expected) {
        try {
            static_cast<void>(CalibrateCrossCurrencyMarket(spec));
            FAIL() << "Expected staged XCCY calibration to fail with " << expected;
        } catch (const Dal::Exception_& exception) {
            ASSERT_NE(std::string(exception.what()).find(expected), std::string::npos) << exception.what();
        }
    }

    RateTradeDefinition_ RefitTrade(const CrossCurrencyCalibrationSpec_& spec, XccyNotionalMode_ mode) {
        const auto& instrument = *spec.instruments_.front();
        auto config = instrument.Config();
        config.notionalMode_ = mode;
        const auto [start, end] = instrument.TimeSpan();
        return {"swap",
                RateInstrumentType_("XCCY"),
                instrument.TradeDate(),
                start,
                end,
                config.pair_.domestic_,
                XccyTradeTerms_{2.0, 0.002, true, false, config}};
    }

    RatePricingMarket_ PricingMarket(const CrossCurrencyCalibrationResult_& result) {
        const auto& market = result.market_;
        return {market.ValuationTime(), market.DomesticCcy(), {}, std::make_shared<CrossCurrencyMarket_>(market), market.Fixings()};
    }

    void AssertUnchangedSpotRisk(const CrossCurrencyCalibrationResult_& base,
                                 const RateTradeDefinition_& trade,
                                 const XccyFxSpotRefitDeltaResult_& before) {
        const auto rows = XccyFxSpotRefitDeltaBatch({trade}, base, 1e-4);
        ASSERT_EQ(rows.size(), 1u);
        const auto& after = rows.front();
        ASSERT_EQ(before.status_, "OK");
        ASSERT_EQ(after.status_, "OK");
        ASSERT_EQ(after.fixed_.delta_, before.fixed_.delta_);
        ASSERT_EQ(after.refitDelta_, before.refitDelta_);
        ASSERT_EQ(after.difference_, before.difference_);
        ASSERT_EQ(after.fixed_.pv_, before.fixed_.pv_);
        ASSERT_EQ(after.up_.pv_, before.up_.pv_);
        ASSERT_EQ(after.down_.pv_, before.down_.pv_);
        ASSERT_EQ(XccyFxSpotDelta(trade, PricingMarket(base)).delta_, before.fixed_.delta_);
    }

    struct StagedNodeMarket_ {
        RateTradeDefinition_ trade_;
        RatePricingMarket_ market_, reference_;
        std::array<std::shared_ptr<Tape::DiscountPWC_<double>>, 5> curves_;
    };

    StagedNodeMarket_ MakeStagedNodeMarket() {
        auto config = MtmConfig();
        config.notionalMode_ = XccyNotionalMode_::Value_::FIXED;
        const Date_ today(2025, 1, 16), start(2025, 4, 16), end(2027, 4, 16);
        const auto curve = [&](const String_& ccy, double rate) {
            return std::make_shared<Tape::DiscountPWC_<double>>(ccy, ccy, Vector_<Date_>{end}, Vector_<>{rate});
        };
        const auto usd = curve("USD", 0.04), usd3m = curve("USD", 0.04), eur = curve("EUR", 0.03), eur3m = curve("EUR", 0.03);
        const CollateralType_ ois("OIS");
        const PeriodLength_ tenor("3M");
        const auto block = [&](const String_& ccy, const auto& discount, const auto& forecast) {
            return Handle_<CurveBlock_>(
                new CurveBlock_(ccy, ccy, {{ois, Handle_<DiscountCurve_>(discount)}}, {{tenor, Handle_<DiscountCurve_>(forecast)}}));
        };
        CrossCurrencyCalibrationSpec_ spec;
        spec.today_ = today;
        spec.basisPair_ = config.pair_;
        spec.fxSpot_ = 1.10;
        spec.domesticCurveBlock_ = block("USD", usd, usd3m);
        spec.foreignCurveBlock_ = block("EUR", eur, eur3m);
        spec.instruments_ = {Handle_<CrossCurrencySwap_>(new CrossCurrencySwap_(today, start, end, 0.001, config))};
        spec.knotDates_ = {end};
        const auto base = CalibrateCrossCurrencyMarket(spec);
        const auto trade = RefitTrade(spec, config.notionalMode_);
        auto market = PricingMarket(base);
        market.curveComponents_ = {{"usd", Handle_<DiscountCurve_>(usd)},         {"usd3m", Handle_<DiscountCurve_>(usd3m)},
                                   {"eur", Handle_<DiscountCurve_>(eur)},         {"eur3m", Handle_<DiscountCurve_>(eur3m)},
                                   {"basis", base.basisCurves_.at(config.pair_)}, {"unused", Handle_<DiscountCurve_>(curve("USD", 0.04))}};
        // Bump the original curves in a separate live market, leaving the calibrated market untouched.
        const auto basis = curve("USD", Parameters(base, config.pair_).front());
        auto live = std::make_shared<CrossCurrencyMarket_>(spec.domesticCurveBlock_, spec.foreignCurveBlock_, spec.fxSpot_, DateTime_(today),
                                                           config.pair_.domestic_);
        live->SetBasisCurve(Handle_<DiscountCurve_>(basis));
        auto reference = market;
        reference.xccyMarket_ = live;
        return {trade, market, reference, {usd, usd3m, eur, eur3m, basis}};
    }

    RatePricingMarket_ FrozenComponents(const RatePricingMarket_& market) {
        auto result = market;
        const auto& domestic = market.xccyMarket_->DomesticBlock();
        const auto& foreign = market.xccyMarket_->ForeignBlock();
        result.curveComponents_["usd"] = domestic.DiscountCurves().at(CollateralType_("OIS"));
        result.curveComponents_["usd3m"] = domestic.ForwardCurves().at(PeriodLength_("3M"));
        result.curveComponents_["eur"] = foreign.DiscountCurves().at(CollateralType_("OIS"));
        result.curveComponents_["eur3m"] = foreign.ForwardCurves().at(PeriodLength_("3M"));
        return result;
    }

    void AssertUsdJacobian(const RateTradeDefinition_& trade, const RatePricingMarket_& market, double expected) {
        const Vector_<RateCurveParameterCoordinate_> axis{{"usd", 0}};
        const auto risk = RateTradeNodeSensitivities(trade, market, "usd");
        ASSERT_TRUE(risk.eligible_) << risk.reason_;
        ASSERT_EQ(risk.gradient_.size(), 1u);
        ASSERT_NEAR(risk.gradient_[0], expected, 1e-7);
        const auto descriptor = CaptureRateStructuralJacobian({trade}, market, axis);
        ASSERT_TRUE(descriptor.Available()) << descriptor.Reason();
        ASSERT_EQ(descriptor.RowSupport(0), (Vector_<size_t>{0}));
        const auto dense = RateTradeParameterJacobian({trade}, market, axis);
        const auto compressed = ExecuteRateStructuralJacobian({trade}, market, PlanRateStructuralJacobian(descriptor));
        for (const auto* result : {&dense, &compressed}) {
            ASSERT_NEAR(result->prices_.front().pv_, risk.pv_, 1e-10);
            ASSERT_NEAR(result->jacobian_(0, 0), risk.gradient_[0], 1e-10);
            ASSERT_NEAR(result->jacobian_(0, 0), expected, 1e-7);
        }
    }
} // namespace

TEST(XccyFxSpotRefitTest, TestInputComponentsAddressFrozenNodeRisk) {
    const auto [trade, market, reference, curves] = MakeStagedNodeMarket();
    const Vector_<String_> keys{"usd", "usd3m", "eur", "eur3m", "basis"};
    const auto price = PriceRateTrade(trade, market);
    ASSERT_TRUE(price.succeeded_) << price.error_;
    ASSERT_EQ(price.dependencyComponentKeys_, keys);
    ASSERT_EQ(BuildRateCashflowPlan(trade, market).dependencyComponentKeys_, keys);
    const auto unrelated = RateTradeNodeSensitivities(trade, market, "unused");
    ASSERT_FALSE(unrelated.eligible_);
    ASSERT_EQ(unrelated.reason_, "TRADE_DOES_NOT_DEPEND_ON_COMPONENT");
    const auto cells = RateTradeNodeSensitivitiesBatch({trade}, market, keys);
    ASSERT_EQ(cells.size(), keys.size());
    auto direct = market;
    direct.curveComponents_["usd"] = market.xccyMarket_->DomesticBlock().DiscountCurves().at(CollateralType_("OIS"));
    ASSERT_EQ(BuildRateCashflowPlan(trade, direct).dependencyComponentKeys_, keys);
    ASSERT_EQ(RateTradeNodeSensitivities(trade, direct, "usd").gradient_, cells.front().result_.gradient_);
    size_t i = 0;
    for (const auto& target : curves) {
        SCOPED_TRACE(keys[i]);
        const auto& risk = cells[i].result_;
        ASSERT_TRUE(risk.eligible_) << risk.reason_;
        ASSERT_EQ(risk.gradient_.size(), 1u);
        ASSERT_NEAR(risk.pv_, price.pv_, 1e-10);
        const Vector_<> bump{1e-6};
        target->ApplyDX(bump.begin(), 1.);
        const auto high = PriceRateTrade(trade, reference);
        ASSERT_EQ(PriceRateTrade(trade, market).pv_, price.pv_);
        ASSERT_EQ(RateTradeNodeSensitivities(trade, market, keys[i]).gradient_, risk.gradient_);
        target->ApplyDX(bump.begin(), -2.);
        const auto low = PriceRateTrade(trade, reference);
        target->ApplyDX(bump.begin(), 1.);
        ASSERT_TRUE(high.succeeded_ && low.succeeded_);
        ASSERT_GT(std::abs(risk.gradient_[0]), 1e-6);
        ASSERT_NEAR(risk.gradient_[0], (high.pv_ - low.pv_) / (2 * bump[0]), 1e-7);
        ++i;
    }
}

TEST(XccyFxSpotRefitTest, TestUsdParameterJacobianWithOriginalAndFrozenHandles) {
    const auto [trade, market, reference, curves] = MakeStagedNodeMarket();
    const auto& usd = curves.front();
    const Vector_<> bump{1e-6};
    usd->ApplyDX(bump.begin(), 1.);
    const auto high = PriceRateTrade(trade, reference);
    usd->ApplyDX(bump.begin(), -2.);
    const auto low = PriceRateTrade(trade, reference);
    usd->ApplyDX(bump.begin(), 1.);
    ASSERT_TRUE(high.succeeded_ && low.succeeded_);
    const double expected = (high.pv_ - low.pv_) / (2. * bump[0]);
    ASSERT_GT(std::abs(expected), 1.);
    const auto frozen = FrozenComponents(market);
    auto both = frozen;
    both.curveComponents_["frozen_usd"] = frozen.curveComponents_.at("usd");
    both.curveComponents_["usd"] = market.curveComponents_.at("usd");
    AssertUsdJacobian(trade, market, expected);
    AssertUsdJacobian(trade, both, expected);
    AssertUsdJacobian(trade, frozen, expected);
    const Vector_<RateCurveParameterCoordinate_> axis{{"usd", 0}};
    const auto original = CaptureRateStructuralJacobian({trade}, market, axis);
    ASSERT_TRUE(SameRateStructuralJacobianStructure(original, CaptureRateStructuralJacobian({trade}, frozen, axis)));
    ASSERT_FALSE(SameRateStructuralJacobianStructure(original, CaptureRateStructuralJacobian({trade}, both, axis)));
    auto unrelated = market;
    unrelated.curveComponents_["usd"] = market.curveComponents_.at("unused");
    ASSERT_EQ(CaptureRateStructuralJacobian({trade}, unrelated, axis).Reason(), "RATE_STRUCTURAL_UNREGISTERED_CONSUMED_CURVE");
    ASSERT_THROW(static_cast<void>(RateTradeParameterJacobian({trade}, unrelated, axis)), Exception_);
    const Vector_<RateCurveParameterCoordinate_> duplicate{{"usd", 0}, {"frozen_usd", 0}};
    ASSERT_THROW(static_cast<void>(CaptureRateStructuralJacobian({trade}, both, duplicate)), Exception_);
    ASSERT_THROW(static_cast<void>(RateTradeParameterJacobian({trade}, both, duplicate)), Exception_);
}

TEST(XccyFxSpotRefitTest, TestUsdParameterJacobianKeepsSingleCurrencyRoute) {
    auto fixture = MakeStagedNodeMarket();
    const auto& swap = fixture.trade_;
    auto& market = fixture.market_;
    market.curveComponents_["frozen_usd"] = FrozenComponents(market).curveComponents_.at("usd");
    const auto deposit = [&](const String_& key) {
        const DepositTradeTerms_ terms{100., 0.05, true, MtmConfig().convention_.domesticIndex_, key};
        return RateTradeDefinition_{key, RateInstrumentType_("DEPOSIT"), swap.tradeDate_, swap.startDate_, swap.maturityDate_, Ccy_("USD"), terms};
    };
    const Vector_<RateTradeDefinition_> trades{swap, deposit("usd"), deposit("frozen_usd")};
    const Vector_<RateCurveParameterCoordinate_> axis{{"usd", 0}};
    const auto plan = PlanRateStructuralJacobian(CaptureRateStructuralJacobian(trades, market, axis));
    const Vector_<> shift{0.01};
    fixture.curves_.front()->ApplyDX(shift.begin(), 1.);
    const auto xccy = RateTradeNodeSensitivities(swap, market, "usd");
    const auto live = RateTradeNodeSensitivities(trades[1], market, "usd");
    const auto frozen = RateTradeNodeSensitivities(trades[2], market, "frozen_usd");
    ASSERT_TRUE(xccy.eligible_ && live.eligible_ && frozen.eligible_);
    ASSERT_NE(live.pv_, frozen.pv_);
    const auto dense = RateTradeParameterJacobian(trades, market, axis);
    const auto compressed = ExecuteRateStructuralJacobian(trades, market, plan);
    const auto single = RateTradeParameterJacobian({trades[1]}, market, axis);
    ASSERT_NEAR(single.jacobian_(0, 0), live.gradient_.front(), 1e-10);
    ASSERT_EQ(plan.Descriptor().RowSupport(0), (Vector_<size_t>{0}));
    ASSERT_EQ(plan.Descriptor().RowSupport(1), (Vector_<size_t>{0}));
    ASSERT_TRUE(plan.Descriptor().RowSupport(2).empty());
    for (const auto* result : {&dense, &compressed}) {
        ASSERT_NEAR(result->prices_[0].pv_, xccy.pv_, 1e-10);
        ASSERT_NEAR(result->prices_[1].pv_, live.pv_, 1e-10);
        ASSERT_NEAR(result->prices_[2].pv_, frozen.pv_, 1e-10);
        ASSERT_NEAR(result->jacobian_(0, 0), xccy.gradient_.front(), 1e-10);
        ASSERT_NEAR(result->jacobian_(1, 0), live.gradient_.front(), 1e-10);
        ASSERT_EQ(result->jacobian_(2, 0), 0.);
    }
}

TEST(XccyFxSpotRefitTest, TestQuoteMutationDoesNotChangeCalibratedRisk) {
    auto spec = MakeFixture().spec_;
    const auto swap = std::make_shared<CrossCurrencySwap_>(*spec.instruments_.front());
    spec.instruments_.front() = Handle_<CrossCurrencySwap_>(swap);
    const auto trade = RefitTrade(spec, XccyNotionalMode_::Value_::FIXED);
    const auto base = CalibrateCrossCurrencyMarket(spec);
    const auto before = XccyFxSpotRefitDeltaBatch({trade}, base, 1e-4);
    ASSERT_EQ(before.size(), 1u);
    const auto [start, end] = swap->TimeSpan();
    *swap = CrossCurrencySwap_(swap->TradeDate(), start, end, swap->MarketRate() + 1e-4, swap->Config());
    ASSERT_NE(swap->MarketRate(), base.diagnostics_.marketRates_.front());
    AssertUnchangedSpotRisk(base, trade, before.front());
}

TEST(XccyFxSpotRefitTest, TestNestedCurveMutationsDoNotChangeCalibratedRisk) {
    auto spec = MakeFixture().spec_;
    const auto& knots = spec.knotDates_;
    const Vector_<> usdRates(knots.size(), 0.02), eurRates(knots.size(), 0.01);
    const auto usd = std::make_shared<Tape::DiscountPWLF_<double>>("usd", "USD", knots, usdRates, usdRates);
    const auto eur = std::make_shared<Tape::DiscountPWLF_<double>>("eur", "EUR", knots, eurRates, eurRates);
    const PiecewiseConstant_ zeroSpread(knots, Vector_<>(knots.size(), 0.0));
    const Handle_<DiscountCurve_> discount(NewDiscountPWC("usd_ois", "USD", zeroSpread, Handle_<DiscountCurve_>(usd)));
    const Handle_<DiscountCurve_> forecast(NewDiscountPWC("eur_3m", "EUR", zeroSpread, Handle_<DiscountCurve_>(eur)));
    spec.domesticCurveBlock_.reset(new CurveBlock_(discount));
    spec.foreignCurveBlock_.reset(
        new CurveBlock_("eur", "EUR", spec.foreignCurveBlock_->DiscountCurves(), {{PeriodLength_("3M"), forecast}}, DayBasis_("ACT_360")));
    const auto trade = RefitTrade(spec, XccyNotionalMode_::Value_::MARK_TO_MARKET);
    const auto base = CalibrateCrossCurrencyMarket(spec);
    ASSERT_EQ(base.market_.ForeignBlock().LiborBasis(), DayBasis_("ACT_360"));
    auto market = PricingMarket(base);
    market.curveComponents_ = {{"usd", Handle_<DiscountCurve_>(usd)}, {"eur", Handle_<DiscountCurve_>(eur)}};
    ASSERT_TRUE(BuildRateCashflowPlan(trade, market).dependencyComponentKeys_.empty());
    const Vector_<String_> keys{"usd", "eur"};
    const auto joint = RateCashflowPricingInternal::JointNodeSensitivitiesBatch({trade}, market, keys);
    ASSERT_EQ(joint.size(), keys.size());
    for (const auto& cell : joint) {
        ASSERT_TRUE(cell.result_.eligible_) << cell.result_.reason_;
        ASSERT_TRUE(std::any_of(cell.result_.gradient_.begin(), cell.result_.gradient_.end(), [](double g) { return std::abs(g) > 1e-6; }));
    }
    const auto before = XccyFxSpotRefitDeltaBatch({trade}, base, 1e-4);
    ASSERT_EQ(before.size(), 1u);
    for (const auto& curve : {usd, eur}) {
        const Vector_<> bump(curve->NX(), 1e-4);
        curve->ApplyDX(bump.begin(), 1.0);
        AssertUnchangedSpotRisk(base, trade, before.front());
        const auto after = RateCashflowPricingInternal::JointNodeSensitivitiesBatch({trade}, market, keys);
        ASSERT_EQ(after.size(), joint.size());
        for (size_t i = 0; i < joint.size(); ++i)
            ASSERT_EQ(after[i].result_.gradient_, joint[i].result_.gradient_);
        curve->ApplyDX(bump.begin(), -1.0);
    }
}

TEST(XccyFxSpotRefitTest, TestReferenceBackedBlockRetainsCurveAndDayBasis) {
    auto spec = MakeFixture().spec_;
    const auto usd = MakeFlatCurve("usd", "USD", spec.today_, 0.02);
    spec.domesticCurveBlock_.reset(new CurveBlock_(*usd, DayBasis_("ACT_360")));
    const auto base = CalibrateCrossCurrencyMarket(spec);
    ASSERT_EQ(base.market_.DomesticBlock().LiborBasis(), DayBasis_("ACT_360"));
    const auto& curve = base.market_.DomesticDiscountCurve(CollateralType_(CollateralType_::Value_::OIS));
    ASSERT_NE(&curve, usd.get());
    ASSERT_EQ(curve(spec.today_, spec.knotDates_.back()), (*usd)(spec.today_, spec.knotDates_.back()));
    const auto rows = XccyFxSpotRefitDeltaBatch({RefitTrade(spec, XccyNotionalMode_::Value_::FIXED)}, base, 1e-4);
    ASSERT_EQ(rows.size(), 1u);
    ASSERT_EQ(rows.front().status_, "OK") << rows.front().fixed_.error_;
}

TEST(XccyFxSpotRefitTest, TestTwoCalibrationsMatchIndependentRepricing) {
    const auto spec = MakeFixture().spec_;
    const auto base = CalibrateCrossCurrencyMarket(spec);
    const Vector_<RateTradeDefinition_> trades = {RefitTrade(spec, XccyNotionalMode_::Value_::FIXED),
                                                  RefitTrade(spec, XccyNotionalMode_::Value_::RESETTABLE),
                                                  RefitTrade(spec, XccyNotionalMode_::Value_::MARK_TO_MARKET)};
    constexpr double H = 5e-5;
    const int before = CurveCalibrationInvocationCount();
    const auto rows = XccyFxSpotRefitDeltaBatch(trades, base, H);
    ASSERT_EQ(CurveCalibrationInvocationCount() - before, 2);
    ASSERT_EQ(rows.size(), trades.size());
    const auto half = XccyFxSpotRefitDeltaBatch(trades, base, H / 2);
    ASSERT_EQ(half.size(), trades.size());
    auto bumped = spec;
    bumped.fxSpot_ += H;
    const auto up = CalibrateCrossCurrencyMarket(bumped);
    bumped.fxSpot_ = spec.fxSpot_ - H;
    const auto down = CalibrateCrossCurrencyMarket(bumped);
    for (size_t i = 0; i < trades.size(); ++i) {
        const auto& row = rows[i];
        const auto fixed = XccyFxSpotDelta(trades[i], PricingMarket(base));
        ASSERT_TRUE(fixed.delta_) << fixed.error_;
        ASSERT_EQ(row.fixed_.delta_, fixed.delta_);
        ASSERT_EQ(row.up_.status_, "OK") << row.up_.error_;
        ASSERT_EQ(row.down_.status_, "OK") << row.down_.error_;
        ASSERT_EQ(row.up_.maxAbsResidual_, up.diagnostics_.maxAbsResidual_);
        ASSERT_EQ(row.down_.maxAbsResidual_, down.diagnostics_.maxAbsResidual_);
        ASSERT_LE(*row.up_.maxAbsResidual_, spec.tolerance_);
        ASSERT_LE(*row.down_.maxAbsResidual_, spec.tolerance_);
        const auto high = PriceRateTrade(trades[i], PricingMarket(up));
        const auto low = PriceRateTrade(trades[i], PricingMarket(down));
        ASSERT_TRUE(high.succeeded_) << high.error_;
        ASSERT_TRUE(low.succeeded_) << low.error_;
        const double expected = (high.pv_ - low.pv_) / (2 * H);
        ASSERT_TRUE(row.refitDelta_);
        ASSERT_TRUE(row.difference_);
        ASSERT_NEAR(*row.refitDelta_, expected, 1e-9);
        ASSERT_NEAR(*row.difference_, expected - *fixed.delta_, 1e-9);
        ASSERT_TRUE(half[i].refitDelta_);
        ASSERT_NEAR(*row.refitDelta_, *half[i].refitDelta_, 2e-6);
    }
}

TEST(XccyFxSpotRefitTest, TestOneSideExhaustsEvaluationBudget) {
    auto fixture = MakeFixture();
    auto& spec = fixture.spec_;
    constexpr double H = 1e-4;
    // The down shock returns to the quoted market. Only the up shock needs a second evaluation.
    spec.initialGuessPerNode_ = fixture.trueParameters_;
    spec.maxEvaluations_ = 1;
    spec.fxSpot_ += H;
    spec.tolerance_ = 1.1 * ResidualStats(Residuals(spec, fixture.trueParameters_)).maxAbsResidual_;
    const auto base = CalibrateCrossCurrencyMarket(spec);
    const auto trade = RefitTrade(spec, XccyNotionalMode_::Value_::MARK_TO_MARKET);
    const int before = CurveCalibrationInvocationCount();
    const auto rows = XccyFxSpotRefitDeltaBatch({trade, trade}, base, H);
    ASSERT_EQ(CurveCalibrationInvocationCount() - before, 2);
    ASSERT_EQ(rows.size(), 2u);
    for (const auto& row : rows) {
        ASSERT_EQ(row.status_, "REFIT_FAILED");
        ASSERT_TRUE(row.fixed_.delta_);
        ASSERT_EQ(row.fixed_.delta_, XccyFxSpotDelta(trade, PricingMarket(base)).delta_);
        ASSERT_EQ(row.up_.status_, "NOT_CONVERGED");
        ASSERT_FALSE(row.up_.error_.empty());
        ASSERT_FALSE(row.up_.pv_);
        ASSERT_FALSE(row.up_.maxAbsResidual_);
        ASSERT_EQ(row.down_.status_, "OK");
        ASSERT_TRUE(row.down_.pv_);
        ASSERT_TRUE(row.down_.maxAbsResidual_);
        ASSERT_LE(*row.down_.maxAbsResidual_, spec.tolerance_);
        ASSERT_FALSE(row.refitDelta_);
        ASSERT_FALSE(row.difference_);
    }
}

TEST(XccyFxSpotRefitTest, TestResetAtValuationUsesCapturedSnapshotOnBothSides) {
    const auto fixture = MakeFixture();
    auto spec = fixture.spec_;
    auto trade = RefitTrade(spec, XccyNotionalMode_::Value_::MARK_TO_MARKET);
    trade.tradeDate_ = trade.startDate_ = Date_(2024, 10, 16);
    auto& terms = std::get<XccyTradeTerms_>(trade.terms_);
    auto& config = terms.config_;
    // With matched projections and discounting, only a domestic spread exposes the reset amount.
    terms.spreadOnForeignLeg_ = config.convention_.spreadOnForeignLeg_ = false;
    config.fxReset_.fixingHour_ = 9;
    const auto plan = BuildXccyCashflowPlan(trade.startDate_, trade.maturityDate_, config);
    ASSERT_EQ(plan.resets_.front().fxFixingTime_, spec.valuationTime_);
    auto history = fixture.fixingValues_;
    for (const auto& fixing : RequiredHistoricalFixings(plan, spec.valuationTime_))
        history[fixing.indexName_][fixing.fixingTime_] = 0.03;
    Vector_<> deltas;
    for (bool known : {false, true}) {
        if (known)
            history[FxIndexName(config.pair_)][spec.valuationTime_] = 1.35;
        spec.fixings_ = Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_(history));
        const auto base = CalibrateCrossCurrencyMarket(spec);
        constexpr double H = 1e-4;
        const auto rows = XccyFxSpotRefitDeltaBatch({trade}, base, H);
        ASSERT_EQ(rows.size(), 1u);
        const auto& row = rows.front();
        ASSERT_EQ(row.status_, "OK") << row.fixed_.error_ << row.up_.error_ << row.down_.error_;
        for (double bump : {H, -H}) {
            auto shifted = spec;
            shifted.fxSpot_ += bump;
            const auto expected = PriceRateTrade(trade, PricingMarket(CalibrateCrossCurrencyMarket(shifted)));
            ASSERT_TRUE(expected.succeeded_) << expected.error_;
            ASSERT_EQ((bump > 0 ? row.up_ : row.down_).pv_, expected.pv_);
        }
        ASSERT_TRUE(row.refitDelta_);
        deltas.push_back(*row.refitDelta_);
    }
    const double accrual = (Date_(2025, 4, 16) - spec.today_) / 365.;
    const double expected = terms.positionCount_ * config.foreignNotional_ * terms.contractSpread_ * accrual * std::exp(-.02 * accrual);
    ASSERT_NEAR(deltas[0] - deltas[1], expected, 1e-8);
}

TEST(XccyFxSpotRefitTest, TestInvalidStepsAndEmptyBatchDoNotRefit) {
    const auto spec = MakeFixture().spec_;
    const auto base = CalibrateCrossCurrencyMarket(spec);
    const auto trade = RefitTrade(spec, XccyNotionalMode_::Value_::FIXED);
    const int before = CurveCalibrationInvocationCount();
    ASSERT_TRUE(XccyFxSpotRefitDeltaBatch({}, base, 1e-4).empty());
    for (double step : {0., -1e-4, spec.fxSpot_, 1e-30, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
        ASSERT_THROW(XccyFxSpotRefitDeltaBatch({trade}, base, step), Exception_);
    ASSERT_EQ(CurveCalibrationInvocationCount(), before);
}

TEST(XccyBasisJacobianTest, TestAnalyticMatchesCentralDifferenceIncludingHistoricalResetRow) {
    const auto fixture = MakeFixture();
    CrossCurrencyCalibrationOptions_ options;
    options.jacobianMode_ = CurveJacobianMode_::Value_::ANALYTIC;
    const auto calibrated = CalibrateCrossCurrencyMarket(fixture.spec_, options);

    const auto basis = calibrated.basisCurves_.at(fixture.spec_.basisPair_);
    const auto* typed = dynamic_cast<const Tape::DiscountPWC_<double>*>(basis.get());
    ASSERT_NE(typed, nullptr);
    const Vector_<> parameters = typed->FRight();
    ASSERT_LE(calibrated.diagnostics_.maxAbsResidual_, 1.0e-8);

    const Matrix_<> central = CentralJacobian(fixture.spec_, parameters);
    const Matrix_<>& analytic = calibrated.diagnostics_.jacobian_;
    ASSERT_EQ(analytic.Rows(), central.Rows());
    ASSERT_EQ(analytic.Cols(), central.Cols());
    for (int row = 0; row < analytic.Rows(); ++row)
        for (int column = 0; column < analytic.Cols(); ++column)
            ASSERT_NEAR(analytic(row, column), central(row, column), 1.0e-7) << "row=" << row << " column=" << column;
}

TEST(XccyBasisJacobianTest, TestDiagnosticsExposeStableAxesScalingAndAvailability) {
    const auto fixture = MakeFixture();
    const auto calibrated = CalibrateCrossCurrencyMarket(fixture.spec_);
    const auto& diagnostics = calibrated.diagnostics_;

    ASSERT_EQ(diagnostics.instrumentNames_.size(), fixture.spec_.instruments_.size());
    ASSERT_EQ(diagnostics.instrumentNames_[0], diagnostics.instrumentNames_[1]);
    ASSERT_EQ(diagnostics.parameterKnotDates_, fixture.spec_.knotDates_);
    ASSERT_EQ(diagnostics.jacobian_.Rows(), static_cast<int>(diagnostics.instrumentNames_.size()));
    ASSERT_EQ(diagnostics.jacobian_.Cols(), static_cast<int>(diagnostics.parameterKnotDates_.size()));
    ASSERT_EQ(diagnostics.effJacobianInverse_.Rows(), static_cast<int>(diagnostics.parameterKnotDates_.size()));
    ASSERT_EQ(diagnostics.effJacobianInverse_.Cols(), static_cast<int>(diagnostics.instrumentNames_.size()));
    ASSERT_NEAR(diagnostics.residualTolerance_, fixture.spec_.tolerance_, 1.0e-20);
    ASSERT_EQ(diagnostics.jacobianScaling_, String_("unscaled"));
    ASSERT_EQ(diagnostics.effJacobianInverseScaling_, String_("solver_scaled"));
    ASSERT_EQ(diagnostics.jacobianAvailability_, String_("available"));
    ASSERT_EQ(diagnostics.effJacobianInverseAvailability_, String_("available"));
}

TEST(XccyBasisJacobianTest, TestEffectiveInverseRequiresToleranceScalingForSmallQuoteBumps) {
    auto fixture = MakeLadderFixture(3, 12);
    fixture.spec_.tolerance_ = 1.0e-8;
    const auto base = CalibrateCrossCurrencyMarket(fixture.spec_);
    const Vector_<> baseParameters = Parameters(base, fixture.spec_.basisPair_);
    constexpr double bump = 1.0e-6;

    for (int instrument = 0; instrument < static_cast<int>(fixture.spec_.instruments_.size()); ++instrument) {
        SCOPED_TRACE("instrument=" + std::to_string(instrument));
        Vector_<> predictedMoves(baseParameters.size());
        for (int parameter = 0; parameter < static_cast<int>(baseParameters.size()); ++parameter)
            predictedMoves[parameter] = base.diagnostics_.effJacobianInverse_(parameter, instrument) * bump / fixture.spec_.tolerance_;
        auto bumpedSpec = BumpQuote(fixture.spec_, instrument, bump);
        bumpedSpec.initialGuess_ = baseParameters.front() + predictedMoves.front();
        CrossCurrencyCalibrationOptions_ reSolveOptions;
        reSolveOptions.jacobianMode_ = CurveJacobianMode_::Value_::BUMPED;
        reSolveOptions.computeEffJacobianInverse_ = false;
        reSolveOptions.computeForwardJacobian_ = false;
        Vector_<> bumpedParameters;
        try {
            bumpedParameters = Parameters(CalibrateCrossCurrencyMarket(bumpedSpec, reSolveOptions), fixture.spec_.basisPair_);
        } catch (const Dal::Exception_& exception) {
            FAIL() << "instrument=" << instrument << " " << exception.what();
        }
        double observedNorm = 0.0;
        double unscaledError = 0.0;
        Vector_<> observedMoves(baseParameters.size());
        for (int parameter = 0; parameter < static_cast<int>(baseParameters.size()); ++parameter) {
            observedMoves[parameter] = bumpedParameters[parameter] - baseParameters[parameter];
            const double incorrectlyUnscaled = base.diagnostics_.effJacobianInverse_(parameter, instrument) * bump;
            observedNorm = std::max(observedNorm, std::fabs(observedMoves[parameter]));
            unscaledError = std::max(unscaledError, std::fabs(incorrectlyUnscaled - observedMoves[parameter]));
        }
        ASSERT_GT(observedNorm, 1.0e-8) << "instrument=" << instrument;
        for (int parameter = 0; parameter < static_cast<int>(baseParameters.size()); ++parameter)
            ASSERT_NEAR(predictedMoves[parameter], observedMoves[parameter], 0.03 * observedNorm + 1.0e-10)
                << "instrument=" << instrument << " parameter=" << parameter;
        ASSERT_GT(unscaledError, 0.5 * observedNorm) << "instrument=" << instrument;
    }
}

TEST(XccyBasisJacobianTest, TestEffectiveInversePredictsOneBasisPointAcrossFixedLadders) {
    constexpr double bump = 1.0e-4;
    for (const int instrumentCount : {3, 5}) {
        const auto fixture = MakeLadderFixture(instrumentCount, 12);
        const auto base = CalibrateCrossCurrencyMarket(fixture.spec_);
        const Vector_<> baseParameters = Parameters(base, fixture.spec_.basisPair_);
        const int instrument = instrumentCount - 1;
        const Vector_<> bumpedParameters =
            Parameters(CalibrateCrossCurrencyMarket(BumpQuote(fixture.spec_, instrument, bump)), fixture.spec_.basisPair_);

        double observedNorm = 0.0;
        Vector_<> observedMoves(baseParameters.size());
        Vector_<> predictedMoves(baseParameters.size());
        for (int parameter = 0; parameter < static_cast<int>(baseParameters.size()); ++parameter) {
            observedMoves[parameter] = bumpedParameters[parameter] - baseParameters[parameter];
            predictedMoves[parameter] = base.diagnostics_.effJacobianInverse_(parameter, instrument) * bump / base.diagnostics_.residualTolerance_;
            observedNorm = std::max(observedNorm, std::fabs(observedMoves[parameter]));
        }

        ASSERT_GT(observedNorm, 1.0e-8) << "instrumentCount=" << instrumentCount;
        for (int parameter = 0; parameter < static_cast<int>(baseParameters.size()); ++parameter)
            ASSERT_NEAR(predictedMoves[parameter], observedMoves[parameter], 0.03 * observedNorm + 1.0e-10)
                << "instrumentCount=" << instrumentCount << " parameter=" << parameter;
    }
}

// Short exposure beyond each knot makes the long ladder's quadratic form ill-conditioned.
TEST(XccyBasisJacobianTest, TestEffectiveInverseIsWithheldForIllConditionedLadders) {
    for (const int instrumentCount : {10, 16}) {
        const auto fixture = MakeLadderFixture(instrumentCount, 3);
        const auto base = CalibrateCrossCurrencyMarket(fixture.spec_);
        ASSERT_TRUE(base.diagnostics_.effJacobianInverse_.Empty()) << "instrumentCount=" << instrumentCount;
        ASSERT_EQ(base.diagnostics_.effJacobianInverseAvailability_, String_("not_available_for_mapping"))
            << "instrumentCount=" << instrumentCount;
    }
}

// The staged driver enforces the same post-solve convergence bar as its siblings: an
// approximate solve that exhausts its evaluations returns above the bar and must throw
// instead of publishing an unconverged basis curve.
TEST(XccyBasisJacobianTest, TestApproximateSolveThatExhaustsEvaluationsThrowsConvergenceError) {
    auto fixture = MakeFixture();
    fixture.spec_.solveMode_ = CurveSolveMode_::Value_::APPROXIMATE;
    fixture.spec_.maxEvaluations_ = 1;
    try {
        static_cast<void>(CalibrateCrossCurrencyMarket(fixture.spec_));
        FAIL() << "Expected an exhausted approximate solve to fail the convergence bar";
    } catch (const Dal::Exception_& exception) {
        ASSERT_NE(std::string(exception.what()).find("Cross-currency calibration failed to converge for pair"), std::string::npos)
            << exception.what();
    }
}

TEST(XccyBasisJacobianTest, TestOmittedSnapshotCapturesRequiredGlobalFixingsOnce) {
    const auto fixture = MakeFixture();
    const ScopedGlobalFixingHistoryRestore_ restore(fixture.fixingValues_);
    StoreGlobalFixings(fixture.fixingValues_);

    const auto explicitResult = CalibrateCrossCurrencyMarket(fixture.spec_);
    auto omittedSpec = fixture.spec_;
    omittedSpec.fixings_ = Handle_<MarketFixingSnapshot_>();
    const auto capturedResult = CalibrateCrossCurrencyMarket(omittedSpec);

    ASSERT_TRUE(capturedResult.market_.Fixings());
    ASSERT_NO_FATAL_FAILURE(AssertCapturedFixingsAndReplaceGlobals(capturedResult.market_.Fixings(), fixture.fixingValues_));
    ASSERT_NO_FATAL_FAILURE(AssertSnapshotFixings(capturedResult.market_.Fixings(), fixture.fixingValues_));

    const auto trade = RefitTrade(fixture.spec_, XccyNotionalMode_::Value_::MARK_TO_MARKET);
    const auto captured = XccyFxSpotRefitDeltaBatch({trade}, capturedResult, 1e-4);
    const auto supplied = XccyFxSpotRefitDeltaBatch({trade}, explicitResult, 1e-4);
    ASSERT_EQ(captured.front().status_, "OK");
    ASSERT_EQ(captured.front().up_.pv_, supplied.front().up_.pv_);
    ASSERT_EQ(captured.front().down_.pv_, supplied.front().down_.pv_);

    const auto* explicitBasis = dynamic_cast<const Tape::DiscountPWC_<double>*>(explicitResult.basisCurves_.at(fixture.spec_.basisPair_).get());
    const auto* capturedBasis = dynamic_cast<const Tape::DiscountPWC_<double>*>(capturedResult.basisCurves_.at(fixture.spec_.basisPair_).get());
    ASSERT_NE(explicitBasis, nullptr);
    ASSERT_NE(capturedBasis, nullptr);
    ASSERT_EQ(explicitBasis->FRight().size(), capturedBasis->FRight().size());
    for (int i = 0; i < static_cast<int>(explicitBasis->FRight().size()); ++i)
        ASSERT_NEAR(explicitBasis->FRight()[i], capturedBasis->FRight()[i], 1.0e-12);
    ASSERT_EQ(explicitResult.diagnostics_.modelRates_.size(), capturedResult.diagnostics_.modelRates_.size());
    for (int i = 0; i < static_cast<int>(explicitResult.diagnostics_.modelRates_.size()); ++i)
        ASSERT_NEAR(explicitResult.diagnostics_.modelRates_[i], capturedResult.diagnostics_.modelRates_[i], 1.0e-12);
    ASSERT_EQ(explicitResult.fxForwardCurve_.forwards_.size(), capturedResult.fxForwardCurve_.forwards_.size());
    for (int i = 0; i < static_cast<int>(explicitResult.fxForwardCurve_.forwards_.size()); ++i)
        ASSERT_NEAR(explicitResult.fxForwardCurve_.forwards_[i], capturedResult.fxForwardCurve_.forwards_[i], 1.0e-12);
}

TEST(XccyBasisJacobianTest, TestExplicitSnapshotRemainsAuthoritativeWhenFixingsAreMissing) {
    auto fixture = MakeFixture();
    const ScopedGlobalFixingHistoryRestore_ restore(fixture.fixingValues_);
    StoreGlobalFixings(fixture.fixingValues_);

    fixture.spec_.fixings_ = Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_());
    ASSERT_THROW(static_cast<void>(CalibrateCrossCurrencyMarket(fixture.spec_)), Dal::Exception_);
}

TEST(XccyBasisJacobianTest, TestBumpedModeKeepsOnlyEffectiveInverse) {
    const auto fixture = MakeFixture();
    CrossCurrencyCalibrationOptions_ options;
    options.jacobianMode_ = CurveJacobianMode_::Value_::BUMPED;
    const auto calibrated = CalibrateCrossCurrencyMarket(fixture.spec_, options);
    ASSERT_TRUE(calibrated.diagnostics_.jacobian_.Empty());
    ASSERT_FALSE(calibrated.diagnostics_.effJacobianInverse_.Empty());
    ASSERT_LE(calibrated.diagnostics_.maxAbsResidual_, 1.0e-8);
}

TEST(XccyBasisJacobianTest, TestAvailabilityDistinguishesModeAndRequestFlags) {
    auto fixture = MakeFixture();

    CrossCurrencyCalibrationOptions_ bumpedOptions;
    bumpedOptions.jacobianMode_ = CurveJacobianMode_::Value_::BUMPED;
    const auto bumped = CalibrateCrossCurrencyMarket(fixture.spec_, bumpedOptions);
    ASSERT_EQ(bumped.diagnostics_.jacobianAvailability_, String_("not_available_for_mode"));
    ASSERT_EQ(bumped.diagnostics_.effJacobianInverseAvailability_, String_("available"));
    ASSERT_TRUE(bumped.diagnostics_.jacobian_.Empty());
    ASSERT_FALSE(bumped.diagnostics_.effJacobianInverse_.Empty());

    CrossCurrencyCalibrationOptions_ options;
    options.computeEffJacobianInverse_ = false;
    options.computeForwardJacobian_ = false;
    const auto withoutMatrices = CalibrateCrossCurrencyMarket(fixture.spec_, options);
    ASSERT_EQ(withoutMatrices.diagnostics_.jacobianAvailability_, String_("not_requested"));
    ASSERT_EQ(withoutMatrices.diagnostics_.effJacobianInverseAvailability_, String_("not_requested"));
    ASSERT_TRUE(withoutMatrices.diagnostics_.jacobian_.Empty());
    ASSERT_TRUE(withoutMatrices.diagnostics_.effJacobianInverse_.Empty());

    fixture.spec_.solveMode_ = CurveSolveMode_::Value_::APPROXIMATE;
    const auto approximate = CalibrateCrossCurrencyMarket(fixture.spec_, CrossCurrencyCalibrationOptions_());
    ASSERT_TRUE(approximate.diagnostics_.usedApproximateFit_);
    ASSERT_EQ(approximate.diagnostics_.jacobianAvailability_, String_("not_available_for_mode"));
    ASSERT_EQ(approximate.diagnostics_.effJacobianInverseAvailability_, String_("not_available_for_mode"));
    ASSERT_TRUE(approximate.diagnostics_.jacobian_.Empty());
    ASSERT_TRUE(approximate.diagnostics_.effJacobianInverse_.Empty());

    const auto approximateWithoutMatrices = CalibrateCrossCurrencyMarket(fixture.spec_, options);
    ASSERT_EQ(approximateWithoutMatrices.diagnostics_.jacobianAvailability_, String_("not_requested"));
    ASSERT_EQ(approximateWithoutMatrices.diagnostics_.effJacobianInverseAvailability_, String_("not_requested"));
}

TEST(XccyBasisJacobianTest, TestAvailabilityTruthTableCoversEveryModeAndFlagCombination) {
    struct Case_ {
        CurveSolveMode_::Value_ solveMode_;
        CurveJacobianMode_::Value_ jacobianMode_;
        bool computeForwardJacobian_;
        bool computeEffJacobianInverse_;
        const char* expectedForwardAvailability_;
        const char* expectedInverseAvailability_;
        bool expectedForwardValues_;
        bool expectedInverseValues_;
    };
    const std::array<Case_, 16> cases = {{
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::ANALYTIC, false, false, "not_requested", "not_requested", false, false},
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::ANALYTIC, false, true, "not_requested", "available", false, true},
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::ANALYTIC, true, false, "available", "not_requested", true, false},
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::ANALYTIC, true, true, "available", "available", true, true},
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::BUMPED, false, false, "not_requested", "not_requested", false, false},
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::BUMPED, false, true, "not_requested", "available", false, true},
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::BUMPED, true, false, "not_available_for_mode", "not_requested", false, false},
        {CurveSolveMode_::Value_::EXACT, CurveJacobianMode_::Value_::BUMPED, true, true, "not_available_for_mode", "available", false, true},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::ANALYTIC, false, false, "not_requested", "not_requested", false, false},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::ANALYTIC, false, true, "not_requested", "not_available_for_mode", false,
         false},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::ANALYTIC, true, false, "not_available_for_mode", "not_requested", false,
         false},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::ANALYTIC, true, true, "not_available_for_mode", "not_available_for_mode",
         false, false},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::BUMPED, false, false, "not_requested", "not_requested", false, false},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::BUMPED, false, true, "not_requested", "not_available_for_mode", false,
         false},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::BUMPED, true, false, "not_available_for_mode", "not_requested", false,
         false},
        {CurveSolveMode_::Value_::APPROXIMATE, CurveJacobianMode_::Value_::BUMPED, true, true, "not_available_for_mode", "not_available_for_mode",
         false, false},
    }};

    for (int i = 0; i < static_cast<int>(cases.size()); ++i) {
        SCOPED_TRACE("case=" + std::to_string(i));
        auto fixture = MakeFixture();
        fixture.spec_.solveMode_ = cases[i].solveMode_;
        CrossCurrencyCalibrationOptions_ options;
        options.jacobianMode_ = cases[i].jacobianMode_;
        options.computeForwardJacobian_ = cases[i].computeForwardJacobian_;
        options.computeEffJacobianInverse_ = cases[i].computeEffJacobianInverse_;

        const auto& diagnostics = CalibrateCrossCurrencyMarket(fixture.spec_, options).diagnostics_;
        ASSERT_EQ(diagnostics.jacobianAvailability_, String_(cases[i].expectedForwardAvailability_));
        ASSERT_EQ(diagnostics.effJacobianInverseAvailability_, String_(cases[i].expectedInverseAvailability_));
        ASSERT_EQ(!diagnostics.jacobian_.Empty(), cases[i].expectedForwardValues_);
        ASSERT_EQ(!diagnostics.effJacobianInverse_.Empty(), cases[i].expectedInverseValues_);
    }
}

TEST(XccyBasisJacobianTest, TestResidualStatsRemainFiniteForLargeFiniteResiduals) {
    constexpr double largeResidual = 1.0e200;
    const ResidualStats_ stats = ResidualStats(Vector_<>{largeResidual, -largeResidual});

    ASSERT_TRUE(std::isfinite(stats.maxAbsResidual_));
    ASSERT_TRUE(std::isfinite(stats.rmsResidual_));
    ASSERT_DOUBLE_EQ(stats.maxAbsResidual_, largeResidual);
    ASSERT_DOUBLE_EQ(stats.rmsResidual_, largeResidual);
}

TEST(XccyBasisJacobianTest, TestPublicDiagnosticsRemainFiniteForLargeFiniteResiduals) {
    constexpr double largeResidual = 1.0e200;
    auto fixture = MakeFixture();
    for (int i = 0; i < static_cast<int>(fixture.spec_.instruments_.size()); ++i)
        fixture.spec_ = BumpQuote(fixture.spec_, i, largeResidual - fixture.spec_.instruments_[i]->MarketRate());
    fixture.spec_.solveMode_ = CurveSolveMode_::Value_::APPROXIMATE;
    fixture.spec_.tolerance_ = largeResidual;
    fixture.spec_.fitTolerance_ = 2.0;
    CrossCurrencyCalibrationOptions_ options;
    options.computeForwardJacobian_ = false;
    options.computeEffJacobianInverse_ = false;

    // The post-solve convergence bar rejects the far-from-converged result; the thrown message
    // must still carry finite residual statistics rather than overflowing to inf.
    try {
        static_cast<void>(CalibrateCrossCurrencyMarket(fixture.spec_, options));
        FAIL() << "Expected the convergence bar to reject an unconverged approximate solve";
    } catch (const Dal::Exception_& exception) {
        const std::string message = exception.what();
        ASSERT_NE(message.find("Cross-currency calibration failed to converge for pair"), std::string::npos) << message;
        ASSERT_NE(message.find("maxAbsResidual = "), std::string::npos) << message;
        ASSERT_EQ(message.find("inf"), std::string::npos) << message;
    }
}

TEST(XccyBasisJacobianTest, TestResidualStatsOutputValidationRejectsNonFiniteScalars) {
    const double infinity = std::numeric_limits<double>::infinity();
    const std::array<std::pair<ResidualStats_, const char*>, 2> cases = {{
        {ResidualStats_{infinity, 0.0}, "maximum absolute residual"},
        {ResidualStats_{0.0, infinity}, "RMS residual"},
    }};

    for (const auto& testCase : cases) {
        try {
            RequireFiniteResidualStats(testCase.first, "Cross-currency calibration");
            FAIL() << "Expected non-finite residual statistics to fail validation";
        } catch (const Dal::Exception_& exception) {
            ASSERT_NE(std::string(exception.what()).find(testCase.second), std::string::npos) << exception.what();
        }
    }
}

TEST(XccyBasisJacobianTest, TestValidationRejectsNonFiniteSolverInputsBeforeSolving) {
    for (const auto& invalid : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        auto fixture = MakeFixture();
        fixture.spec_.smoothingWeight_ = invalid;
        AssertCalibrationFailsWith(fixture.spec_, "smoothing weight must be finite and positive");

        fixture = MakeFixture();
        fixture.spec_.tolerance_ = invalid;
        AssertCalibrationFailsWith(fixture.spec_, "tolerance must be finite and positive");

        fixture = MakeFixture();
        fixture.spec_.fitTolerance_ = invalid;
        AssertCalibrationFailsWith(fixture.spec_, "fit tolerance must be finite and positive");

        fixture = MakeFixture();
        fixture.spec_.initialGuess_ = invalid;
        AssertCalibrationFailsWith(fixture.spec_, "initial guess must be finite");
    }
}

TEST(XccyBasisJacobianTest, TestInstrumentConstructionRejectsNonFiniteMarketRates) {
    const auto fixture = MakeFixture();
    for (const auto& invalid : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        try {
            static_cast<void>(BumpQuote(fixture.spec_, 0, invalid - fixture.spec_.instruments_[0]->MarketRate()));
            FAIL() << "Expected a non-finite XCCY market rate to fail";
        } catch (const Dal::Exception_& exception) {
            ASSERT_NE(std::string(exception.what()).find("requires a finite market rate"), std::string::npos) << exception.what();
        }
    }
}

TEST(XccyBasisJacobianTest, TestCompiledJitMatchesAadetAndUsesJitSweeps) {
    const auto fixture = MakeFixture();
    CrossCurrencyCalibrationOptions_ options;
    options.computeForwardJacobian_ = true;

    const auto aadetResult = [&] {
        const AAD::EngineScope_ scope("AADET");
        return CalibrateCrossCurrencyMarket(fixture.spec_, options);
    }();

    const size_t beforeJit = AAD::SweepStatistics().jit_;
    const auto jitResult = [&] {
        const AAD::EngineScope_ scope("JIT");
        return CalibrateCrossCurrencyMarket(fixture.spec_, options);
    }();
    if (AAD::JitAvailable())
        ASSERT_GT(AAD::SweepStatistics().jit_, beforeJit);
    ASSERT_EQ(jitResult.diagnostics_.jacobian_.Rows(), aadetResult.diagnostics_.jacobian_.Rows());
    ASSERT_EQ(jitResult.diagnostics_.jacobian_.Cols(), aadetResult.diagnostics_.jacobian_.Cols());
    for (int r = 0; r < jitResult.diagnostics_.jacobian_.Rows(); ++r)
        for (int c = 0; c < jitResult.diagnostics_.jacobian_.Cols(); ++c)
            ASSERT_NEAR(jitResult.diagnostics_.jacobian_(r, c), aadetResult.diagnostics_.jacobian_(r, c), 1.0e-10);
}
