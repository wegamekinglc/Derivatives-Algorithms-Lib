#include <gtest/gtest.h>

#include <numeric>
#include <type_traits>

#include <dal/math/aad/recording.hpp>
#include <dal/model/marketivlocalvolmodel.hpp>
#include <dal/model/surface/marketivsurfaceinternal.hpp>
#include <dal/script/jitdiagnostics.hpp>
#include <dal/script/marketivlocalvol.hpp>

#include "script_test_observers.hpp"

using namespace Dal;
using namespace Dal::Script;

namespace {
    MarketIvScriptRefitRequest_ Request(bool premiumBand = false, double volatility = .2) {
        const Date_ today(2026, 11, 16), expiry = today.AddDays(365);
        const MarketIvMarket_ market(today, 100., {{expiry, 105., .96}});
        const OptionType_ call("CALL");
        MarketIvFitRequest_ fit{market, {}, {}};
        for (const double strike : {90., 100., 110.}) {
            const bool premium = strike == 110.;
            const double mid = premium ? .96 * 105. * MarketIvDetail::NormalizedBlack(std::log(strike / 105.), volatility * volatility) : volatility;
            fit.quotes_.push_back({String_(std::to_string(static_cast<int>(strike))), expiry, strike, call, MarketIvQuoteType_(premium ? "PRICE" : "DECIMAL_IV"), mid});
            if (premium && premiumBand) {
                fit.quotes_.back().bid_ = fit.quotes_.back().mid_;
                fit.quotes_.back().ask_ = 16.;
            }
        }
        const auto result = FitMarketIvSurface(fit);
        REQUIRE(result.IsSuccess(), result.Failure());
        MarketIvScriptRefitRequest_ request{result.Snapshot(), {{80., 100., 120.}, {.1, 1.}, {}}, {"EQ[A]", "USD", "W_EQ", 1.},
                                            Handle_<ScriptProductData_>(new ScriptProductData_("call", {Cell_(expiry)}, {"pay PAYS MAX(spot() - 100, 0)"}))};
        request.valuation_.evaluationDate_ = today;
        request.quoteIds_ = {"110", "90"};
        return request;
    }

    MarketIvScriptRefitRequest_ TwoStepRequest() {
        auto request = Request();
        request.grid_.spots_ = {100.};
        request.grid_.times_ = {.25};
        request.model_.maxStep_ = 1.;
        request.product_ = Handle_<ScriptProductData_>(new ScriptProductData_("stock", request.product_->Dates(), {"pay PAYS spot()"}));
        request.quoteIds_ = {"90"};
        request.steps_ = {.01};
        request.blocks_ = 3;
        request.pathsPerBlock_ = 2;
        return request;
    }

    MarketIvScriptPortfolioRefitRequest_ PortfolioRequest(const MarketIvScriptRefitRequest_& single) {
        MarketIvScriptPortfolioRefitBudget_ budget;
        static_cast<MarketIvScriptRefitBudget_&>(budget) = single.budget_;
        return {single.snapshot_, single.grid_, single.model_, {{"long", single.product_, 1.}}, single.valuation_, single.simulation_,
                single.blocks_, single.pathsPerBlock_, single.quoteIds_, single.steps_, budget};
    }

    MarketIvScriptRefitRequest_ FlatRefitRequest() {
        auto request = TwoStepRequest();
        auto fit = request.snapshot_.Request();
        fit.quotes_ = {{"flat", fit.quotes_.front().expiry_, 105., OptionType_("CALL"), MarketIvQuoteType_("DECIMAL_IV"), .2}};
        request.snapshot_ = FitMarketIvSurface(fit).Snapshot();
        request.quoteIds_ = {"flat"};
        return request;
    }

    MarketIvCalibrationSnapshot_ BranchSnapshot(double vol) {
        const Date_ today(2026, 11, 16), expiry = today.AddDays(365);
        MarketIvFitRequest_ fit{MarketIvMarket_(today, 100., {{expiry, 105., 1.}}), {}, {}};
        for (int strike : {90, 100, 110})
            fit.quotes_.push_back(
                {String_(std::to_string(strike)), expiry, double(strike), OptionType_("CALL"), MarketIvQuoteType_("DECIMAL_IV"), vol});
        const auto fitted = FitMarketIvSurface(fit);
        REQUIRE(fitted.IsSuccess(), fitted.Failure());
        return fitted.Snapshot();
    }

    MarketIvScriptRefitRequest_ BranchRequest() {
        auto request = TwoStepRequest();
        request.snapshot_ = BranchSnapshot(.2);
        request.simulation_.compiled_ = true;
        request.product_ = Handle_<ScriptProductData_>(new ScriptProductData_(
            "branch", request.product_->Dates(), {"IF spot() > 112.5 OR spot() < 112 THEN pay PAYS 1E16 ELSE pay PAYS -9999999999999998 END"}));
        return request;
    }

    Vector_<> EnumeratedPvs(double vol, bool bridge) {
        // Seed 1024, consecutive MRG32 draws transformed independently with the normal quantile.
        const double normals[][2] = {{-.4055684161278695, .7560724540882088}, {.8931393704012665, -.030318933107075754},
                                     {.7600511022612914, .5440022882119729},  {1.9421280634017497, -.16742512224731482},
                                     {1.1872376013353831, .432597484966376},  {-.2192065064927242, -.43031290384969717}};
        Vector_<> pvs;
        for (const auto& z : normals) {
            const double first = bridge ? (z[0] + z[1]) / std::sqrt(2.) : z[0];
            const double second = bridge ? (z[0] - z[1]) / std::sqrt(2.) : z[1];
            pvs.push_back(.96 * 105. * std::exp(vol * (.5 * first + std::sqrt(.75) * second) - .5 * vol * vol));
        }
        return pvs;
    }

    void CheckEnumeratedBlockPvs(
        const MarketIvScriptSamplingResult_& result, const Vector_<>& basePvs, const Vector_<>& plus, const Vector_<>& minus, bool record) {
        const size_t blockSize = result.pathsPerBlock_, blocks = basePvs.size() / blockSize;
        const auto& row = result.rows_.front();
        ASSERT_EQ(result.base_.blockMeans_.size(), blocks);
        ASSERT_EQ(row.plus_.blockMeans_.size(), blocks);
        ASSERT_EQ(row.minus_.blockMeans_.size(), blocks);
        Vector_<> slopes;
        for (size_t b = 0; b < blocks; ++b) {
            const auto average = [&](const Vector_<>& paths) {
                const auto first = paths.begin() + b * blockSize;
                return std::accumulate(first, first + blockSize, 0.) / blockSize;
            };
            ASSERT_NEAR(result.base_.blockMeans_[b], average(basePvs), 1e-10);
            ASSERT_NEAR(row.plus_.blockMeans_[b], average(plus), 1e-10);
            ASSERT_NEAR(row.minus_.blockMeans_[b], average(minus), 1e-10);
            slopes.push_back((average(plus) - average(minus)) / .02);
        }
        const double mean = std::accumulate(slopes.begin(), slopes.end(), 0.) / slopes.size();
        double sumSquares = 0.;
        for (const double slope : slopes)
            sumSquares += (slope - mean) * (slope - mean);
        ASSERT_NEAR(row.slope_, mean, 1e-9);
        ASSERT_NEAR(row.standardError_, std::sqrt(sumSquares / (slopes.size() - 1) / slopes.size()), 1e-9);
        ASSERT_NEAR(row.plus_.mean_, std::accumulate(plus.begin(), plus.end(), 0.) / 6., 1e-10);
        ASSERT_NEAR(row.minus_.mean_, std::accumulate(minus.begin(), minus.end(), 0.) / 6., 1e-10);
        if (record) {
            for (size_t b = 0; b < slopes.size(); ++b) {
                const auto suffix = std::to_string(b);
                ::testing::Test::RecordProperty("base" + suffix, ToString(result.base_.blockMeans_[b]).c_str());
                ::testing::Test::RecordProperty("plus" + suffix, ToString(row.plus_.blockMeans_[b]).c_str());
                ::testing::Test::RecordProperty("minus" + suffix, ToString(row.minus_.blockMeans_[b]).c_str());
                ::testing::Test::RecordProperty("slope" + suffix, ToString(slopes[b]).c_str());
            }
            ::testing::Test::RecordProperty("meanSlope", ToString(row.slope_).c_str());
            ::testing::Test::RecordProperty("pairedSE", ToString(row.standardError_).c_str());
        }
    }

