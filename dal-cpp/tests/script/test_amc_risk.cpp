#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>

#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/script/amc.hpp>
#include <dal/script/simulation.hpp>

using namespace Dal;
using namespace Dal::Script;

TEST(ScriptAmericanCashflowRiskTest, TestFrozenSwaptionRiskMatchesAcrossTrainingEngines) {
    if (!AAD::JitAvailable())
        GTEST_SKIP();
    const Date_ today(2026, 10, 1), first(2027, 10, 1), second(2028, 4, 1), end(2028, 10, 1);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, end}, {0., -0.06}, {}, {}));
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.02}, {today}, {1.}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, vol));
    const ScriptProductData_ product(
        "amc",
        {Cell_("K"), Cell_("STREAM Swap"), Cell_(first), Cell_(first), Cell_(second), Cell_(second), Cell_(end),
         Cell_("STREAM Tail"), Cell_(second), Cell_(second), Cell_(end)},
        {"0.03", "USD", "EXERCISE INTO Swap", "Swap PAYS 0.5 * FIX(IR[USD,LIBOR_6M_LCH,2027-10-01]) ON 2028-04-01",
         "Swap PAYS -0.5 * K", "Swap PAYS 0.5 * FIX(IR[USD,LIBOR_6M_LCH,2028-04-01]) ON 2028-10-01", "Swap PAYS -0.5 * K",
         "USD", "EXERCISE INTO Tail", "Tail PAYS 0.5 * FIX(IR[USD,LIBOR_6M_LCH,2028-04-01]) ON 2028-10-01", "Tail PAYS -0.5 * K"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    constexpr size_t PATHS = 16384;
    for (const auto& [trainingPaths, seed] : {std::pair{4096, 0}, std::pair{1024, 6}, std::pair{256, 11}}) {
        SCOPED_TRACE(trainingPaths);
        MonteCarloSettings_ settings;
        settings.enableAad_ = true;
        settings.smooth_ = 1.e-3;
        settings.lsmcTrainingPaths_ = trainingPaths;
        if (seed != 0) {
            settings.lsmcRqmcReplicates_ = 2;
            settings.lsmcTrainingSeed_ = seed;
            settings.lsmcPricingSeed_ = 542;
        }
        settings.aadEngine_ = "AADET";
        const auto reference = MCSimulation<AAD::Number_>(product, model, PATHS, valuation, settings);
        settings.aadEngine_ = "JIT";
        const auto jit = MCSimulation<AAD::Number_>(product, model, PATHS, valuation, settings);
        ASSERT_EQ(reference.aad_.Backend(), "AADET");
        ASSERT_EQ(jit.aad_.Backend(), "JIT") << jit.aad_.fallback_.c_str();
        ASSERT_NEAR(jit.aggregated_ / PATHS, reference.aggregated_ / PATHS, 1.e-10);
        for (const auto* risk : {"logdf:OIS:2028-10-01", "g:2026-10-01", "H:2026-10-01", "K"})
            ASSERT_NEAR(jit[risk], reference[risk], 1.e-8) << risk;
    }
}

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

    simulation.fullHessian_ = true;
    const auto cross = MCSimulation<AAD::Number_>(option, model, paths, valuation, simulation);
    ASSERT_NEAR(cross.Hessian("K", "K"), risk.SecondOrder("K"), 1e-12);
    ASSERT_NEAR(cross.Hessian("K", "logdf:OIS:2028-10-01"), risk["K"], 1e-10);
    ASSERT_NEAR(cross.Hessian("logdf:OIS:2028-10-01", "K"), risk["K"], 1e-10);
    simulation.fullHessian_ = false;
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
    template <class Replay_>
    std::optional<std::pair<double, double>> PairedCentralSlope(double& slot, double bump, size_t paths, const Replay_& replay) {
        const double base = slot;
        const double upperSlot = base + bump, lowerSlot = base - bump;
        slot = upperSlot;
        const auto upper = replay();
        slot = lowerSlot;
        const auto lower = replay();
        slot = base;
        if (!upper || !lower)
            return std::nullopt;
        const double difference =
            std::inner_product(upper->begin(), upper->end(), lower->begin(), 0.0, std::plus<double>(), std::minus<double>());
        const double width = upperSlot - lowerSlot;
        return std::pair{difference / (paths * width), width};
    }

    void CheckSlopeBumpAgreement(double frozen, double slope, bool zeroSlope, const String_& label) {
        if (zeroSlope)
            ASSERT_NEAR(frozen, 0.0, 1e-12) << label;
        const double tolerance = zeroSlope ? 1e-8 : 1e-8 + 1e-6 * std::abs(slope);
        ASSERT_NEAR(frozen, slope, tolerance) << label;
    }

    void CheckFixedExerciseSlopeBumps(AAD::Model_<double>* model,
                                      const Vector_<>& timeline,
                                      const Vector_<AAD::SampleDef_>& definitions,
                                      const MonteCarloSettings_& simulation,
                                      const SimResults_& frozen,
                                      size_t training,
                                      size_t paths,
                                      double bump,
                                      bool zeroSlope) {
        const auto* gsr = dynamic_cast<const AAD::GSR_<double>*>(model);
        ASSERT_NE(gsr, nullptr);
        model->Allocate(timeline, definitions);
        AAD::Scenario_<> path;
        AAD::AllocatePath(definitions, path);
        auto rng = CreateRNG(simulation.rsg_, *model, simulation.useBb_);
        Vector_<> normal(model->SimDim());
        const auto fixedExercisePvs = [&]() -> std::optional<Vector_<>> {
            model->Init(timeline, definitions);
            if (!gsr->HasPositiveGaussianPivots() || gsr->FirstIllConditionedGaussianStep())
                return std::nullopt;
            rng->SkipTo(training);
            Vector_<> pvs(paths);
            for (auto& pv : pvs) {
                rng->FillNormal(&normal);
                model->GeneratePath(normal, &path);
                pv = 0.10 / path.back().numeraire_;
            }
            return pvs;
        };
        const auto pvs = fixedExercisePvs();
        ASSERT_TRUE(pvs);
        ASSERT_NEAR(frozen.aggregated_ / paths, std::accumulate(pvs->begin(), pvs->end(), 0.0) / paths, 1e-12);
        for (size_t i = 0; i < model->Parameters().size(); ++i) {
            const auto& label = model->ParameterLabels()[i];
            if (label.find("g:slope:") != 0)
                continue;
            auto& slot = *model->Parameters()[i];
            const auto wide = PairedCentralSlope(slot, bump, paths, fixedExercisePvs);
            const auto narrow = PairedCentralSlope(slot, 0.5 * bump, paths, fixedExercisePvs);
            ASSERT_TRUE(wide && narrow) << label;
            // Extrapolate the paired differences using the representable bump widths.
            const double widthRatio = wide->second / narrow->second;
            const double slope = narrow->first + (narrow->first - wide->first) / (widthRatio * widthRatio - 1.0);
            ASSERT_NO_FATAL_FAILURE(CheckSlopeBumpAgreement(frozen[label], slope, zeroSlope, label));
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

        ASSERT_NO_FATAL_FAILURE(CheckFixedExerciseSlopeBumps(model.get(), timeline, definitions, simulation, frozen, training, paths, 1e-10, true));
    }
}

namespace {
    const Date_ UNEQUAL_STEP_TODAY(2026, 10, 2);
    const Date_ UNEQUAL_STEP_EXERCISE = UNEQUAL_STEP_TODAY.AddDays(1460);
    const Date_ UNEQUAL_STEP_PAY = UNEQUAL_STEP_TODAY.AddDays(1825);
    constexpr double BASE_SLOPE = 0.013;

    ScriptProductData_ UnequalStepProduct() {
        return {"endpoint",
                {Cell_("STREAM Swap"), Cell_(UNEQUAL_STEP_EXERCISE), Cell_(UNEQUAL_STEP_PAY)},
                {"USD", "EXERCISE INTO Swap", "Swap PAYS 0.10"}};
    }

    // For segment lengths (1, 1, 2) the slope offsets (0, 2u, 5u) have weighted residual norm sqrt(18) * u.
    double UnequalStepBoundaryIncrement() { return (2.0 * BASE_SLOPE / std::sqrt(18.0)) * 8.0 * std::sqrt(std::numeric_limits<double>::epsilon()); }

    Handle_<ModelData_> UnequalStepGsr(double rho, double increment, double lastLoading = 1.0) {
        const auto& today = UNEQUAL_STEP_TODAY;
        const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, UNEQUAL_STEP_PAY}, {0.0, -0.15}, {}, Matrix_<>(0, 0)));
        MultiFactorGSRVolSettings_ vol;
        vol.factorNames_ = {"level", "slope"};
        vol.gKnotDates_ = vol.hKnotDates_ = {today, today.AddDays(365), today.AddDays(730), today.AddDays(1640)};
        vol.gValues_ = Matrix_<>(2, 4, 0.02);
        vol.gValues_(1, 0) = BASE_SLOPE;
        vol.gValues_(1, 1) = BASE_SLOPE + 2.0 * increment;
        vol.gValues_(1, 2) = BASE_SLOPE + 5.0 * increment;
        vol.gValues_(1, 3) = 0.025;
        vol.hValues_ = Matrix_<>(2, 4, 0.0);
        for (int i = 0; i < 4; ++i)
            vol.hValues_(0, i) = i < 2 ? 1.0 : lastLoading;
        vol.correlations_ = Matrix_<>(2, 2, rho);
        vol.correlations_(0, 0) = vol.correlations_(1, 1) = 1.0;
        const Handle_<MultiFactorGSRVolData_> volatility(new MultiFactorGSRVolData_("vol", vol));
        return Handle_<ModelData_>(new MultiFactorGSRModelData_("gsr", curve, volatility));
    }
} // namespace

