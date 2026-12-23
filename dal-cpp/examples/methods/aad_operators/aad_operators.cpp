#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/forwardoverreverse.hpp>
#include <dal/math/aad/implicitroot.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/structuraljacobiannative.hpp>
#include <dal/platform/initall.hpp>

#include "../../aadreport.hpp"
#include "../../exampletable.hpp"

using namespace Dal;
using Examples::Compare;

namespace {
    void RecordedSolve(std::vector<Examples::PerfRow_>* perf) {
        double adjoint = 0.0;
        double backwardError = 0.0;
        const double ms = Examples::MeasureMedianMs(
            [&] {
                AAD::RecordingScope_ recording;
                AAD::Number_ input;
                recording.RegisterInput(input, 3.0);
                recording.StartRecording();
                const SquareMatrix_<> matrix(1, 2.0);
                Matrix_<AAD::Number_> rhs(1, 1);
                rhs(0, 0) = input;
                const auto solved = AAD::LinearSolveWithAccuracy(&recording, matrix, rhs, LinearSolveAccuracyPolicy_{1e-12, 1e-12});
                AAD::Number_ objective = solved.solution_(0, 0) * solved.solution_(0, 0);
                recording.FinishRecording();
                recording.ClearAdjoints();
                AAD::NativeOperations_::SetSeed(objective, 1.0);
                const auto reports = AAD::ReverseWithSolveAccuracy(&recording);
                adjoint = AAD::NativeOperations_::ReadAdjoint(input);
                backwardError = reports.Report(solved.event_).transposeBackwardErrors_(0, 0);
                recording.Close();
            },
            1, 5);
        Compare("Solve: d(input/2)^2 / dinput", adjoint, 1.5);
        Compare("Solve: transpose backward error", backwardError, 0.0);
        perf->push_back({"Recorded linear solve", AAD::CurrentEngine().c_str(), "1x1 system", ms, "median of 5"});
    }

    template <class T_> Vector_<T_> CoupledRootResiduals(const Vector_<T_>& theta, const Vector_<T_>& inputs) {
        using std::exp;
        const size_t n = theta.size();
        Vector_<T_> res(n);
        for (size_t i = 0; i < n; ++i) {
            T_ term = theta[i] * theta[i] + 0.1 * exp(theta[i] - 1.0) - inputs[i];
            if (i > 0)
                term = term + 0.05 * (theta[i] - theta[i - 1]);
            res[i] = term;
        }
        return res;
    }

    void ImplicitRoot(std::vector<Examples::PerfRow_>* perf) {
        const auto compiledSquareRoot = AAD::MakeCompiledImplicitRootEquation(
            {2.0}, {4.0}, [](const auto& theta, const auto& inputs) {
                using T_ = std::decay_t<decltype(theta[0])>;
                return Vector_<T_>{theta[0] * theta[0] - inputs[0]};
            });
        double adjoint = 0.0;
        double residual = 0.0;
        const double singleMs = Examples::MeasureMedianMs(
            [&] {
                AAD::RecordingScope_ recording;
                AAD::Number_ input;
                recording.RegisterInput(input, 4.0);
                recording.StartRecording();
                const auto root = AAD::ImplicitRootWithAccuracy(&recording, compiledSquareRoot, {2.0}, {input}, {{1e-12}, 1e-12});
                AAD::Number_ objective = 3.0 * root.parameters_[0] + input;
                recording.FinishRecording();
                recording.ClearAdjoints();
                AAD::NativeOperations_::SetSeed(objective, 1.0);
                recording.Reverse();
                adjoint = AAD::NativeOperations_::ReadAdjoint(input);
                residual = root.diagnostics_.residuals_[0];
                recording.Close();
            },
            1, 5);
        Compare("Root: d(3*sqrt(x)+x) / dx", adjoint, 1.75);
        Compare("Root: retained equation residual", residual, 0.0);
        perf->push_back({"Compiled implicit root (1D)", compiledSquareRoot.Compiled() ? "JIT" : AAD::CurrentEngine().c_str(), "1x1 eq",
                         singleMs, compiledSquareRoot.Compiled() ? std::to_string(compiledSquareRoot.CodeBytes()) + " B" : "fallback"});

        constexpr size_t DIM = 16;
        Vector_<> theta(DIM, 1.0);
        Vector_<> inputs(DIM);
        for (size_t i = 0; i < DIM; ++i)
            inputs[i] = 1.0 + 0.1 + 0.02 * static_cast<double>(i);
        const auto coupled = AAD::MakeCompiledImplicitRootEquation(
            theta, inputs, [](const auto& p, const auto& x) { return CoupledRootResiduals(p, x); });
        const auto evalCoupled = [&] {
            double acc = 0.0;
            for (int r = 0; r < 200; ++r) {
                const auto ev = coupled.Evaluate(theta, inputs);
                acc += ev.parameterJacobian_(0, 0) + ev.inputJacobian_(0, 0);
            }
            return acc;
        };
        double aadetMs = 0.0;
        double jitMs = 0.0;
        double checksumA = 0.0;
        double checksumJ = 0.0;
        {
            const AAD::EngineScope_ scope("AADET");
            aadetMs = Examples::MeasureMedianMs([&] { checksumA = evalCoupled(); }, 1, 3);
        }
        if (AAD::CurrentEngine() == "JIT" && coupled.Compiled()) {
            const AAD::EngineScope_ scope("JIT");
            jitMs = Examples::MeasureMedianMs([&] { checksumJ = evalCoupled(); }, 1, 3);
            REQUIRE(std::abs(checksumA - checksumJ) < 1e-10, "Compiled implicit root Jacobian disagrees with AADET");
            perf->push_back({"Implicit root 16x16 (AADET)", "AADET", "200 Jacobian evals", aadetMs, "scalar fallback"});
            perf->push_back({"Implicit root 16x16 (JIT)", "JIT", "200 Jacobian evals", jitMs,
                             std::to_string(coupled.CodeBytes()) + " B; " + Examples::FmtSpeedup(aadetMs / jitMs) + " vs AADET"});
        } else {
            perf->push_back({"Implicit root 16x16", AAD::CurrentEngine().c_str(), "200 Jacobian evals", aadetMs, "median of 3"});
        }
    }

