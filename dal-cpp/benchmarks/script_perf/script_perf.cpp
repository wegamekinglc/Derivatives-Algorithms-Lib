//
// Created by wegam on 2026/5/30.
//
// Benchmark set for the script engine front-end.
//
// The engine is split into two independently testable stages:
//   1. Preprocessor_ -- resolves the "definition" part (const variables,
//      macros and schedules) of an events table into dated descriptions.
//   2. Parser_       -- turns those descriptions into the payoff AST.
//
// This benchmark measures each stage on its own and the combined
// ScriptProduct_ construction so we can confirm the refactor into two parts
// does not degrade end-to-end throughput.

#include <iomanip>
#include <iostream>

#include <dal/benchmarks/bench.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/event.hpp>
#include <dal/script/parser.hpp>
#include <dal/script/preprocessor.hpp>
#include <dal/storage/globals.hpp>
#include <dal/utilities/algorithms.hpp>
#include <dal/utilities/timer.hpp>

using namespace std;
using namespace Dal;
using namespace Dal::Script;

namespace {
    // A non-trivial barrier/snowball-like events table exercising const
    // variables, macros, a weekly monitoring schedule and a final payoff.
    void BuildEventsTable(Vector_<Cell_>* dates, Vector_<String_>* events) {
        dates->clear();
        events->clear();

        // const variable definitions
        dates->emplace_back("BARRIER");
        events->emplace_back("150.00");
        dates->emplace_back("STRIKE");
        events->emplace_back("120.00");

        // initialization
        dates->emplace_back(Date_(2022, 9, 25));
        events->emplace_back("alive = 1");

        // monitoring schedule
        dates->emplace_back(
            "START: 2022-09-25\n"
            "END: 2025-09-25\n"
            "FREQ: 1W");
        events->emplace_back("IF spot() > BARRIER:0.1 THEN alive = 0 END");

        // final payoff
        dates->emplace_back(Date_(2025, 9, 25));
        events->emplace_back(
            "IF spot() > BARRIER:0.1 THEN alive = 0 END "
            "uoc pays alive * MAX(spot() - STRIKE, 0.0)");
    }

    void Report(const String_& label, int64_t micros, size_t iterations) {
        cout << setw(28) << left << label.c_str()
             << setw(14) << right << fixed << setprecision(3)
             << static_cast<double>(micros) / static_cast<double>(iterations)
             << " us/iter" << endl;
    }

    void BenchmarkEvent(const String_& label, const String_& text, size_t iterations) {
        const Vector_<SourceOrigin_> origins{{0, 1, Date_(2026, 9, 11)}};
        size_t sink = 0;
        Timer_ timer;
        for (size_t i = 0; i < iterations; ++i) {
            Parser_ parser;
            sink += parser.Parse(text, origins).size();
        }
        Bench::DoNotOptimize(&sink);
        Report(label, timer.Elapsed<microseconds>(), iterations);
    }

    void BenchmarkSeries(const String_& label, const Vector_<String_>& scripts) {
        constexpr size_t ITERATIONS = 2000;
        Vector_<Vector_<SourceOrigin_>> origins;
        for (size_t i = 0; i < scripts.size(); ++i)
            origins.push_back({{0, i + 1, Date_(2027, 1, 1).AddDays(static_cast<int>(i))}});
        size_t sink = 0;
        Timer_ timer;
        for (size_t i = 0; i < ITERATIONS; ++i) {
            Parser_ parser;
            for (size_t j = 0; j < scripts.size(); ++j)
                sink += parser.Parse(scripts[j], origins[j]).size();
        }
        Bench::DoNotOptimize(&sink);
        Report(label, timer.Elapsed<microseconds>(), ITERATIONS);
    }

    void BenchmarkEvaluation(const String_& label, const ScriptProduct_& product, bool compiled) {
        constexpr size_t ITERATIONS = 100000;
        AAD::Scenario_<double> path(1);
        path[0].spot_ = 100.0;
        path[0].numeraire_ = 1.0;
        double sink = 0.0;
        Timer_ timer;
        if (compiled) {
            const auto program = product.Compile();
            auto state = product.BuildEvalState<double>();
            for (size_t i = 0; i < ITERATIONS; ++i) {
                program.Evaluate(path, state);
                sink += state.VarVals()[product.PayOffIdx()];
            }
        } else {
            auto evaluator = product.BuildEvaluator<double>();
            for (size_t i = 0; i < ITERATIONS; ++i) {
                product.Evaluate(path, evaluator);
                sink += evaluator.VarVals()[product.PayOffIdx()];
            }
        }
        Bench::DoNotOptimize(&sink);
        Report(label, timer.Elapsed<microseconds>(), ITERATIONS);
    }