    struct SamplingCapacity_ final : Dal::Detail::OwnedBufferAccount_ {
        size_t live_ = 0, peak_ = 0;
        void Reserve(size_t bytes) override {
            live_ += bytes;
            peak_ = std::max(peak_, live_);
        }
        void Release(size_t bytes) noexcept override { live_ -= bytes; }
    };

    MarketIvScriptSamplingResult_ SampleBaseOnly(const MarketIvScriptRefitPlan_& plan) {
        return SampleMarketIvScriptModelPairs(plan, [&](const auto&) { return MarketIvScriptModelPair_{plan.baseModel_, plan.baseModel_}; });
    }
} // namespace

TEST(MarketIvScriptRefitTest, TestBuildsIndependentCertifiedModelsForOneQuote) {
    const auto plan = PlanMarketIvScriptRefit(Request());
    size_t fits = 0;
    const MarketIvDetail::ScopedFitStartCounter_ observeFits(&fits);
    const auto pair = BuildMarketIvScriptRefitPair(plan, 0);
    ASSERT_EQ(fits, 2U);
    ASSERT_EQ(pair.row_.id_, "90");
    ASSERT_TRUE(pair.plus_.model_);
    ASSERT_TRUE(pair.minus_.model_);
    ASSERT_NE(pair.plus_.model_->ModelIdentity(), pair.minus_.model_->ModelIdentity());
    for (const auto* side : {&pair.plus_, &pair.minus_}) {
        ASSERT_NE(side->model_->SourceIdentity(), plan.baseModel_->SourceIdentity());
        ASSERT_GE(side->selectedStart_, 0);
        ASSERT_TRUE(side->failureStage_.empty());
        ASSERT_TRUE(side->failure_.empty());
    }
}

TEST(MarketIvScriptRefitTest, TestCompiledBlocksUseSharedMarketPathAndKeepPairedStatistics) {
    auto single = Request();
    single.blocks_ = 3;
    single.pathsPerBlock_ = 129;
    single.simulation_.compiled_ = true;
    single.simulation_.aadEngine_ = "AADET";
    const auto baseline = EvaluateMarketIvScriptRefitRisk(single);
    single.simulation_.aadEngine_ = "JIT";
    auto portfolio = PortfolioRequest(single);
    portfolio.trades_.push_back({"short", single.product_, -0.5});
    JitDiagnostics_ trace;
    const ScopedJitDiagnostics_ scope(&trace);
    const auto result = EvaluateMarketIvScriptRefitRisk(single);
    const auto shared = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
    ASSERT_EQ(result.execution_.totalPaths_, baseline.execution_.totalPaths_);
    ASSERT_EQ(shared.execution_.totalPaths_, baseline.execution_.totalPaths_);
    ASSERT_EQ(shared.execution_.productEvaluations_, 2 * shared.execution_.totalPaths_);
    for (size_t b = 0; b < single.blocks_; ++b) {
        ASSERT_NEAR(result.baseBlockMeans_[b], baseline.baseBlockMeans_[b], 1e-11);
        ASSERT_NEAR(shared.baseBlockMeans_[b], 0.5 * baseline.baseBlockMeans_[b], 1e-11);
    }
    for (size_t i = 0; i < baseline.rows_.size(); ++i) {
        ASSERT_TRUE(baseline.rows_[i].slope_ && result.rows_[i].slope_ && shared.rows_[i].risk_.slope_);
        ASSERT_NEAR(*result.rows_[i].slope_, *baseline.rows_[i].slope_, 1e-8);
        ASSERT_NEAR(*shared.rows_[i].risk_.slope_, 0.5 * *baseline.rows_[i].slope_, 1e-8);
    }
    ASSERT_EQ(trace.size(), 2 * (1 + 2 * single.quoteIds_.size()));
    for (const auto& event : trace)
        ASSERT_EQ(event.execution_.WholePath(), JitAvailable()) << event.execution_.fallback_.c_str();
}

TEST(MarketIvScriptRefitTest, TestSharedPathUsesNumerairesRequiredByLaterTrades) {
    auto single = FlatRefitRequest();
    single.simulation_.compiled_ = true;
    single.simulation_.aadEngine_ = "AADET";
    auto portfolio = PortfolioRequest(single);
    const Cell_ observation(Date_(2027, 5, 16)), expiry(Date_(2027, 11, 16));
    const auto deferred = Handle_<ScriptProductData_>(new ScriptProductData_("deferred", {expiry}, {"pay PAYS FIX(EQ[A], 2027-05-16)"}));
    const auto immediate =
        Handle_<ScriptProductData_>(new ScriptProductData_("immediate", {observation, expiry}, {"pay PAYS FIX(EQ[A])", "pay PAYS 1"}));
    portfolio.trades_ = {{"deferred", deferred, 1.}, {"immediate", immediate, 1.}};
    single.product_ = deferred;
    const auto first = EvaluateMarketIvScriptRefitRisk(single);
    single.product_ = immediate;
    const auto second = EvaluateMarketIvScriptRefitRisk(single);
    portfolio.simulation_.aadEngine_ = "JIT";
    JitDiagnostics_ trace;
    const ScopedJitDiagnostics_ scope(&trace);
    const auto result = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
    for (size_t b = 0; b < single.blocks_; ++b)
        ASSERT_NEAR(result.baseBlockMeans_[b], first.baseBlockMeans_[b] + second.baseBlockMeans_[b], 1e-11);
    ASSERT_TRUE(result.rows_[0].risk_.slope_ && first.rows_[0].slope_ && second.rows_[0].slope_);
    ASSERT_NEAR(*result.rows_[0].risk_.slope_, *first.rows_[0].slope_ + *second.rows_[0].slope_, 1e-8);
    ASSERT_EQ(trace.size(), 3U);
    for (const auto& event : trace)
        ASSERT_EQ(event.execution_.WholePath(), JitAvailable()) << event.execution_.fallback_.c_str();
}