TEST(ScriptAmericanCashflowRiskTest, TestUnequalThreeBucketStepPricesButRejectsUnreliableFrozenRisk) {
    const auto product = UnequalStepProduct();
    const auto source = *ParseAmcSource(product);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = UNEQUAL_STEP_TODAY;
    constexpr size_t paths = 64;
    const double ulp = std::nextafter(BASE_SLOPE, 1.0) - BASE_SLOPE;
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;

    for (const double rho : {-1.0, 1.0}) {
        for (const double increment : {ulp, 0.99 * UnequalStepBoundaryIncrement()}) {
            SCOPED_TRACE(testing::Message() << "rho=" << rho << ", increment=" << increment);
            const auto data = UnequalStepGsr(rho, increment);
            ASSERT_NEAR(MCSimulation<double>(product, data, paths, valuation).aggregated_ / paths, 0.10 * std::exp(-0.15), 1e-3);

            bool prepared = false;
            try {
                MCAmericanCashflowSimulation(product, source, data, paths, valuation, simulation, {}, nullptr, nullptr,
                                             [&](const auto&) { prepared = true; });
                FAIL() << "Expected ill-conditioned frozen risk rejection";
            } catch (const ScriptError_& error) {
                const std::string message = error.what();
                ASSERT_NE(message.find("UnsupportedAmcIllConditionedStepRisk"), std::string::npos) << message;
                ASSERT_NE(message.find(("2026-10-02 to " + Date::ToString(UNEQUAL_STEP_EXERCISE)).c_str()), std::string::npos) << message;
                ASSERT_NE(message.find("second pivot / second state standard deviation="), std::string::npos) << message;
                ASSERT_NE(message.find(", minimum="), std::string::npos) << message;
            }
            ASSERT_FALSE(prepared);
        }
    }
}

