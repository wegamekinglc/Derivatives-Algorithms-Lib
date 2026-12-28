#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/platform/platform.hpp>

#include <dal/math/distribution/black.hpp>
#include <dal/math/integral/quadrature.hpp>
#include <dal/model/correlatedblackscholes.hpp>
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
    struct BasketInputs_ {
        double spotA_ = 100.0;
        double spotB_ = 120.0;
        double volA_ = 0.20;
        double volB_ = 0.30;
        double rate_ = 0.05;
        double correlation_ = 0.40;
        double strike_ = 110.0;
        double maturity_ = 1.0;
    };

    Handle_<ModelData_> Model(const BasketInputs_& inputs) {
        CorrelatedBSSettings_ settings;
        settings.assets_ = {{"EQ[AAA]", inputs.spotA_, inputs.volA_, 0.0}, {"EQ[BBB]", inputs.spotB_, inputs.volB_, 0.0}};
        settings.rate_ = inputs.rate_;
        settings.correlations_ = Matrix_<>(2, 2, 0.0);
        settings.correlations_(0, 0) = settings.correlations_(1, 1) = 1.0;
        settings.correlations_(0, 1) = settings.correlations_(1, 0) = inputs.correlation_;
        return Handle_<ModelData_>(new CorrelatedBSModelData_("two_equities", settings));
    }

    double ConditionalQuadrature(const BasketInputs_& inputs, int nodes) {
        const NormalExpectation_<> normal(nodes);
        const auto& x = normal.Abscissa();
        const auto& w = normal.Weight();
        const OptionType_ call("CALL");
        const double rootTime = std::sqrt(inputs.maturity_);
        const double conditionalVol = inputs.volB_ * rootTime * std::sqrt(1.0 - inputs.correlation_ * inputs.correlation_);
        double expectation = 0.0;
        for (size_t i = 0; i < x.size(); ++i) {
            const double stockA =
                inputs.spotA_ * std::exp((inputs.rate_ - 0.5 * inputs.volA_ * inputs.volA_) * inputs.maturity_ + inputs.volA_ * rootTime * x[i]);
            const double forwardB =
                inputs.spotB_ *
                std::exp((inputs.rate_ - 0.5 * inputs.volB_ * inputs.volB_ * inputs.correlation_ * inputs.correlation_) * inputs.maturity_ +
                         inputs.volB_ * rootTime * inputs.correlation_ * x[i]);
            expectation += 0.5 * w[i] * Distribution::BlackOpt(forwardB, conditionalVol, 2.0 * inputs.strike_ - stockA, call);
        }
        return std::exp(-inputs.rate_ * inputs.maturity_) * expectation;
    }

    template <class T_> SimResults_ MonteCarlo(const ScriptProductData_& product, const Handle_<ModelData_>& model, size_t paths) {
        MonteCarloSettings_ simulation;
        simulation.compiled_ = true;
        if constexpr (!std::is_same_v<T_, double>)
            simulation.secondOrderInputs_ = {"spot:EQ[AAA]", "spot:EQ[BBB]", "vol:EQ[AAA]"};
        return MCSimulation<T_>(product, model, paths, {}, simulation);
    }

    double Price(const SimResults_& results, size_t paths) { return results.aggregated_ / static_cast<double>(paths); }
} // namespace