TEST(MarketIvScriptRefitTest, TestPortfolioSingletonMatchesAndOffsetsOnOneSetOfPaths) {
    const auto single = FlatRefitRequest();
    auto portfolio = PortfolioRequest(single);
    const auto expected = EvaluateMarketIvScriptRefitRisk(single);
    const auto actual = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
    ASSERT_TRUE(expected.rows_[0].slope_) << expected.rows_[0].plus_.failure_ << expected.rows_[0].minus_.failure_;
    ASSERT_EQ(actual.baseBlockMeans_, expected.baseBlockMeans_);
    ASSERT_EQ(actual.rows_.size(), 1U);
    ASSERT_EQ(actual.rows_[0].risk_.slope_, expected.rows_[0].slope_);
    ASSERT_EQ(actual.rows_[0].risk_.standardError_, expected.rows_[0].standardError_);
    ASSERT_EQ(actual.execution_.totalPaths_, expected.execution_.totalPaths_);
    ASSERT_EQ(actual.execution_.productEvaluations_, actual.execution_.totalPaths_);

    portfolio.trades_.push_back({"short", single.product_, -1.});
    const auto offset = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
    ASSERT_EQ(offset.baseBlockMeans_, Vector_<>(single.blocks_, 0.));
    ASSERT_EQ(offset.rows_[0].risk_.slope_, 0.);
    ASSERT_EQ(offset.rows_[0].risk_.standardError_, 0.);
    ASSERT_EQ(offset.rows_[0].risk_.plus_.pv_, 0.);
    ASSERT_EQ(offset.rows_[0].risk_.minus_.pv_, 0.);
    ASSERT_EQ(offset.execution_.refits_, expected.execution_.refits_);
    ASSERT_EQ(offset.execution_.grids_, expected.execution_.grids_);
    ASSERT_EQ(offset.execution_.totalPaths_, expected.execution_.totalPaths_);
    ASSERT_EQ(offset.execution_.productEvaluations_, 2 * offset.execution_.totalPaths_);
}

TEST(MarketIvScriptRefitTest, TestPortfolioStatisticsAgainstIndependentPathEnumeration) {
    auto portfolio = PortfolioRequest(FlatRefitRequest());
    const auto call = Handle_<ScriptProductData_>(
        new ScriptProductData_("call", portfolio.trades_.front().product_->Dates(), {"pay PAYS MAX(spot() - 112, 0)"}));
    portfolio.trades_.push_back({"call", call, -2.});
    const auto block = [](const Vector_<>& paths, size_t b) {
        const auto weighted = [](double stock) { return stock - 2. * std::max(stock - .96 * 112., 0.); };
        return .5 * (weighted(paths[2 * b]) + weighted(paths[2 * b + 1]));
    };
    const auto implied = [&](double bump) {
        auto shifted = portfolio.snapshot_.Request();
        shifted.quotes_.front().mid_ += bump;
        return std::sqrt(FitMarketIvSurface(shifted).Snapshot().Theta().back());
    };

    for (const bool bridge : {false, true}) {
        portfolio.simulation_.useBb_ = bridge;
        for (const bool compiled : {false, true}) {
            portfolio.simulation_.compiled_ = compiled;
            for (const double h : {.01, .005}) {
                portfolio.steps_ = {h};
                const auto result = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
                const auto base = EnumeratedPvs(implied(0.), bridge);
                const auto plus = EnumeratedPvs(implied(h), bridge);
                const auto minus = EnumeratedPvs(implied(-h), bridge);
                Vector_<> slopes;
                for (size_t b = 0; b < portfolio.blocks_; ++b) {
                    ASSERT_NEAR(result.baseBlockMeans_[b], block(base, b), 1e-10);
                    slopes.push_back((block(plus, b) - block(minus, b)) / (2. * h));
                }
                const double mean = (slopes[0] + slopes[1] + slopes[2]) / 3.;
                const double variance = (std::pow(slopes[0] - mean, 2) + std::pow(slopes[1] - mean, 2) + std::pow(slopes[2] - mean, 2)) / 6.;
                const auto& row = result.rows_.front().risk_;
                ASSERT_TRUE(row.slope_) << row.plus_.failure_ << row.minus_.failure_;
                ASSERT_TRUE(row.standardError_);
                ASSERT_NEAR(*row.slope_, mean, 1e-9);
                ASSERT_NEAR(*row.standardError_, std::sqrt(variance), 1e-9);
            }
        }
    }
}

TEST(MarketIvScriptRefitTest, TestPortfolioSharesDatesAndProjectsDifferentDiscountSlots) {
    auto portfolio = PortfolioRequest(FlatRefitRequest());
    portfolio.model_.horizon_ = 2.;
    const auto dates = portfolio.trades_.front().product_->Dates();
    portfolio.trades_ = {{"first", Handle_<ScriptProductData_>(new ScriptProductData_("first", dates, {"pay PAYS 3 ON 2027-12-01"})), 2.},
                         {"second", Handle_<ScriptProductData_>(new ScriptProductData_("second", dates, {"pay PAYS 5 ON 2028-01-01"})), -1.}};
    portfolio.budget_.maxProductEvaluations_ = 3 * portfolio.blocks_ * portfolio.pathsPerBlock_ * portfolio.trades_.size();
    for (const bool compiled : {false, true}) {
        portfolio.simulation_.compiled_ = compiled;
        const auto result = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
        const Date_ today = *portfolio.valuation_.evaluationDate_;
        const double reference = 6. * std::pow(.96, (Date_(2027, 12, 1) - today) / 365.) -
                                 5. * std::pow(.96, (Date_(2028, 1, 1) - today) / 365.);
        ASSERT_NEAR(result.basePv_, reference, 1e-12);
        ASSERT_EQ(result.execution_.productEvaluations_, portfolio.budget_.maxProductEvaluations_);
        ASSERT_EQ(result.simulationTimes_.back(), (Date_(2028, 1, 1) - today) / 365.);
        ASSERT_EQ(result.rows_.front().risk_.slope_, 0.);
    }
    --portfolio.budget_.maxProductEvaluations_;
    ASSERT_THROW(static_cast<void>(EvaluateMarketIvScriptPortfolioRefitRisk(portfolio)), MarketIvLocalVolError_);
    ++portfolio.budget_.maxProductEvaluations_;
    portfolio.trades_.back().product_ =
        Handle_<ScriptProductData_>(new ScriptProductData_("incompatible", {Cell_(Date_(2027, 11, 14))}, {"pay PAYS 5"}));
    try {
        static_cast<void>(EvaluateMarketIvScriptPortfolioRefitRisk(portfolio));
        FAIL() << "Mismatched sample dates should fail";
    } catch (const Exception_& error) {
        const std::string message = error.what();
        ASSERT_NE(message.find("trade=second"), std::string::npos);
        ASSERT_NE(message.find("/simulation/sample_dates/0"), std::string::npos);
    }
}

TEST(MarketIvScriptRefitTest, TestPortfolioAttachesTradeIdToFailedPayoff) {
    auto portfolio = PortfolioRequest(FlatRefitRequest());
    portfolio.grid_.times_ = {1.};
    portfolio.blocks_ = 2;
    portfolio.pathsPerBlock_ = 1;
    portfolio.trades_.push_back({
        "domain",
        Handle_<ScriptProductData_>(new ScriptProductData_(
            "domain", portfolio.trades_.front().product_->Dates(),
            {"IF spot() < 94.6 THEN pay PAYS LOG(-spot()) ELSE pay PAYS spot() END"})),
        1.});
    const auto result = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
    const auto& row = result.rows_.front();
    ASSERT_EQ(row.risk_.status_, "SIDE_FAILED");
    ASSERT_EQ(row.risk_.plus_.failureStage_, "SAMPLE");
    ASSERT_EQ(row.plusFailureTradeId_, "domain");
    ASSERT_TRUE(row.risk_.minus_.pv_);
    ASSERT_FALSE(row.risk_.slope_);
    ASSERT_EQ(result.execution_.totalPaths_, 5U);
    ASSERT_EQ(result.execution_.productEvaluations_, 10U);
}

