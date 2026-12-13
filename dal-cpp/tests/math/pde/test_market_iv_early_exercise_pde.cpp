#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <tuple>

#include <dal/math/pde/earlyexercisepdeinternal.hpp>
#include <dal/math/pde/marketivearlyexercisepde.hpp>
#include <dal/model/surface/marketivsurfaceinternal.hpp>

#include <marketivpdefixture.hpp>

using namespace Dal;
using namespace Dal::PDE;

namespace {
    const Date_ TODAY(2026, 11, 16);
    const Date_ MATURITY = TODAY.AddDays(365);

    MarketIvDupireResult_ FlatGrid(bool atmOnly = false) {
        MarketIvFitRequest_ fit{NewFlatMarketIvMarket(TODAY, 100., 0.05, 0.01, {MATURITY}), {}, {}};
        const auto strikes = atmOnly ? Vector_<>{fit.market_.Terms().front().forward_} : Vector_<>{85., 100., 115.};
        for (const double strike : strikes) {
            MarketIvQuote_ quote;
            quote.id_ = String_(std::to_string(fit.quotes_.size()));
            quote.expiry_ = MATURITY;
            quote.strike_ = strike;
            quote.optionType_ = OptionType_("CALL");
            quote.quoteType_ = MarketIvQuoteType_("DECIMAL_IV");
            quote.mid_ = 0.2;
            fit.quotes_.push_back(quote);
        }
        const auto fitResult = FitMarketIvSurface(fit);
        REQUIRE(fitResult.IsSuccess(), fitResult.Failure());
        return CalibrateMarketIvDupire(fitResult.Snapshot(), {{80., 100., 120.}, {1.}, {}});
    }

    EarlyExercisePdeContract_ AmericanPut() { return {TODAY, MATURITY, 100., OptionType_("PUT"), EarlyExerciseStyle_("AMERICAN"), {}}; }
    MarketIvEarlyExercisePdeQuoteRiskBudget_ RiskBudget(size_t buckets) {
        return {4 * buckets, 1 + 4 * buckets, 20000000 * buckets, 500000000, 300000000};
    }
    MarketIvEarlyExercisePdeQuoteRiskRequest_ BermudanCrankNicolsonQuoteRiskRequest() {
        const Date_ event = TODAY.AddDays(146);
        const MarketIvMarket_ market(TODAY, 100., {{event, 102., .99}, {MATURITY, 106., 1.005}});
        const MarketIvQuote_ quote{"atm", MATURITY, 106., OptionType_("CALL"), MarketIvQuoteType_("DECIMAL_IV"), .20};
        const auto fit = FitMarketIvSurface({market, {quote}, {}});
        REQUIRE(fit.IsSuccess(), fit.Failure());
        const EarlyExercisePdeContract_ contract{TODAY, MATURITY, 100., OptionType_("PUT"), EarlyExerciseStyle_("BERMUDAN"), {event, MATURITY}};
        auto settings = EarlyExercisePdeSettings_();
        settings.gridPoints_ = 41;
        settings.ordinarySteps_ = 4;
        settings.theta_ = .5;
        settings.rannacherIntervals_ = 1;
        settings.maxActualSteps_ = 512;
        return {contract, fit.Snapshot(), {{80., 100., 120.}, {.4, 1.}, {}}, {"atm"}, {.15}, RiskBudget(1), settings};
    }
    MarketIvDupireResult_ ExplicitRefit(const MarketIvEarlyExercisePdeQuoteRiskRequest_& request, size_t index, double change) {
        auto quotes = request.snapshot_.Request().quotes_;
        auto& quote = quotes[index];
        quote.mid_ += change;
        if (quote.bid_) {
            *quote.bid_ += change;
            *quote.ask_ += change;
        }
        const auto fit = RefitMarketIvSurface(request.snapshot_, quotes);
        REQUIRE(fit.IsSuccess(), fit.Failure());
        const auto grid = CalibrateMarketIvDupire(fit.Snapshot(), request.grid_);
        REQUIRE(grid.IsSuccess(), grid.Failure());
        return grid;
    }
    double VolatilityAt(const LocalVolSurfaceData_& surface, double x, double t) {
        const auto weights = [](const Vector_<>& knots, double z) {
            const auto upper = std::upper_bound(knots.begin(), knots.end(), z);
            if (upper == knots.begin())
                return std::tuple{0, 0, 0.0};
            const auto last = static_cast<int>(knots.size()) - 1;
            if (upper == knots.end())
                return std::tuple{last, last, 0.0};
            const int b = static_cast<int>(upper - knots.begin());
            return std::tuple{b - 1, b, (z - knots[b - 1]) / (knots[b] - knots[b - 1])};
        };
        const auto [a, b, f] = weights(surface.spots_, std::exp(x));
        const auto [c, d, g] = weights(surface.times_, t);
        const double spatial = a == b ? f : (x - std::log(surface.spots_[a])) / std::log(surface.spots_[b] / surface.spots_[a]);
        const double lower = surface.vols_(a, c) + g * (surface.vols_(a, d) - surface.vols_(a, c));
        const double upper = surface.vols_(b, c) + g * (surface.vols_(b, d) - surface.vols_(b, c));
        return lower + spatial * (upper - lower);
    }
    struct LogPutReference_ {
        double price_;
        double lastExerciseSpot_;
    };
    void SolveLogPut(const Vector_<>& lower,
                     const Vector_<>& diag,
                     const Vector_<>& upper,
                     const Vector_<>& rhs,
                     const Vector_<>& payoff,
                     bool american,
                     Vector_<>* value) {
        for (int iter = 0; iter < 200; ++iter) {
            double change = 0.0;
            for (size_t i = 1; i + 1 < value->size(); ++i) {
                const double target = (rhs[i] + lower[i] * (*value)[i - 1] + upper[i] * (*value)[i + 1]) / diag[i];
                const double next = american ? std::max(payoff[i], target) : target;
                change = std::max(change, std::abs(next - (*value)[i]));
                (*value)[i] = next;
            }
            if (change <= 1e-12)
                return;
        }
        THROW("Independent log-spot projected iteration did not converge");
    }
    double LogPutExerciseBoundary(const Vector_<>& x, const Vector_<>& payoff, const Vector_<>& value) {
        double last = 0.0;
        for (size_t i = 0; i < payoff.size() && payoff[i] > 0.0 && value[i] == payoff[i]; ++i)
            last = std::exp(x[i]);
        return last;
    }
    LogPutReference_ IndependentLogPut(const LocalVolSurfaceData_& surface, bool american, int halfNodes, int steps) {
        constexpr double rate = 0.05, yield = 0.01, strike = 100.0;
        const double dx = 2.0 / halfNodes, dt = 1.0 / steps;
        const int nodes = 2 * halfNodes + 1;
        Vector_<> x(nodes), payoff(nodes), value(nodes), previous(nodes), lower(nodes), diag(nodes), upper(nodes);
        for (int i = 0; i < nodes; ++i) {
            x[i] = std::log(strike) + (i - halfNodes) * dx;
            value[i] = payoff[i] = std::max(strike - std::exp(x[i]), 0.0);
        }
        for (int step = steps - 1; step >= 0; --step) {
            previous = value;
            const double t = step * dt;
            value[0] = american ? payoff[0] : strike * std::exp(-rate * (1.0 - t)) - std::exp(x[0] - yield * (1.0 - t));
            for (int i = 1; i < nodes - 1; ++i) {
                const double vol = VolatilityAt(surface, x[i], t);
                const double variance = vol * vol;
                const double diffusion = variance / (2.0 * dx * dx), drift = (rate - yield - variance / 2.0) / (2.0 * dx);
                lower[i] = dt * (diffusion - drift);
                upper[i] = dt * (diffusion + drift);
                diag[i] = 1.0 + dt * (2.0 * diffusion + rate);
            }
            SolveLogPut(lower, diag, upper, previous, payoff, american, &value);
        }
        return {value[halfNodes], american ? LogPutExerciseBoundary(x, payoff, value) : 0.0};
    }
} // namespace