TEST(ScriptAmericanCashflowRiskTest, TestUnequalThreeBucketFrozenRiskMatchesSamePathsAboveConditioningLimit) {
    const auto product = UnequalStepProduct();
    const auto source = *ParseAmcSource(product);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = UNEQUAL_STEP_TODAY;
    MonteCarloSettings_ simulation;
    constexpr size_t training = 256, paths = 128;
    simulation.lsmcTrainingPaths_ = training;
    simulation.smooth_ = 0.01;
    const double increment = 1.01 * UnequalStepBoundaryIncrement();
    const double bump = increment * 1e-3;

    for (const double rho : {-1.0, 1.0}) {
        SCOPED_TRACE(rho);
        const auto data = UnequalStepGsr(rho, increment, 0.7);
        Vector_<> timeline;
        Vector_<AAD::SampleDef_> definitions;
        LsmcDiagnostics_ diagnostics;
        MCAmericanCashflowSimulation(product, source, data, paths, valuation, simulation, {}, &diagnostics, nullptr,
                                     [&](const PreparedScript_& prepared) {
                                         timeline = prepared.TimeLine();
                                         definitions = prepared.DefLine();
                                     });
        ASSERT_EQ(timeline, (Vector_<>{4.0, 5.0}));
        ASSERT_EQ(diagnostics.events_.size(), 1u);
        ASSERT_DOUBLE_EQ(diagnostics.events_[0].exerciseRate_, 1.0);
        const auto frozen = MCSimulation<AAD::Number_>(product, data, paths, valuation, simulation);
        ASSERT_GT(std::abs(frozen["g:slope:2026-10-02"]), 1.0);
        const auto model = CreateModel<double>(data);
        ASSERT_NO_FATAL_FAILURE(CheckFixedExerciseSlopeBumps(model.get(), timeline, definitions, simulation, frozen, training, paths, bump, false));
    }
}