TEST(MarketIvScriptRefitTest, TestPortfolioFreezesUnionOfHistoricalFixingsOnce) {
    auto portfolio = PortfolioRequest(FlatRefitRequest());
    const String_ firstIndex = "EQ[PORTFOLIO_REFIT_FIRST]";
    const String_ secondIndex = "EQ[PORTFOLIO_REFIT_SECOND]";
    const DateTime_ fixing(Date_(2026, 11, 15), 0.);
    const auto restoreFirst = XGLOBAL::ScopedOverride_<FixHistory_>(
        [](const FixHistory_& saved) { XGLOBAL::StoreFixings("EQ[PORTFOLIO_REFIT_FIRST]", saved, false); }, Global::Fixings_().History(firstIndex));
    const auto restoreSecond = XGLOBAL::ScopedOverride_<FixHistory_>(
        [](const FixHistory_& saved) { XGLOBAL::StoreFixings("EQ[PORTFOLIO_REFIT_SECOND]", saved, false); }, Global::Fixings_().History(secondIndex));
    TestSupport::StoreScriptTestFixing(firstIndex, 80., fixing);
    TestSupport::StoreScriptTestFixing(secondIndex, 20., fixing);
    const auto dates = portfolio.trades_.front().product_->Dates();
    const auto trade = [&](const String_& index) {
        return Handle_<ScriptProductData_>(new ScriptProductData_(index, dates, {"pay PAYS FIX(" + index + ", 2026-11-15)"}));
    };
    portfolio.trades_ = {{"first", trade(firstIndex), 1.}, {"second", trade(secondIndex), -1.}};

    struct Mutation_ final : TestSupport::NamedFixingReadCounter_ {
        const String_& changedIndex_;
        DateTime_ time_;

        Mutation_(const String_& index, DateTime_ time) : changedIndex_(index), time_(time) {}

        void BeforeFixing(const Index_& index, const Environment_* environment, const DateTime_& time) override {
            if (fixings_ == 0)
                TestSupport::StoreScriptTestFixing(changedIndex_, 35., time_);
            NamedFixingReadCounter_::BeforeFixing(index, environment, time);
        }
    } observer(secondIndex, fixing);
    const Dal::Detail::ScopedFixingReadObserver_ scoped(&observer);
    const auto result = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
    ASSERT_NEAR(result.basePv_, .96 * (80. - 20.), 1e-12);
    ASSERT_EQ(observer.histories_.at(firstIndex), 1U);
    ASSERT_EQ(observer.histories_.at(secondIndex), 1U);
    ASSERT_EQ(observer.fixings_, 2U);
}

TEST(MarketIvScriptRefitTest, TestPortfolioContinuesAfterOneBadQuoteSide) {
    auto single = Request();
    auto fit = single.snapshot_.Request();
    fit.quotes_[0].bid_ = 0.;
    fit.quotes_[0].ask_ = .201;
    single.snapshot_ = FitMarketIvSurface(fit).Snapshot();
    single.blocks_ = 2;
    single.pathsPerBlock_ = 3;
    auto portfolio = PortfolioRequest(single);
    portfolio.trades_.push_back({"offset", single.product_, -.5});
    const auto result = EvaluateMarketIvScriptPortfolioRefitRisk(portfolio);
    ASSERT_EQ(result.rows_.size(), 2U);
    const auto& failed = result.rows_[0].risk_;
    ASSERT_EQ(failed.status_, "SIDE_FAILED");
    ASSERT_EQ(failed.minus_.failureStage_, "BUMP");
    ASSERT_FALSE(failed.minus_.pv_);
    ASSERT_TRUE(failed.plus_.pv_);
    ASSERT_FALSE(failed.slope_);
    ASSERT_FALSE(failed.standardError_);
    ASSERT_TRUE(result.rows_[1].risk_.slope_);
    ASSERT_EQ(result.execution_.refits_ + 1, result.execution_.plannedRefits_);
    ASSERT_EQ(result.execution_.totalPaths_ * 2, result.execution_.productEvaluations_);
}

TEST(MarketIvScriptRefitTest, TestMixedQuoteOrderAndSteps) {
    auto request = Request();
    request.steps_ = {.012, .0003};
    const auto explicitPlan = PlanMarketIvScriptRefit(request);
    const auto& rows = explicitPlan.rows_;
    ASSERT_EQ(rows.size(), 2U);
    ASSERT_EQ(rows[0].id_, "90");
    ASSERT_EQ(rows[0].quoteIndex_, 0U);
    ASSERT_EQ(rows[0].quoteType_, MarketIvQuoteType_::Value_::DECIMAL_IV);
    ASSERT_EQ(rows[0].inputUnit_, "decimal_iv");
    ASSERT_EQ(rows[0].step_, .0003);
    ASSERT_EQ(rows[1].id_, "110");
    ASSERT_EQ(rows[1].quoteIndex_, 2U);
    ASSERT_EQ(rows[1].quoteType_, MarketIvQuoteType_::Value_::PRICE);
    ASSERT_EQ(rows[1].inputUnit_, "premium");
    ASSERT_EQ(rows[1].step_, .012);
    ASSERT_DOUBLE_EQ(rows[1].forward_, 105.);
    ASSERT_DOUBLE_EQ(rows[1].discount_, .96);

    request.steps_.clear();
    const auto defaults = PlanMarketIvScriptRefit(request);
    ASSERT_EQ(defaults.rows_[0].step_, 1e-4);
    ASSERT_DOUBLE_EQ(defaults.rows_[1].step_, 1e-4 * .96 * 105.);
    ASSERT_EQ(explicitPlan.request_.steps_.size(), 2U);
}

TEST(MarketIvScriptRefitTest, TestFixedPairsShareOneBaseAndDisjointBlocks) {
    auto request = Request();
    request.blocks_ = 3;
    request.pathsPerBlock_ = 2;
    request.budget_.maxScenarios_ = 5;
    request.budget_.maxTotalPaths_ = 30;
    request.budget_.workspaceBudgetBytes_ = PlanMarketIvScriptRefit(request).work_.reservedWorkspaceBytes_;
    const auto plan = PlanMarketIvScriptRefit(request);
    Vector_<String_> quoted;
    size_t fits = 0;
    const MarketIvDetail::ScopedFitStartCounter_ observeFits(&fits);
    const auto result = SampleMarketIvScriptModelPairs(plan, [&](const auto& quote) {
        quoted.push_back(quote.id_);
        return MarketIvScriptModelPair_{plan.baseModel_, plan.baseModel_};
    });
    ASSERT_EQ(quoted, (Vector_<String_>{"90", "110"}));
    ASSERT_EQ(fits, 0U);
    ASSERT_EQ(result.base_.blockMeans_.size(), 3U);
    ASSERT_NE(result.base_.blockMeans_[0], result.base_.blockMeans_[1]);
    ASSERT_EQ(result.rows_.size(), 2U);
    for (const auto& row : result.rows_) {
        ASSERT_EQ(row.plus_.blockMeans_, result.base_.blockMeans_);
        ASSERT_EQ(row.minus_.blockMeans_, result.base_.blockMeans_);
        ASSERT_EQ(row.slope_, 0.);
        ASSERT_EQ(row.standardError_, 0.);
    }
    ASSERT_EQ(result.scenarios_, 5U);
    ASSERT_EQ(result.totalPaths_, 30U);
    ASSERT_EQ(result.refits_, 0U);
    ASSERT_EQ(result.grids_, 0U);
    ASSERT_GT(result.peakWorkspaceBytes_, 0U);
    ASSERT_LE(result.peakWorkspaceBytes_, plan.work_.reservedWorkspaceBytes_);
    RecordProperty("samplingPeakBytes", std::to_string(result.peakWorkspaceBytes_));
}