TEST(MarketIvEarlyExercisePdeTest, TestFlatGridMatchesConstantVolatility) {
    auto settings = EarlyExercisePdeSettings_{};
    settings.gridPoints_ = 101;
    settings.ordinarySteps_ = 80;
    const auto grid = FlatGrid();
    ASSERT_TRUE(grid.IsSuccess()) << grid.Failure();
    const auto legacy = EvaluateEarlyExercisePde({AmericanPut(), {100., 0.2, {{MATURITY, 0.05, 0.01}}}, settings});
    const auto market = EvaluateMarketIvEarlyExercisePde({AmericanPut(), grid, settings});
    ASSERT_TRUE(legacy.IsSuccess());
    ASSERT_TRUE(market.IsSuccess());
    ASSERT_NEAR(market.Price(), legacy.Price(), 1e-10);
    ASSERT_EQ(market.Execution().plannedSteps_, legacy.Execution().plannedSteps_);
    ASSERT_EQ(market.ExerciseRegions().size(), legacy.ExerciseRegions().size());
    ASSERT_EQ(market.CoefficientEvaluations(), size_t(101 - 2) * market.Execution().actualSteps_);
}

TEST(MarketIvEarlyExercisePdeTest, TestPortfolioReusesRefitsAcrossDistinctExercisePlans) {
    const auto single = BermudanCrankNicolsonQuoteRiskRequest();
    const auto early = TODAY.AddDays(200);
    const EarlyExercisePdeContract_ other{TODAY, early, 95., OptionType_("CALL"), EarlyExerciseStyle_("AMERICAN"), {}};
    auto budget = single.budget_;
    budget.maxRollbacks_ = 10;
    MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ request{{{"long", single.contract_, 2.}, {"short", other, -.5}},
                                                               single.snapshot_,
                                                               single.grid_,
                                                               single.quoteIds_,
                                                               single.steps_,
                                                               budget,
                                                               single.settings_};
    size_t fits = 0, nodes = 0, rollbacks = 0;
    const auto result = [&] {
        const MarketIvDetail::ScopedFitStartCounter_ countFits(&fits);
        const MarketIvDetail::ScopedDupireNodeCounter_ countNodes(&nodes);
        const EarlyExercisePdeInternal::ScopedMarketRollbackCounter_ countRollbacks(&rollbacks);
        return EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request);
    }();
    ASSERT_EQ(fits, 4U);
    ASSERT_EQ(nodes, 30U);
    ASSERT_EQ(rollbacks, 10U);
    ASSERT_EQ(result.execution_.actual_.refits_, fits);
    ASSERT_EQ(result.execution_.actual_.dupireNodes_, nodes);
    ASSERT_EQ(result.execution_.actual_.rollbacks_, rollbacks);
    ASSERT_EQ(result.status_, "COMPLETE");
    ASSERT_EQ(result.trades_.size(), 2U);
    ASSERT_EQ(result.buckets_.size(), 1U);
    double pv = 0., full = 0., half = 0.;
    for (size_t i = 0; i < request.trades_.size(); ++i) {
        const auto& trade = request.trades_[i];
        auto reference = single;
        reference.contract_ = trade.contract_;
        const auto expected = EvaluateMarketIvEarlyExercisePdeQuoteRisk(reference);
        const auto& actual = result.trades_[i].risk_;
        ASSERT_EQ(result.trades_[i].id_, trade.id_);
        ASSERT_EQ(result.trades_[i].weight_, trade.weight_);
        ASSERT_EQ(actual.status_, expected.status_);
        ASSERT_EQ(actual.base_.pv_, expected.base_.pv_);
        ASSERT_EQ(actual.commonTimeGrid_.size(), expected.commonTimeGrid_.size());
        for (size_t j = 0; j < actual.commonTimeGrid_.size(); ++j) {
            ASSERT_EQ(actual.commonTimeGrid_[j].timeYears_, expected.commonTimeGrid_[j].timeYears_);
            ASSERT_EQ(actual.commonTimeGrid_[j].isExerciseDate_, expected.commonTimeGrid_[j].isExerciseDate_);
        }
        ASSERT_EQ(actual.buckets_.size(), 1U);
        const auto& bucket = actual.buckets_[0];
        const auto& ref = expected.buckets_[0];
        ASSERT_EQ(bucket.inputUnit_, ref.inputUnit_);
        for (auto step : {&MarketIvEarlyExercisePdeQuoteRiskBucket_::fullStep_, &MarketIvEarlyExercisePdeQuoteRiskBucket_::halfStep_}) {
            ASSERT_EQ((bucket.*step).status_, (ref.*step).status_);
            ASSERT_EQ((bucket.*step).plus_.pv_, (ref.*step).plus_.pv_);
            ASSERT_EQ((bucket.*step).minus_.pv_, (ref.*step).minus_.pv_);
            ASSERT_EQ((bucket.*step).slope_, (ref.*step).slope_);
        }
        pv += trade.weight_ * expected.base_.pv_.value();
        full += trade.weight_ * ref.fullStep_.slope_.value();
        half += trade.weight_ * ref.halfStep_.slope_.value();
    }
    ASSERT_EQ(result.base_.pv_, pv);
    ASSERT_EQ(result.buckets_[0].inputUnit_, "decimal_iv");
    ASSERT_NEAR(result.buckets_[0].fullStep_.slope_.value(), full, 1e-12);
    ASSERT_NEAR(result.buckets_[0].halfStep_.slope_.value(), half, 1e-12);
}

