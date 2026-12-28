#include <gtest/gtest.h>

#include <limits>
#include <utility>

#include <dal-public/src/models.hpp>
#include <dal-public/src/portfolioreplayinternal.hpp>
#include <dal-public/src/portfoliorisk.hpp>
#include <dal-public/src/value.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/model/factory.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/simulation.hpp>

#include <script_test_observers.hpp>

using namespace Dal;
using namespace Dal::Script;

namespace {
    struct ScopedPortfolioThreads_ {
        ThreadPool_* pool_ = ThreadPool_::GetInstance();
        size_t threads_ = pool_->NumThreads();
        bool active_ = pool_->IsActive();
        explicit ScopedPortfolioThreads_(size_t threads) { pool_->Start(threads, true); }
        ~ScopedPortfolioThreads_() {
            pool_->Start(threads_, true);
            if (!active_)
                pool_->Stop();
        }
    };

    ScriptValuationSettings_ Valuation() {
        ScriptValuationSettings_ result;
        result.evaluationDate_ = Date_(2026, 1, 1);
        return result;
    }

    Handle_<ScriptProductData_> Trade(double constant, const String_& event, const Date_& date = Date_(2027, 1, 1)) {
        return Handle_<ScriptProductData_>(new ScriptProductData_("", {Cell_("X"), Cell_(date)}, {String_(std::to_string(constant)), event}));
    }

    Dal::Script::Detail::PortfolioBatchOutput_ Payoff(const Dal::Script::Detail::PreparedPortfolio_& portfolio, size_t trade, double weight) {
        auto output = ScriptRiskOutputAxis(portfolio.Trades()[trade].Product())[portfolio.Trades()[trade].PayOffIdx()];
        output.id_ = "trade:" + String_(std::to_string(trade)) + ":" + output.id_;
        return {trade, std::move(output), weight};
    }

    Vector_<MonteCarloSettings_> ExecutionModes(const Vector_<String_>& generators, bool bridge) {
        Vector_<MonteCarloSettings_> modes;
        for (const bool compiled : {false, true})
            for (const bool native : {true, false})
                for (const auto& generator : generators) {
                    auto simulation = DefaultRiskMonteCarloSettings();
                    simulation.compiled_ = compiled;
                    simulation.enableAad_ = native;
                    simulation.rsg_ = generator;
                    simulation.useBb_ = bridge;
                    modes.push_back(simulation);
                }
        return modes;
    }

    Vector_<size_t> SelectedRiskInputs(const Vector_<size_t>& inputs, const MonteCarloSettings_& simulation) {
        return simulation.enableAad_ ? inputs : Vector_<size_t>{};
    }

    void AssertLinearWeightedWorker(const Dal::Detail::PortfolioWeightedReplayResult_& result, bool native, size_t paths, size_t batches) {
        ASSERT_DOUBLE_EQ(result.weightedValue_, 103.0);
        ASSERT_EQ(result.componentMeans_.size(), 2);
        ASSERT_DOUBLE_EQ(result.componentMeans_[0], 307.0);
        ASSERT_DOUBLE_EQ(result.componentMeans_[1], 205.0);
        ASSERT_EQ(result.gradient_.size(), native ? 3 : 0);
        if (native) {
            ASSERT_DOUBLE_EQ(result.gradient_[0], -1.0);
            ASSERT_DOUBLE_EQ(result.gradient_[1], 1.0);
            ASSERT_DOUBLE_EQ(result.gradient_[2], 2.0);
        }
        ASSERT_EQ(result.groupCounters_[0].generatedScenarios_, paths);
        ASSERT_EQ(result.groupCounters_[0].evaluatorCalls_, paths * 2);
        ASSERT_EQ(result.groupCounters_[0].suffixReversals_, native ? paths : 0);
        ASSERT_EQ(result.groupCounters_[0].prefixReversals_, native ? batches : 0);
    }

    void AssertLinearJacobian(const Dal::Detail::PortfolioJacobianReplayResult_& result, bool native) {
        ASSERT_EQ(result.jacobian_.Rows(), 2);
        ASSERT_EQ(result.jacobian_.Cols(), native ? 3 : 0);
        if (native) {
            ASSERT_DOUBLE_EQ(result.jacobian_(0, 0), 1.0);
            ASSERT_DOUBLE_EQ(result.jacobian_(0, 1), 3.0);
            ASSERT_DOUBLE_EQ(result.jacobian_(0, 2), 0.0);
            ASSERT_DOUBLE_EQ(result.jacobian_(1, 0), 0.0);
            ASSERT_DOUBLE_EQ(result.jacobian_(1, 1), 2.0);
            ASSERT_DOUBLE_EQ(result.jacobian_(1, 2), 1.0);
        }
    }

    void AssertJacobianWorkerCounts(const Dal::Detail::PortfolioJacobianReplayResult_& result,
                                    size_t submissions,
                                    bool native,
                                    size_t paths,
                                    size_t workers,
                                    size_t batches,
                                    size_t width) {
        const size_t blocks = native && width == 1 ? 2 : 1;
        ASSERT_EQ(submissions, workers * blocks);
        ASSERT_EQ(result.groupCounters_[0].generatedScenarios_, paths * blocks);
        ASSERT_EQ(result.groupCounters_[0].evaluatorCalls_, paths * 2);
        ASSERT_EQ(result.groupCounters_[0].prefixReversals_, native ? batches * blocks : 0);
    }

    void AssertSameGradient(const Vector_<double>& actual, const Vector_<double>& expected) { ASSERT_EQ(actual, expected); }