TEST(ScriptAmericanCashflowRiskTest, TestJitAmcSecondOrderMatchesAadetAcrossFullHessianAndRqmc) {
    const Date_ valuationDate(2026, 10, 1), ex1(2027, 10, 1), ex2(2028, 10, 1), pay1(2028, 10, 1), pay2(2029, 10, 1), end(2030, 10, 1);
    const Handle_<GSRCurveData_> curve(
        new GSRCurveData_("curve", valuationDate, "USD", {valuationDate, pay1, pay2, end}, {0.0, -0.04, -0.09, -0.14}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> volatility(new GSRVolData_("volatility", {valuationDate}, {0.012}, {valuationDate}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, volatility));
    const ScriptProductData_ option("amc-jit-so",
                                    {Cell_("K"), Cell_("STREAM S1"), Cell_("STREAM S2"), Cell_(ex1), Cell_(ex2), Cell_(pay1), Cell_(pay2)},
                                    {"0.03", "USD", "USD", "EXERCISE INTO S1", "EXERCISE INTO S2",
                                     "S1 PAYS 1.0 - (1.0 + K) * FIX(IR[USD,DF,2030-10-01])",
                                     "S2 PAYS 0.8 + K * K - 0.5 * FIX(IR[USD,DF,2030-10-01])"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuationDate;
    MonteCarloSettings_ sim;
    sim.smooth_ = 0.005;
    sim.lsmcTrainingPaths_ = 256;
    sim.lsmcRqmcReplicates_ = 2;
    sim.lsmcTrainingSeed_ = 11;
    sim.lsmcPricingSeed_ = 19;
    sim.secondOrderInputs_ = {"K", "logdf:OIS:2029-10-01"};
    sim.fullHessian_ = true;

    sim.aadEngine_ = "AADET";
    const auto aadet = MCSimulation<AAD::Number_>(option, model, 257, valuation, sim);
    sim.aadEngine_ = "JIT";
    const auto jit = MCSimulation<AAD::Number_>(option, model, 257, valuation, sim);
    if (AAD::JitAvailable())
        ASSERT_TRUE(jit.aad_.WholePath()) << jit.aad_.fallback_.c_str();
    ASSERT_NEAR(jit.aggregated_, aadet.aggregated_, 1e-10);
    for (size_t i = 0; i < aadet.risks_.size(); ++i)
        ASSERT_NEAR(jit.risks_[i], aadet.risks_[i], 1e-9 * (1.0 + std::abs(aadet.risks_[i])));
    for (size_t i = 0; i < aadet.secondOrderRisks_.size(); ++i)
        ASSERT_NEAR(jit.secondOrderRisks_[i], aadet.secondOrderRisks_[i], 1e-8 * (1.0 + std::abs(aadet.secondOrderRisks_[i])));
}