TEST(MarketIvEarlyExercisePdeTest, TestPortfolioFitFailureSharedAcrossTradesButNotOtherSides) {
    const auto market = NewFlatMarketIvMarket(TODAY, 100., 0., 0., {MATURITY});
    const auto fit = FitMarketIvSurface({market,
                                         {{"call", MATURITY, 100., OptionType_("CALL"), MarketIvQuoteType_("PRICE"), 8.005},
                                          {"put", MATURITY, 100., OptionType_("PUT"), MarketIvQuoteType_("PRICE"), 8.},
                                          {"wing", MATURITY, 110., OptionType_("CALL"), MarketIvQuoteType_("DECIMAL_IV"), .2}},
                                         {}});
    ASSERT_TRUE(fit.IsSuccess()) << fit.Failure();
    auto budget = RiskBudget(2);
    budget.maxRollbacks_ = 18;
    auto settings = EarlyExercisePdeSettings_();
    settings.gridPoints_ = 41;
    settings.ordinarySteps_ = 20;
    const MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ request{{{"a", AmericanPut(), 2.}, {"b", AmericanPut(), -1.}},
                                                                     fit.Snapshot(),
                                                                     {{80., 100., 120.}, {1.}, {}},
                                                                     {"wing", "call"},
                                                                     {.0001, .02},
                                                                     budget,
                                                                     settings};
    const auto result = EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request);
    ASSERT_EQ(result.status_, "PARTIAL");
    ASSERT_EQ(result.execution_.actual_.refits_, 8U);
    ASSERT_EQ(result.execution_.actual_.rollbacks_, 16U);
    const auto check = [](const auto& risk) {
        ASSERT_EQ(risk.buckets_.size(), 2U);
        const auto& first = risk.buckets_[0];
        ASSERT_EQ(first.id_, "call");
        ASSERT_EQ(first.inputUnit_, "premium");
        ASSERT_EQ(first.fullStep_.plus_.failureStage_, String_("FIT"));
        ASSERT_EQ(first.fullStep_.plus_.fitStatus_, String_("INCONSISTENT_QUOTES"));
        ASSERT_FALSE(first.fullStep_.plus_.pv_);
        ASSERT_TRUE(first.fullStep_.minus_.pv_);
        ASSERT_FALSE(first.fullStep_.slope_);
        ASSERT_TRUE(first.halfStep_.slope_);
        ASSERT_EQ(risk.buckets_[1].inputUnit_, "decimal_iv");
        ASSERT_TRUE(risk.buckets_[1].fullStep_.slope_);
        ASSERT_TRUE(risk.buckets_[1].halfStep_.slope_);
    };
    check(result);
    for (const auto& trade : result.trades_)
        check(trade.risk_);
}

TEST(MarketIvEarlyExercisePdeTest, TestPortfolioWeightsControlMissingRollbackSide) {
    const auto grid = FlatGrid(true);
    auto settings = EarlyExercisePdeSettings_();
    settings.gridPoints_ = 41;
    settings.ordinarySteps_ = 20;
    // The American put needs 61 solves at base, 62 at -h and at most 61 on the other three sides.
    settings.maxWorkUnits_ = 61 * 39;
    auto budget = RiskBudget(1);
    budget.maxRollbacks_ = 10;
    const EarlyExercisePdeContract_ other{TODAY, MATURITY, 100., OptionType_("CALL"), EarlyExerciseStyle_("BERMUDAN"), {MATURITY}};
    MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ request{
        {{"limited", AmericanPut(), 0.}, {"other", other, -2.}}, grid.Snapshot(), grid.Request(), {"0"}, {.05}, budget, settings};
    for (double weight : {0., 1.}) {
        request.trades_[0].weight_ = weight;
        const auto result = EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request);
        ASSERT_EQ(result.trades_.size(), 2U);
        ASSERT_EQ(result.execution_.actual_.rollbacks_, 10U);
        const auto& limited = result.trades_[0].risk_;
        ASSERT_EQ(limited.status_, "PARTIAL");
        ASSERT_EQ(limited.buckets_.size(), 1U);
        const auto& failed = limited.buckets_[0].fullStep_.minus_;
        ASSERT_EQ(failed.failureStage_, String_("ROLLBACK"));
        ASSERT_EQ(failed.pdeStatus_, String_("WORK_LIMIT"));
        ASSERT_FALSE(failed.pv_);
        const auto& otherRisk = result.trades_[1].risk_;
        ASSERT_EQ(otherRisk.status_, "COMPLETE");
        ASSERT_EQ(result.buckets_.size(), 1U);
        const auto& bucket = result.buckets_[0];
        ASSERT_TRUE(bucket.fullStep_.plus_.pv_);
        ASSERT_TRUE(bucket.halfStep_.slope_);
        if (weight == 0.) {
            ASSERT_EQ(result.status_, "COMPLETE");
            ASSERT_EQ(bucket.fullStep_.minus_.pv_, -2. * otherRisk.buckets_[0].fullStep_.minus_.pv_.value());
            ASSERT_EQ(bucket.fullStep_.slope_, -2. * otherRisk.buckets_[0].fullStep_.slope_.value());
        } else {
            ASSERT_EQ(result.status_, "PARTIAL");
            ASSERT_EQ(bucket.fullStep_.minus_.failureStage_, String_("AGGREGATION"));
            ASSERT_FALSE(bucket.fullStep_.minus_.pv_);
            ASSERT_FALSE(bucket.fullStep_.slope_);
            ASSERT_EQ(bucket.fullStep_.status_, "INCOMPLETE");
        }
    }
}

