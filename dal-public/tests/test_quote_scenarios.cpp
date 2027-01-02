#include <gtest/gtest.h>

#include <dal-public/src/curveinstrument.hpp>
#include <dal-public/src/global.hpp>
#include <dal-public/src/marketivlocalvol.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/quotescenarios.hpp>
#include <dal-public/src/value.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 11, 16), EXPIRY = TODAY.AddDays(365), FIRST = TODAY.AddDays(180);

    ScenarioCurve_ Rates(double quote) {
        CurveCalibrationSpecBuilder_ builder;
        builder.today_ = TODAY;
        builder.ccy_ = "USD";
        builder.curveName_ = "USD-OIS";
        RateLegConvention_ fixed, floating;
        fixed.paymentFrequency_ = PeriodLength_("6M");
        floating.paymentFrequency_ = PeriodLength_("3M");
        RateIndexConvention_ index;
        index.forecastTenor_ = PeriodLength_("12M");
        const Date_ start = TODAY.AddDays(2);
        for (int year : {2, 5}) {
            const auto end = start.AddDays(365 * year);
            builder.knotDates_.push_back(end);
            builder.instruments_.push_back(OISSwapNew(TODAY, start, end, year == 2 ? quote : 0.04, fixed, index, floating));
        }
        return {"usd", builder.Build(), {"2Y", "5Y"}};
    }

    QuoteScenarioPortfolio_ Book() {
        QuoteScenarioPortfolio_ book;
        book.paths_ = 4096;
        auto& portfolio = book.positions_;
        portfolio.market_.valuationTime_ = DateTime_(TODAY, 9);
        portfolio.market_.resultCurrency_ = Ccy_("USD");
        RateLegConvention_ leg;
        leg.paymentFrequency_ = PeriodLength_("3M");
        RateIndexConvention_ index;
        index.forecastTenor_ = leg.paymentFrequency_;
        const FixedFloatTradeTerms_ terms{100000., 0.05, true, leg, leg, index, {"USD-3M", 11, 0}, "usd", "usd"};
        portfolio.swaps_.push_back({"swap", RateInstrumentType_("IRS"), TODAY, TODAY.AddDays(2), EXPIRY, Ccy_("USD"), IrsTradeTerms_{terms}});
        book.curves_.push_back(Rates(0.04));
        const auto model = NewBSModelData("BS", 100., 0.2, 0.05, 0.);
        portfolio.options_.push_back({"bermudan", Ccy_("USD"), {OptionType_("PUT"), 100., {FIRST, EXPIRY}}, model});
        return book;
    }

    ScenarioSurface_ Surface(double iv) {
        const MarketIvMarket_ market(TODAY, 100., {{EXPIRY, 102., .98}});
        const MarketIvFitRequest_ fit{market, {{"atm", EXPIRY, 102., OptionType_("CALL"), MarketIvQuoteType_("DECIMAL_IV"), iv}}, {}};
        MarketIvLocalVolModelSettings_ settings;
        settings.index_ = "EQ[A]";
        settings.currency_ = "USD";
        settings.factor_ = "W_EQ";
        settings.horizon_ = 1.25;
        return {"surface", fit, {{80., 100., 120.}, {.1, 1.}, {}}, settings};
    }

    ScenarioCurve_ TermRates(double bump) {
        CurveCalibrationSpecBuilder_ builder;
        builder.today_ = TODAY;
        builder.ccy_ = "USD";
        builder.curveName_ = "USD-LIBOR";
        RateLegConvention_ fixed, floating;
        fixed.paymentFrequency_ = PeriodLength_("6M");
        floating.paymentFrequency_ = PeriodLength_("3M");
        RateIndexConvention_ index;
        index.forecastTenor_ = floating.paymentFrequency_;
        const Date_ start = TODAY.AddDays(2), end = start.AddDays(730);
        const Date_ first = start.AddDays(90), second = start.AddDays(180);
        builder.knotDates_ = {first, second, end};
        builder.instruments_ = {DepositNew(TODAY, start, first, 0.03 + bump, index),
                                FRANew(TODAY, first, second, 0.035 - bump, index),
                                SwapNew(TODAY, start, end, 0.04 + bump, fixed, index, floating)};
        return {"usd", builder.Build(), {"deposit", "fra", "irs"}};
    }

    double DirectRatePv(const QuoteScenarioPortfolio_& book, double quote) {
        auto market = book.positions_.market_;
        market.curveComponents_["usd"] = CalibrateSingleCurve(Rates(quote).spec_).curve_;
        const auto result = PriceRateTrade(book.positions_.swaps_.front(), market);
        REQUIRE(result.succeeded_, result.error_);
        return result.pv_;
    }
} // namespace

