// Curve-calibration Jacobian micro-benchmark.
//
// Legacy cases isolate a ZeroAdjoints/seed/propagate/harvest reference. Additional cases call
// HarvestCurveJacobian directly, including native consumed-adjoint behavior.
//
// The Jacobian is lower-triangular by maturity: each residual touches only a leading window of
// parameters, so columns at or beyond that window are structural zeros. The "dense harvest" case
// reads all N adjoints per row; the "row-width harvest" case reads only the leading RowWidth(j)
// adjoints and leaves the trailing zeros at their 0.0 fill. This remains a synthetic comparison:
// curve calibration uses full-width harvesting because payment lags and date adjustments make a
// nominal-maturity prefix unsafe.
//
// N = 24 (curve free nodes), M = 23 (calibration instruments).

#include <optional>
#include <vector>

#include <dal/benchmarks/aad.hpp>
#include <dal/benchmarks/bench.hpp>
#include <dal/curve/aadjacobian.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/structuraljacobiannative.hpp>
#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/platform/platform.hpp>

using namespace Dal;
using namespace Dal::AAD;

namespace {
    constexpr int kN = 24; // parameters (free log-DF nodes)
    constexpr int kM = 23; // residuals (instruments)

    // A non-trivial residual function: weighted sum of params over a small contiguous window.
    // Each residual touches a leading window of parameters so the Jacobian has the lower-triangular
    // structure real curve-instrument exposures do.
    Number_ Residual(const std::vector<Number_>& params, int rowIdx) {
        const int start = std::max(0, rowIdx - 1);
        const int end = std::min(kN, rowIdx + 3);
        Number_ acc(0.0);
        const double weight = 0.01 + 0.001 * static_cast<double>(rowIdx);
        for (int i = start; i < end; ++i)
            acc += Number_(weight) * params[static_cast<size_t>(i)];
        return acc;
    }

    // Row width = the last parameter this synthetic residual touches + 1. The benchmark can prove
    // this prefix from Residual() itself; production curve residuals do not make that assumption.
    int RowWidth(int rowIdx) { return std::min(kN, rowIdx + 3); }

    void VerifyJacobian(const Matrix_<>& jacobian, int parameters, int rows) {
        for (int row = 0; row < rows; ++row) {
            const int first = std::max(0, row - 1);
            const int end = std::min(parameters, row + 3);
            for (int column = 0; column < parameters; ++column) {
                const double expected = column >= first && column < end ? 0.01 + 0.001 * row : 0.0;
                Bench::VerifyAadResult(jacobian(row, column), expected);
            }
        }
    }

    struct ProductionGraph_ {
        Vector_<Number_> inputs_;
        Vector_<Number_> outputs_;
        Vector_<int> widths_;
    };

    void RecordRows(int parameters, int rows, ProductionGraph_* graph) {
        graph->outputs_.Resize(static_cast<size_t>(rows));
        graph->widths_.Resize(static_cast<size_t>(rows));
        for (int row = 0; row < rows; ++row) {
            Number_ residual(0.0);
            const double weight = 0.01 + 0.001 * row;
            const int end = std::min(parameters, row + 3);
            for (int i = std::max(0, row - 1); i < end; ++i)
                residual += weight * graph->inputs_[i];
            graph->outputs_[row] = residual;
            graph->widths_[row] = end;
        }
    }

    ProductionGraph_ RecordProductionGraph(int parameters, int rows) {
        Clear(*Tape());
        ProductionGraph_ graph;
        graph.inputs_.Resize(static_cast<size_t>(parameters));
        for (int i = 0; i < parameters; ++i)
            RegisterIndependent(graph.inputs_[i], -0.001 * i);
        NewRecording(*Tape());
        RecordRows(parameters, rows, &graph);
        return graph;
    }

    void RunProductionCase(int parameters, int rows, int repeats, bool diagnostics) {
        auto graph = RecordProductionGraph(parameters, rows);
        if (diagnostics)
            Bench::PrintTapeStatistics("HarvestCurveJacobian", *Tape(), static_cast<size_t>(parameters), static_cast<size_t>(rows));
        const std::string size = " (" + std::to_string(rows) + " outputs x " + std::to_string(parameters) + " parameters)";
        const Vector_<int> fullWidths;
        const int innerLoops = parameters <= 24 ? 100 : 20;
        Matrix_<> result;
        for (bool prefix : {false, true}) {
            const std::string name = "HarvestCurveJacobian " + std::string(prefix ? "proven prefix" : "dense") + size;
            const auto& widths = prefix ? graph.widths_ : fullWidths;
            Bench::Print(Bench::Run(
                name,
                [&]() {
                    result = HarvestCurveJacobian(*Tape(), graph.inputs_, graph.outputs_, widths);
                    Bench::DoNotOptimize(&result);
                },
                3, repeats, innerLoops));
            VerifyJacobian(result, parameters, rows);
        }
        Clear(*Tape());
    }

    StructuralJacobianPlan_ MakePlan(int parameters, int rows) {
        Vector_<Vector_<size_t>> supports(rows);
        for (int row = 0; row < rows; ++row)
            for (int col = std::max(0, row - 1); col < std::min(parameters, row + 3); ++col)
                supports[row].push_back(static_cast<size_t>(col));
        auto plan = PlanStructuralJacobian(parameters, supports);
        REQUIRE(plan.ColorCount() == 4, "Expected four colors for the synthetic residuals");
        return plan;
    }