TEST(MarketIvEarlyExercisePdeTest, TestPortfolioBudgetsRejectBeforeAnyNumericalWork) {
    const auto single = BermudanCrankNicolsonQuoteRiskRequest();
    auto budget = single.budget_;
    budget.maxRollbacks_ = 10;
    MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ request{{{"a", single.contract_, 1.}, {"b", single.contract_, 0.}},
                                                               single.snapshot_,
                                                               single.grid_,
                                                               single.quoteIds_,
                                                               single.steps_,
                                                               budget,
                                                               single.settings_};
    const auto upper = EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request).execution_.upperBound_;
    request.budget_ = {upper.refits_, upper.rollbacks_, upper.modelRowEvaluations_, upper.gridWorkUnits_, upper.peakNumericBytes_};
    size_t fits = 0, nodes = 0, rollbacks = 0;
    const MarketIvDetail::ScopedFitStartCounter_ countFits(&fits);
    const MarketIvDetail::ScopedDupireNodeCounter_ countNodes(&nodes);
    const EarlyExercisePdeInternal::ScopedMarketRollbackCounter_ countRollbacks(&rollbacks);
    using Budget_ = MarketIvEarlyExercisePdeQuoteRiskBudget_;
    for (auto limit : {&Budget_::maxRefits_, &Budget_::maxRollbacks_, &Budget_::maxModelRowEvaluations_, &Budget_::maxGridWorkUnits_,
                       &Budget_::maxPeakNumericBytes_}) {
        auto insufficient = request;
        --(insufficient.budget_.*limit);
        ASSERT_THROW((void)EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(insufficient), Exception_);
    }
    auto invalid = request;
    invalid.trades_.back() = {"b", single.contract_};
    ASSERT_THROW(ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(invalid), Exception_);
    invalid.trades_.back().weight_ = std::numeric_limits<double>::infinity();
    ASSERT_THROW(ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(invalid), Exception_);
    invalid.trades_.clear();
    ASSERT_THROW(ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(invalid), Exception_);
    ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(request);
    ASSERT_EQ(fits, 0U);
    ASSERT_EQ(nodes, 0U);
    ASSERT_EQ(rollbacks, 0U);
    const auto exact = EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request);
    ASSERT_EQ(exact.status_, "COMPLETE");
    ASSERT_EQ(fits, 4U);
    ASSERT_EQ(nodes, 30U);
    ASSERT_EQ(rollbacks, 10U);
    ASSERT_LE(exact.execution_.actual_.peakNumericBytes_, upper.peakNumericBytes_);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskImplicitMatchesExplicitRefit) {
    const auto grid = FlatGrid(true);
    MarketIvEarlyExercisePdeQuoteRiskRequest_ request{AmericanPut(), grid.Snapshot(), grid.Request(), {"0"}, {0.001}, RiskBudget(1), {}};
    const auto result = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(result.status_, "COMPLETE") << result.base_.failure_.value_or("");
    ASSERT_EQ(result.buckets_.size(), 1U);
    ASSERT_EQ(result.buckets_.front().inputUnit_, "decimal_iv");
    const auto legacy = EvaluateMarketIvEarlyExercisePde({request.contract_, grid, request.settings_});
    ASSERT_EQ(result.base_.pv_, legacy.Price());
    for (const auto& step : {result.buckets_.front().fullStep_, result.buckets_.front().halfStep_}) {
        const auto repriced = [&](double bump) {
            return EvaluateMarketIvEarlyExercisePde({request.contract_, ExplicitRefit(request, 0, bump), request.settings_}).Price();
        };
        const double plus = repriced(step.step_), minus = repriced(-step.step_);
        ASSERT_EQ(step.plus_.pv_, plus);
        ASSERT_EQ(step.minus_.pv_, minus);
        ASSERT_EQ(step.slope_, (plus - minus) / (2.0 * step.step_));
    }
    request.settings_.gridPoints_ = 2 * request.settings_.gridPoints_ - 1;
    request.settings_.ordinarySteps_ *= 2;
    const auto refined = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(refined.status_, "COMPLETE");
    ASSERT_NEAR(*refined.base_.pv_, *result.base_.pv_, .01);
    ASSERT_NEAR(*refined.buckets_[0].fullStep_.slope_, *result.buckets_[0].fullStep_.slope_, .15);
    ASSERT_NEAR(*refined.buckets_[0].halfStep_.slope_, *result.buckets_[0].halfStep_.slope_, .15);
    const auto finePrice = EvaluateMarketIvEarlyExercisePde({request.contract_, grid, request.settings_});
    const auto boundary = [](const MarketIvEarlyExercisePdeResult_& price) {
        const auto& level = price.ExerciseLevels().front();
        REQUIRE(level.timeIndex_ == 0 && level.regionCount_ > 0, "expected the time-zero put exercise region");
        return price.Grid()[price.ExerciseRegions()[level.regionOffset_].lastNode_];
    };
    ASSERT_NEAR(boundary(finePrice), boundary(legacy), 1.0);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskScenarioDeterminesCommonCrankNicolsonPlan) {
    using namespace EarlyExercisePdeInternal;
    const auto request = BermudanCrankNicolsonQuoteRiskRequest();
    const auto& contract = request.contract_;
    const auto& settings = request.settings_;
    const auto event = contract.exerciseDates_.front();
    const auto baseGrid = CalibrateMarketIvDupire(request.snapshot_, request.grid_);
    const auto base = EvaluateMarketIvEarlyExercisePde({contract, baseGrid, settings});
    const auto plusGrid = ExplicitRefit(request, 0, .15);
    const auto leader = EvaluateMarketIvEarlyExercisePde({contract, plusGrid, settings});
    ASSERT_TRUE(base.IsSuccess());
    ASSERT_TRUE(leader.IsSuccess());
    ASSERT_GT(leader.Execution().actualSteps_, base.Execution().actualSteps_);
    ASSERT_GT(leader.Execution().dampingAddedSteps_, 0);
    const auto plan = BuildMarketPlan({contract, plusGrid, settings});
    const auto result = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(result.status_, "COMPLETE") << result.base_.failure_.value_or("");
    ASSERT_EQ(result.execution_.commonSteps_, plan.steps_.size());
    ASSERT_EQ(result.commonTimeGrid_.size(), leader.TimeGrid().size());
    ASSERT_EQ(std::count_if(result.commonTimeGrid_.begin(), result.commonTimeGrid_.end(),
                            [&](const auto& time) { return time.calendarDate_ == event && time.isExerciseDate_ && time.isCarryKnot_; }),
              1);
    for (size_t i = 0; i < result.commonTimeGrid_.size(); ++i)
        ASSERT_DOUBLE_EQ(result.commonTimeGrid_[i].timeYears_, leader.TimeGrid()[i].timeYears_);
    const auto rollback = [&](const MarketIvDupireResult_& grid) {
        const auto price = RollbackMarketPlan({contract, grid, settings}, plan);
        EXPECT_TRUE(price.IsSuccess());
        return price.Price();
    };
    ASSERT_EQ(result.base_.pv_, rollback(baseGrid));
    ASSERT_NE(result.base_.pv_, base.Price());
    const auto& bucket = result.buckets_.front();
    ASSERT_EQ(bucket.fullStep_.plus_.pv_, leader.Price());
    for (const auto* step : {&bucket.fullStep_, &bucket.halfStep_}) {
        const double up = rollback(ExplicitRefit(request, 0, step->step_));
        const double down = rollback(ExplicitRefit(request, 0, -step->step_));
        ASSERT_EQ(step->plus_.pv_, up);
        ASSERT_EQ(step->minus_.pv_, down);
        ASSERT_EQ(step->slope_, (up - down) / (2.0 * step->step_));
    }
    ASSERT_EQ(result.execution_.actual_.rollbacks_, 5U);
    ASSERT_EQ(result.execution_.actual_.coefficientEvaluations_, 5 * leader.CoefficientEvaluations());
    ASSERT_EQ(result.execution_.actual_.solveWorkUnits_, 5 * leader.Execution().workUnits_);

    auto limited = request;
    limited.settings_.maxActualSteps_ = base.Execution().actualSteps_;
    const auto partial = EvaluateMarketIvEarlyExercisePdeQuoteRisk(limited);
    ASSERT_EQ(partial.status_, "PARTIAL");
    ASSERT_EQ(partial.buckets_[0].fullStep_.plus_.failureStage_, String_("TIME_PLAN"));
    ASSERT_TRUE(partial.buckets_[0].fullStep_.plus_.fitStatus_);
    ASSERT_TRUE(partial.buckets_[0].fullStep_.plus_.selectedStart_);
    ASSERT_TRUE(partial.buckets_[0].fullStep_.minus_.pv_);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskBermudanSolveBudgetRejectsOnlyExpensiveSide) {
    auto request = BermudanCrankNicolsonQuoteRiskRequest();
    request.settings_.maxWorkUnits_ = 2028;
    const auto result = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(result.status_, "PARTIAL") << result.base_.failure_.value_or("");
    ASSERT_TRUE(result.base_.pv_);
    ASSERT_EQ(result.execution_.commonSteps_, 52U);
    ASSERT_EQ(result.execution_.actual_.rollbacks_, 4U);
    ASSERT_EQ(result.execution_.actual_.solveWorkUnits_, 4U * request.settings_.maxWorkUnits_);
    ASSERT_EQ(result.buckets_.size(), 1U);
    const auto& bucket = result.buckets_.front();
    const auto& rejected = bucket.fullStep_.plus_;
    ASSERT_EQ(rejected.failureStage_, String_("TIME_PLAN"));
    ASSERT_TRUE(rejected.failure_);
    ASSERT_NE(rejected.failure_->find("max_work_units"), String_::npos);
    ASSERT_NE(rejected.failure_->find("3900"), String_::npos);
    ASSERT_TRUE(rejected.fitStatus_);
    ASSERT_TRUE(rejected.selectedStart_);
    ASSERT_FALSE(rejected.pdeStatus_);
    ASSERT_FALSE(rejected.pv_);
    ASSERT_TRUE(bucket.fullStep_.minus_.pv_);
    ASSERT_FALSE(bucket.fullStep_.slope_);
    ASSERT_TRUE(bucket.halfStep_.slope_);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskBermudanSolveBudgetPreservesLaterBucket) {
    auto request = BermudanCrankNicolsonQuoteRiskRequest();
    auto fitRequest = request.snapshot_.Request();
    const auto& early = fitRequest.market_.Terms().front();
    fitRequest.quotes_.push_back({"early", early.expiry_, early.forward_, OptionType_("CALL"), MarketIvQuoteType_("DECIMAL_IV"), .20});
    const auto fit = FitMarketIvSurface(fitRequest);
    ASSERT_TRUE(fit.IsSuccess()) << fit.Failure();
    request.snapshot_ = fit.Snapshot();
    request.quoteIds_.push_back("early");
    request.steps_ = {.06, .001};
    request.budget_ = RiskBudget(2);
    request.settings_.maxWorkUnits_ = 2028;
    const auto result = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(result.status_, "PARTIAL") << result.base_.failure_.value_or("");
    ASSERT_TRUE(result.base_.pv_);
    ASSERT_EQ(result.buckets_.size(), 2U);
    const auto& atm = result.buckets_[0];
    ASSERT_EQ(atm.id_, "atm");
    ASSERT_EQ(atm.fullStep_.plus_.failureStage_, String_("TIME_PLAN"));
    ASSERT_TRUE(atm.fullStep_.minus_.pv_) << atm.fullStep_.minus_.failure_.value_or("");
    ASSERT_TRUE(atm.halfStep_.slope_) << atm.halfStep_.plus_.failure_.value_or("") << atm.halfStep_.minus_.failure_.value_or("");
    const auto& later = result.buckets_[1];
    ASSERT_EQ(later.id_, "early");
    ASSERT_TRUE(later.fullStep_.slope_) << later.fullStep_.plus_.failure_.value_or("") << later.fullStep_.minus_.failure_.value_or("");
    ASSERT_TRUE(later.halfStep_.slope_) << later.halfStep_.plus_.failure_.value_or("") << later.halfStep_.minus_.failure_.value_or("");
    ASSERT_EQ(result.execution_.actual_.rollbacks_, 8U);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskPremiumAndSingleSideFailureIsolation) {
    const auto smile = MarketIvPdeFixture::Grid(TODAY, MATURITY, true);
    auto fitRequest = smile.Snapshot().Request();
    auto& premium = fitRequest.quotes_[3];
    premium.quoteType_ = MarketIvQuoteType_("PRICE");
    premium.mid_ = *EvaluateMarketIvSurface(smile.Snapshot(), {premium.strike_, (premium.expiry_ - TODAY) / 365.}).CallPrice();
    premium.bid_ = .00075;
    premium.ask_ = premium.mid_ + .01;
    const auto fit = FitMarketIvSurface(fitRequest);
    ASSERT_TRUE(fit.IsSuccess()) << fit.Failure();
    auto settings = EarlyExercisePdeSettings_();
    settings.gridPoints_ = 101;
    settings.ordinarySteps_ = 100;
    const MarketIvEarlyExercisePdeQuoteRiskRequest_ request{AmericanPut(), fit.Snapshot(), smile.Request(), {"10", "3"},
                                                            {.0001, .001}, RiskBudget(2),  settings};
    const auto result = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(result.status_, "PARTIAL") << result.base_.failure_.value_or("");
    ASSERT_EQ(result.buckets_.size(), 2U);
    const auto& first = result.buckets_[0];
    ASSERT_EQ(first.id_, "3");
    ASSERT_EQ(first.quoteIndex_, 3U);
    ASSERT_EQ(first.inputUnit_, "premium");
    ASSERT_EQ(first.fullStep_.status_, "INCOMPLETE");
    ASSERT_EQ(first.fullStep_.minus_.failureStage_, String_("BUMP"));
    ASSERT_FALSE(first.fullStep_.minus_.fitStatus_);
    ASSERT_FALSE(first.fullStep_.minus_.pv_);
    ASSERT_FALSE(first.fullStep_.slope_);
    ASSERT_EQ(first.fullStep_.plus_.pv_,
              EvaluateMarketIvEarlyExercisePde({request.contract_, ExplicitRefit(request, 3, .001), request.settings_}).Price());
    ASSERT_TRUE(first.halfStep_.slope_);
    const auto& second = result.buckets_[1];
    ASSERT_EQ(second.id_, "10");
    ASSERT_EQ(second.inputUnit_, "decimal_iv");
    ASSERT_TRUE(second.fullStep_.slope_);
    ASSERT_TRUE(second.halfStep_.slope_);
    ASSERT_EQ(result.execution_.actual_.refits_, 7U);
    ASSERT_EQ(result.execution_.actual_.rollbacks_, 8U);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskReportsFitRegimeChangeWithAvailableSlope) {
    const auto grid = MarketIvPdeFixture::Grid(TODAY, MATURITY, false);
    auto settings = EarlyExercisePdeSettings_();
    settings.gridPoints_ = 101;
    settings.ordinarySteps_ = 80;
    const MarketIvEarlyExercisePdeQuoteRiskRequest_ request{AmericanPut(), grid.Snapshot(), grid.Request(), {"3"}, {.0001}, RiskBudget(1), settings};
    const auto result = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(result.status_, "COMPLETE");
    const auto& step = result.buckets_[0].fullStep_;
    const auto plus = ExplicitRefit(request, 3, step.step_);
    const auto minus = ExplicitRefit(request, 3, -step.step_);
    ASSERT_EQ(step.plus_.regimeChanged_, plus.Snapshot().RegimeSignature() != request.snapshot_.RegimeSignature());
    ASSERT_EQ(step.minus_.regimeChanged_, minus.Snapshot().RegimeSignature() != request.snapshot_.RegimeSignature());
    ASSERT_EQ(step.status_, "REGIME_CHANGED");
    ASSERT_TRUE(step.slope_);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskAdmissionRejectsBeforeNumericalWork) {
    const auto grid = FlatGrid(true);
    const auto multipleQuotes = FlatGrid().Snapshot();
    auto overflowRequest = grid.Snapshot().Request();
    overflowRequest.settings_.maxModelRowEvaluations_ = (std::numeric_limits<size_t>::max)();
    const auto overflowFit = FitMarketIvSurface(overflowRequest);
    ASSERT_TRUE(overflowFit.IsSuccess());
    MarketIvEarlyExercisePdeQuoteRiskRequest_ request{AmericanPut(), grid.Snapshot(), grid.Request(), {"0"}, {.001}, RiskBudget(1), {}};
    const auto upper = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request).execution_.upperBound_;
    request.budget_ = {upper.refits_, upper.rollbacks_, upper.modelRowEvaluations_, upper.gridWorkUnits_, upper.peakNumericBytes_};
    ASSERT_NO_THROW(ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(request));
    size_t fits = 0, nodes = 0, rollbacks = 0;
    const MarketIvDetail::ScopedFitStartCounter_ countFits(&fits);
    const MarketIvDetail::ScopedDupireNodeCounter_ countNodes(&nodes);
    const EarlyExercisePdeInternal::ScopedMarketRollbackCounter_ countRollbacks(&rollbacks);
    for (const auto limit :
         {&MarketIvEarlyExercisePdeQuoteRiskBudget_::maxRefits_, &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxRollbacks_,
          &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxModelRowEvaluations_, &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxGridWorkUnits_,
          &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxPeakNumericBytes_}) {
        auto shortRequest = request;
        --(shortRequest.budget_.*limit);
        try {
            static_cast<void>(EvaluateMarketIvEarlyExercisePdeQuoteRisk(shortRequest));
            FAIL() << "Expected an aggregate budget rejection";
        } catch (const Exception_& error) {
            ASSERT_NE(std::string(error.what()).find("MarketIvEarlyExercisePdeQuoteRiskBudgetExceeded"), std::string::npos);
        }
    }
    auto invalid = request;
    invalid.quoteIds_ = {"missing"};
    ASSERT_THROW(ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(invalid), Exception_);
    invalid.snapshot_ = multipleQuotes;
    invalid.quoteIds_ = {"0", "0"};
    invalid.steps_ = {.001, .002};
    ASSERT_THROW(ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(invalid), Exception_);
    invalid = request;
    for (double h : {0.0, -0.001, std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max()}) {
        invalid.steps_.front() = h;
        ASSERT_THROW(ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(invalid), Exception_);
    }
    auto overflow = request;
    overflow.snapshot_ = overflowFit.Snapshot();
    try {
        static_cast<void>(EvaluateMarketIvEarlyExercisePdeQuoteRisk(overflow));
        FAIL() << "Expected a model-row count overflow";
    } catch (const Exception_& error) {
        ASSERT_NE(std::string(error.what()).find("MarketIvEarlyExercisePdeQuoteRiskBudgetExceeded"), std::string::npos);
        ASSERT_NE(std::string(error.what()).find("overflow"), std::string::npos);
    }
    ASSERT_EQ(fits, 0U);
    ASSERT_EQ(nodes, 0U);
    ASSERT_EQ(rollbacks, 0U);
    static_cast<void>(EvaluateMarketIvEarlyExercisePdeQuoteRisk(request));
    ASSERT_EQ(fits, 4U);
    ASSERT_EQ(nodes, 15U);
    ASSERT_EQ(rollbacks, 5U);
}

