#include <array>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/platform/platform.hpp>

#include <dal/math/distribution/black.hpp>
#include <dal/math/integral/quadrature.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/script/settings.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;
using namespace Dal::Script;

namespace {
    struct AverageInputs_ {
        double spot_ = 100.0;
        double vol_ = 0.20;
        double rate_ = 0.05;
        double strike_ = 100.0;
        Date_ today_ = Date_(2026, 9, 27);
        std::array<Date_, 4> observations_ = {Date_(2026, 12, 27), Date_(2027, 3, 27), Date_(2027, 6, 27), Date_(2027, 9, 27)};
    };

    ScriptProductData_ Product(const AverageInputs_& inputs) {
        Vector_<Cell_> dates{Cell_("STRIKE")};
        Vector_<String_> events;
        events.emplace_back(std::to_string(inputs.strike_).c_str());
        for (size_t i = 0; i < inputs.observations_.size(); ++i) {
            dates.emplace_back(inputs.observations_[i]);
            events.emplace_back(i + 1 == inputs.observations_.size() ? "APPEND(fixings, SPOT()) pay PAYS MAX(AVERAGE(fixings) - STRIKE, 0)"
                                                                     : "APPEND(fixings, SPOT())");
        }
        return {"average_call", dates, events};
    }

    std::array<double, 4> StepYears(const AverageInputs_& inputs) {
        std::array<double, 4> steps{};
        Date_ previous = inputs.today_;
        for (size_t i = 0; i < steps.size(); ++i) {
            steps[i] = (inputs.observations_[i] - previous) / DAYS_PER_YEAR;
            previous = inputs.observations_[i];
        }
        return steps;
    }

    double ConditionalQuadrature(const AverageInputs_& inputs, int nodes) {
        const auto steps = StepYears(inputs);
        const NormalExpectation_<> normal(nodes);
        const auto& x = normal.Abscissa();
        const auto& w = normal.Weight();
        const OptionType_ call("CALL");
        const double drift = inputs.rate_ - 0.5 * inputs.vol_ * inputs.vol_;
        const double discount = std::exp(-inputs.rate_ * (inputs.observations_.back() - inputs.today_) / DAYS_PER_YEAR);
        double expectation = 0.0;
        for (size_t i = 0; i < x.size(); ++i) {
            const double first = inputs.spot_ * std::exp(drift * steps[0] + inputs.vol_ * std::sqrt(steps[0]) * x[i]);
            for (size_t j = 0; j < x.size(); ++j) {
                const double second = first * std::exp(drift * steps[1] + inputs.vol_ * std::sqrt(steps[1]) * x[j]);
                for (size_t k = 0; k < x.size(); ++k) {
                    const double third = second * std::exp(drift * steps[2] + inputs.vol_ * std::sqrt(steps[2]) * x[k]);
                    const double forwardLast = third * std::exp(inputs.rate_ * steps[3]);
                    const double strikeLast = 4.0 * inputs.strike_ - first - second - third;
                    expectation +=
                        w[i] * w[j] * w[k] * 0.25 * Distribution::BlackOpt(forwardLast, inputs.vol_ * std::sqrt(steps[3]), strikeLast, call);
                }
            }
        }
        return discount * expectation;
    }

    template <class T_> SimResults_ MonteCarlo(const ScriptProductData_& product, const Handle_<ModelData_>& model, size_t paths) {
        MonteCarloSettings_ simulation;
        simulation.compiled_ = true;
        if constexpr (!std::is_same_v<T_, double>)
            simulation.secondOrderInputs_ = {"spot", "vol"};
        return MCSimulation<T_>(product, model, paths, {}, simulation);
    }

    double Price(const SimResults_& results, size_t paths) { return results.aggregated_ / static_cast<double>(paths); }
} // namespace