TEST(QuoteScenarioTest, TestRefitOnceAfterOrderedQuotesAndRetrainBermudan) {
    InitGlobalData(1);
    const auto book = Book();
    const Vector_<QuoteShift_> steps{RateQuoteShift_{"usd", "2Y", 0.001}, SpotShift_{"bermudan", 1.0, 10.0},
                                    RateQuoteShift_{"usd", "2Y", -0.0002}, SpotShift_{"bermudan", 0.8, 0.0},
                                    VolatilityShift_{"bermudan", 0.02}};
    const auto report = RevaluePortfolioWithRefit(book, steps);
    ASSERT_TRUE(report.recalibrated_);
    ASSERT_TRUE(report.retrained_);
    ASSERT_EQ(report.refittedCurves_.size(), 1u);
    ASSERT_EQ(report.refittedCurves_.front(), "usd");
    ASSERT_EQ(report.retrainedTrades_.size(), 1u);
    ASSERT_EQ(report.retrainedTrades_.front(), "bermudan");
    ASSERT_EQ(report.steps_.size(), 5u);
    ASSERT_DOUBLE_EQ(report.steps_[2].before_, 0.041);
    ASSERT_DOUBLE_EQ(report.steps_[2].after_, 0.0408);
    ASSERT_DOUBLE_EQ(report.steps_[3].after_, 88.0);
    ASSERT_DOUBLE_EQ(report.steps_[4].after_, 0.22);
    ASSERT_EQ(report.trades_.size(), 2u);
    const auto& swap = report.trades_[0];
    const auto& option = report.trades_[1];
    ASSERT_TRUE(swap.change_) << swap.error_;
    ASSERT_TRUE(option.change_) << option.error_;
    ASSERT_NEAR(*swap.base_, DirectRatePv(book, 0.04), 1e-8);
    ASSERT_NEAR(*swap.value_, DirectRatePv(book, 0.0408), 1e-8);
    ASSERT_GT(std::abs(*swap.change_), 1.);
    PricingRequest_ direct;
    direct.paths_ = book.paths_;
    direct.contract_ = book.positions_.options_.front().contract_;
    direct.method_ = "MonteCarlo";
    direct.evaluationDate_ = TODAY;
    direct.model_ = NewBSModelData("BS", 88., 0.22, 0.05, 0.);
    ASSERT_NEAR(*option.value_, ValueByPricingMethod(direct).price_, 1e-12);
    ASSERT_DOUBLE_EQ(report.changesByCurrency_.at("USD"), *swap.change_ + *option.change_);
    ASSERT_DOUBLE_EQ(book.curves_[0].spec_.instruments_[0]->MarketRate(), 0.04);
    const auto replay = RevaluePortfolioWithRefit(report.base_, steps);
    ASSERT_NEAR(replay.changesByCurrency_.at("USD"), report.changesByCurrency_.at("USD"), 1e-10);
}