TEST(MarketIvEarlyExercisePdeTest, TestQuoteRiskBaseFailuresStopOnceDiagnosed) {
    const auto grid = FlatGrid(true);
    MarketIvEarlyExercisePdeQuoteRiskRequest_ request{AmericanPut(), grid.Snapshot(), grid.Request(), {"0"}, {.001}, RiskBudget(1), {}};
    request.grid_.settings_.evaluation_.densityFactorFloor_ = 2.0;
    const auto gridFailure = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(gridFailure.status_, "BASE_FAILED");
    ASSERT_EQ(gridFailure.base_.failureStage_, String_("GRID"));
    ASSERT_TRUE(gridFailure.buckets_.empty());
    ASSERT_EQ(gridFailure.execution_.actual_.dupireNodes_, 3U);
    ASSERT_EQ(gridFailure.execution_.actual_.refits_, 0U);
    ASSERT_EQ(gridFailure.execution_.actual_.rollbacks_, 0U);

    request.grid_ = grid.Request();
    request.settings_.maxWorkUnits_ = 0;
    const auto rollbackFailure = EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
    ASSERT_EQ(rollbackFailure.status_, "BASE_FAILED");
    ASSERT_EQ(rollbackFailure.base_.failureStage_, String_("ROLLBACK"));
    ASSERT_EQ(rollbackFailure.base_.pdeStatus_, String_("WORK_LIMIT"));
    ASSERT_FALSE(rollbackFailure.base_.pv_);
    ASSERT_TRUE(rollbackFailure.buckets_.empty());
    ASSERT_EQ(rollbackFailure.execution_.actual_.refits_, 4U);
    ASSERT_EQ(rollbackFailure.execution_.actual_.rollbacks_, 1U);
    ASSERT_EQ(rollbackFailure.execution_.actual_.solveWorkUnits_, 0U);
    ASSERT_GT(rollbackFailure.execution_.actual_.coefficientEvaluations_, 0U);
}

