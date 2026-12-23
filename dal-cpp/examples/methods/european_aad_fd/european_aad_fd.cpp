#include <algorithm>
#include <array>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/platform/initall.hpp>
#include <dal/platform/platform.hpp>

#include "../../../test-support/europeanaadfd.hpp"
#include "../../exampletable.hpp"

using namespace Dal;
using namespace Dal::AAD;

namespace {
    struct Result_ {
        std::array<double, 2> prices_;
        Matrix_<> risks_;
        double forwardError_, transposeError_;
        size_t steps_;
    };

    Result_ Calculate() {
        Clear(*Tape());
        auto mode = SetNumResultsForAAD(true, 2);
        RecordingScope_ scope;
        std::array<Number_, 3> parameters;
        const std::array<double, 3> values = {0.05, 0.20, 110.0};
        for (size_t coordinate = 0; coordinate < parameters.size(); ++coordinate)
            scope.RegisterInput(parameters[coordinate], values[coordinate]);
        scope.StartRecording();
        auto recording = Example::RecordEuropeanOptions(&scope, {61, 120}, parameters);
        scope.FinishRecording();
        scope.ClearAdjoints();
        for (size_t layer = 0; layer < 2; ++layer)
            NativeOperations_::SetSeed(recording.prices_[layer], 1.0, layer);
        const auto reports = ReverseWithSolveAccuracy(&scope);
        Result_ result{{Value(recording.prices_[0]), Value(recording.prices_[1])},
                       Matrix_<>(2, 3),
                       recording.largestForwardError_,
                       0.0,
                       reports.Entries().size()};
        for (int layer = 0; layer < 2; ++layer)
            for (int coordinate = 0; coordinate < 3; ++coordinate)
                result.risks_(layer, coordinate) = NativeOperations_::ReadAdjoint(parameters[coordinate], layer);
        for (const auto& event : recording.events_)
            for (double error : reports.Report(event).transposeBackwardErrors_)
                result.transposeError_ = std::max(result.transposeError_, error);
        scope.Close();
        Clear(*Tape());
        return result;
    }

    void Print(const Result_& result, double elapsedMs, const SweepStatistics_& delta) {
        std::cout << "\nS=100, K=110, r=0.05, q=0.02, sigma=0.20, T=1\n"
                  << "61 space nodes, 120 ordinary time steps, four implicit half steps\n";
        Examples::Table_ table("Fixed-grid European option prices and native AAD risks",
                               {Examples::LeftCol("Option", 10), Examples::RightCol("Price", 14), Examples::RightCol("dPrice/dr", 14),
                                Examples::RightCol("dPrice/dSigma", 14), Examples::RightCol("dPrice/dK", 14)});
        const std::array<const char*, 2> names = {"Call", "Put"};
        for (int layer = 0; layer < 2; ++layer) {
            table.AddRow({names[layer], ExampleFloat(result.prices_[layer], 6), ExampleFloat(result.risks_(layer, 0), 6),
                          ExampleFloat(result.risks_(layer, 1), 6), ExampleFloat(result.risks_(layer, 2), 6)});
        }
        table.Print(std::cout, true);

        Examples::Table_ diag("Linear-solve accuracy diagnostics",
                              {Examples::LeftCol("Diagnostic", 34), Examples::RightCol("Value", 18)});
        diag.AddRow({"Checked steps", std::to_string(result.steps_)});
        diag.AddRow({"Largest physical forward error", Examples::FmtSci(result.forwardError_, 3)});
        diag.AddRow({"Largest physical transpose error", Examples::FmtSci(result.transposeError_, 3)});
        diag.Print();

        Examples::PrintPerformanceTable({{"Fixed-grid PDE AAD (2 payoffs)", CurrentEngine().c_str(), "61x120 grid", elapsedMs,
                                          "median of 3; sweeps jit=" + std::to_string(delta.jit_) + " aadet=" + std::to_string(delta.aadet_)}});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    try {
        const auto before = SweepStatistics();
        Result_ result;
        const double ms = Examples::MeasureMedianMs([&] { result = Calculate(); }, 1, 3);
        const auto after = SweepStatistics();
        const SweepStatistics_ delta{after.jit_ - before.jit_, after.aadet_ - before.aadet_, after.codeBytes_ - before.codeBytes_,
                                     after.compileSeconds_ - before.compileSeconds_};
        Print(result, ms, delta);
        return 0;
    } catch (const std::exception& error) {
        Clear(*Tape());
        std::cerr << "European AAD example: " << error.what() << '\n';
        return 1;
    }
}
