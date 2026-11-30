#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <tuple>

#include <dal/math/pde/marketivearlyexercisepde.hpp>

#include <marketivpdefixture.hpp>

using namespace Dal;
using namespace Dal::PDE;

namespace {
    const Date_ TODAY(2026, 11, 16);
    const Date_ MATURITY = TODAY.AddDays(365);

    MarketIvDupireResult_ FlatGrid() {
        MarketIvFitRequest_ fit{NewFlatMarketIvMarket(TODAY, 100., 0.05, 0.01, {MATURITY}), {}, {}};
        for (const double strike : {85., 100., 115.}) {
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