TEST(MarketIvScriptRefitTest, TestEnumeratedPathsAndPairedStandardError) {
    auto request = TwoStepRequest();
    const auto grid = [&](const auto& snapshot) { return CalibrateMarketIvDupire(snapshot, request.grid_); };
    const auto base = grid(request.snapshot_), up = grid(Request(false, .21).snapshot_), down = grid(Request(false, .19).snapshot_);
    const MarketIvScriptModelPair_ models{BuildMarketIvLocalVolModelData("up", up, request.model_),
                                          BuildMarketIvLocalVolModelData("down", down, request.model_)};
    for (bool bridge : {false, true}) {
        const auto reference = [&](const auto& scenario) { return EnumeratedPvs(scenario.SurfaceData().vols_(0, 0), bridge); };
        const auto basePvs = reference(base), plus = reference(up), minus = reference(down);
        for (bool compiled : {true, false})
            for (size_t blockSize : {1U, 2U}) {
                SCOPED_TRACE(::testing::Message() << "compiled=" << compiled << " bridge=" << bridge << " paths per block=" << blockSize);
                request.simulation_.useBb_ = bridge;
                request.simulation_.compiled_ = compiled;
                request.blocks_ = 6 / blockSize;
                request.pathsPerBlock_ = blockSize;
                const auto plan = PlanMarketIvScriptRefit(request);
                const auto result = SampleMarketIvScriptModelPairs(plan, [&](const auto&) { return models; });
                ASSERT_EQ(result.simulationTimes_, (Vector_<>{0., .25, 1.}));
                ASSERT_EQ(result.factor_, "W_EQ");
                ASSERT_EQ(result.useBb_, bridge);
                ASSERT_EQ(result.pathsPerBlock_, blockSize);
                ASSERT_EQ(result.rows_.size(), 1U);
                CheckEnumeratedBlockPvs(result, basePvs, plus, minus, !bridge && compiled && blockSize == 2);
            }
    }
}

TEST(MarketIvScriptRefitTest, TestSwappedIntervalsIdentifySideAndPreserveCallerTape) {
    auto request = TwoStepRequest();
    const auto plan = PlanMarketIvScriptRefit(request);
    request.grid_.times_ = {.75}; // Exchange dt=1/4 and dt=3/4, preserving SimDim, factor and RNG.
    const auto swapped = BuildMarketIvLocalVolModelData("swapped", CalibrateMarketIvDupire(request.snapshot_, request.grid_), request.model_);
    AAD::RecordingScope_ caller;
    caller.StartRecording();
    AAD::Number_ input(3.);
    AAD::Number_ output = input * input;
    const auto nodes = AAD::Tape()->nodes_.Size();
    const auto reverses = AAD::Tape()->ReverseEventCount();
    for (bool mismatch : {false, true}) {
        try {
            const auto result = SampleMarketIvScriptModelPairs(
                plan, [&](const auto&) { return MarketIvScriptModelPair_{plan.baseModel_, mismatch ? swapped : plan.baseModel_}; });
            ASSERT_FALSE(mismatch);
            ASSERT_EQ(result.totalPaths_, 18U);
        } catch (const MarketIvLocalVolError_& e) {
            ASSERT_TRUE(mismatch);
            ASSERT_EQ(e.code_, "MarketIvCoordinateMismatch");
            ASSERT_EQ(e.field_, "/models/90/minus/simulation/times/1");
            ASSERT_DOUBLE_EQ(std::stod(e.expected_.c_str()), .25);
            ASSERT_DOUBLE_EQ(std::stod(e.actual_.c_str()), .75);
        }
        ASSERT_EQ(AAD::Tape()->nodes_.Size(), nodes);
        ASSERT_EQ(AAD::Tape()->ReverseEventCount(), reverses);
    }
    caller.FinishRecording();
    caller.ClearAdjoints();
    Adjoint(output) = 1.;
    caller.Reverse();
    ASSERT_DOUBLE_EQ(Adjoint(input), 6.);
}

TEST(MarketIvScriptRefitTest, TestSideCannotExpandFrozenWorkspaceEnvelope) {
    auto request = TwoStepRequest();
    const auto plan = PlanMarketIvScriptRefit(request);
    ++request.model_.workspaceBudgetBytes_;
    const auto larger = BuildMarketIvLocalVolModelData("larger", CalibrateMarketIvDupire(request.snapshot_, request.grid_), request.model_);
    try {
        static_cast<void>(SampleMarketIvScriptModelPairs(plan, [&](const auto&) { return MarketIvScriptModelPair_{larger, plan.baseModel_}; }));
        FAIL() << "Expected the frozen model workspace envelope";
    } catch (const MarketIvLocalVolError_& error) {
        ASSERT_EQ(error.code_, "MarketIvLocalVolBudgetExceeded");
        ASSERT_EQ(error.stage_, "Sample");
        ASSERT_EQ(error.field_, "/models/90/plus/settings/workspace_budget_bytes");
    }
}

TEST(MarketIvScriptRefitTest, TestFrozenMarketRejectsSideDrift) {
    auto request = TwoStepRequest();
    request.product_ = Handle_<ScriptProductData_>(new ScriptProductData_("cash", request.product_->Dates(), {"pay PAYS 1"}));
    const auto plan = PlanMarketIvScriptRefit(request);
    const Date_ today = *request.valuation_.evaluationDate_, expiry = today.AddDays(365);
    const auto reject = [&](double spot, double forward, double discount, const String_& field) {
        auto fit = request.snapshot_.Request();
        fit.market_ = MarketIvMarket_(today, spot, {{expiry, forward, discount}});
        fit.quotes_.back().mid_ = discount * forward * MarketIvDetail::NormalizedBlack(std::log(110. / forward), .04);
        const auto fitted = FitMarketIvSurface(fit);
        ASSERT_TRUE(fitted.IsSuccess());
        const auto side = BuildMarketIvLocalVolModelData("drift", CalibrateMarketIvDupire(fitted.Snapshot(), request.grid_), request.model_);
        try {
            const auto result = SampleMarketIvScriptModelPairs(plan, [&](const auto&) { return MarketIvScriptModelPair_{plan.baseModel_, side}; });
            FAIL() << "Accepted market drift with slope " << result.rows_.front().slope_;
        } catch (const MarketIvLocalVolError_& e) {
            ASSERT_EQ(e.code_, "MarketIvSourceMismatch");
            ASSERT_EQ(e.stage_, "Sample");
            ASSERT_EQ(e.field_, "/models/90/minus/market/" + field);
        }
    };
    reject(100., 105., .95, "terms/0/discount");
    reject(100., 104., .96, "terms/0/forward");
    reject(101., 105., .96, "spot");
}

TEST(MarketIvScriptRefitTest, TestPathCountFollowsAdmittedBatches) {
    auto request = TwoStepRequest();
    request.budget_.maxTotalPaths_ = 18;
    const auto plan = PlanMarketIvScriptRefit(request);
    request.pathsPerBlock_ = 4;
    ASSERT_THROW(static_cast<void>(PlanMarketIvScriptRefit(request)), MarketIvLocalVolError_);
    ASSERT_FALSE(std::is_aggregate_v<MarketIvScriptRefitPlan_>);
    ASSERT_FALSE((std::is_constructible_v<MarketIvScriptRefitPlan_, decltype(request), decltype(plan.rows_), decltype(plan.work_),
                                          decltype(plan.baseModel_), decltype(plan.prepared_)>));
    const auto result = SampleBaseOnly(plan);
    ASSERT_EQ(result.totalPaths_, 18U);
    RecordProperty("pathsAtBudget18", std::to_string(result.totalPaths_));
    request.budget_.maxTotalPaths_ = 36;
    const auto larger = PlanMarketIvScriptRefit(request);
    const auto expanded = SampleBaseOnly(larger);
    ASSERT_EQ(expanded.totalPaths_, 36U);
    RecordProperty("pathsAtBudget36", std::to_string(expanded.totalPaths_));
}