    void AssertSameGradient(const Matrix_<double>& actual, const Matrix_<double>& expected) {
        ASSERT_EQ(actual.Rows(), expected.Rows());
        ASSERT_EQ(actual.Cols(), expected.Cols());
        for (int row = 0; row < expected.Rows(); ++row)
            for (int column = 0; column < expected.Cols(); ++column)
                ASSERT_DOUBLE_EQ(actual(row, column), expected(row, column));
    }

    template <class G_>
    void AssertFreshBatch(const Dal::Script::Detail::PortfolioBatchResult_<G_>& actual,
                          const Dal::Script::Detail::PortfolioBatchResult_<G_>& expected,
                          size_t paths) {
        ASSERT_EQ(actual.componentSums_, expected.componentSums_);
        ASSERT_DOUBLE_EQ(actual.weightedSum_, expected.weightedSum_);
        ASSERT_EQ(actual.tradePositions_, expected.tradePositions_);
        ASSERT_NO_FATAL_FAILURE(AssertSameGradient(actual.modelGradientSums_, expected.modelGradientSums_));
        ASSERT_EQ(actual.constantGradientSums_.size(), expected.constantGradientSums_.size());
        for (size_t trade = 0; trade < expected.constantGradientSums_.size(); ++trade)
            ASSERT_NO_FATAL_FAILURE(AssertSameGradient(actual.constantGradientSums_[trade], expected.constantGradientSums_[trade]));
        ASSERT_EQ(actual.generatedScenarios_, paths);
        ASSERT_EQ(actual.evaluatorCalls_, expected.evaluatorCalls_);
        ASSERT_EQ(actual.suffixReversals_, paths);
        ASSERT_EQ(actual.prefixReversals_, 1);
    }

    std::pair<Vector_<Handle_<ModelData_>>, Vector_<String_>> SixModelFamilies() {
        const Date_ today(2026, 1, 1);
        HybridSettings_ hybridSettings;
        hybridSettings.domesticCurrency_ = "USD";
        hybridSettings.components_ = {NewHybridBSEquityData("A", "EQ[A]", "USD", "FA", 100.0, 0.2, 0.0),
                                      NewHybridDeterministicRateData("RATE", "USD", 0.03)};
        hybridSettings.correlation_ = NewHybridConstantCorrelationData("correlation", {"FA"}, Matrix_<>(1, 1, 1.0));
        const auto curve = NewGSRCurveData("curve", today, "USD", {today, today.AddDays(1095)}, {0.0, -0.09}, {}, Matrix_<>(0, 0));
        const auto gsr = NewGSRModelData("gsr", curve, NewGSRVolData("vol", {today}, {0.02}, {today}, {1.0}));
        MultiFactorGSRVolSettings_ multiSettings;
        multiSettings.factorNames_ = {"level"};
        multiSettings.gKnotDates_ = multiSettings.hKnotDates_ = {today};
        multiSettings.gValues_ = Matrix_<>(1, 1, 0.02);
        multiSettings.hValues_ = multiSettings.correlations_ = Matrix_<>(1, 1, 1.0);
        const auto multi = NewMultiFactorGSRModelData("multi", curve, NewMultiFactorGSRVolData("vol", multiSettings));
        GSRSLVSettings_ slvSettings;
        slvSettings.maxStep_ = 0.25;
        const auto slv = NewGSRSLVModelData("slv", multi, NewGSRLeverageData("leverage", {-0.02, 0.02}, {0.0}, Matrix_<>(2, 1, 1.0)), slvSettings);
        const Vector_<Handle_<ModelData_>> families{
            NewBSModelData("bs", 100.0, 0.2, 0.03, 0.0),
            NewCorrelatedBSModelData("correlated", {"EQ[A]"}, {100.0}, {0.2}, {0.0}, 0.03, Matrix_<>(1, 1, 1.0)),
            NewHybridModelData("hybrid", hybridSettings),
            gsr,
            multi,
            slv};
        const Vector_<String_> observations{
            "SPOT()", "FIX(EQ[A])", "FIX(EQ[A])", "FIX(IR[USD,DF,2028-01-01])", "FIX(IR[USD,DF,2028-01-01])", "FIX(IR[USD,DF,2028-01-01])"};
        return {families, observations};
    }

    void AssertWeightedWork(const Dal::Detail::PortfolioWeightedReplayResult_& result, size_t workers, const MonteCarloSettings_& simulation) {
        for (const auto& group : result.groupCounters_) {
            ASSERT_EQ(group.generatedScenarios_, 257);
            ASSERT_EQ(group.suffixReversals_, simulation.enableAad_ ? 257 : 0);
            ASSERT_EQ(group.prefixReversals_, simulation.enableAad_ ? workers : 0);
        }
    }

    void AssertIndependentScalarRisk(const Handle_<ScriptPortfolioData_>& data,
                                     const PortfolioRiskAxes_& axes,
                                     const Vector_<size_t>& trades,
                                     const Vector_<double>& weights,
                                     const MonteCarloSettings_& simulation,
                                     const Dal::Detail::PortfolioWeightedReplayResult_& result) {
        double objective = 0.0;
        Vector_<double> gradient(simulation.enableAad_ ? axes.InputAxis().size() : 0, 0.0);
        for (size_t row = 0; row < trades.size(); ++row) {
            const auto trade = trades[row];
            const auto reference =
                ValueByMonteCarloWithRisk(data->Products()[trade], data->Models()[data->ModelOwners()[trade]], 257, {}, Valuation(), simulation);
            ASSERT_NEAR(result.componentMeans_[row], reference.Values()[0], 1e-10);
            objective += weights[row] * reference.Values()[0];
            for (size_t local = 0; local < reference.InputAxis().size(); ++local)
                gradient[axes.TradeInputPositions()[trade][local]] += weights[row] * reference.Jacobian()(0, static_cast<int>(local));
        }
        ASSERT_NEAR(result.weightedValue_, objective, 1e-10);
        for (size_t column = 0; column < gradient.size(); ++column)
            ASSERT_NEAR(result.gradient_[column], gradient[column], 1e-10) << axes.InputAxis()[column].id_;
    }

