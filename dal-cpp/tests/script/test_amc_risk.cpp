#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/script/amc.hpp>
#include <dal/script/simulation.hpp>

using namespace Dal;
using namespace Dal::Script;

TEST(ScriptAmericanCashflowRiskTest, TestFrozenSwaptionReplaysCouponCurvature) {
    const Date_ valuationDate(2026, 10, 1), exerciseDate(2027, 10, 1), paymentDate(2028, 10, 1);
    constexpr double fixed = 0.3;
    constexpr size_t paths = 256;
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", valuationDate, "USD", {valuationDate, paymentDate}, {0.0, -0.06}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("volatility", {valuationDate}, {0.01}, {valuationDate}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, volatility));
    const ScriptProductData_ option("cashflow-curvature", {Cell_("K"), Cell_("STREAM Swap"), Cell_(exerciseDate), Cell_(paymentDate)},
                                    {"0.3", "USD", "EXERCISE INTO Swap", "Swap PAYS 1 + K * K"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuationDate;
    MonteCarloSettings_ simulation;
    simulation.smooth_ = 0.001;
    simulation.lsmcTrainingPaths_ = 1;
    simulation.secondOrderInputs_ = {"K", "logdf:OIS:2028-10-01"};

    const auto risk = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);
    const double pv = risk.aggregated_ / static_cast<double>(paths);
    const double discount = pv / (1.0 + fixed * fixed);
    ASSERT_NEAR(discount, std::exp(-0.06), 0.002);
    ASSERT_NEAR(risk["K"], 2.0 * fixed * discount, 1e-12);
    ASSERT_NEAR(risk.SecondOrder("K"), 2.0 * discount, 1e-12);

    simulation.secondOrderInputs_.clear();
    const auto first = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);
    ASSERT_NEAR(first.aggregated_, risk.aggregated_, 1e-12);
    ASSERT_NEAR(first["K"], risk["K"], 1e-12);
}

TEST(ScriptAmericanCashflowRiskTest, TestRetrainedExerciseRiskUsesPairedCashflowSecant) {
    const Date_ valuationDate(2026, 10, 1), exerciseDate(2027, 10, 1), paymentDate(2028, 10, 1);
    constexpr double fixed = 0.002, bump = 0.001, width = 0.01, terminalLogDf = -0.06;
    constexpr size_t paths = 64;
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", valuationDate, "USD", {valuationDate, paymentDate}, {0.0, terminalLogDf}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("volatility", {valuationDate}, {0.0}, {valuationDate}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, volatility));
    const ScriptProductData_ option("cashflow-policy-risk", {Cell_("K"), Cell_("STREAM Swap"), Cell_(exerciseDate), Cell_(paymentDate)},
                                    {"0.002", "USD", "EXERCISE INTO Swap", "Swap PAYS K"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuationDate;
    MonteCarloSettings_ simulation;
    simulation.smooth_ = width;
    simulation.lsmcTrainingPaths_ = 1;
    simulation.lsmcPolicyBumpRelative_ = bump;
    const auto frozen = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);
    simulation.lsmcPolicyRiskMode_ = "RetrainedBump";
    const auto retrained = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);

    const double exerciseDf = std::exp(terminalLogDf * (paymentDate - exerciseDate) / (paymentDate - valuationDate));
    const auto smoothStep = [](double x) {
        const double t = std::clamp(x, 0.0, 1.0);
        return 10.0 * std::pow(t, 3) - 15.0 * std::pow(t, 4) + 6.0 * std::pow(t, 5);
    };
    const auto weight = [&](double coupon) {
        const double score = coupon * exerciseDf / width;
        return smoothStep(score) * smoothStep(score + 0.5);
    };
    const auto policyChange = [&](double coupon) { return coupon * std::exp(terminalLogDf) * (weight(coupon) - weight(fixed)); };
    ASSERT_NEAR(frozen["K"], std::exp(terminalLogDf) * weight(fixed), 1e-13);
    ASSERT_NEAR(retrained["K"], frozen["K"] + (policyChange(fixed + bump) - policyChange(fixed - bump)) / (2.0 * bump), 1e-12);
    ASSERT_DOUBLE_EQ(retrained.aggregated_, frozen.aggregated_);
}