    template <class F_> void WithGraph(int parameters, int rows, bool colored, const F_& evaluate) {
        RecordingScope_ recording;
        ProductionGraph_ graph;
        graph.inputs_.Resize(parameters);
        for (int col = 0; col < parameters; ++col)
            recording.RegisterInput(graph.inputs_[col], -0.001 * col);
        recording.StartRecording();
        std::optional<NativeStructuralInputs_> binding;
        std::optional<StructuralJacobianPlan_> plan;
        if (colored) {
            binding.emplace(BindStructuralJacobianInputs(&recording, graph.inputs_));
            plan.emplace(MakePlan(parameters, rows));
        }
        RecordRows(parameters, rows, &graph);
        recording.FinishRecording();
        evaluate([&] {
            if (colored)
                return ExecuteStructuralJacobian(&recording, *binding, *plan, graph.inputs_, graph.outputs_);
            return HarvestCurveJacobian(*Tape(), graph.inputs_, graph.outputs_, {});
        });
    }

    void RunStructuralCases(int parameters, int rows, int repeats) {
        for (size_t width : {1U, 4U, 8U, 16U}) {
            auto mode = SetNumResultsForAAD(width > 1, width);
            for (bool colored : {false, true}) {
                if (colored && width > 4)
                    continue;
                const auto name = std::string(colored ? "Colored" : "Dense") + " " + std::to_string(rows) + "x" + std::to_string(parameters)
                                + " width " + std::to_string(width);
                const int loops = parameters <= 24 ? 100 : 20;
                Matrix_<> result;
                const auto harvest = [&](const auto& run) {
                    result = run();
                    Bench::DoNotOptimize(&result);
                };
                WithGraph(parameters, rows, colored, [&](const auto& run) {
                    Bench::Print(Bench::Run(name + " harvest", [&] { harvest(run); }, 3, repeats, loops));
                });
                VerifyJacobian(result, parameters, rows);
                Bench::Print(Bench::Run(name + " full", [&] { WithGraph(parameters, rows, colored, harvest); }, 3, repeats, loops));
                VerifyJacobian(result, parameters, rows);
            }
        }
    }

    // Isolate the established timed fixture from command parsing and additional coverage.
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((noinline))
#elif defined(_MSC_VER)
    __declspec(noinline)
#endif
    void RunReferenceCases(int repeats) {
        // Each harvest body runs all 24 rows (~7-9us): time ~100 bodies per rep so one timed rep
        // clears the ~600us stability floor -- single-iteration timing left these cases in the
        // transient-dominated regime and tripped the paired gate as min-statistic noise.
        constexpr int kHarvestInnerLoops = 100;

        // Tape-record the parameters and residuals once.
        Clear(*Tape());
        std::vector<Number_> params(static_cast<size_t>(kN));
        for (int i = 0; i < kN; ++i) {
            params[static_cast<size_t>(i)] = Number_(-0.001 * static_cast<double>(i));
            PutOnTape(params[static_cast<size_t>(i)]);
        }
        std::vector<Number_> residuals(static_cast<size_t>(kM));
        for (int j = 0; j < kM; ++j)
            residuals[static_cast<size_t>(j)] = Residual(params, j);

        // Dense harvest: read all N adjoints per row (the pre-optimization pattern).
        Matrix_<double> jacobianDense(kM, kN, 0.0);
        {
            auto r = Bench::Run(
                "AnalyticJacobian dense harvest (24 x 23)",
                [&]() {
                    for (int j = 0; j < kM; ++j) {
                        ZeroAdjoints(*Tape());
                        Adjoint(residuals[static_cast<size_t>(j)]) = 1.0;
                        PropagateToStart(*Tape());
                        for (int i = 0; i < kN; ++i)
                            jacobianDense(static_cast<size_t>(j), i) = Adjoint(params[static_cast<size_t>(i)]);
                    }
                },
                3, repeats, kHarvestInnerLoops);
            Bench::Print(r);
        }

        // Row-width harvest: read only the provably active leading prefix for this synthetic graph.
        Matrix_<double> jacobianSparse(kM, kN, 0.0);
        {
            auto r = Bench::Run(
                "AnalyticJacobian row-width harvest (24 x 23)",
                [&]() {
                    for (int j = 0; j < kM; ++j) {
                        const int width = RowWidth(j);
                        ZeroAdjoints(*Tape());
                        Adjoint(residuals[static_cast<size_t>(j)]) = 1.0;
                        PropagateToStart(*Tape());
                        for (int i = 0; i < width; ++i)
                            jacobianSparse(static_cast<size_t>(j), i) = Adjoint(params[static_cast<size_t>(i)]);
                    }
                },
                3, repeats, kHarvestInnerLoops);
            Bench::Print(r);
        }

        double sink = jacobianDense(0, 0) + jacobianSparse(0, 0);
        Bench::DoNotOptimize(&sink);
        VerifyJacobian(jacobianDense, kN, kM);
        VerifyJacobian(jacobianSparse, kN, kM);
    }
} // namespace

int main(int argc, char** argv) {
    constexpr int kRepeats = 100;
    if (argc == 2 && std::string(argv[1]) == "--structural") {
        Bench::PrintHeader();
        RunStructuralCases(24, 23, kRepeats);
        RunStructuralCases(96, 95, kRepeats);
        return 0;
    }
    const bool diagnostics = argc == 2 && std::string(argv[1]) == "--diagnostics";
    if (argc > 1 && !diagnostics)
        return 2;
    Bench::PrintHeader();
    RunReferenceCases(kRepeats);
    RunProductionCase(24, 23, kRepeats, diagnostics);
    RunProductionCase(96, 95, kRepeats, diagnostics);

    return 0;
}