    void AssertJacobianRows(const PortfolioJacobianRiskResult_& result,
                            const PortfolioRiskAxes_& axes,
                            const Vector_<size_t>& trades,
                            const Vector_<Script::RiskResult_>& references) {
        const auto matrix = result.Jacobian();
        const auto columns = references.front().InputAxis().empty() ? 0 : axes.InputAxis().size();
        ASSERT_EQ(matrix.Rows(), static_cast<int>(trades.size()));
        ASSERT_EQ(matrix.Cols(), static_cast<int>(columns));
        for (size_t row = 0; row < trades.size(); ++row) {
            ASSERT_NEAR(result.Values()[row], references[row].Values()[0], 1e-10);
            Vector_<double> expected(columns, 0.0);
            for (size_t local = 0; local < references[row].InputAxis().size(); ++local)
                expected[axes.TradeInputPositions()[trades[row]][local]] = references[row].Jacobian()(0, static_cast<int>(local));
            for (size_t column = 0; column < expected.size(); ++column)
                ASSERT_NEAR(matrix(static_cast<int>(row), static_cast<int>(column)), expected[column], 1e-10) << axes.InputAxis()[column].id_;
        }
    }

    void AssertJacobianWidths(const Handle_<ScriptPortfolioData_>& data,
                              const PortfolioRiskAxes_& axes,
                              const Vector_<size_t>& trades,
                              const MonteCarloSettings_& simulation) {
        PortfolioJacobianRiskRequest_ request;
        request.selection_.outputs_.emplace();
        Vector_<Script::RiskResult_> references;
        for (const auto trade : trades) {
            request.selection_.outputs_->push_back("trade:" + String_(std::to_string(trade)) + ":payoff");
            references.push_back(
                ValueByMonteCarloWithRisk(data->Products()[trade], data->Models()[data->ModelOwners()[trade]], 257, {}, Valuation(), simulation));
        }
        for (const size_t width : {1, 2, 3}) {
            request.maxBlockWidth_ = width;
            const auto result = ValuePortfolioByMonteCarloWithJacobianRisk(data, 257, request, Valuation(), simulation);
            ASSERT_NO_FATAL_FAILURE(AssertJacobianRows(result, axes, trades, references));
        }
    }
    Matrix_<double> SelectedScalarColumns(const PortfolioRiskAxes_& axes,
                                          const Vector_<size_t>& trades,
                                          const Vector_<size_t>& inputs,
                                          const Vector_<Script::RiskResult_>& references) {
        Matrix_<double> result(static_cast<int>(trades.size()), static_cast<int>(inputs.size()), 0.0);
        for (size_t row = 0; row < trades.size(); ++row) {
            const auto& positions = axes.TradeInputPositions()[trades[row]];
            for (size_t column = 0; column < inputs.size(); ++column) {
                const auto found = std::find(positions.begin(), positions.end(), inputs[column]);
                if (found != positions.end())
                    result(static_cast<int>(row), static_cast<int>(column)) =
                        references[row].Jacobian()(0, static_cast<int>(found - positions.begin()));
            }
        }
        return result;
    }

    void AssertSelectedFamilyRows(const PortfolioJacobianRiskResult_& result,
                                  const Vector_<Script::RiskResult_>& references,
                                  const Matrix_<double>& expected) {
        const auto matrix = result.Jacobian();
        ASSERT_EQ(matrix.Rows(), expected.Rows());
        ASSERT_EQ(matrix.Cols(), expected.Cols());
        for (int row = 0; row < expected.Rows(); ++row) {
            ASSERT_NEAR(result.Values()[row], references[row].Values()[0], 1e-10);
            for (int column = 0; column < expected.Cols(); ++column)
                ASSERT_NEAR(matrix(row, column), expected(row, column), 1e-10);
        }
    }