TEST(MarketIvEarlyExercisePdeTest, TestNonflatReferenceAndNestedExercise) {
    const auto grid = MarketIvPdeFixture::Grid(TODAY, MATURITY, true);
    ASSERT_TRUE(grid.IsSuccess()) << grid.Failure();
    const auto& surface = grid.SurfaceData();
    ASSERT_GT(std::abs(surface.vols_(0, 0) - surface.vols_(3, 0)), 0.02);
    auto settings = EarlyExercisePdeSettings_{};
    settings.gridPoints_ = 801;
    settings.ordinarySteps_ = 1500;
    settings.numericPayloadBudgetBytes_ = 128U << 20;
    auto request = MarketIvEarlyExercisePdeRequest_{AmericanPut(), grid, settings};
    const auto american = EvaluateMarketIvEarlyExercisePde(request);
    request.contract_.exerciseStyle_ = EarlyExerciseStyle_("BERMUDAN");
    request.contract_.exerciseDates_ = {TODAY.AddDays(182), MATURITY};
    const auto bermudan = EvaluateMarketIvEarlyExercisePde(request);
    request.contract_.exerciseDates_ = {MATURITY};
    const auto european = EvaluateMarketIvEarlyExercisePde(request);
    for (const auto* r : {&american, &bermudan, &european}) {
        ASSERT_TRUE(r->IsSuccess()) << r->Failure()->reason_;
        ASSERT_EQ(r->TimeGrid().size(), american.TimeGrid().size());
        for (size_t i = 0; i < r->TimeGrid().size(); ++i)
            ASSERT_DOUBLE_EQ(r->TimeGrid()[i].timeYears_, american.TimeGrid()[i].timeYears_);
    }
    ASSERT_GT(american.Price(), bermudan.Price());
    ASSERT_GT(bermudan.Price(), european.Price() + 0.01);
    ASSERT_TRUE(american.Execution().maxComplementarityResidual_);
    ASSERT_LE(*american.Execution().maxComplementarityResidual_, american.Execution().epsilon_);
    for (bool exercise : {false, true}) {
        const auto coarse = IndependentLogPut(surface, exercise, 300, 1200);
        const auto fine = IndependentLogPut(surface, exercise, 600, 2400);
        ASSERT_NEAR(coarse.price_, fine.price_, 0.0025);
        ASSERT_NEAR(exercise ? american.Price() : european.Price(), fine.price_, 0.01);
        if (exercise) {
            const auto& today = american.ExerciseLevels().front();
            ASSERT_EQ(today.timeIndex_, 0);
            ASSERT_GT(today.regionCount_, 0U);
            const auto node = american.ExerciseRegions()[today.regionOffset_].lastNode_;
            ASSERT_NEAR(american.Grid()[node], fine.lastExerciseSpot_, 0.8);
        }
    }
    ASSERT_TRUE(american.ExtendsVolToTimeZero());
    ASSERT_TRUE(american.ExtendsVolBelowGrid());
    ASSERT_TRUE(american.ExtendsVolAboveGrid());
    const auto atKnot = std::find_if(bermudan.TimeGrid().begin(), bermudan.TimeGrid().end(), [](const auto& t) { return t.timeYears_ == 0.47; });
    ASSERT_NE(atKnot, bermudan.TimeGrid().end());
    ASSERT_FALSE(atKnot->calendarDate_);
    ASSERT_FALSE(atKnot->isExerciseDate_);

    request.contract_ = AmericanPut();
    const auto refinedPrice = [&](int nodes, int steps, double upper) {
        auto refined = request;
        refined.settings_.gridPoints_ = nodes;
        refined.settings_.ordinarySteps_ = steps;
        refined.settings_.upper_ = upper;
        return EvaluateMarketIvEarlyExercisePde(refined).Price();
    };
    ASSERT_NEAR(american.Price(), refinedPrice(1601, 1500, 400.), 0.005);
    ASSERT_NEAR(american.Price(), refinedPrice(801, 3000, 400.), 0.005);
    ASSERT_NEAR(american.Price(), refinedPrice(1201, 1500, 600.), 0.005);
}