int main() {
    RegisterAll_::Init();
    const Date_ today(2026, 9, 27);
    const Date_ maturity(2027, 9, 27);
    Global::Dates_::SetEvaluationDate(today);

    BasketInputs_ inputs;
    inputs.maturity_ = (maturity - today) / DAYS_PER_YEAR;
    const ScriptProductData_ product(
        "basket_call", {Cell_("STRIKE"), Cell_(maturity)},
        {String_(std::to_string(inputs.strike_).c_str()), "pay PAYS MAX(0.5 * FIX(EQ[AAA]) + 0.5 * FIX(EQ[BBB]) - STRIKE, 0)"});
    constexpr size_t N_PATHS = size_t{1} << 16;
    constexpr int N_NODES = 48;
    constexpr double BUMP = 0.01;
    const std::array<double, 4> correlations = {-0.60, 0.00, 0.40, 0.80};

    Examples::Table_ table("Two-asset basket call: 0.5 * AAA + 0.5 * BBB, strike 110 (" + std::to_string(N_PATHS) + " Sobol paths)",
                           {Examples::RightCol("rho", 6), Examples::LeftCol("Method", 18), Examples::RightCol("PV", 11),
                            Examples::RightCol("PV - ref", 11), Examples::RightCol("dPV/dS_A", 11), Examples::RightCol("dPV/dS_B", 11),
                            Examples::RightCol("Gamma_A", 10), Examples::RightCol("Gamma_B", 10), Examples::RightCol("Volga_A", 10),
                            Examples::RightCol("Time (ms)", 10)});

    std::vector<Examples::FirstOrderComparison_> comparisons;
    double previousReference = -1.0;
    for (size_t idx = 0; idx < correlations.size(); ++idx) {
        const double correlation = correlations[idx];
        inputs.correlation_ = correlation;
        const auto model = Model(inputs);

        Examples::ScopedClock_ clock;
        const double reference = ConditionalQuadrature(inputs, N_NODES);
        auto up = inputs;
        auto down = inputs;
        up.spotA_ += BUMP;
        down.spotA_ -= BUMP;
        const double referenceDeltaA = (ConditionalQuadrature(up, N_NODES) - ConditionalQuadrature(down, N_NODES)) / (2.0 * BUMP);
        up = down = inputs;
        up.spotB_ += BUMP;
        down.spotB_ -= BUMP;
        const double referenceDeltaB = (ConditionalQuadrature(up, N_NODES) - ConditionalQuadrature(down, N_NODES)) / (2.0 * BUMP);
        const double referenceMs = clock.ElapsedMs();

        const auto [plain, plainMs] = Examples::TimedMedian([&] { return MonteCarlo<double>(product, model, N_PATHS); }, 1, 3);
        const double plainPv = Price(plain, N_PATHS);

        const String_ label("Basket rho=" + Examples::FmtFixed(correlation, 2));
        const auto firstOrder = Examples::MeasureFirstOrder(label, product, model, N_PATHS);
        comparisons.push_back(firstOrder);

        const auto [aad, aadMs] = Examples::TimedMedian([&] { return MonteCarlo<AAD::Number_>(product, model, N_PATHS); }, 1, 3);
        const double aadPv = Price(aad, N_PATHS);
        const double aadDeltaA = aad["spot:EQ[AAA]"];
        const double aadDeltaB = aad["spot:EQ[BBB]"];
        const double gammaA = aad.SecondOrder("spot:EQ[AAA]");
        const double gammaB = aad.SecondOrder("spot:EQ[BBB]");
        const double volgaA = aad.SecondOrder("vol:EQ[AAA]");
        const std::array<double, 9> values = {reference, plainPv, aadPv, referenceDeltaA, referenceDeltaB, aadDeltaA, aadDeltaB, gammaA, gammaB};
        REQUIRE(std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); }), "basket call result must be finite");
        REQUIRE(reference > previousReference && std::abs(plainPv - reference) < 0.20 && std::abs(aadPv - plainPv) < 0.02 &&
                    std::abs(aadDeltaA - referenceDeltaA) < 0.02 && std::abs(aadDeltaB - referenceDeltaB) < 0.02,
                "basket call correlation sweep must agree with the independent reference");
        previousReference = reference;

        if (idx > 0)
            table.AddDivider();
        const std::string rhoStr = Examples::FmtFixed(correlation, 2);
        table.AddRow({rhoStr, "Cond. GH + Black", Examples::FmtFixed(reference, 6), Examples::FmtFixed(0.0, 6),
                      Examples::FmtFixed(referenceDeltaA, 6), Examples::FmtFixed(referenceDeltaB, 6), "-", "-", "-", Examples::FmtMs(referenceMs)});
        table.AddRow({rhoStr, "MC double", Examples::FmtFixed(plainPv, 6), Examples::FmtSignedFixed(plainPv - reference, 6), "-", "-", "-", "-", "-",
                      Examples::FmtMs(plainMs)});
        table.AddRow({rhoStr, "MC AAD (1st JIT)", Examples::FmtFixed(firstOrder.pv_, 6), Examples::FmtSignedFixed(firstOrder.pv_ - reference, 6),
                      Examples::FmtFixed(firstOrder.result_["spot:EQ[AAA]"], 6), Examples::FmtFixed(firstOrder.result_["spot:EQ[BBB]"], 6), "-", "-",
                      "-", Examples::FmtMs(firstOrder.jitMs_)});
        table.AddRow({rhoStr, "MC AAD + d2", Examples::FmtFixed(aadPv, 6), Examples::FmtSignedFixed(aadPv - reference, 6),
                      Examples::FmtFixed(aadDeltaA, 6), Examples::FmtFixed(aadDeltaB, 6), Examples::FmtFixed(gammaA, 6),
                      Examples::FmtFixed(gammaB, 6), Examples::FmtFixed(volgaA, 6), Examples::FmtMs(aadMs)});
    }
    table.Print(std::cout, true);
    Examples::PrintFirstOrderComparisonTable(comparisons);
    return 0;
}