    void AssertSelectedFamilyRisk(const Handle_<ScriptPortfolioData_>& data, int paths, const MonteCarloSettings_& simulation, bool packed) {
        const auto axes = ScriptPortfolioRiskAxes(data);
        const size_t modelInputs = CreateModel<double>(data->Models()[0])->NumParams();
        ASSERT_GT(modelInputs, 1);
        const Vector_<size_t> inputs{axes.TradeInputPositions()[1].back(), 0, modelInputs - 1, axes.TradeInputPositions()[0].back()};
        const auto discarded = (axes.InputAxis().size() - inputs.size()) * sizeof(double);
        const auto metadata = (data->Models().size() + data->TradeIds().size()) * sizeof(Dal::Script::Detail::PortfolioInputColumns_);
        if (packed)
            ASSERT_GT(discarded, metadata);
        else
            ASSERT_LE(discarded, metadata);
        Vector_<Script::RiskResult_> references;
        for (const size_t trade : {1, 0})
            references.push_back(ValueByMonteCarloWithRisk(data->Products()[trade], data->Models()[0], paths, {}, Valuation(), simulation));
        const auto expected = SelectedScalarColumns(axes, {1, 0}, inputs, references);
        PortfolioWeightedRiskRequest_ weightedRequest;
        weightedRequest.weights_ = Vector_<double>{-1.0, 2.0};
        weightedRequest.selection_.outputs_ = Vector_<String_>{"trade:1:payoff", "trade:0:payoff"};
        weightedRequest.selection_.inputs_.emplace();
        for (const auto input : inputs)
            weightedRequest.selection_.inputs_->push_back(axes.InputAxis()[input].id_);
        weightedRequest.scratchCapacityBudgetBytes_ = 64 * 1024 * 1024;
        weightedRequest.recordingCapacityBudgetBytes_ = 256 * 1024 * 1024;
        const auto weighted = ValuePortfolioByMonteCarloWithWeightedRisk(data, paths, weightedRequest, Valuation(), simulation);
        ASSERT_NEAR(weighted.WeightedValue(), -references[0].Values()[0] + 2 * references[1].Values()[0], 1e-10);
        for (int column = 0; column < expected.Cols(); ++column)
            ASSERT_NEAR(weighted.Jacobian()(0, column), -expected(0, column) + 2 * expected(1, column), 1e-10);
        PortfolioJacobianRiskRequest_ request;
        request.selection_ = weightedRequest.selection_;
        request.scratchCapacityBudgetBytes_ = weightedRequest.scratchCapacityBudgetBytes_;
        request.recordingCapacityBudgetBytes_ = weightedRequest.recordingCapacityBudgetBytes_;
        for (const size_t width : {1, 2, 3}) {
            request.maxBlockWidth_ = width;
            const auto result = ValuePortfolioByMonteCarloWithJacobianRisk(data, paths, request, Valuation(), simulation);
            ASSERT_NO_FATAL_FAILURE(AssertSelectedFamilyRows(result, references, expected));
            ASSERT_EQ(result.Execution().groups_[0].generatedScenarios_, static_cast<size_t>(paths) * (width == 1 ? 2 : 1));
        }
    }
    Handle_<ScriptProductData_> SelectedFamilyTrade(double constant, const String_& event, size_t extraInputs) {
        Vector_<Cell_> dates{Cell_("X")};
        Vector_<String_> events{String_(std::to_string(constant))};
        String_ sum = "0";
        for (size_t input = 0; input < extraInputs; ++input) {
            const auto name = "C" + String_(std::to_string(input));
            dates.push_back(Cell_(name));
            events.push_back("1");
            sum += " + " + name;
        }
        if (extraInputs > 0) {
            dates.push_back(Cell_(Date_(2025, 1, 1)));
            events.push_back("extra = " + sum);
        }
        dates.push_back(Cell_(Date_(2027, 1, 1)));
        events.push_back(event + (extraInputs > 0 ? " + extra" : ""));
        return Handle_<ScriptProductData_>(new ScriptProductData_("", dates, events));
    }

    void AssertSelectedFamilies(size_t extraInputs, bool packed) {
        const auto [families, observations] = SixModelFamilies();
        for (size_t family = 0; family < families.size(); ++family) {
            SCOPED_TRACE(families[family]->Type());
            const Handle_<ScriptPortfolioData_> data(new ScriptPortfolioData_(
                "",
                {{"A", SelectedFamilyTrade(5.0, "v[5] = X pay PAYS MAX(" + observations[family] + " - SUM(v), 0)", extraInputs), families[family]},
                 {"B", SelectedFamilyTrade(7.0, "alias = X pay PAYS 3 * " + observations[family] + " + alias", extraInputs), families[family]}}));
            for (const size_t workers : {1, 4}) {
                const ScopedPortfolioThreads_ threads(workers);
                for (const bool compiled : {false, true}) {
                    auto simulation = DefaultRiskMonteCarloSettings();
                    simulation.compiled_ = compiled;
                    ASSERT_NO_FATAL_FAILURE(AssertSelectedFamilyRisk(data, 8193, simulation, packed));
                }
            }
        }
    }
} // namespace

TEST(PortfolioReplayTest, TestSixNativeFamiliesSelectedColumnsMatchIndependentScalarRisksAcrossBatches) {
    RegisterAll_::Init();
    ASSERT_NO_FATAL_FAILURE(AssertSelectedFamilies(32, true));
}

TEST(PortfolioReplayTest, TestSixNativeFamiliesCompactSelectionMatchesIndependentScalarRisksAcrossBatches) {
    RegisterAll_::Init();
    ASSERT_NO_FATAL_FAILURE(AssertSelectedFamilies(0, false));
}

TEST(PortfolioReplayTest, TestSharedOwnershipScatterAndParallelReductionMatchOracle) {
    RegisterAll_::Init();
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.0));
    const Handle_<ScriptPortfolioData_> data(
        new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS 2 * SPOT() + X"), model}, {"B", Trade(7.0, "pay PAYS 3 * SPOT() + X"), model}}));
    for (const size_t workers : {1, 4}) {
        const ScopedPortfolioThreads_ threads(workers);
        for (const bool compiled : {false, true}) {
            MonteCarloSettings_ simulation;
            simulation.enableAad_ = true;
            simulation.compiled_ = compiled;
            const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 257, Valuation(), simulation);
            JitDiagnostics_ diagnostics;
            const ScopedJitDiagnostics_ observe(&diagnostics);
            const auto result =
                Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {Payoff(prepared, 1, -1.0), Payoff(prepared, 0, 2.0)}, {5, 0, 4});
            ASSERT_EQ(diagnostics.size(), 1U);
            ASSERT_EQ(diagnostics.front().phase_, "Portfolio.Weighted");
            ASSERT_FALSE(diagnostics.front().execution_.WholePath());
            ASSERT_EQ(diagnostics.front().execution_.fallback_.empty(), simulation.aadEngine_ == "AADET");
            ASSERT_DOUBLE_EQ(result.weightedValue_, 103.0);
            ASSERT_DOUBLE_EQ(result.componentMeans_[0], 307.0);
            ASSERT_DOUBLE_EQ(result.componentMeans_[1], 205.0);
            ASSERT_EQ(result.gradient_.size(), 3);
            ASSERT_DOUBLE_EQ(result.gradient_[0], -1.0);
            ASSERT_DOUBLE_EQ(result.gradient_[1], 1.0);
            ASSERT_DOUBLE_EQ(result.gradient_[2], 2.0);
            ASSERT_EQ(result.groupCounters_.size(), 1);
            ASSERT_EQ(result.groupCounters_[0].generatedScenarios_, 257);
            ASSERT_EQ(result.groupCounters_[0].evaluatorCalls_, 514);
            ASSERT_EQ(result.groupCounters_[0].suffixReversals_, 257);
            ASSERT_EQ(result.groupCounters_[0].prefixReversals_, workers);
        }
    }
}

