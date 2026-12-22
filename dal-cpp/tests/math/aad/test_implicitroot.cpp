#include <gtest/gtest.h>

#include <cmath>
#include <future>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/implicitroot.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/operators.hpp>
#include <dal/platform/platform.hpp>

namespace {
    class RecordedQuadraticEquation_ final : public Dal::ImplicitRootEquation_ {
    public:
        [[nodiscard]] Dal::ImplicitRootEvaluation_ Evaluate(const Dal::Vector_<>& theta, const Dal::Vector_<>& inputs) const override {
            return {Dal::Vector_<>{theta[0] * theta[0] - inputs[0]}, Dal::SquareMatrix_<>(1, 2.0 * theta[0]), Dal::Matrix_<>(1, 1, -1.0)};
        }
    };

    template <class T_> Dal::Vector_<T_> CurveCalibrationResiduals(const Dal::Vector_<T_>& theta, const Dal::Vector_<T_>& quotes) {
        const size_t n = theta.size();
        Dal::Vector_<T_> res(n);
        T_ cumLogDf(0.0), annuity(0.0);
        for (size_t i = 0; i < n; ++i) {
            cumLogDf = cumLogDf - theta[i] * 0.5;
            const T_ df = Dal::exp(cumLogDf);
            annuity = annuity + df * 0.5;
            res[i] = (T_(1.0) - df) / annuity - quotes[i];
        }
        return res;
    }

    void CheckEvaluationNear(const Dal::ImplicitRootEvaluation_& actual, const Dal::ImplicitRootEvaluation_& ref, double tol) {
        ASSERT_EQ(actual.residuals_.size(), ref.residuals_.size());
        for (size_t i = 0; i < ref.residuals_.size(); ++i)
            ASSERT_NEAR(actual.residuals_[i], ref.residuals_[i], tol) << i;
        ASSERT_EQ(actual.parameterJacobian_.Rows(), ref.parameterJacobian_.Rows());
        for (int r = 0; r < ref.parameterJacobian_.Rows(); ++r)
            for (int c = 0; c < ref.parameterJacobian_.Cols(); ++c)
                ASSERT_NEAR(actual.parameterJacobian_(r, c), ref.parameterJacobian_(r, c), tol) << r << "/" << c;
        ASSERT_EQ(actual.inputJacobian_.Rows(), ref.inputJacobian_.Rows());
        ASSERT_EQ(actual.inputJacobian_.Cols(), ref.inputJacobian_.Cols());
        for (int r = 0; r < ref.inputJacobian_.Rows(); ++r)
            for (int c = 0; c < ref.inputJacobian_.Cols(); ++c)
                ASSERT_NEAR(actual.inputJacobian_(r, c), ref.inputJacobian_(r, c), tol) << r << "/" << c;
    }
} // namespace

TEST(AADLinearSolveTest, TestRecordedImplicitRootCompositionAndOwningDiagnostics) {
    using namespace Dal;
    using namespace Dal::AAD;
    Clear(*Tape());
    auto mode = SetNumResultsForAAD(false, 1);
    const RecordedQuadraticEquation_ equation;
    RecordingScope_ scope;
    Number_ input;
    scope.RegisterInput(input, 4.0);
    scope.StartRecording();
    const auto root =
        ImplicitRootWithAccuracy(&scope, equation, Vector_<>{2.0}, Vector_<Number_>{input}, ImplicitRootAccuracyPolicy_{Vector_<>{0.0}, 0.0});
    Number_ objective = 3.0 * root.parameters_[0] + input;
    scope.FinishRecording();
    scope.ClearAdjoints();
    NativeOperations_::SetSeed(objective, 1.0);
    const auto reports = ReverseWithSolveAccuracy(&scope);
    ASSERT_DOUBLE_EQ(Value(root.parameters_[0]), 2.0);
    ASSERT_DOUBLE_EQ(NativeOperations_::ReadAdjoint(input), 1.75);
    ASSERT_EQ(reports.Report(root.event_).transposeBackwardErrors_.Rows(), 1);
    ASSERT_EQ(reports.Report(root.event_).transposeBackwardErrors_.Cols(), 1);
    ASSERT_DOUBLE_EQ(reports.Report(root.event_).transposeBackwardErrors_(0, 0), 0.0);
    scope.Close();
    ASSERT_DOUBLE_EQ(root.diagnostics_.residuals_[0], 0.0);
    ASSERT_DOUBLE_EQ(root.diagnostics_.policy_.residualAbsoluteLimits_[0], 0.0);
    ASSERT_DOUBLE_EQ(root.diagnostics_.reciprocalConditionInfinity_, 1.0);
    ASSERT_EQ(reports.Entries().size(), 1);
    Clear(*Tape());
}

