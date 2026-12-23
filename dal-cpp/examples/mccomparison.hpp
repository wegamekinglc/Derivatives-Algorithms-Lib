#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/script/simulation.hpp>

#include "exampletable.hpp"

namespace Dal::Examples {
    inline std::string EngineLabel(const Script::AadExecution_& aad) {
        return !aad.engine_.empty() ? std::string(aad.engine_.c_str()) : std::string(AAD::CurrentEngine().c_str());
    }

    inline bool WholePath(const Script::AadExecution_& aad) {
        return aad.engine_ == "JIT" && aad.codeBytes_ > 0 && aad.fallback_.empty();
    }

    inline std::string Execution(const Script::AadExecution_& aad) {
        if (WholePath(aad))
            return "whole-path JIT (" + std::to_string(aad.codeBytes_) + " B)";
        std::string result = aad.engine_.empty() ? "unreported" : std::string(aad.engine_.c_str()) + " reverse";
        if (!aad.fallback_.empty())
            result += " [fallback: " + std::string(aad.fallback_.c_str()) + "]";
        return result;
    }

    inline double CheckFirstOrder(const Script::SimResults_& reference, const Script::SimResults_& result, size_t paths) {
        REQUIRE(reference.names_ == result.names_ && reference.SecondOrderNames().empty() && result.SecondOrderNames().empty(),
                "Different first-order risk requests");
        REQUIRE(std::abs(reference.aggregated_ - result.aggregated_) / paths <= 1e-9, "First-order MC prices differ");
        double maximum = 0.0;
        for (const auto& name : reference.names_) {
            const double difference = std::abs(result[name] - reference[name]);
            REQUIRE(difference <= 1e-8, "First-order MC risk differs for " + name);
            maximum = std::max(maximum, difference);
        }
        return maximum;
    }

    inline void CheckExecution(const Script::AadExecution_& expected, const Script::AadExecution_& actual) {
        REQUIRE(actual.engine_ == expected.engine_ && actual.codeBytes_ == expected.codeBytes_ && actual.fallback_ == expected.fallback_,
                "Execution changed during timing");
    }

    struct FirstOrderComparison_ {
        std::string label_;
        size_t paths_ = 0;
        double pv_ = 0.0;
        double maxRiskDiff_ = 0.0;
        double aadetMs_ = 0.0;
        double jitMs_ = 0.0;
        Script::SimResults_ result_;
    };

    inline FirstOrderComparison_ MeasureFirstOrder(const String_& label,
                                                   const Script::ScriptProductData_& product,
                                                   const Handle_<ModelData_>& model,
                                                   size_t paths,
                                                   const Script::ScriptValuationSettings_& valuation = {},
                                                   Script::MonteCarloSettings_ simulation = {}) {
        REQUIRE(simulation.secondOrderInputs_.empty(), "Run selected curvature separately");
        simulation.enableAad_ = true;
        simulation.compiled_ = true;
        const auto run = [&] { return Script::MCSimulation<AAD::Number_>(product, model, paths, valuation, simulation); };
        simulation.aadEngine_ = "AADET";
        const auto reference = run();
        simulation.aadEngine_ = "JIT";
        const auto candidate = run();
        REQUIRE(reference.aad_.engine_ == "AADET", "Missing AADET reference");
        double maxRiskDiff = CheckFirstOrder(reference, candidate, paths);

        // Warm both backends above. Time the entire call, including preparation and any policy training.
        std::array<double, 4> aadet{}, jit{};
        for (size_t i = 0; i < aadet.size(); ++i) {
            for (bool useJit : {i % 2 != 0, i % 2 == 0}) {
                simulation.aadEngine_ = useJit ? "JIT" : "AADET";
                const auto start = std::chrono::steady_clock::now();
                const auto result = run();
                const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
                (useJit ? jit : aadet)[i] = elapsed.count();
                CheckExecution(useJit ? candidate.aad_ : reference.aad_, result.aad_);
                maxRiskDiff = std::max(maxRiskDiff, CheckFirstOrder(reference, result, paths));
            }
        }
        const auto median = [](auto samples) {
            std::sort(samples.begin(), samples.end());
            return 0.5 * (samples[1] + samples[2]);
        };
        return {std::string(label.c_str()),
                paths,
                candidate.aggregated_ / static_cast<double>(paths),
                maxRiskDiff,
                median(aadet),
                median(jit),
                candidate};
    }

    inline void PrintFirstOrderComparisonTable(const std::vector<FirstOrderComparison_>& rows,
                                               const std::string& title = "First-order Monte Carlo AAD performance (JIT vs AADET)",
                                               std::ostream& out = std::cout) {
        Table_ table(title, {LeftCol("Contract", 18), RightCol("Paths", 8), RightCol("PV", 14), RightCol("Max diff", 11),
                             RightCol("AADET (ms)", 11), RightCol("JIT (ms)", 11), RightCol("AADET/JIT", 10), LeftCol("Execution", 24)});
        for (const auto& row : rows) {
            const std::string speedup =
                WholePath(row.result_.aad_) && row.jitMs_ > 0.0 ? FmtSpeedup(row.aadetMs_ / row.jitMs_) : std::string("-");
            table.AddRow({row.label_, std::to_string(row.paths_), ExampleFloat(row.pv_, 8), FmtSci(row.maxRiskDiff_, 2),
                          FmtMs(row.aadetMs_), FmtMs(row.jitMs_), speedup, Execution(row.result_.aad_)});
        }
        table.Print(out);
    }

    inline Script::SimResults_ CompareFirstOrder(const String_& label,
                                                 const Script::ScriptProductData_& product,
                                                 const Handle_<ModelData_>& model,
                                                 size_t paths,
                                                 const Script::ScriptValuationSettings_& valuation = {},
                                                 Script::MonteCarloSettings_ simulation = {}) {
        const auto row = MeasureFirstOrder(label, product, model, paths, valuation, simulation);
        PrintFirstOrderComparisonTable({row});
        return row.result_;
    }
} // namespace Dal::Examples