TEST(PortfolioReplayTest, TestMultipleOriginalBatchesUseBoundedWorkersAndIndependentResults) {
    RegisterAll_::Init();
    constexpr size_t paths = 32785;
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.0));
    const Handle_<ScriptPortfolioData_> data(
        new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS 2 * SPOT() + X"), model}, {"B", Trade(7.0, "pay PAYS 3 * SPOT() + X"), model}}));
    for (const size_t workers : {1, 4}) {
        const ScopedPortfolioThreads_ threads(workers);
        const BatchPlan_ batches(paths, workers);
        ASSERT_GT(batches.BatchCount(), workers);
        for (const bool compiled : {false, true})
            for (const bool native : {true, false}) {
                MonteCarloSettings_ simulation;
                simulation.enableAad_ = native;
                simulation.compiled_ = compiled;
                const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, paths, Valuation(), simulation);
                Script::TestSupport::SubmissionCounter_ submissions;
                const Script::Detail::ScopedSimulationObserver_ observer(&submissions);
                const Vector_<size_t> inputs = native ? Vector_<size_t>{5, 0, 4} : Vector_<size_t>{};
                const auto result =
                    Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {Payoff(prepared, 1, -1.0), Payoff(prepared, 0, 2.0)}, inputs);
                ASSERT_EQ(submissions.submissions_, workers);
                ASSERT_NO_FATAL_FAILURE(AssertLinearWeightedWorker(result, native, paths, batches.BatchCount()));
                for (const size_t width : native ? Vector_<size_t>{1, 3} : Vector_<size_t>{1}) {
                    submissions.submissions_ = 0;
                    const auto rows =
                        Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {Payoff(prepared, 1, 1.0), Payoff(prepared, 0, 1.0)}, inputs, {width});
                    ASSERT_EQ(rows.componentMeans_, result.componentMeans_);
                    ASSERT_NO_FATAL_FAILURE(AssertLinearJacobian(rows, native));
                    ASSERT_NO_FATAL_FAILURE(
                        AssertJacobianWorkerCounts(rows, submissions.submissions_, native, paths, workers, batches.BatchCount(), width));
                }
            }
    }
}

TEST(PortfolioReplayTest, TestOriginalMeshesAndDistinctOwnersMatchIndependentScalarCalls) {
    RegisterAll_::Init();
    const Handle_<ModelData_> shared(new BSModelData_("same", 100.0, 0.23, 0.02, 0.01));
    const Handle_<ModelData_> distinct(new BSModelData_("same", 100.0, 0.23, 0.02, 0.01));
    const Handle_<ScriptPortfolioData_> data(new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS MAX(SPOT() - 20 * X, 0)"), shared},
                                                                           {"B", Trade(7.0, "pay PAYS 3 * SPOT() + X", Date_(2027, 6, 3)), shared},
                                                                           {"C", Trade(11.0, "pay PAYS 2 * SPOT() + X"), shared},
                                                                           {"D", Trade(13.0, "pay PAYS SPOT() * X"), distinct}}));
    const auto axes = ScriptPortfolioRiskAxes(data);
    Vector_<size_t> inputs;
    for (size_t input = 0; input < axes.InputAxis().size(); ++input)
        inputs.push_back(input);
    const Vector_<size_t> trades{3, 2, 1, 0};
    const Vector_<double> weights{0.5, 2.0, -1.0, 3.0};
    for (const size_t workers : {1, 4}) {
        const ScopedPortfolioThreads_ threads(workers);
        for (const auto& simulation : ExecutionModes({"sobol", "mrg32"}, true)) {
            const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 257, Valuation(), simulation);
            ASSERT_EQ(prepared.Groups().size(), 3);
            ASSERT_EQ(prepared.Groups()[0].tradePositions_, Vector_<size_t>({0, 2}));
            Vector_<Dal::Script::Detail::PortfolioBatchOutput_> outputs;
            for (size_t row = 0; row < trades.size(); ++row)
                outputs.push_back(Payoff(prepared, trades[row], weights[row]));
            const auto result = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, outputs, SelectedRiskInputs(inputs, simulation));
            ASSERT_NO_FATAL_FAILURE(AssertIndependentScalarRisk(data, axes, trades, weights, simulation, result));
            ASSERT_NO_FATAL_FAILURE(AssertJacobianWidths(data, axes, trades, simulation));
            ASSERT_NO_FATAL_FAILURE(AssertWeightedWork(result, workers, simulation));
            ASSERT_EQ(result.groupCounters_[0].evaluatorCalls_, 514);
            ASSERT_EQ(result.groupCounters_[1].evaluatorCalls_, 257);
            ASSERT_EQ(result.groupCounters_[2].evaluatorCalls_, 257);
        }
    }
}