TEST(AADLinearSolveTest, TestCompiledImplicitRootBatchedJacobianMatchesAadetAndCaches) {
    using namespace Dal;
    using namespace Dal::AAD;
    for (const size_t n : {size_t{1}, size_t{4}, size_t{5}, size_t{10}}) {
        SCOPED_TRACE(n);
        Vector_<> theta(n), quotes(n, 0.0);
        for (size_t i = 0; i < n; ++i)
            theta[i] = 0.025 + 0.0015 * static_cast<double>(i);
        quotes = CurveCalibrationResiduals(theta, Vector_<>(n, 0.0));
        const auto eq1 = MakeCompiledImplicitRootEquation(
            theta, quotes, [](const auto& t, const auto& q) { return CurveCalibrationResiduals(t, q); });
        const auto eq2 = MakeCompiledImplicitRootEquation(
            theta, quotes, [](const auto& t, const auto& q) { return CurveCalibrationResiduals(t, q); });
        ASSERT_EQ(eq1.Compiled(), Jit::Available());
        if (Jit::Available()) {
            ASSERT_GT(eq1.CodeBytes(), 0U);
            ASSERT_TRUE(eq2.CacheHit());
        }
        Vector_<> bumped = theta;
        bumped[0] += 0.002;
        const ImplicitRootEvaluation_ ref = [&] {
            const EngineScope_ aadet("AADET");
            return eq1.Evaluate(bumped, quotes);
        }();
        const ImplicitRootEvaluation_ jit = [&] {
            const EngineScope_ modeJit("JIT");
            return eq1.Evaluate(bumped, quotes);
        }();
        ASSERT_NO_FATAL_FAILURE(CheckEvaluationNear(jit, ref, 1e-12));
    }
}

TEST(AADLinearSolveTest, TestCompiledImplicitRootComposesWithImplicitRootWithAccuracyInJitAndAadet) {
    using namespace Dal;
    using namespace Dal::AAD;
    const size_t n = 6;
    Vector_<> theta(n), quotes(n, 0.0);
    for (size_t i = 0; i < n; ++i)
        theta[i] = 0.03 + 0.001 * static_cast<double>(i);
    quotes = CurveCalibrationResiduals(theta, Vector_<>(n, 0.0));
    const auto eq = MakeCompiledImplicitRootEquation(
        theta, quotes, [](const auto& t, const auto& q) { return CurveCalibrationResiduals(t, q); });

    const auto runPullback = [&](const char* engine) {
        const EngineScope_ scopeEng(engine);
        Clear(*Tape());
        auto mode = SetNumResultsForAAD(false, 1);
        RecordingScope_ scope;
        Vector_<Number_> activeQuotes(n);
        for (size_t i = 0; i < n; ++i)
            scope.RegisterInput(activeQuotes[i], quotes[i]);
        scope.StartRecording();
        const auto root = ImplicitRootWithAccuracy(&scope, eq, theta, activeQuotes, ImplicitRootAccuracyPolicy_{Vector_<>(n, 1e-12), 1e-12});
        Number_ objective(0.0);
        for (size_t i = 0; i < n; ++i)
            objective = objective + (static_cast<double>(i + 1) * 0.5) * root.parameters_[i];
        scope.FinishRecording();
        scope.ClearAdjoints();
        NativeOperations_::SetSeed(objective, 1.0);
        const auto reports = ReverseWithSolveAccuracy(&scope);
        EXPECT_EQ(reports.Entries().size(), 1U);
        Vector_<> grads(n);
        for (size_t i = 0; i < n; ++i)
            grads[i] = NativeOperations_::ReadAdjoint(activeQuotes[i]);
        scope.Close();
        Clear(*Tape());
        return grads;
    };

    const auto gradAadet = runPullback("AADET");
    const auto gradJit = runPullback("JIT");
    for (size_t i = 0; i < n; ++i) {
        ASSERT_TRUE(std::isfinite(gradJit[i]));
        ASSERT_NEAR(gradJit[i], gradAadet[i], 1e-12) << i;
    }
    // Verify lock-free concurrent const Evaluate().
    std::vector<std::future<ImplicitRootEvaluation_>> futures;
    for (int t = 0; t < 4; ++t) {
        futures.push_back(std::async(std::launch::async, [&, t] {
            Vector_<> localTheta = theta;
            localTheta[0] += 1e-4 * static_cast<double>(t + 1);
            return eq.Evaluate(localTheta, quotes);
        }));
    }
    for (int t = 0; t < 4; ++t) {
        Vector_<> localTheta = theta;
        localTheta[0] += 1e-4 * static_cast<double>(t + 1);
        const auto expected = [&] {
            const EngineScope_ aadet("AADET");
            return eq.Evaluate(localTheta, quotes);
        }();
        ASSERT_NO_FATAL_FAILURE(CheckEvaluationNear(futures[t].get(), expected, 1e-12));
    }
}

TEST(AADLinearSolveTest, TestCompiledImplicitRootHandlesZeroInputsAndFallback) {
    using namespace Dal;
    using namespace Dal::AAD;
    const auto eq = MakeCompiledImplicitRootEquation(
        Vector_<>{2.0, 3.0}, Vector_<>{}, [](const auto& t, const auto&) {
            using Num = std::decay_t<decltype(t[0])>;
            return Vector_<Num>{t[0] * t[0] - 4.0, t[0] + t[1] * t[1] - 11.0};
        });
    const auto ev = eq.Evaluate(Vector_<>{2.0, 3.0}, Vector_<>{});
    ASSERT_EQ(ev.residuals_.size(), 2U);
    ASSERT_NEAR(ev.residuals_[0], 0.0, 1e-14);
    ASSERT_NEAR(ev.residuals_[1], 0.0, 1e-14);
    ASSERT_DOUBLE_EQ(ev.parameterJacobian_(0, 0), 4.0);
    ASSERT_DOUBLE_EQ(ev.parameterJacobian_(0, 1), 0.0);
    ASSERT_DOUBLE_EQ(ev.parameterJacobian_(1, 0), 1.0);
    ASSERT_DOUBLE_EQ(ev.parameterJacobian_(1, 1), 6.0);
    ASSERT_EQ(ev.inputJacobian_.Rows(), 2);
    ASSERT_EQ(ev.inputJacobian_.Cols(), 0);
}