TEST(QuoteScenarioTest, TestMarketIvRefitIsSharedByScriptsAndMatchesDirectRebuild) {
    InitGlobalData(1);
    auto book = Book();
    book.surfaces_.push_back(Surface(0.20));
    auto& quote = book.surfaces_.front().fit_.quotes_.front();
    quote.bid_ = 0.199;
    quote.ask_ = 0.201;
    const auto product = NewScriptProduct("call", {Cell_(EXPIRY)}, {"pay PAYS MAX(SPOT() - 100, 0)"});
    book.scripts_.push_back({"call", "surface", product});
    book.scripts_.push_back({"bond", "surface", NewScriptProduct("bond", {Cell_(EXPIRY)}, {"pay PAYS 1"})});
    const auto report = RevaluePortfolioWithRefit(book, {SurfaceQuoteShift_{"surface", "atm", 0.01}});
    ASSERT_TRUE(report.base_.positions_.market_.fixings_);
    ASSERT_FALSE(book.positions_.market_.fixings_);
    ASSERT_TRUE(report.recalibrated_);
    ASSERT_FALSE(report.retrained_);
    ASSERT_TRUE(report.refittedCurves_.empty());
    ASSERT_EQ(report.refittedSurfaces_.size(), 1u);
    ASSERT_EQ(report.steps_[0].unit_, "DECIMAL_IV");
    ASSERT_EQ(report.trades_.size(), 4u);
    ASSERT_TRUE(report.trades_[2].change_) << report.trades_[2].error_;
    auto bumped = Surface(0.21);
    bumped.fit_.quotes_.front().bid_ = 0.209;
    bumped.fit_.quotes_.front().ask_ = 0.211;
    const auto grid = CalibrateMarketIvDupire(FitMarketIvSurface(bumped.fit_).Snapshot(), bumped.grid_);
    const auto model = NewMarketIvLocalVolModelData("surface", grid, bumped.settings_);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const auto expected = ValueByMonteCarlo(product, Handle_<ModelData_>(model), book.paths_, valuation);
    ASSERT_NEAR(*report.trades_[2].value_, expected.at("PV"), 1e-10);
    ASSERT_GT(*report.trades_[2].change_, 0.0);
    ASSERT_NEAR(report.trades_[3].change_.value(), 0.0, 1e-12);
    ASSERT_DOUBLE_EQ(book.surfaces_[0].fit_.quotes_[0].mid_, 0.20);
}

TEST(QuoteScenarioTest, TestTermCurveRebuildPreservesInstrumentConventions) {
    InitGlobalData(1);
    auto book = Book();
    book.curves_.front() = TermRates(0.0);
    const double bump = 0.0001;
    const Vector_<QuoteShift_> steps{RateQuoteShift_{"usd", "deposit", bump}, RateQuoteShift_{"usd", "fra", -bump},
                                    RateQuoteShift_{"usd", "irs", bump}};
    const auto report = RevaluePortfolioWithRefit(book, steps);
    ASSERT_EQ(report.refittedCurves_.size(), 1u);
    ASSERT_FALSE(report.retrained_);
    auto market = book.positions_.market_;
    market.curveComponents_["usd"] = CalibrateSingleCurve(TermRates(bump).spec_).curve_;
    const auto expected = PriceRateTrade(book.positions_.swaps_.front(), market);
    ASSERT_TRUE(expected.succeeded_) << expected.error_;
    ASSERT_TRUE(report.trades_.front().value_) << report.trades_.front().error_;
    ASSERT_NEAR(*report.trades_.front().value_, expected.pv_, 1e-10);
}

TEST(QuoteScenarioTest, TestNoopAndFailureAttribution) {
    InitGlobalData(1);
    auto book = Book();
    const auto same = RevaluePortfolioWithRefit(book, {SpotShift_{"bermudan", 1., 10.}, SpotShift_{"bermudan", 1., -10.}});
    ASSERT_FALSE(same.recalibrated_);
    ASSERT_FALSE(same.retrained_);
    ASSERT_DOUBLE_EQ(same.changesByCurrency_.at("USD"), 0.0);
    book.positions_.swaps_[0].startDate_ = TODAY.AddDays(-10);
    book.positions_.options_[0].currency_ = Ccy_("EUR");
    book.positions_.options_[0].contract_.exerciseDates_ = {EXPIRY};
    const auto failed = RevaluePortfolioWithRefit(book, {SpotShift_{"bermudan", 1., -1.}});
    ASSERT_FALSE(failed.retrained_);
    ASSERT_FALSE(failed.trades_[0].change_);
    ASSERT_FALSE(failed.trades_[0].error_.empty());
    ASSERT_EQ(failed.changesByCurrency_.count("USD"), 0u);
    ASSERT_GT(failed.changesByCurrency_.at("EUR"), 0.0);
}