TEST(PortfolioReplayTest, TestMalformedSelectionSubmitsNoTasks) {
    RegisterAll_::Init();
    const ScopedPortfolioThreads_ threads(4);
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.2));
    const Handle_<ScriptPortfolioData_> data(new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS SPOT() + X"), model}}));
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 257, Valuation(), simulation);
    const auto output = Payoff(prepared, 0, 1.0);
    auto wrongTrade = output;
    wrongTrade.tradePosition_ = std::numeric_limits<size_t>::max();
    auto wrongSlot = output;
    wrongSlot.coordinate_.slot_ = std::numeric_limits<size_t>::max();
    auto wrongId = output;
    wrongId.coordinate_.id_ = "trade:9:payoff";
    auto wrongLabel = output;
    wrongLabel.coordinate_.label_ = "changed";
    auto wrongWeight = output;
    wrongWeight.weight_ = std::numeric_limits<double>::infinity();
    Script::TestSupport::RejectSubmissions_ tasks;
    const Script::Detail::ScopedSimulationObserver_ observer(&tasks);
    for (const auto& outputs : Vector_<Vector_<Dal::Script::Detail::PortfolioBatchOutput_>>{
             {}, {output, output}, {wrongTrade}, {wrongSlot}, {wrongId}, {wrongLabel}, {wrongWeight}})
        ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, outputs, {0})), ScriptError_);
    for (const auto& inputs : Vector_<Vector_<size_t>>{{0, 0}, {5}, {std::numeric_limits<size_t>::max()}})
        ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, inputs)), ScriptError_);
    ASSERT_EQ(tasks.calls_, 0);
}

TEST(PortfolioReplayTest, TestUnselectedGroupIsSkippedAndEmptyInputsKeepNativePricing) {
    RegisterAll_::Init();
    const ScopedPortfolioThreads_ threads(4);
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.2));
    const Handle_<ModelData_> poison(new BSModelData_("", 1000.0, 0.0));
    const Handle_<ScriptPortfolioData_> data(
        new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS SPOT() + X"), model}, {"B", Trade(7.0, "pay PAYS EXP(SPOT())"), poison}}));
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    for (const bool compiled : {false, true}) {
        simulation.compiled_ = compiled;
        const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 257, Valuation(), simulation);
        const auto risk = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {Payoff(prepared, 0, 2.0)}, {0, 8});
        const auto price = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {Payoff(prepared, 0, 2.0)}, {});
        ASSERT_EQ(price.componentMeans_, risk.componentMeans_);
        ASSERT_EQ(price.weightedValue_, risk.weightedValue_);
        ASSERT_TRUE(price.gradient_.empty());
        ASSERT_EQ(price.groupCounters_.size(), 2);
        ASSERT_EQ(price.groupCounters_[0].generatedScenarios_, 257);
        ASSERT_EQ(price.groupCounters_[0].evaluatorCalls_, 257);
        ASSERT_EQ(price.groupCounters_[1].generatedScenarios_, 0);
        ASSERT_EQ(price.groupCounters_[1].evaluatorCalls_, 0);
        ASSERT_EQ(price.groupCounters_[1].prefixReversals_, 0);
    }
}

TEST(PortfolioReplayTest, TestInvalidLaterGroupWidthRejectsBeforeAnyTasks) {
    RegisterAll_::Init();
    const ScopedPortfolioThreads_ threads(4);
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.2));
    const Handle_<ScriptPortfolioData_> data(new ScriptPortfolioData_(
        "", {{"A", Trade(5.0, "pay PAYS SPOT() + X"), model}, {"B", Trade(7.0, "pay PAYS SPOT() + X", Date_(2027, 6, 3)), model}}));
    const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 257, Valuation(), DefaultRiskMonteCarloSettings());
    const Vector_<Dal::Script::Detail::PortfolioBatchOutput_> outputs{Payoff(prepared, 0, 1.0), Payoff(prepared, 1, 1.0)};
    for (const size_t width : {size_t{0}, AAD::ADJ_SIZE + 1}) {
        Script::TestSupport::RejectSubmissions_ tasks;
        const Script::Detail::ScopedSimulationObserver_ observer(&tasks);
        try {
            static_cast<void>(Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, outputs, {}, {1, width}));
            FAIL() << "invalid later width must reject before any group submits";
        } catch (const ScriptError_& error) {
            ASSERT_NE(String_(error.what()).find("field=widths"), String_::npos) << error.what();
            ASSERT_NE(String_(error.what()).find("group=1"), String_::npos) << error.what();
        }
        ASSERT_EQ(tasks.calls_, 0);
    }
}

TEST(PortfolioReplayTest, TestPartialSubmissionAndWorkerFailureDrainAndRecover) {
    RegisterAll_::Init();
    const ScopedPortfolioThreads_ threads(4);
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.2));
    const Handle_<ModelData_> poison(new BSModelData_("", 1000.0, 0.0));
    const Handle_<ScriptPortfolioData_> data(
        new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS SPOT() + X"), model}, {"B", Trade(7.0, "pay PAYS EXP(SPOT())"), poison}}));
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    for (const bool compiled : {false, true}) {
        simulation.compiled_ = compiled;
        const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 32785, Valuation(), simulation);
        const auto output = Payoff(prepared, 0, 1.0);
        const auto prior = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {0, 8});
        const auto priorRows = Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {output}, {0, 8}, {1, 0});
        {
            Script::TestSupport::RejectSubmissions_ tasks("injected portfolio submission failure");
            const Script::Detail::ScopedSimulationObserver_ observer(&tasks);
            ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {0, 8})), ScriptError_);
            ASSERT_EQ(tasks.calls_, 1);
        }
        {
            Script::TestSupport::RejectSubmissions_ tasks("injected portfolio attribution submission failure");
            const Script::Detail::ScopedSimulationObserver_ observer(&tasks);
            ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {output}, {0, 8}, {1, 0})), ScriptError_);
            ASSERT_EQ(tasks.calls_, 1);
        }
        ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output, Payoff(prepared, 1, 0.0)}, {0, 8})),
                     ScriptError_);
        ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {output, Payoff(prepared, 1, 1.0)}, {0, 8}, {1, 1})),
                     ScriptError_);
        const auto recovered = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {0, 8});
        ASSERT_EQ(recovered.weightedValue_, prior.weightedValue_);
        ASSERT_EQ(recovered.componentMeans_, prior.componentMeans_);
        ASSERT_EQ(recovered.gradient_, prior.gradient_);
        const auto recoveredRows = Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {output}, {0, 8}, {1, 0});
        ASSERT_EQ(recoveredRows.componentMeans_, priorRows.componentMeans_);
        for (int column = 0; column < 2; ++column)
            ASSERT_DOUBLE_EQ(recoveredRows.jacobian_(0, column), priorRows.jacobian_(0, column));
    }
}