int main() {
    RegisterAll_::Init();
    const AverageInputs_ inputs;
    Global::Dates_::SetEvaluationDate(inputs.today_);
    const auto product = Product(inputs);
    const Handle_<ModelData_> model(new BSModelData_("equity", inputs.spot_, inputs.vol_, inputs.rate_, 0.0));
    constexpr size_t N_PATHS = size_t{1} << 16;
    constexpr int N_NODES = 48;
    constexpr double BUMP = 0.01;

    Examples::ScopedClock_ clock;
    const double reference = ConditionalQuadrature(inputs, N_NODES);
    auto up = inputs;
    auto down = inputs;
    up.spot_ += BUMP;
    down.spot_ -= BUMP;
    const double referenceDelta = (ConditionalQuadrature(up, N_NODES) - ConditionalQuadrature(down, N_NODES)) / (2.0 * BUMP);
    const double referenceMs = clock.ElapsedMs();

    const auto [plain, plainMs] = Examples::TimedMedian([&] { return MonteCarlo<double>(product, model, N_PATHS); }, 1, 3);
    const double plainPv = Price(plain, N_PATHS);

    const auto firstOrder = Examples::MeasureFirstOrder("Average call", product, model, N_PATHS);

    const auto [aad, aadMs] = Examples::TimedMedian([&] { return MonteCarlo<AAD::Number_>(product, model, N_PATHS); }, 1, 3);
    const double aadPv = Price(aad, N_PATHS);
    const double aadDelta = aad["spot"];
    const double aadGamma = aad.SecondOrder("spot");
    const double aadVolga = aad.SecondOrder("vol");
    REQUIRE(std::isfinite(reference) && std::isfinite(plainPv) && std::isfinite(aadPv) && std::isfinite(aadDelta) && std::isfinite(aadGamma),
            "average call result must be finite");
    REQUIRE(std::abs(plainPv - reference) < 0.20 && std::abs(aadPv - plainPv) < 0.02 && std::abs(aadDelta - referenceDelta) < 0.02,
            "average call Monte Carlo and AAD must agree with the independent reference");

    Examples::Table_ table("Four-fixing arithmetic-average call, strike 100 (" + std::to_string(N_PATHS) + " Sobol paths)",
                           {Examples::LeftCol("Method", 20), Examples::RightCol("Work", 14), Examples::RightCol("PV", 12),
                            Examples::RightCol("PV - ref", 12), Examples::RightCol("dPV/dS0", 12), Examples::RightCol("Gamma", 12),
                            Examples::RightCol("Volga", 12), Examples::RightCol("Time (ms)", 11)});
    table.AddRow({"Cond. GH + Black", std::to_string(N_NODES) + "^3 nodes", Examples::FmtFixed(reference, 6), Examples::FmtFixed(0.0, 6),
                  Examples::FmtFixed(referenceDelta, 6), "-", "-", Examples::FmtMs(referenceMs)});
    table.AddRow({"MC double", std::to_string(N_PATHS) + " paths", Examples::FmtFixed(plainPv, 6), Examples::FmtSignedFixed(plainPv - reference, 6),
                  "-", "-", "-", Examples::FmtMs(plainMs)});
    table.AddRow({"MC AAD (1st JIT)", std::to_string(N_PATHS) + " paths", Examples::FmtFixed(firstOrder.pv_, 6),
                  Examples::FmtSignedFixed(firstOrder.pv_ - reference, 6), Examples::FmtFixed(firstOrder.result_["spot"], 6), "-", "-",
                  Examples::FmtMs(firstOrder.jitMs_)});
    table.AddRow({"MC AAD + d2", std::to_string(N_PATHS) + " paths", Examples::FmtFixed(aadPv, 6), Examples::FmtSignedFixed(aadPv - reference, 6),
                  Examples::FmtFixed(aadDelta, 6), Examples::FmtFixed(aadGamma, 6), Examples::FmtFixed(aadVolga, 6), Examples::FmtMs(aadMs)});
    table.Print(std::cout, true);

    Examples::PrintFirstOrderComparisonTable({firstOrder});
    return 0;
}
