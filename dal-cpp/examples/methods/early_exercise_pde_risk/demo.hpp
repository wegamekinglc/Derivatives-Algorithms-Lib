#pragma once

#include <iostream>
#include <string>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/pde/earlyexercisepderisk.hpp>

#include "../../exampletable.hpp"

namespace Dal::EarlyExerciseRiskExample {
    inline PDE::EarlyExercisePdeRiskRequest_ Request(bool american) {
        PDE::EarlyExercisePdeRiskRequest_ request;
        const Date_ today(2026, 10, 18), maturity(2027, 10, 18);
        request.valuation_.contract_ = {today, maturity, 100.0, OptionType_("PUT"), EarlyExerciseStyle_(american ? "AMERICAN" : "BERMUDAN"), {}};
        if (!american)
            request.valuation_.contract_.exerciseDates_ = {Date_(2027, 3, 4), maturity};
        request.valuation_.market_ = {100.0, .2, {{maturity, .05, 0.0}}};
        request.valuation_.settings_.upper_ = 400.0;
        return request;
    }

    inline void Print(const char* name, const PDE::EarlyExercisePdeRiskResult_& result, double elapsedMs) {
        REQUIRE(result.PriceAvailable(), "example base price unavailable");
        const std::string title = std::string(name) + "  (" + result.Status().String() + ", " + result.Method().c_str() +
                                  ", PV=" + ExampleFloat(result.Price(), 6) + ", " + Examples::FmtMs(elapsedMs) + " ms)";
        Examples::Table_ table(title, {Examples::LeftCol("Risk", 20), Examples::RightCol("Value", 14), Examples::LeftCol("Status", 36),
                                       Examples::LeftCol("Unit", 24)});
        for (const auto& row : result.Risks()) {
            const bool available = row.status_ == EarlyExercisePdeRiskAvailability_("AVAILABLE") ||
                                   row.status_ == EarlyExercisePdeRiskAvailability_("AVAILABLE_EXERCISE_REGION");
            REQUIRE(available == row.value_.has_value(), "availability/value mismatch");
            table.AddRow({row.riskId_.c_str(), available ? ExampleFloat(*row.value_, 6) : "unavailable", row.status_.String(),
                          row.unit_.c_str()});
        }
        table.Print();
        std::cout << "Gamma: FINITE_SCALE_MODEL_APPROXIMATION; carry: NATIVE_MARKET_PARAMETER_PARTIAL\n"
                  << "Scenarios: " << result.Scenarios().size() << "  Solves: " << result.Execution().totalSolves_
                  << "  Work: " << result.Execution().workUnits_ << "\n";
    }

    template <class Evaluate_> int Run(Evaluate_ evaluate) {
        RegisterAll_::Init();
        std::vector<Examples::PerfRow_> perf;
        for (const bool american : {false, true}) {
            const char* label = american ? "American" : "Bermudan";
            Examples::ScopedClock_ clock;
            const auto result = evaluate(Request(american));
            const double ms = clock.ElapsedMs();
            REQUIRE(result.IsComplete(), "smooth example must be complete");
            Print(label, result, ms);
            perf.push_back({std::string(label) + " PDE risk", AAD::CurrentEngine().c_str(),
                            std::to_string(result.Execution().totalSolves_) + " solves", ms, result.Status().String()});
        }
        auto boundary = Request(true);
        const auto base = PDE::EvaluateEarlyExercisePde(boundary.valuation_);
        REQUIRE(base.IsSuccess() && !base.ExerciseLevels().empty() && base.ExerciseLevels().front().regionCount_ > 0, "missing exercise region");
        const auto& region = base.ExerciseRegions()[base.ExerciseLevels().front().regionOffset_];
        REQUIRE(!region.rightClipped_, "exercise edge clipped");
        boundary.valuation_.market_.spot_ = .5 * (base.Grid()[region.lastNode_] + base.Grid()[region.lastNode_ + 1]);
        Examples::ScopedClock_ clock;
        const auto result = evaluate(boundary);
        const double boundaryMs = clock.ElapsedMs();
        REQUIRE(result.Status() == EarlyExercisePdeRiskStatus_("PARTIAL") &&
                    result.Risks()[0].status_ == EarlyExercisePdeRiskAvailability_("UNAVAILABLE_NEAR_EXERCISE_BOUNDARY"),
                "expected partial boundary risk");
        Print("Boundary", result, boundaryMs);
        perf.push_back({"Boundary PDE risk", AAD::CurrentEngine().c_str(),
                        std::to_string(result.Execution().totalSolves_) + " solves", boundaryMs, result.Status().String()});
        Examples::PrintPerformanceTable(perf);
        return 0;
    }
} // namespace Dal::EarlyExerciseRiskExample