TEST(PortfolioReplayTest, TestOnlyRequiredDerivativesAreValidatedAndRecoveryPreservesResults) {
    RegisterAll_::Init();
    const ScopedPortfolioThreads_ threads(1);
    const Handle_<ModelData_> model(new BSModelData_("", 709.0, 0.0));
    const Handle_<ScriptPortfolioData_> data(new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS EXP(SPOT())"), model}}));
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    for (const bool compiled : {false, true}) {
        simulation.compiled_ = compiled;
        const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 1, Valuation(), simulation);
        const auto output = Payoff(prepared, 0, 1.0);
        const auto prior = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {});
        const auto priorRows = Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {output}, {}, {1});
        ASSERT_TRUE(std::isfinite(priorRows.componentMeans_[0]));
        ASSERT_EQ(priorRows.jacobian_.Cols(), 0);
        ASSERT_TRUE(std::isfinite(prior.weightedValue_));
        ASSERT_TRUE(prior.gradient_.empty());
        try {
            static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {2}));
            FAIL() << "the required rate derivative must reject overflow";
        } catch (const ScriptError_& error) {
            ASSERT_NE(String_(error.what()).find("group=0"), String_::npos);
            ASSERT_NE(String_(error.what()).find("model:0:parameter:2"), String_::npos);
        }
        const auto recovered = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {});
        ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {output}, {2}, {1})), ScriptError_);
        const auto recoveredRows = Dal::Detail::EvaluatePortfolioJacobianReplay(prepared, {output}, {}, {1});
        ASSERT_EQ(recoveredRows.componentMeans_, priorRows.componentMeans_);
        ASSERT_EQ(recovered.weightedValue_, prior.weightedValue_);
        ASSERT_EQ(recovered.componentMeans_, prior.componentMeans_);
    }
}

TEST(PortfolioReplayTest, TestSixModelFamiliesShareOriginalPathsAndMatchEveryIndependentRisk) {
    RegisterAll_::Init();
    const auto [families, observations] = SixModelFamilies();
    for (size_t family = 0; family < families.size(); ++family) {
        SCOPED_TRACE(families[family]->Type());
        const auto expression = observations[family];
        const Handle_<ScriptPortfolioData_> data(
            new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS MAX(" + expression + " - X, 0)"), families[family]},
                                          {"B", Trade(7.0, "pay PAYS 3 * " + expression + " + X"), families[family]}}));
        const auto axes = ScriptPortfolioRiskAxes(data);
        Vector_<size_t> inputs;
        for (size_t input = 0; input < axes.InputAxis().size(); ++input)
            inputs.push_back(input);
        for (const size_t workers : {1, 4}) {
            const ScopedPortfolioThreads_ threads(workers);
            for (const auto& simulation : ExecutionModes({"sobol"}, false)) {
                const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 257, Valuation(), simulation);
                ASSERT_EQ(prepared.Groups().size(), 1);
                const auto result = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {Payoff(prepared, 1, -1.0), Payoff(prepared, 0, 2.0)},
                                                                                 SelectedRiskInputs(inputs, simulation));
                ASSERT_NO_FATAL_FAILURE(AssertIndependentScalarRisk(data, axes, {1, 0}, {-1.0, 2.0}, simulation, result));
                ASSERT_NO_FATAL_FAILURE(AssertJacobianWidths(data, axes, {1, 0}, simulation));
                ASSERT_NO_FATAL_FAILURE(AssertWeightedWork(result, workers, simulation));
                ASSERT_EQ(result.groupCounters_[0].evaluatorCalls_, 514);
            }
        }
    }
}

TEST(PortfolioReplayTest, TestSixNativeFamiliesResetBetweenOriginalBatches) {
    RegisterAll_::Init();
    constexpr size_t paths = 8193;
    const BatchPlan_ batches(paths, 1);
    ASSERT_EQ(batches.BatchCount(), 2);
    const auto [families, observations] = SixModelFamilies();
    for (size_t family = 0; family < families.size(); ++family) {
        SCOPED_TRACE(families[family]->Type());
        const Handle_<ScriptPortfolioData_> data(
            new ScriptPortfolioData_("", {{"A", Trade(5.0, "v[5] = X pay PAYS MAX(" + observations[family] + " - SUM(v), 0)"), families[family]},
                                          {"B", Trade(7.0, "alias = X pay PAYS 3 * " + observations[family] + " + alias"), families[family]}}));
        for (const bool compiled : {false, true}) {
            auto simulation = DefaultRiskMonteCarloSettings();
            simulation.compiled_ = compiled;
            const auto portfolio = Dal::Script::Detail::PrepareScriptPortfolio(data, paths, Valuation(), simulation);
            const Vector_<Dal::Script::Detail::PortfolioBatchOutput_> outputs{Payoff(portfolio, 1, -1.0), Payoff(portfolio, 0, 2.0)};
            Vector_<Dal::Script::Detail::PortfolioWeightedBatchResult_> weighted;
            for (size_t batch = 0; batch < batches.BatchCount(); ++batch)
                weighted.emplace_back(outputs.size());
            Dal::Script::Detail::EvaluatePortfolioWeightedWorker(portfolio, 0, batches, 0, 1, outputs, &weighted);
            for (size_t batch = 0; batch < batches.BatchCount(); ++batch) {
                const auto fresh = Dal::Script::Detail::EvaluatePortfolioWeightedBatch(portfolio, 0, batches.BatchAt(batch), outputs);
                ASSERT_NO_FATAL_FAILURE(AssertFreshBatch(weighted[batch], fresh, batches.BatchAt(batch).pathCount_));
            }
            for (const size_t width : {2, 3}) {
                SCOPED_TRACE(width);
                Vector_<Dal::Script::Detail::PortfolioJacobianBatchResult_> rows;
                for (size_t batch = 0; batch < batches.BatchCount(); ++batch)
                    rows.emplace_back(outputs.size());
                Dal::Script::Detail::EvaluatePortfolioJacobianWorker(portfolio, 0, batches, 0, 1, outputs, width, &rows);
                for (size_t batch = 0; batch < batches.BatchCount(); ++batch) {
                    const auto fresh = Dal::Script::Detail::EvaluatePortfolioJacobianBatch(portfolio, 0, batches.BatchAt(batch), outputs, width);
                    ASSERT_NO_FATAL_FAILURE(AssertFreshBatch(rows[batch], fresh, batches.BatchAt(batch).pathCount_));
                }
            }
        }
    }
}

