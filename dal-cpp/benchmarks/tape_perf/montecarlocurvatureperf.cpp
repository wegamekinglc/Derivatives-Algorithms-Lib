#include <cmath>
#include <exception>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>

#include <dal/benchmarks/bench.hpp>
#include <dal/concurrency/threadpool.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "montecarlocurvatureperf.hpp"

using namespace Dal;
namespace Script = Dal::Script;

namespace {
    struct Case_ {
        const char* name_;
        int steps_;
        size_t threads_;
        Vector_<String_> selected_;
    };

    Case_ ParseCase(int argc, char** argv) {
        REQUIRE(argc == 3 && std::string(argv[1]) == "--case", "MC second-order benchmark expects --case spot|mixed");
        const std::string name = argv[2];
        if (name == "spot")
            return {"spot", 1, 1, {"spot"}};
        REQUIRE(name == "mixed", "MC second-order benchmark case must be spot or mixed");
        return {"mixed", 16, 2, {"spot", "vol", "SCALE"}};
    }

    Script::ScriptProductData_ Product(int steps, const Date_& today) {
        Vector_<Cell_> dates{Cell_("SCALE")};
        Vector_<String_> events{"2"};
        for (int step = 1; step <= steps; ++step) {
            dates.emplace_back(today.AddDays(step));
            events.emplace_back("s = spot()");
        }
        events.back() += " pay PAYS SCALE * s * s";
        return {"", dates, events};
    }

    void Run(const Case_& shape) {
        ThreadPool_::GetInstance()->Start(shape.threads_, true);
        const Date_ today(2026, 10, 1);
        Global::Dates_::SetEvaluationDate(today);
        const auto product = Product(shape.steps_, today);
        const Handle_<ModelData_> model(new BSModelData_("bs", 100.0, 0.2, 0.03, 0.01));
        Script::MonteCarloSettings_ settings;
        settings.secondOrderInputs_ = shape.selected_;
        const auto evaluate = [&] { return Script::MCSimulation<AAD::Number_>(product, model, 65, {}, settings); };
        auto firstOrderSettings = settings;
        firstOrderSettings.secondOrderInputs_.clear();
        const auto evaluateFirstOrder = [&] { return Script::MCSimulation<AAD::Number_>(product, model, 65, {}, firstOrderSettings); };
        auto result = evaluate();
        REQUIRE(std::isfinite(result.aggregated_) && result.SecondOrder("spot") > 0.0, "MC second-order benchmark produced invalid risk");
        const auto firstOrderTiming = Bench::Run(
            "MC first order reference",
            [&]() {
                const auto firstOrder = evaluateFirstOrder();
                Bench::DoNotOptimize(&firstOrder);
            },
            1, 3);
        const auto timing = Bench::Run(
            "MC selected diagonal second order",
            [&]() {
                result = evaluate();
                Bench::DoNotOptimize(&result);
            },
            1, 3);
        std::cout << std::setprecision(17) << "{\"case\":\"" << shape.name_ << "\",\"method\":\"ForwardOverReverse"
                  << "\",\"backend\":\"" << result.aad_.Backend() << "\",\"first_order_min_ns\":" << firstOrderTiming.minNs
                  << ",\"min_ns\":" << timing.minNs << ",\"value\":" << result.aggregated_ / 65.0 << ",\"spot_gamma\":" << result.SecondOrder("spot")
                  << ",\"selected_inputs\":" << shape.selected_.size() << "}\n";
    }
} // namespace

int RunMonteCarloCurvatureBenchmarks(int argc, char** argv) {
    try {
        Dal::RegisterAll_::Init();
        Run(ParseCase(argc, argv));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