    void BenchmarkCompilation(const ScriptProduct_& product) {
        constexpr size_t ITERATIONS = 2000;
        size_t sink = 0;
        Timer_ timer;
        for (size_t i = 0; i < ITERATIONS; ++i) {
            const auto program = product.Compile();
            sink += program.NodeStreams().size();
        }
        Bench::DoNotOptimize(&sink);
        Report("compile (lowering)", timer.Elapsed<microseconds>(), ITERATIONS);
    }
} // namespace

int main() {
    Dal::RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));

    Vector_<Cell_> dates;
    Vector_<String_> events;
    BuildEventsTable(&dates, &events);
    const auto table = Zip(dates, events);

    constexpr size_t kIterations = 2000;

    // Stage 1: preprocessing only.
    {
        Preprocessor_ preprocessor;
        size_t sink = 0;
        Timer_ timer;
        for (size_t i = 0; i < kIterations; ++i) {
            auto result = preprocessor.Process(table);
            sink += result.events_.size();
        }
        Bench::DoNotOptimize(&sink);
        Report("preprocess (stage 1)", timer.Elapsed<microseconds>(), kIterations);
    }

    // Stage 2: parsing only (preprocess once, reparse repeatedly).
    {
        Preprocessor_ preprocessor;
        auto preprocessed = preprocessor.Process(table);
        size_t sink = 0;
        Timer_ timer;
        for (size_t i = 0; i < kIterations; ++i) {
            Parser_ parser(preprocessed.constVariables_);
            for (const auto& dateEvent : preprocessed.events_)
                sink += parser.Parse(dateEvent.second).size();
        }
        Bench::DoNotOptimize(&sink);
        Report("parse (stage 2)", timer.Elapsed<microseconds>(), kIterations);
    }

    // Combined: full ScriptProduct_ construction (stage 1 + stage 2).
    {
        size_t sink = 0;
        Timer_ timer;
        for (size_t i = 0; i < kIterations; ++i) {
            ScriptProduct_ product(dates, events);
            sink += product.EventDates().size();
        }
        Bench::DoNotOptimize(&sink);
        Report("construct (stage 1+2)", timer.Elapsed<microseconds>(), kIterations);
    }

    // Each single-event case starts with a fresh parser, unlike the recurring schedule above.
    BenchmarkEvent("parse vanilla", "pay PAYS MAX(spot() - 120.0, 0.0)", 50000);
    BenchmarkEvent("parse dated fixing", "pay PAYS FIX(EQ[AAPL], 2026-09-10) ON 2026-09-15", 20000);
    BenchmarkEvent("parse day count", "pay PAYS DCF(ACT365F, 2026-06-11, 2026-09-11)", 20000);
    BenchmarkEvent("parse nested (128)", "x = " + String_(128, '(') + "spot()" + String_(128, ')'), 2000);
    BenchmarkEvent("parse vector loop (64)", "FOR(i, 0, 64) v[i] = v[i] + i END pay PAYS SUM(v)", 500);
    BenchmarkEvent("parse long names", "accumulated_observation_value = previous_observation_value + SPOT()", 50000);

    Vector_<String_> distinct;
    for (int i = 0; i < 32; ++i)
        distinct.push_back("pay PAYS MAX(SPOT() - " + String::FromInt(100 + i) + ", 0)");
    BenchmarkSeries("parse distinct (32)", distinct);
    BenchmarkSeries("parse repeated (32)", Vector_<String_>(32, distinct.front()));
    BenchmarkSeries("parse lagged (32)", Vector_<String_>(32, "pay PAYS SPOT() ON 2D"));

    ScriptProduct_ scalar({Cell_(Date_(2022, 10, 25))}, {"pay PAYS SPOT() + 2 * SPOT()"});
    ScriptProduct_ vector({Cell_(Date_(2022, 10, 25))}, {"APPEND(v, SPOT()) APPEND(v, 2 * SPOT()) pay PAYS SUM(v)"});
    ScriptProduct_ constant({Cell_(Date_(2022, 10, 25))}, {"pay PAYS 2 * 3 + 4"});
    ScriptProduct_ fused({Cell_(Date_(2022, 10, 25))}, {"pay PAYS 2 * SPOT() + 3"});
    ScriptProduct_ scheduled(dates, events);
    scalar.PreProcess(false, true);
    vector.PreProcess(false, true);
    constant.PreProcess(false, true);
    fused.PreProcess(false, true);
    scheduled.PreProcess(false, true);
    BenchmarkEvaluation("scalar tree evaluation", scalar, false);
    BenchmarkEvaluation("vector tree evaluation", vector, false);
    BenchmarkEvaluation("scalar compiled evaluation", scalar, true);
    BenchmarkEvaluation("vector compiled evaluation", vector, true);
    BenchmarkEvaluation("constant tree evaluation", constant, false);
    BenchmarkEvaluation("fused compiled evaluation", fused, true);
    BenchmarkCompilation(scheduled);

    return 0;
}