TEST(PortfolioReplayTest, TestFiniteAggregateBudgetsRetainRiskAndReportActualPeaks) {
    RegisterAll_::Init();
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.2));
    const Handle_<ScriptPortfolioData_> data(
        new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS SPOT() + X"), model}, {"B", Trade(7.0, "pay PAYS 3 * SPOT() + X"), model}}));
    for (const size_t workers : {1, 4}) {
        const ScopedPortfolioThreads_ threads(workers);
        for (const bool compiled : {false, true}) {
            MonteCarloSettings_ simulation;
            simulation.enableAad_ = true;
            simulation.compiled_ = compiled;
            const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 32785, Valuation(), simulation);
            const Vector_<Dal::Script::Detail::PortfolioBatchOutput_> outputs{Payoff(prepared, 1, -1.0), Payoff(prepared, 0, 2.0)};
            const auto prior = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, outputs, {5, 0, 4});
            ASSERT_GT(prior.peakScratchBytes_, 0);
            ASSERT_GT(prior.peakTapeBytes_, 0);
            Dal::Script::Detail::PortfolioCapacityLimits_ limits;
            limits.scratchBudgetBytes_ = workers * 4 * 1024 * 1024;
            limits.tapeBudgetBytes_ = workers * 16 * 1024 * 1024;
            const auto bounded = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, outputs, {5, 0, 4}, limits);
            ASSERT_EQ(bounded.componentMeans_, prior.componentMeans_);
            ASSERT_EQ(bounded.weightedValue_, prior.weightedValue_);
            ASSERT_EQ(bounded.gradient_, prior.gradient_);
            ASSERT_LE(bounded.peakScratchBytes_, *limits.scratchBudgetBytes_);
            ASSERT_LE(bounded.peakTapeBytes_, *limits.tapeBudgetBytes_);
        }
    }
}

TEST(PortfolioReplayTest, TestBudgetRejectionAndPrivateEvaluatorExhaustionDrainAndRecover) {
    RegisterAll_::Init();
    const ScopedPortfolioThreads_ threads(1);
    const Handle_<ModelData_> model(new BSModelData_("", 100.0, 0.2));
    const Handle_<ScriptPortfolioData_> data(new ScriptPortfolioData_("", {{"A", Trade(5.0, "pay PAYS SPOT() + X"), model}}));
    const Handle_<ScriptPortfolioData_> large(new ScriptPortfolioData_(
        "", {{"A", Trade(5.0, "v[4095] = X pay PAYS SPOT() + SUM(v)"), model}, {"B", Trade(7.0, "v[4095] = X pay PAYS SPOT() + SUM(v)"), model}}));
    for (const bool compiled : {false, true}) {
        MonteCarloSettings_ simulation;
        simulation.enableAad_ = true;
        simulation.compiled_ = compiled;
        const auto prepared = Dal::Script::Detail::PrepareScriptPortfolio(data, 257, Valuation(), simulation);
        const auto big = Dal::Script::Detail::PrepareScriptPortfolio(large, 257, Valuation(), simulation);
        const auto output = Payoff(prepared, 0, 1.0);
        const auto prior = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {0, 4});
        Dal::Script::Detail::PortfolioCapacityLimits_ limits;
        {
            Script::TestSupport::RejectSubmissions_ tasks;
            const Script::Detail::ScopedSimulationObserver_ observer(&tasks);
            limits.scratchBudgetBytes_ = 0;
            ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {0, 4}, limits)), Exception_);
            limits.scratchBudgetBytes_.reset();
            limits.tapeBudgetBytes_ = 0;
            ASSERT_THROW(static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {0, 4}, limits)), Exception_);
            ASSERT_EQ(tasks.calls_, 0);
        }
        limits.tapeBudgetBytes_.reset();
        limits.scratchBudgetBytes_ = prior.peakScratchBytes_ + 32768;
        try {
            static_cast<void>(Dal::Detail::EvaluatePortfolioWeightedReplay(big, {Payoff(big, 0, 1.0), Payoff(big, 1, 1.0)}, {0}, limits));
            FAIL() << "private vector evaluator capacities must be admitted";
        } catch (const Exception_& error) {
            ASSERT_NE(String_(error.what()).find("Scratch buffer capacity budget exceeded"), String_::npos);
            ASSERT_NE(String_(error.what()).find("group=0"), String_::npos);
        }
        const auto recovered = Dal::Detail::EvaluatePortfolioWeightedReplay(prepared, {output}, {0, 4});
        ASSERT_EQ(recovered.weightedValue_, prior.weightedValue_);
        ASSERT_EQ(recovered.gradient_, prior.gradient_);
    }
}