TEST(ScriptAmericanCashflowRiskTest, TestHistoricalExerciseKeepsDormantRiskCoordinates) {
    const Date_ first(2027, 10, 1), second(2028, 4, 1), valuationDate(2028, 5, 1), paymentDate(2028, 10, 1);
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", valuationDate, "USD", {valuationDate, paymentDate}, {0.0, -0.02}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("volatility", {valuationDate}, {0.01}, {valuationDate}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, volatility));
    const ScriptProductData_ option(
        "cashflow-history",
        {Cell_("K1"), Cell_("K2"), Cell_("STREAM Early"), Cell_("STREAM Late"), Cell_(first), Cell_(second), Cell_(paymentDate), Cell_(paymentDate)},
        {"0.3", "0.4", "USD", "USD", "EXERCISE INTO Early", "EXERCISE INTO Late", "Early PAYS K1", "Late PAYS K2"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuationDate;
    valuation.amcExerciseHistoryThrough_ = first;
    valuation.amcExercisedStream_ = "Early";
    MonteCarloSettings_ simulation;
    simulation.secondOrderInputs_ = {"K2"};
    const auto risk = MCSimulation<AAD::Number_>(option, model, 128, valuation, simulation);
    ASSERT_NEAR(risk["K1"], risk.aggregated_ / (128.0 * 0.3), 1e-12);
    ASSERT_DOUBLE_EQ(risk["K2"], 0.0);
    ASSERT_DOUBLE_EQ(risk.SecondOrder("K2"), 0.0);
}

namespace {
    void CheckFixedExerciseSlopeBumps(AAD::Model_<double>* model,
                                      const Vector_<>& timeline,
                                      const Vector_<AAD::SampleDef_>& definitions,
                                      const MonteCarloSettings_& simulation,
                                      const SimResults_& frozen,
                                      size_t training,
                                      size_t paths) {
        model->Allocate(timeline, definitions);
        AAD::Scenario_<> path;
        AAD::AllocatePath(definitions, path);
        auto rng = CreateRNG(simulation.rsg_, *model, simulation.useBb_);
        Vector_<> normal(model->SimDim());
        const auto fixedExercisePv = [&] {
            model->Init(timeline, definitions);
            rng->SkipTo(training);
            double pv = 0.0;
            for (size_t i = 0; i < paths; ++i) {
                rng->FillNormal(&normal);
                model->GeneratePath(normal, &path);
                pv += 0.10 / path.back().numeraire_;
            }
            return pv / paths;
        };
        ASSERT_NEAR(frozen.aggregated_ / paths, fixedExercisePv(), 1e-12);
        constexpr double bump = 1e-10;
        for (size_t i = 0; i < model->Parameters().size(); ++i) {
            const auto& label = model->ParameterLabels()[i];
            if (label.find("g:slope:") != 0)
                continue;
            auto& slot = *model->Parameters()[i];
            const double base = slot;
            slot = base + bump;
            const double upper = fixedExercisePv();
            slot = base - bump;
            const double lower = fixedExercisePv();
            slot = base;
            ASSERT_NEAR(frozen[label], 0.0, 1e-12) << label;
            ASSERT_NEAR(frozen[label], (upper - lower) / (2.0 * bump), 1e-8) << label;
        }
    }
} // namespace

TEST(ScriptAmericanCashflowRiskTest, TestEndpointFrozenSlopeRiskMatchesSamePathsBeforeRankChanges) {
    const Date_ today(2026, 10, 2), middle = today.AddDays(365), exercise = today.AddDays(730), pay = today.AddDays(1095);
    const Date_ laterKnot = today.AddDays(900);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, pay}, {0.0, -0.09}, {}, Matrix_<>(0, 0)));
    const ScriptProductData_ product("endpoint", {Cell_("STREAM Swap"), Cell_(exercise), Cell_(pay)},
                                     {"USD", "EXERCISE INTO Swap", "Swap PAYS 0.10"});
    MultiFactorGSRVolSettings_ vol;
    vol.factorNames_ = {"level", "slope"};
    vol.gKnotDates_ = vol.hKnotDates_ = {today, middle, laterKnot};
    vol.gValues_ = Matrix_<>(2, 3, 0.02);
    vol.gValues_(1, 0) = vol.gValues_(1, 2) = 0.013;
    vol.gValues_(1, 1) = 0.013 + 4e-10;
    vol.hValues_ = Matrix_<>(2, 3, 0.0);
    vol.hValues_(0, 0) = vol.hValues_(0, 2) = 1.0;
    vol.hValues_(0, 1) = 0.5;
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    MonteCarloSettings_ simulation;
    constexpr size_t training = 256, paths = 128;
    simulation.lsmcTrainingPaths_ = training;
    simulation.smooth_ = 0.01;
    const auto source = *ParseAmcSource(product);

    for (const double rho : {-1.0, 1.0}) {
        SCOPED_TRACE(rho);
        vol.correlations_ = Matrix_<>(2, 2, rho);
        vol.correlations_(0, 0) = vol.correlations_(1, 1) = 1.0;
        const Handle_<MultiFactorGSRVolData_> volatility(new MultiFactorGSRVolData_("vol", vol));
        const Handle_<ModelData_> data(new MultiFactorGSRModelData_("gsr", curve, volatility));
        auto model = CreateModel<double>(data);
        Vector_<> timeline;
        Vector_<AAD::SampleDef_> definitions;
        LsmcDiagnostics_ diagnostics;
        const auto hard = MCAmericanCashflowSimulation(product, source, data, paths, valuation, simulation, {}, &diagnostics, nullptr,
                                                       [&](const PreparedScript_& prepared) {
                                                           timeline = prepared.TimeLine();
                                                           definitions = prepared.DefLine();
                                                       });
        ASSERT_EQ(diagnostics.events_.size(), 1u);
        ASSERT_DOUBLE_EQ(diagnostics.events_[0].exerciseRate_, 1.0);
        const auto frozen = MCSimulation<AAD::Number_>(product, data, paths, valuation, simulation);
        ASSERT_NEAR(frozen.aggregated_ / paths, hard.aggregated_ / paths, 1e-12);

        ASSERT_NO_FATAL_FAILURE(CheckFixedExerciseSlopeBumps(model.get(), timeline, definitions, simulation, frozen, training, paths));
    }
}