TEST(QuoteScenarioTest, TestRejectAmbiguousOrUnknownShockTargets) {
    InitGlobalData(1);
    auto book = Book();
    const auto price = [&](const QuoteShift_& shift) { return RevaluePortfolioWithRefit(book, {shift}); };
    ASSERT_THROW(price(RateQuoteShift_{"usd", "unknown", 0.0001}), Exception_);
    ASSERT_THROW(price(SurfaceQuoteShift_{"unknown", "atm", 0.01}), Exception_);
    ASSERT_THROW(price(VolatilityShift_{"bermudan", -0.3}), Exception_);
    ASSERT_THROW(price(SpotShift_{"missing", 1., 0.1}), Exception_);
    book.surfaces_.push_back(Surface(0.20));
    ASSERT_THROW(price(SurfaceQuoteShift_{"surface", "atm", -0.30}), Exception_);
    ASSERT_THROW(price(SurfaceQuoteShift_{"surface", "missing", 0.01}), Exception_);
    book.surfaces_.clear();
    book.curves_[0].quoteIds_ = {"2Y", "2Y"};
    ASSERT_THROW(price(RateQuoteShift_{"usd", "2Y", 0.0001}), Exception_);
}

TEST(QuoteScenarioTest, TestUnsupportedExerciseReportsTradeFailureWithoutRetraining) {
    InitGlobalData(1);
    auto book = Book();
    book.surfaces_.push_back(Surface(0.20));
    const auto exercise = NewScriptProduct("exercise", {Cell_(EXPIRY)}, {"EXERCISE MAX(spot() - 100, 0)"});
    book.scripts_.push_back({"exercise", "surface", exercise});
    const auto report = RevaluePortfolioWithRefit(book, {SurfaceQuoteShift_{"surface", "atm", 0.01}});
    ASSERT_TRUE(report.recalibrated_);
    ASSERT_FALSE(report.retrained_);
    ASSERT_EQ(report.trades_.size(), 3u);
    ASSERT_TRUE(report.trades_[0].change_);
    ASSERT_FALSE(report.trades_[2].change_);
    ASSERT_FALSE(report.trades_[2].error_.empty());
    ASSERT_EQ(report.changesByCurrency_.count("USD"), 0u);
}

TEST(QuoteScenarioTest, TestBatchRefitMatchesSingleScenarioAndReusesJitKernelCache) {
    InitGlobalData(4);
    auto book = Book();
    book.surfaces_.push_back(Surface(0.20));
    const auto product = NewScriptProduct("call", {Cell_(EXPIRY)}, {"pay PAYS MAX(SPOT() - 100, 0)"});
    book.scripts_.push_back({"call", "surface", product});

    const Vector_<Vector_<QuoteShift_>> scenarios{
        {RateQuoteShift_{"usd", "2Y", 0.001}},
        {SurfaceQuoteShift_{"surface", "atm", 0.01}},
        {SurfaceQuoteShift_{"surface", "atm", -0.01}, SpotShift_{"bermudan", 0.95, 0.0}},
        {RateQuoteShift_{"usd", "2Y", -0.001}, SurfaceQuoteShift_{"surface", "atm", 0.02}, VolatilityShift_{"bermudan", 0.02}},
        {},
    };

    ASSERT_TRUE(RevaluePortfolioWithRefitBatch(book, {}).empty());

    ClearJitKernelCache(true);
    const auto batch = RevaluePortfolioWithRefitBatch(book, scenarios);
    const auto cacheAfterBatch = JitKernelCacheStats();
    ASSERT_EQ(batch.size(), scenarios.size());
    if (JitAvailable())
        ASSERT_GT(cacheAfterBatch.hits_, 0u);

    for (size_t s = 0; s < scenarios.size(); ++s) {
        const auto single = RevaluePortfolioWithRefit(book, scenarios[s]);
        ASSERT_EQ(batch[s].recalibrated_, single.recalibrated_) << "s=" << s;
        ASSERT_EQ(batch[s].retrained_, single.retrained_) << "s=" << s;
        ASSERT_EQ(batch[s].refittedCurves_, single.refittedCurves_) << "s=" << s;
        ASSERT_EQ(batch[s].refittedSurfaces_, single.refittedSurfaces_) << "s=" << s;
        ASSERT_EQ(batch[s].retrainedTrades_, single.retrainedTrades_) << "s=" << s;
        ASSERT_EQ(batch[s].trades_.size(), single.trades_.size()) << "s=" << s;
        for (size_t t = 0; t < single.trades_.size(); ++t) {
            ASSERT_EQ(batch[s].trades_[t].change_.has_value(), single.trades_[t].change_.has_value()) << "s=" << s << " t=" << t;
            if (single.trades_[t].change_) {
                ASSERT_NEAR(*batch[s].trades_[t].base_, *single.trades_[t].base_, 1e-10) << "s=" << s << " t=" << t;
                ASSERT_NEAR(*batch[s].trades_[t].value_, *single.trades_[t].value_, 1e-10) << "s=" << s << " t=" << t;
                ASSERT_NEAR(*batch[s].trades_[t].change_, *single.trades_[t].change_, 1e-10) << "s=" << s << " t=" << t;
            }
        }
        ASSERT_NEAR(batch[s].changesByCurrency_.at("USD"), single.changesByCurrency_.at("USD"), 1e-9) << "s=" << s;
    }

    // Verify public JIT cache governance APIs work end-to-end.
    const auto prev = JitKernelCacheStats();
    ConfigureJitKernelCache(16, 4U * 1024U * 1024U);
    const auto configured = JitKernelCacheStats();
    if (JitAvailable()) {
        ASSERT_EQ(configured.maxEntries_, 16u);
        ASSERT_EQ(configured.maxCodeBytes_, 4U * 1024U * 1024U);
    } else {
        ASSERT_EQ(configured.maxEntries_, 0u);
        ASSERT_EQ(configured.maxCodeBytes_, 0u);
    }
    ClearJitKernelCache(true);
    ASSERT_EQ(JitKernelCacheStats().entries_, 0u);
    ASSERT_EQ(JitKernelCacheStats().hits_, 0u);
    ConfigureJitKernelCache(prev.maxEntries_, prev.maxCodeBytes_);
}

