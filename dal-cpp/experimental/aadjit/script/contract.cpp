#include "contract.hpp"

#include <dal/script/simulation.hpp>

namespace Dal::JitStudy::Mc {
    namespace {
        String_ AutocallEvent(std::string_view name, int m) {
            String_ event;
            if (name == "snowball") {
                event = "IF SPOT() < 75:0.5 THEN hit = 1 END IF SPOT() >= 105:0.5 THEN pay PAYS alive * " + String_(std::to_string(100 + m)) +
                        " alive = 0 END";
                if (m == 12)
                    event += " pay PAYS alive * ((1 - hit) * 112 + hit * MIN(SPOT(), 100))";
            } else if (name == "phoenix") {
                event = "unpaid = unpaid + 0.8 IF SPOT() >= 80:0.5 THEN pay PAYS alive * unpaid unpaid = 0 END";
                if (m >= 3)
                    event += " IF SPOT() >= 103:0.5 THEN pay PAYS alive * 100 alive = 0 END";
                if (m == 12)
                    event += " IF SPOT() < 70:0.5 THEN hit = 1 END pay PAYS alive * (100 + hit * (SPOT() - 100))";
            } else {
                THROW("Unknown Script MC contract");
            }
            return event;
        }

        String_ MonthlyEvent(std::string_view name, int m) {
            String_ event;
            if (name == "asian") {
                event = "APPEND(fixings, SPOT())";
                if (m == 12)
                    event += " pay PAYS MAX(AVERAGE(fixings) - 100, 0)";
            } else if (name == "lookback") {
                event = "high = MAX(high, SPOT())";
                if (m == 12)
                    event += " pay PAYS high - SPOT()";
            } else if (name == "cliquet") {
                // An unchanged fixing must give exactly zero even with reciprocal-based division.
                event = "total = total + MIN(MAX((SPOT() - prev) / prev, -0.03), 0.05) prev = SPOT()";
                if (m == 12)
                    event += " pay PAYS 100 * MAX(total, 0)";
            } else if (name == "corridor") {
                event = "IF SPOT() >= 90:1 AND SPOT() <= 110:1 THEN pay PAYS 0.75 END";
            } else
                return AutocallEvent(name, m);
            return event;
        }

        template <class F_> void AddMonthly(std::string_view name, Date_ today, const F_& add) {
            if (name == "lookback")
                add(today, "high = SPOT()");
            if (name == "cliquet")
                add(today, "prev = SPOT() total = 0");
            if (name == "snowball" || name == "phoenix")
                add(today, "alive = 1 hit = 0 unpaid = 0");
            for (int m = 1; m <= 12; ++m)
                add(Date_(2024 + m / 12, m % 12 + 1, 2), MonthlyEvent(name, m));
        }

        Script::ScriptProduct_ Build(std::string_view name) {
            const Date_ today(2024, 1, 2);
            const Date_ end(2025, 1, 2);
            Vector_<Cell_> dates;
            Vector_<String_> events;
            const auto add = [&](Date_ date, const String_& event) {
                dates.emplace_back(date);
                events.push_back(event);
            };
            if (name == "call") {
                add(end, "pay PAYS MAX(SPOT() - 100, 0)");
            } else if (name == "digital") {
                add(end, "IF SPOT() >= 100:2 THEN pay PAYS 1 ELSE pay PAYS 0 END");
            } else if (name == "forward") {
                add(Date_(2024, 7, 2), "strike = SPOT() * 1.05");
                add(end, "pay PAYS MAX(SPOT() - strike, 0)");
            } else if (name == "upout") {
                add(today, "alive = 1");
                for (int week = 1; week <= 52; ++week)
                    add(today.AddDays(7 * week), "IF SPOT() >= 125:0.1 THEN alive = 0 END");
                add(end, "pay PAYS alive * MAX(SPOT() - 100, 0)");
            } else {
                AddMonthly(name, today, add);
            }
            return {dates, events, "pay"};
        }
    } // namespace

    Contract_::Contract_(std::string_view name)
        : product_(Build(name)), depth_(static_cast<int>(product_.PreProcess(true, false))), program_(product_.Compile(true)),
          steps_(product_.TimeLine().size() - static_cast<size_t>(product_.TimeLine().front() == 0.0)) {
        REQUIRE(steps_ > 0 && product_.ConstVarNames().empty() && product_.PastEvents().empty(), "Unsupported Script MC inputs");
    }

    Result_ Request(const Engine_& engine, size_t paths) {
        REQUIRE(paths > 0, "Expected at least one path");
        auto* pool = ThreadPool_::GetInstance();
        const Script::BatchPlan_ plan(paths, pool->NumThreads());
        std::vector<Result_> partials(plan.BatchCount());
        Script::Detail::RunSimulationBatches(pool, plan, nullptr, [&](size_t index, const Script::PathBatch_& batch, std::unique_ptr<Random_>) {
            partials[index] = engine.evaluate_(batch.firstPath_, batch.pathCount_, ThreadPool_::ThreadNum());
        });
        Result_ sum{};
        for (size_t i = 0; i < partials.size(); ++i)
            for (size_t j = 0; j < sum.size(); ++j)
                sum[j] += partials[i][j] * plan.BatchAt(i).pathCount_;
        return Mean(sum, paths);
    }
} // namespace Dal::JitStudy::Mc
