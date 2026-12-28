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
#include <string>
#include <string_view>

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

    template <class Work_> void Measure(const string& label, int innerLoops, size_t expected, Work_ work) {
        constexpr int WARMUP = 3, REPEATS = 10;
        size_t count = 0;
        auto result = Bench::Run(label, [&] { count += work(); }, WARMUP, REPEATS, innerLoops);
        REQUIRE(count == expected * (WARMUP + REPEATS * innerLoops), "Unexpected parser benchmark output for " + String_(label));
        Bench::Print(result);
    }

    void BenchmarkEvent(const string& label, const String_& text, int innerLoops, size_t statements = 1) {
        const Vector_<SourceOrigin_> origins{{0, 1, Date_(2026, 9, 11)}};
        Measure(label, innerLoops, statements, [&] { return Parser_().Parse(text, origins).size(); });
    }

    void BenchmarkStatements(size_t count, int innerLoops) {
        const auto suffix = " (" + to_string(count) + ")";
        String_ text;
        for (size_t i = 0; i < count; ++i)
            text += "x=1 ";
        // The cursor fixture retains a large owning token buffer. Keep it out of the whole-text and lexer cases.
        Measure("parse whole" + suffix, innerLoops, count, [&] { return Parser_().Parse(text).size(); });
        if (count == 512)
            Measure("lex (512)", innerLoops, count * 3, [&] { return Lex(text).size(); });

        const auto tokens = Lex(text);
        // Give the public cursor the full remaining range, as a caller without statement boundaries would.
        Measure("parse cursor" + suffix, innerLoops, count, [&] {
            Parser_ parser;
            Event_ event;
            auto cur = tokens.begin();
            for (size_t i = 0; i < count; ++i)
                event.push_back(parser.ParseStatement(cur, tokens.end()));
            return cur == tokens.end() ? event.size() : 0;
        });
    }

    void BenchmarkSeries(const string& label, const Vector_<String_>& scripts) {
        Vector_<Vector_<SourceOrigin_>> origins;
        for (size_t i = 0; i < scripts.size(); ++i)
            origins.push_back({{0, i + 1, Date_(2027, 1, 1).AddDays(static_cast<int>(i))}});
        Measure(label, 200, scripts.size(), [&] {
            Parser_ parser;
            size_t statements = 0;
            for (size_t i = 0; i < scripts.size(); ++i)
                statements += parser.Parse(scripts[i], origins[i]).size();
            return statements;
        });
    }

    void BenchmarkAlternating() {
        Vector_<String_> scripts;
        Vector_<Cell_> dates;
        Vector_<Vector_<SourceOrigin_>> origins;
        for (int i = 0; i < 32; ++i) {
            const auto date = Date_(2027, 1, 1).AddDays(i);
            dates.emplace_back(date);
            scripts.emplace_back(i % 2 ? "pay PAYS MAX(SPOT() - 121, 0)" : "pay PAYS MAX(SPOT() - 120, 0)");
            origins.push_back({{0, scripts.size(), date}});
        }
        // Keep every AST alive until the end of the schedule, just as ScriptProduct_ does.
        Measure("parse alternating (32)", 150, scripts.size(), [&] {
            Parser_ parser;
            Vector_<Event_> events;
            events.reserve(scripts.size());
            size_t statements = 0;
            for (size_t i = 0; i < scripts.size(); ++i) {
                events.push_back(parser.Parse(scripts[i], origins[i]));
                statements += events.back().size();
            }
            return statements;
        });
        Measure("construct alternating (32)", 80, dates.size(), [&] { return ScriptProduct_(dates, scripts).Events().size(); });
    }

    void BenchmarkSchedule(const Vector_<Cell_>& dates, const Vector_<String_>& events) {
        const auto table = Zip(dates, events);
        Preprocessor_ preprocessor;
        const auto processed = preprocessor.Process(table);
        const size_t count = processed.events_.size();
        Measure("preprocess (stage 1)", 200, count, [&] { return preprocessor.Process(table).events_.size(); });
        Measure("parse (stage 2)", 200, count, [&] {
            Parser_ parser(processed.constVariables_);
            size_t parsed = 0;
            for (const auto& event : processed.events_)
                parsed += !parser.Parse(event.second).empty();
            return parsed;
        });
        Measure("construct (stage 1+2)", 200, count, [&] { return ScriptProduct_(dates, events).EventDates().size(); });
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

int main(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && string_view(argv[1]) != "--parser-only")) {
        cerr << "Usage: script_perf [--parser-only]" << endl;
        return 2;
    }
    Dal::RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));

    Vector_<Cell_> dates;
    Vector_<String_> events;
    BuildEventsTable(&dates, &events);
    Bench::PrintHeader();
    BenchmarkSchedule(dates, events);

    // Each single-event case starts with a fresh parser, unlike the recurring schedule above.
    BenchmarkEvent("parse vanilla", "pay PAYS MAX(spot() - 120.0, 0.0)", 5000);
    BenchmarkEvent("parse dated fixing", "pay PAYS FIX(EQ[AAPL], 2026-09-10) ON 2026-09-15", 2000);
    BenchmarkEvent("parse day count", "pay PAYS DCF(ACT365F, 2026-06-11, 2026-09-11)", 2000);
    BenchmarkEvent("parse nested (128)", "x = " + String_(128, '(') + "spot()" + String_(128, ')'), 2000);
    BenchmarkEvent("parse vector loop (64)", "FOR(i, 0, 64) v[i] = v[i] + i END pay PAYS SUM(v)", 50, 2);
    BenchmarkEvent("parse long names", "accumulated_observation_value = previous_observation_value + SPOT()", 5000);

    Vector_<String_> distinct;
    for (int i = 0; i < 32; ++i)
        distinct.push_back("pay PAYS MAX(SPOT() - " + String::FromInt(100 + i) + ", 0)");
    BenchmarkSeries("parse distinct (32)", distinct);
    BenchmarkSeries("parse repeated (32)", Vector_<String_>(32, distinct.front()));
    BenchmarkSeries("parse lagged (32)", Vector_<String_>(32, "pay PAYS SPOT() ON 2D"));

    BenchmarkAlternating();
    BenchmarkStatements(8, 1000);
    BenchmarkStatements(64, 120);
    BenchmarkStatements(512, 12);
    if (argc == 2)
        return 0;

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