TEST(MarketIvEarlyExercisePdeTest, TestCoefficientAndStorageBudgetsAndFailure) {
    auto settings = EarlyExercisePdeSettings_{};
    settings.gridPoints_ = 61;
    settings.ordinarySteps_ = 80;
    settings.theta_ = 0.5;
    auto request = MarketIvEarlyExercisePdeRequest_{AmericanPut(), FlatGrid(), settings};
    const auto base = EvaluateMarketIvEarlyExercisePde(request);
    ASSERT_TRUE(base.IsSuccess());
    ASSERT_EQ(base.CoefficientEvaluations(), base.PlannedCoefficientEvaluations());
    ASSERT_GT(base.CoefficientEvaluations(), size_t(settings.gridPoints_ - 2) * base.Execution().actualSteps_);

    request.maxCoefficientEvaluations_ = base.PlannedCoefficientEvaluations();
    request.settings_.workspaceBudgetBytes_ = base.Execution().plannedWorkspaceBytes_;
    request.settings_.numericPayloadBudgetBytes_ = base.Execution().plannedNumericPayloadBytes_;
    ASSERT_TRUE(EvaluateMarketIvEarlyExercisePde(request).IsSuccess());
    auto shortCoefficient = request;
    --shortCoefficient.maxCoefficientEvaluations_;
    ASSERT_THROW(static_cast<void>(EvaluateMarketIvEarlyExercisePde(shortCoefficient)), Exception_);
    auto shortWork = request;
    --shortWork.settings_.workspaceBudgetBytes_;
    ASSERT_THROW(static_cast<void>(EvaluateMarketIvEarlyExercisePde(shortWork)), Exception_);
    auto shortPayload = request;
    --shortPayload.settings_.numericPayloadBudgetBytes_;
    ASSERT_THROW(static_cast<void>(EvaluateMarketIvEarlyExercisePde(shortPayload)), Exception_);
    request.settings_.maxWorkUnits_ = 0;
    const auto failed = EvaluateMarketIvEarlyExercisePde(request);
    ASSERT_EQ(failed.Status(), EarlyExercisePdeStatus_::Value_::WORK_LIMIT);
    ASSERT_TRUE(failed.Failure());
    ASSERT_GT(failed.CoefficientEvaluations(), 0U);
    ASSERT_LT(failed.CoefficientEvaluations(), failed.PlannedCoefficientEvaluations());
    ASSERT_THROW(static_cast<void>(failed.Price()), Exception_);
    ASSERT_THROW(static_cast<void>(failed.Values()), Exception_);
}

TEST(MarketIvEarlyExercisePdeTest, TestSourceDatesAndCoverage) {
    auto request = MarketIvEarlyExercisePdeRequest_{AmericanPut(), FlatGrid(), {}};
    request.contract_.evaluationDate_ = TODAY.AddDays(-1);
    ASSERT_THROW(ValidateMarketIvEarlyExercisePdeRequest(request), Exception_);
    request.contract_.evaluationDate_ = TODAY;
    request.contract_.maturityDate_ = MATURITY.AddDays(1);
    ASSERT_THROW(ValidateMarketIvEarlyExercisePdeRequest(request), Exception_);
}

TEST(MarketIvEarlyExercisePdeTest, TestDampingOnAdjacentMarketTimeKnots) {
    const double beforeMaturity = std::nextafter(1., 0.);
    const auto flat = FlatGrid();
    const auto adjacent = CalibrateMarketIvDupire(flat.Snapshot(), {{80., 100., 120.}, {beforeMaturity, 1.}, {}});
    ASSERT_TRUE(adjacent.IsSuccess()) << adjacent.Failure();
    auto settings = EarlyExercisePdeSettings_{};
    settings.gridPoints_ = 21;
    settings.ordinarySteps_ = 2;
    settings.theta_ = 0.5;
    settings.rannacherIntervals_ = 1;
    const auto value = EvaluateMarketIvEarlyExercisePde({AmericanPut(), adjacent, settings});
    ASSERT_TRUE(value.IsSuccess()) << value.Failure()->reason_;
    const auto& times = value.TimeGrid();
    ASSERT_EQ(times[times.size() - 2].timeYears_, beforeMaturity);
    ASSERT_EQ(times.back().timeYears_, 1.);
    const auto& damped = value.StepDiagnostics().back();
    ASSERT_TRUE(damped.damped_);
    ASSERT_TRUE(damped.completed_);
    ASSERT_DOUBLE_EQ(damped.theta_, 1.0);
    ASSERT_DOUBLE_EQ(damped.dt_, 1.0 - beforeMaturity);
    ASSERT_EQ(value.Execution().dampingAddedSteps_, 0);
}