TEST(QuoteScenarioTest, TestLargeBatchRefitSimdAnalyticOptionsMatchSingleScenario) {
    InitGlobalData(4);
    auto book = Book();
    book.paths_ = 512;
    book.positions_.options_.push_back({"eu_call", Ccy_("USD"), {OptionType_("CALL"), 100.0, {EXPIRY}}, NewBSModelData("BS", 100.0, 0.22, 0.05, 0.01)});
    book.positions_.options_.push_back({"eu_put", Ccy_("USD"), {OptionType_("PUT"), 105.0, {EXPIRY}}, NewBSModelData("BS", 100.0, 0.25, 0.04, 0.0)});
    book.positions_.options_.push_back({"eu_short", Ccy_("USD"), {OptionType_("CALL"), 95.0, {FIRST}}, NewBSModelData("BS", 100.0, 0.19, 0.05, 0.0)});

    Vector_<Vector_<QuoteShift_>> scenarios;
    for (int s = 0; s < 16; ++s) {
        const double mult = 0.85 + 0.02 * s;
        const double dv = -0.04 + 0.006 * s;
        Vector_<QuoteShift_> shifts{
            SpotShift_{"eu_call", mult, 0.0},
            VolatilityShift_{"eu_call", dv},
            SpotShift_{"eu_put", mult, -1.0},
            SpotShift_{"eu_short", mult, 1.0},
        };
        if (s % 4 == 0)
            shifts.push_back(RateQuoteShift_{"usd", "2Y", 0.0005 * (s - 8)});
        scenarios.push_back(std::move(shifts));
    }

    const auto batch = RevaluePortfolioWithRefitBatch(book, scenarios);
    ASSERT_EQ(batch.size(), scenarios.size());
    for (size_t s = 0; s < scenarios.size(); ++s) {
        const auto single = RevaluePortfolioWithRefit(book, scenarios[s]);
        ASSERT_EQ(batch[s].trades_.size(), single.trades_.size());
        for (size_t t = 0; t < single.trades_.size(); ++t) {
            ASSERT_TRUE(batch[s].trades_[t].change_) << "s=" << s << " t=" << t;
            ASSERT_NEAR(*batch[s].trades_[t].value_, *single.trades_[t].value_, 1e-10) << "s=" << s << " t=" << t;
            ASSERT_NEAR(*batch[s].trades_[t].change_, *single.trades_[t].change_, 1e-10) << "s=" << s << " t=" << t;
        }
        ASSERT_NEAR(batch[s].changesByCurrency_.at("USD"), single.changesByCurrency_.at("USD"), 1e-9) << "s=" << s;
    }
}