TEST(MarketIvScriptRefitTest, TestSamplingPeakMatchesLiveBuffers) {
    auto request = TwoStepRequest();
    request.grid_.spots_.Resize(801);
    for (size_t i = 0; i < request.grid_.spots_.size(); ++i)
        request.grid_.spots_[i] = 80. + i * .05;
    const auto plan = PlanMarketIvScriptRefit(request);
    const auto construction = plan.baseModel_->ConstructionExecution();
    SamplingCapacity_ measured;
    size_t reported;
    {
        const Dal::Detail::OwnedBufferScope_ meter(&measured);
        const auto result = SampleBaseOnly(plan);
        reported = result.peakWorkspaceBytes_;
    }
    ASSERT_EQ(measured.live_, 0U);
    // OwnedBufferScope observes vector storage. The capacity ledger also charges the heap-allocated
    // hybrid model and its components, which remain live from preparation through the last path.
    SamplingCapacity_ preparation;
    size_t modelObjects, preparationPeak;
    {
        const Dal::Detail::OwnedBufferScope_ meter(&preparation);
        AAD::MarketIvLocalVolModel_ model(*plan.baseModel_);
        model.ValidateRequest(false, false, request.valuation_.evaluationDate_, request.simulation_.rsg_);
        model.Allocate(plan.prepared_->TimeLine(), plan.prepared_->DefLine());
        model.Init(plan.prepared_->TimeLine(), plan.prepared_->DefLine());
        const auto shared = model.Execution().sharedNumericBytes_;
        RecordProperty("sharedModel", std::to_string(shared));
        RecordProperty("preparedVectors", std::to_string(preparation.live_));
        RecordProperty("prepareVectorPeak", std::to_string(preparation.peak_));
        RecordProperty("worker", std::to_string(model.Execution().perWorkerNumericBytes_));
        ASSERT_GT(shared, preparation.live_);
        modelObjects = shared - preparation.live_;
        preparationPeak = model.PreparationPeakBytes();
    }
    ASSERT_EQ(preparation.live_, 0U);
    ASSERT_EQ(preparationPeak, preparation.peak_ + modelObjects);
    RecordProperty("modelPayload", std::to_string(construction.numericPayloadBytes_));
    RecordProperty("historicalConstructionPeak", std::to_string(construction.peakWorkspaceBytes_));
    RecordProperty("samplingVectorPeak", std::to_string(measured.peak_));
    RecordProperty("modelObjects", std::to_string(modelObjects));
    RecordProperty("preparationPeak", std::to_string(preparationPeak));
    RecordProperty("reportedPeak", std::to_string(reported));
    ASSERT_EQ(reported, construction.numericPayloadBytes_ + measured.peak_ + modelObjects);
}

TEST(MarketIvScriptRefitTest, TestRepresentableMeanOfLargeCashPayments) {
    auto request = TwoStepRequest();
    request.product_ = Handle_<ScriptProductData_>(new ScriptProductData_("large", request.product_->Dates(), {"pay PAYS 1E308"}));
    const auto plan = PlanMarketIvScriptRefit(request);
    const auto result = SampleBaseOnly(plan);
    for (double pv : result.base_.blockMeans_)
        ASSERT_NEAR(pv / 1e308, .96, 1e-14);
    ASSERT_NEAR(result.base_.mean_ / 1e308, .96, 1e-14);
    ASSERT_EQ(result.rows_[0].slope_, 0.);
    ASSERT_EQ(result.rows_[0].standardError_, 0.);
}

TEST(MarketIvScriptRefitTest, TestOppositePayoffOrdersRetainNetAmount) {
    auto request = BranchRequest();
    const auto modelAtVol = [&](double vol) {
        return BuildMarketIvLocalVolModelData("side", CalibrateMarketIvDupire(BranchSnapshot(vol), request.grid_), request.model_);
    };
    const MarketIvScriptModelPair_ pair{modelAtVol(.21), modelAtVol(.19)};
    const auto sample = [&](size_t paths) {
        request.blocks_ = 6 / paths;
        request.pathsPerBlock_ = paths;
        return SampleMarketIvScriptModelPairs(PlanMarketIvScriptRefit(request), [&](const auto&) { return pair; });
    };
    const auto paths = sample(1).rows_.front();
    constexpr double positive = 1e16, negative = -9999999999999998.;
    ASSERT_EQ(paths.plus_.blockMeans_, (Vector_<>{positive, negative, positive, positive, positive, positive}));
    ASSERT_EQ(paths.minus_.blockMeans_, (Vector_<>{negative, positive, positive, positive, positive, positive}));
    const auto row = sample(2).rows_.front();
    const Vector_<> expected{1., positive, positive};
    EXPECT_EQ(row.plus_.blockMeans_, expected);
    EXPECT_EQ(row.minus_.blockMeans_, expected);
    EXPECT_EQ(row.slope_, 0.);
    EXPECT_EQ(row.standardError_, 0.);
}

TEST(MarketIvScriptRefitTest, TestSamplingCountsDistinctPayloadStorage) {
    auto request = BranchRequest();
    request.grid_.spots_.Resize(801);
    for (size_t i = 0; i < request.grid_.spots_.size(); ++i)
        request.grid_.spots_[i] = 80. + .05 * i;
    const auto plan = PlanMarketIvScriptRefit(request);
    const auto base = plan.baseModel_;
    const auto rename = [](const auto& model, const char* name) {
        return handle_cast<MarketIvLocalVolModelData_>(Handle_<ModelData_>(model->MutantModel(name, {})));
    };
    const auto build = [&](const MarketIvCalibrationSnapshot_& snapshot) {
        return BuildMarketIvLocalVolModelData("same", CalibrateMarketIvDupire(snapshot, request.grid_), request.model_);
    };
    const auto measure = [&](const MarketIvScriptModelPair_& pair) {
        SamplingCapacity_ measured;
        const Dal::Detail::OwnedBufferScope_ meter(&measured);
        const auto peak = SampleMarketIvScriptModelPairs(plan, [&](const auto&) { return pair; }).peakWorkspaceBytes_;
        EXPECT_EQ(measured.live_, 0U);
        return std::make_pair(peak, measured.peak_);
    };
    const auto original = measure({base, base});
    const auto payload = base->ConstructionExecution().numericPayloadBytes_;
    const auto check = [&](const char* label, const MarketIvScriptModelPair_& pair, size_t extraBytes) {
        SCOPED_TRACE(label);
        ASSERT_EQ(pair.plus_->ModelIdentity(), base->ModelIdentity());
        ASSERT_EQ(pair.minus_->ModelIdentity(), base->ModelIdentity());
        const auto [peak, vectorBytes] = measure(pair);
        RecordProperty(label, std::to_string(peak));
        EXPECT_EQ(vectorBytes, original.second);
        EXPECT_EQ(peak, original.first + extraBytes);
    };
    RecordProperty("originalPeak", std::to_string(original.first));
    RecordProperty("payloadBytes", std::to_string(payload));
    RecordProperty("vectorPeak", std::to_string(original.second));
    check("renamed", {rename(base, "up"), rename(base, "down")}, 0);
    const auto independent = build(BranchSnapshot(.2));
    check("independentAndRenamed", {independent, rename(independent, "down")}, payload);
    check("independentPair", {independent, build(BranchSnapshot(.2))}, 2 * payload);
    check("sharedSnapshot", {base, build(request.snapshot_)}, payload - request.snapshot_.Execution().numericPayloadBytes_);
}