    void StructuralJacobian(std::vector<Examples::PerfRow_>* perf) {
        const auto plan = AAD::PlanStructuralJacobian(4, {{0, 1}, {2}, {1, 3}}, {160});
        const auto mode = AAD::SetNumResultsForAAD(true, 2);
        Matrix_<> jacobian;
        const double ms = Examples::MeasureMedianMs(
            [&] {
                AAD::RecordingScope_ recording;
                Vector_<AAD::Number_> inputs(4);
                for (size_t column = 0; column < inputs.size(); ++column)
                    recording.RegisterInput(inputs[column], static_cast<double>(column + 1));
                recording.StartRecording();
                const auto bindings = AAD::BindStructuralJacobianInputs(&recording, inputs);
                const Vector_<AAD::Number_> outputs{2.0 * inputs[0] + 3.0 * inputs[1], 4.0 * inputs[2], 5.0 * inputs[1] + 6.0 * inputs[3]};
                recording.FinishRecording();
                jacobian = AAD::ExecuteStructuralJacobian(&recording, bindings, plan, inputs, outputs);
                recording.Close();
            },
            1, 5);
        const double expected[3][4] = {{2, 3, 0, 0}, {0, 0, 4, 0}, {0, 5, 0, 6}};
        double error = 0.0;
        for (int row = 0; row < jacobian.Rows(); ++row)
            for (int column = 0; column < jacobian.Cols(); ++column)
                error = std::max(error, std::abs(jacobian(row, column) - expected[row][column]));
        Compare("Sparse: full Jacobian max error", error, 0.0);
        Compare("Sparse: compressed directions", double(plan.ColorCount()), 2.0);
        perf->push_back({"Structural Jacobian", AAD::CurrentEngine().c_str(), "3x4 (2 colors)", ms, "median of 5"});
    }

    template <class N_> N_ Quadratic(const Vector_<N_>& x) { return 3.0 * x[0] * x[0] + 2.0 * x[0] * x[1] + 5.0 * x[1] * x[1]; }

    void DirectionalCurvature(std::vector<Examples::PerfRow_>* perf) {
        Matrix_<> directions(1, 2);
        directions(0, 0) = 1.0;
        directions(0, 1) = -0.5;
        AAD::ForwardOverReverseRequest_ smooth;
        smooth.directions_ = directions;
        const auto [mixed, ms] = Examples::TimedMedian(
            [&] {
                return AAD::EvaluateForwardOverReverse(
                    [](AAD::RecordingScope_*, const Vector_<AAD::ForwardOverReverseNumber_>& x) { return Quadratic(x); }, {2.0, -1.0}, smooth);
            },
            1, 5);
        Compare("Smooth HVP: x", mixed.HessianProducts()(0, 0), 5.0);
        Compare("Smooth HVP: y", mixed.HessianProducts()(0, 1), -3.0);
        perf->push_back({"Forward-over-reverse HVP", AAD::CurrentEngine().c_str(), "1 dir, 2 inputs", ms, "median of 5"});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    AAD::Clear(*AAD::Tape());
    const auto mode = AAD::SetNumResultsForAAD(false, 1);
    std::vector<Examples::PerfRow_> perf;
    Examples::PrintReferenceHeader("Native AAD operators: independent analytic references (raw units)");
    RecordedSolve(&perf);
    ImplicitRoot(&perf);
    StructuralJacobian(&perf);
    DirectionalCurvature(&perf);
    Examples::PrintReferenceFooter();
    Examples::PrintPerformanceTable(perf);
    AAD::Clear(*AAD::Tape());
    return 0;
}