TEST(MarketIvEarlyExercisePdeTest, TestSmallAmericanStepAgainstIndependentActiveSet) {
    const auto full = MarketIvPdeFixture::Grid(TODAY, MATURITY, true);
    ASSERT_TRUE(full.IsSuccess()) << full.Failure();
    const auto single = CalibrateMarketIvDupire(full.Snapshot(), {{50., 100., 150.}, {1.}, {}});
    ASSERT_TRUE(single.IsSuccess()) << single.Failure();
    auto settings = EarlyExercisePdeSettings_{};
    settings.gridPoints_ = 5;
    settings.upper_ = 200.;
    settings.ordinarySteps_ = 1;
    settings.rannacherIntervals_ = 0;
    settings.penaltyFactor_ = 1e9;
    const auto value = EvaluateMarketIvEarlyExercisePde({AmericanPut(), single, settings});
    ASSERT_TRUE(value.IsSuccess()) << value.Failure()->reason_;
    ASSERT_EQ(value.Execution().actualSteps_, 1);

    // The S=50 row exercises. Solve the other two interior rows jointly.
    const auto& vols = single.SurfaceData().vols_;
    const auto rates = [&](int row) {
        const double index = row + 1.0;
        const double diffusion = std::pow(vols(row, 0) * index, 2) / 2.0;
        return std::pair{diffusion - 0.02 * index, diffusion + 0.02 * index};
    };
    const auto [left1, right1] = rates(0);
    const auto [left2, right2] = rates(1);
    const auto [left3, right3] = rates(2);
    ASSERT_GT(left1, 0.0);
    ASSERT_GT(left2, 0.0);
    ASSERT_GT(left3, 0.0);
    const double lastDiagonal = 1.05 + left3 + right3;
    const double atStrike = left2 * 50.0 / (1.05 + left2 + right2 - right2 * left3 / lastDiagonal);
    ASSERT_GT(atStrike, 0.0);
    ASSERT_GT((1.05 + left1 + right1) * 50.0 - left1 * 100.0 - right1 * atStrike - 50.0, 0.0);
    const auto tolerance = value.Execution().epsilon_;
    ASSERT_NEAR(value.Values()[1], 50.0, tolerance);
    ASSERT_NEAR(value.Price(), atStrike, tolerance);
    ASSERT_NEAR(value.Values()[3], left3 * atStrike / lastDiagonal, tolerance);
    ASSERT_LE(*value.Execution().maxComplementarityResidual_, tolerance);
}

TEST(MarketIvEarlyExercisePdeTest, TestCrankNicolsonUsesTargetAndSourceVolatility) {
    const auto full = MarketIvPdeFixture::Grid(TODAY, MATURITY, true);
    ASSERT_TRUE(full.IsSuccess()) << full.Failure();
    const auto grid = CalibrateMarketIvDupire(full.Snapshot(), {{50., 100., 150.}, {0.5, 1.}, {}});
    ASSERT_TRUE(grid.IsSuccess()) << grid.Failure();
    const auto& vols = grid.SurfaceData().vols_;
    ASSERT_GT(std::abs(vols(0, 1) - vols(0, 0)), 1e-3);
    auto contract = AmericanPut();
    contract.exerciseStyle_ = EarlyExerciseStyle_("BERMUDAN");
    contract.exerciseDates_ = {MATURITY};
    auto settings = EarlyExercisePdeSettings_{};
    settings.gridPoints_ = 5;
    settings.upper_ = 200.;
    settings.ordinarySteps_ = 1;
    settings.rannacherIntervals_ = 0;
    settings.theta_ = 0.5;
    const auto result = EvaluateMarketIvEarlyExercisePde({contract, grid, settings});
    ASSERT_TRUE(result.IsSuccess()) << result.Failure()->reason_;
    ASSERT_EQ(result.Execution().actualSteps_, 2);
    ASSERT_EQ(result.CoefficientEvaluations(), 12U);

    constexpr double r = 0.05, weight = 0.25;
    Vector_<> old{100., 50., 0., 0., 0.};
    for (int step : {1, 2}) {
        Vector_<> lower(3), diag(3), upper(3), rhs(3);
        const auto coeff = [&](int i, int col) {
            const double diffusion = 0.5 * std::pow(vols(i, col) * (i + 1), 2);
            return std::pair{diffusion - 0.02 * (i + 1), diffusion + 0.02 * (i + 1)};
        };
        for (int i = 0; i < 3; ++i) {
            const auto [l, u] = coeff(i, 0);
            const auto [sourceL, sourceU] = coeff(i, step == 1 ? 1 : 0);
            ASSERT_GT(l, 0.0);
            ASSERT_GT(sourceL, 0.0);
            lower[i] = -weight * l;
            upper[i] = -weight * u;
            diag[i] = 1.0 + weight * (l + u + r);
            rhs[i] = old[i + 1] + weight * (sourceL * (old[i] - old[i + 1]) + sourceU * (old[i + 2] - old[i + 1]) - r * old[i + 1]);
        }
        const double boundary = 100.0 * std::exp(-r * step * 0.5);
        rhs[0] -= lower[0] * boundary;
        for (int i = 1; i < 3; ++i) {
            rhs[i] -= lower[i] * rhs[i - 1] / diag[i - 1];
            diag[i] -= lower[i] * upper[i - 1] / diag[i - 1];
        }
        old[0] = boundary;
        for (int i = 2; i >= 0; --i)
            old[i + 1] = (rhs[i] - upper[i] * old[i + 2]) / diag[i];
    }
    for (int i = 0; i < 5; ++i)
        ASSERT_NEAR(result.Values()[i], old[i], 1e-11);
}

TEST(MarketIvEarlyExercisePdeTest, TestForwardDiscountKnotsAndNegativeRates) {
    const Date_ knot = TODAY.AddDays(146);
    const MarketIvMarket_ model(TODAY, 100., {{knot, 101., 0.98}, {MATURITY, 106., 1.005}});
    MarketIvFitRequest_ request{model, {}, {}};
    for (const auto& term : model.Terms())
        for (double moneyness : {0.85, 1.0, 1.15}) {
            MarketIvQuote_ quote;
            quote.id_ = String_(std::to_string(request.quotes_.size()));
            quote.expiry_ = term.expiry_;
            quote.strike_ = term.forward_ * moneyness;
            quote.optionType_ = OptionType_("CALL");
            quote.quoteType_ = MarketIvQuoteType_("DECIMAL_IV");
            quote.mid_ = 0.2;
            request.quotes_.push_back(quote);
        }
    const auto fit = FitMarketIvSurface(request);
    ASSERT_TRUE(fit.IsSuccess()) << fit.Failure();
    const auto grid = CalibrateMarketIvDupire(fit.Snapshot(), {{80., 100., 120.}, {1.}, {}});
    ASSERT_TRUE(grid.IsSuccess()) << grid.Failure();
    const double r1 = -std::log(0.98) / 0.4, r2 = std::log(0.98 / 1.005) / 0.6;
    const double q1 = r1 - std::log(101. / 100.) / 0.4, q2 = r2 - std::log(106. / 101.) / 0.6;
    auto contract = AmericanPut();
    contract.optionType_ = OptionType_("CALL");
    auto settings = EarlyExercisePdeSettings_{};
    settings.gridPoints_ = 101;
    settings.ordinarySteps_ = 80;
    const auto legacy = EvaluateEarlyExercisePde({contract, {100., 0.2, {{knot, r1, q1}, {MATURITY, r2, q2}}}, settings});
    const auto value = EvaluateMarketIvEarlyExercisePde({contract, grid, settings});
    ASSERT_TRUE(value.IsSuccess());
    ASSERT_NEAR(value.Price(), legacy.Price(), 1e-9);
    const auto it = std::find_if(value.TimeGrid().begin(), value.TimeGrid().end(), [&](const auto& node) { return node.calendarDate_ == knot; });
    ASSERT_NE(it, value.TimeGrid().end());
    ASSERT_TRUE(it->isCarryKnot_);
}