TEST(MarketIvScriptRefitTest, TestSamplingUsesCanonicalModelCurrency) {
    auto request = TwoStepRequest();
    request.model_.currency_ = " USD ";
    const auto plan = PlanMarketIvScriptRefit(request);
    ASSERT_EQ(plan.baseModel_->Configuration().currency_, "USD");
    const auto same = SampleBaseOnly(plan);
    ASSERT_EQ(same.totalPaths_, 18U);
    request.model_.currency_ = "EUR";
    const auto other = BuildMarketIvLocalVolModelData("other", CalibrateMarketIvDupire(request.snapshot_, request.grid_), request.model_);
    ASSERT_THROW(
        static_cast<void>(SampleMarketIvScriptModelPairs(plan, [&](const auto&) { return MarketIvScriptModelPair_{other, plan.baseModel_}; })),
        Exception_);
}

TEST(MarketIvScriptRefitTest, TestInvalidBidRetainsOppositeModelAndFollowingRow) {
    auto request = Request();
    auto base = request.snapshot_.Request();
    base.quotes_[0].bid_ = 0.;
    base.quotes_[0].ask_ = .201;
    request.snapshot_ = FitMarketIvSurface(base).Snapshot();
    const auto plan = PlanMarketIvScriptRefit(request);
    const auto pair = BuildMarketIvScriptRefitPair(plan, 0);
    ASSERT_TRUE(pair.plus_.model_);
    ASSERT_FALSE(pair.minus_.model_);
    ASSERT_EQ(pair.minus_.failureStage_, "BUMP");
    ASSERT_NE(pair.minus_.failure_.find(".bid"), String_::npos);
    ASSERT_EQ(pair.Status(), "SIDE_FAILED");
    ASSERT_FALSE(pair.symmetricBumpSlope_);
    const auto next = BuildMarketIvScriptRefitPair(plan, 1);
    ASSERT_TRUE(next.plus_.model_) << next.plus_.failure_;
    ASSERT_TRUE(next.minus_.model_) << next.minus_.failure_;
}

TEST(MarketIvScriptRefitTest, TestPairReportsChangeFromBaseFitRegime) {
    const auto plan = PlanMarketIvScriptRefit(Request());
    const auto pair = BuildMarketIvScriptRefitPair(plan, 0);
    ASSERT_TRUE(pair.plus_.model_);
    ASSERT_TRUE(pair.minus_.model_);
    const auto& base = plan.request_.snapshot_.RegimeSignature();
    for (const auto* side : {&pair.plus_, &pair.minus_})
        ASSERT_EQ(side->regimeChanged_, side->model_->Snapshot().RegimeSignature() != base);
    ASSERT_TRUE(pair.plus_.regimeChanged_ || pair.minus_.regimeChanged_);
    ASSERT_EQ(pair.Status(), "REGIME_CHANGED");
}

TEST(MarketIvScriptRefitTest, TestUnchangedRegimeWithDistinctModels) {
    auto request = Request();
    request.quoteIds_ = {"90"};
    request.steps_ = {1e-12};
    const auto plan = PlanMarketIvScriptRefit(request);
    const auto pair = BuildMarketIvScriptRefitPair(plan, 0);
    ASSERT_TRUE(pair.plus_.model_);
    ASSERT_TRUE(pair.minus_.model_);
    ASSERT_NE(pair.plus_.model_->ModelIdentity(), pair.minus_.model_->ModelIdentity());
    ASSERT_FALSE(pair.plus_.regimeChanged_);
    ASSERT_FALSE(pair.minus_.regimeChanged_);
    ASSERT_EQ(pair.Status(), "SUCCESS");
    ASSERT_THROW(static_cast<void>(BuildMarketIvScriptRefitPair(plan, plan.rows_.size())), Exception_);
}

TEST(MarketIvScriptRefitTest, TestGridFailurePreservesCertifiedFit) {
    auto request = Request();
    auto base = request.snapshot_.Request();
    base.quotes_.Resize(1);
    base.quotes_[0].id_ = "only-iv";
    base.quotes_[0].strike_ = 105.;
    request.snapshot_ = FitMarketIvSurface(base).Snapshot();
    request.quoteIds_ = {"only-iv"};
    request.steps_ = {.001};
    request.grid_.settings_.evaluation_.minTotalVariance_ = .003995;
    const auto plan = PlanMarketIvScriptRefit(request);
    const auto pair = BuildMarketIvScriptRefitPair(plan, 0);
    ASSERT_TRUE(pair.plus_.model_) << pair.plus_.failure_;
    ASSERT_FALSE(pair.minus_.model_);
    ASSERT_EQ(pair.minus_.failureStage_, "GRID");
    ASSERT_GE(pair.minus_.selectedStart_, 0);
    ASSERT_NE(pair.minus_.failure_.find("Dupire node"), String_::npos);
    ASSERT_FALSE(pair.symmetricBumpSlope_);
}

TEST(MarketIvScriptRefitTest, TestPreflightRejectsInvalidFieldsBeforeWork) {
    size_t fitStarts = 0;
    const MarketIvDetail::ScopedFitStartCounter_ observeFits(&fitStarts);
    const auto base = Request();
    ASSERT_EQ(fitStarts, 1U);
    fitStarts = 0;
    TestSupport::SubmissionCounter_ sampling;
    const Script::Detail::ScopedSimulationObserver_ observeSampling(&sampling);
    const auto reject = [&](const char* field, auto change) {
        SCOPED_TRACE(field);
        auto request = base;
        change(&request);
        try {
            static_cast<void>(PlanMarketIvScriptRefit(request));
            FAIL() << "Expected preflight failure for " << field;
        } catch (const Exception_& e) {
            ASSERT_NE(std::string(e.what()).find(field), std::string::npos) << e.what();
        }
        ASSERT_EQ(fitStarts, 0U);
        ASSERT_EQ(sampling.submissions_, 0U);
    };
    reject("/quote_ids", [](auto* r) { r->quoteIds_ = {"90", "90"}; });
    reject("/quote_ids", [](auto* r) { r->quoteIds_ = {"100", "missing"}; });
    reject("/steps", [](auto* r) { r->steps_ = {1.}; });
    for (double h : {0., -1., std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN(),
                     std::numeric_limits<double>::denorm_min()})
        reject("/steps", [h](auto* r) { r->steps_ = {h, .01}; });
    reject("/valuation/evaluation_date", [](auto* r) { r->valuation_.evaluationDate_ = r->valuation_.evaluationDate_->AddDays(1); });
    reject("/simulation/enable_aad", [](auto* r) { r->simulation_.enableAad_ = true; });
    reject("/product/exercise", [](auto* r) {
        r->product_ = Handle_<ScriptProductData_>(new ScriptProductData_("exercise", r->product_->Dates(), {"EXERCISE MAX(spot() - 100, 0)"}));
    });
    reject("/budget/max_scenarios", [](auto* r) { r->budget_.maxScenarios_ = 4; });
    reject("/budget/workspace_bytes", [](auto* r) { r->budget_.workspaceBudgetBytes_ = 0; });
    reject("/budget/max_total_paths", [](auto* r) { r->budget_.maxTotalPaths_ = 81919; });
    reject("/budget/max_model_row_evaluations", [](auto* r) { r->budget_.maxModelRowEvaluations_ = 19999999; });
    reject("/simulation/rsg", [](auto* r) { r->simulation_.rsg_ = "sobol"; });
    reject("/simulation/normal_precision", [](auto* r) { r->simulation_.normalPrecision_ = "Fast"; });
    reject("/blocks", [](auto* r) { r->blocks_ = 1; });
    reject("/paths_per_block", [](auto* r) { r->pathsPerBlock_ = 0; });
}

TEST(MarketIvScriptRefitTest, TestBothBumpsMustMoveTheWholeBand) {
    auto request = Request(true);
    request.steps_ = {1e-15, .0003};
    const auto& quote = request.snapshot_.Request().quotes_[2];
    ASSERT_NE(quote.mid_ + request.steps_[0], quote.mid_);
    ASSERT_EQ(*quote.ask_ + request.steps_[0], *quote.ask_);
    ASSERT_THROW(static_cast<void>(PlanMarketIvScriptRefit(request)), Exception_);
}

