#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <sstream>
#include <string>

#include <dal/script/simulation.hpp>

#include "floatformat.hpp"

namespace Dal::Examples {
    inline bool WholePath(const Script::AadExecution_& aad) {
        return aad.engine_ == "JIT" && aad.codeBytes_ > 0 && aad.fallback_.empty();
    }

    inline std::string Execution(const Script::AadExecution_& aad) {
        if (WholePath(aad))
            return "whole-path JIT (" + std::to_string(aad.codeBytes_) + " bytes)";
        std::string result = aad.engine_.empty() ? "unreported" : std::string(aad.engine_.c_str()) + " reverse";
        if (!aad.fallback_.empty())
            result += ", fallback: " + std::string(aad.fallback_.c_str());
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

    inline Script::SimResults_ CompareFirstOrder(const String_& label,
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
                const auto& expected = useJit ? candidate.aad_ : reference.aad_;
                REQUIRE(result.aad_.engine_ == expected.engine_ && result.aad_.codeBytes_ == expected.codeBytes_ &&
                            result.aad_.fallback_ == expected.fallback_,
                        "Execution changed during timing");
                maxRiskDiff = std::max(maxRiskDiff, CheckFirstOrder(reference, result, paths));
            }
        }
        const auto median = [](auto samples) {
            std::sort(samples.begin(), samples.end());
            return (samples[1] + samples[2]) / 2.0;
        };
        const double referenceMs = median(aadet), candidateMs = median(jit);
        const auto& aad = candidate.aad_;
        std::ostringstream out;
        out << label << " | first order, paths=" << paths << " PV=" << ExampleFloat(candidate.aggregated_ / paths, 9)
            << " max risk diff=" << maxRiskDiff << " | median AADET ms=" << ExampleFloat(referenceMs, 4)
            << " JIT request ms=" << ExampleFloat(candidateMs, 4) << " | " << Execution(aad);
        if (WholePath(aad) && candidateMs > 0.0)
            out << " AADET/JIT=" << ExampleFloat(referenceMs / candidateMs, 2) << "x";
        std::cout << out.str() << '\n';
        return candidate;
    }
} // namespace Dal::Examples