TEST(MarketIvScriptRefitTest, TestBudgetOverflowsIdentifyPreflightFieldBeforeWork) {
    const auto base = Request();
    const auto maximum = std::numeric_limits<size_t>::max();
    const auto rejectOverflow = [&](const char* operation, const char* field, auto configure) {
        SCOPED_TRACE(operation);
        auto request = base;
        configure(&request);
        size_t fitStarts = 0;
        const MarketIvDetail::ScopedFitStartCounter_ observeFits(&fitStarts);
        TestSupport::SubmissionCounter_ sampling;
        const Script::Detail::ScopedSimulationObserver_ observeSampling(&sampling);
        try {
            static_cast<void>(PlanMarketIvScriptRefit(request));
            FAIL() << "Expected budget overflow";
        } catch (const MarketIvLocalVolError_& error) {
            EXPECT_STREQ(error.code_.c_str(), "MarketIvLocalVolBudgetExceeded");
            EXPECT_STREQ(error.stage_.c_str(), "Preflight");
            EXPECT_STREQ(error.field_.c_str(), field);
            EXPECT_STREQ(error.actual_.c_str(), "overflow");
        }
        EXPECT_EQ(fitStarts, 0U);
        EXPECT_EQ(sampling.submissions_, 0U);
    };

    rejectOverflow("paths per scenario", "/budget/max_total_paths", [&](auto* r) {
        r->blocks_ = 2;
        r->pathsPerBlock_ = maximum;
    });
    rejectOverflow("paths across all scenarios", "/budget/max_total_paths", [&](auto* r) {
        r->blocks_ = 2;
        r->pathsPerBlock_ = maximum / 2;
        r->budget_.maxTotalPaths_ = maximum;
    });
    auto fitRequest = base.snapshot_.Request();
    fitRequest.settings_.maxModelRowEvaluations_ = maximum;
    const auto fit = FitMarketIvSurface(fitRequest);
    ASSERT_TRUE(fit.IsSuccess()) << fit.Failure().c_str();
    rejectOverflow("fit rows across refits", "/budget/max_model_row_evaluations", [&](auto* r) { r->snapshot_ = fit.Snapshot(); });
    rejectOverflow("three model payloads", "/budget/workspace_bytes", [&](auto* r) { r->model_.numericPayloadBudgetBytes_ = maximum; });
    rejectOverflow("grid plus model payload", "/budget/workspace_bytes", [&](auto* r) { r->grid_.settings_.numericPayloadBudgetBytes_ = maximum; });
}

TEST(MarketIvScriptRefitTest, TestPlanOwnsInputsAndAdmitsExactBudget) {
    const auto plan = [] {
        auto request = Request();
        request.blocks_ = 2;
        request.pathsPerBlock_ = 3;
        request.budget_.maxScenarios_ = 5;
        request.budget_.maxTotalPaths_ = 30;
        request.budget_.maxModelRowEvaluations_ = 20000000;
        const auto initial = PlanMarketIvScriptRefit(request);
        request.budget_.workspaceBudgetBytes_ = initial.work_.reservedWorkspaceBytes_;
        const auto exact = PlanMarketIvScriptRefit(request);
        --request.budget_.workspaceBudgetBytes_;
        EXPECT_THROW(static_cast<void>(PlanMarketIvScriptRefit(request)), Exception_);
        request.grid_.spots_[0] = 1.;
        request.model_.maxStep_ = .5;
        request.simulation_.useBb_ = true;
        return exact;
    }();
    ASSERT_EQ(plan.rows_[0].id_, "90");
    ASSERT_EQ(plan.request_.product_->EventTexts().front(), "pay PAYS MAX(spot() - 100, 0)");
    ASSERT_EQ(plan.request_.grid_.spots_, (Vector_<>{80., 100., 120.}));
    ASSERT_EQ(plan.request_.grid_.times_, (Vector_<>{.1, 1.}));
    ASSERT_EQ(plan.request_.model_.maxStep_, 1. / 52.);
    ASSERT_FALSE(plan.request_.simulation_.useBb_);
    ASSERT_TRUE(plan.baseModel_);
    ASSERT_EQ(plan.work_.refits_, 4U);
    ASSERT_EQ(plan.work_.grids_, 5U);
    ASSERT_EQ(plan.work_.scenarios_, 5U);
    ASSERT_EQ(plan.work_.pathsPerScenario_, 6U);
    ASSERT_EQ(plan.work_.totalPaths_, 30U);
    ASSERT_EQ(plan.work_.modelRowEvaluationLimit_, 20000000U);
    ASSERT_EQ(plan.work_.reservedWorkspaceBytes_, plan.request_.budget_.workspaceBudgetBytes_);
}

TEST(MarketIvScriptRefitTest, TestMovedRequestCannotChangePlanThroughSavedReferences) {
    auto request = Request();
    request.steps_ = {.012, .0003};
    auto& time = request.grid_.times_.front();
    auto& step = request.steps_.front();
    auto& id = request.quoteIds_.front();

    const auto plan = PlanMarketIvScriptRefit(std::move(request));
    time = .2;
    step = .04;
    id = "100";

    const auto summary = plan.baseModel_->Summary();
    ASSERT_EQ(summary.gridFirstTime_, .1);
    EXPECT_EQ(plan.request_.grid_.times_.front(), summary.gridFirstTime_);
    ASSERT_EQ(plan.rows_.size(), 2U);
    ASSERT_EQ(plan.rows_[1].id_, "110");
    ASSERT_EQ(plan.rows_[1].step_, .012);
    EXPECT_EQ(plan.request_.quoteIds_.front(), plan.rows_[1].id_);
    EXPECT_EQ(plan.request_.steps_.front(), plan.rows_[1].step_);
}

TEST(MarketIvScriptRefitTest, TestPlanFreezesGlobalFixingAndValuationDate) {
    auto request = Request();
    const Date_ today = *request.valuation_.evaluationDate_;
    const auto dateScope = XGLOBAL::SetEvaluationDateInScope(today);
    request.valuation_.evaluationDate_.reset();
    const String_ index = "EQ[DAL561_HISTORY]";
    const XGLOBAL::ScopedOverride_<FixHistory_> restore([](const FixHistory_& saved) { XGLOBAL::StoreFixings("EQ[DAL561_HISTORY]", saved, false); },
                                                        Global::Fixings_().History(index));
    const DateTime_ fixingTime(today.AddDays(-1), 0.);
    request.product_ = Handle_<ScriptProductData_>(new ScriptProductData_("fixed", request.product_->Dates(), {"pay PAYS FIX(" + index + ", 2026-11-15)"}));
    TestSupport::StoreScriptTestFixing(index, 87., fixingTime);
    const auto plan = PlanMarketIvScriptRefit(request);
    TestSupport::StoreScriptTestFixing(index, 91., fixingTime);
    const auto changed = PlanMarketIvScriptRefit(request);
    ASSERT_EQ(plan.request_.valuation_.evaluationDate_, today);
    ASSERT_TRUE(plan.request_.valuation_.fixings_);
    ASSERT_EQ(plan.request_.valuation_.fixings_->Find(index, fixingTime), 87.);
    ASSERT_EQ(changed.request_.valuation_.fixings_->Find(index, fixingTime), 91.);
    request.valuation_.fixings_ = plan.request_.valuation_.fixings_;
    ASSERT_EQ(PlanMarketIvScriptRefit(request).request_.valuation_.fixings_, request.valuation_.fixings_);
}
