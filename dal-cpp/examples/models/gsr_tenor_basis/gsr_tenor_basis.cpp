#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/platform/platform.hpp>

#include <dal/model/gsr.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/json.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28);
    const Date_ FIXING(2027, 9, 28);
    constexpr double MARKET = 2.183146004112445;
    constexpr int PATHS = 65536;

    Handle_<GSRBasisModelData_> Model(double sigma) {
        Matrix_<> projection(2, 2, 0.);
        projection(0, 1) = -.072;
        projection(1, 1) = -.08;
        const Handle_<GSRCurveData_> curve(new GSRCurveData_("USD", TODAY, "USD", {TODAY, TODAY.AddDays(730)}, {0., -.06}, {"3M", "6M"}, projection));
        Matrix_<> g(2, 1, .012), h(2, 1, 1.), rho(2, 2, -.35);
        g(1, 0) = sigma;
        h(1, 0) = 0.;
        rho(0, 0) = rho(1, 1) = 1.;
        const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", {"OIS", "basis3M"}, {TODAY}, g, {TODAY}, h, rho));
        const Handle_<MultiFactorGSRModelData_> rates(new MultiFactorGSRModelData_("rates", curve, vol));
        return Handle_<GSRBasisModelData_>(new GSRBasisModelData_("tenor", rates, {"3M"}, {"basis3M"}));
    }

    void ShowShocks(const GSRBasisModelData_& data) {
        AAD::GSR_<> model(data);
        Vector_<AAD::SampleDef_> defs(1);
        defs[0].indexNames_ = {"IR[USD,LIBOR_3M_LCH,2027-09-30]", "IR[USD,LIBOR_6M_LCH,2027-09-30]", "IR[USD,DF,2027-12-30]"};
        model.Allocate({1.}, defs);
        model.Init({1.}, defs);
        AAD::Scenario_<> path;
        AAD::AllocatePath(defs, path);

        Examples::Table_ table("Independent basis shock at fixed OIS normal",
                               {Examples::RightCol("Normal", 8), Examples::RightCol("3M (%)", 12), Examples::RightCol("6M (%)", 12),
                                Examples::RightCol("OIS discount", 14)});
        for (double z : {-1., 0., 1.}) {
            model.GeneratePath({0., z}, &path);
            const auto& values = path[0].observations_;
            table.AddRow({ExampleFloat(z, 1), ExampleFloat(100. * values[0], 6), ExampleFloat(100. * values[1], 6), ExampleFloat(values[2], 9)});
        }
        table.Print(std::cout, true);
    }

    template <class T_> Script::SimResults_ Price(const Script::ScriptProductData_& product, double sigma, bool compiled) {
        Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        Script::MonteCarloSettings_ settings;
        settings.compiled_ = compiled;
        return Script::MCSimulation<T_>(product, handle_cast<ModelData_>(Model(sigma)), PATHS, valuation, settings);
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const double scale = 1.e6 * std::exp(-.03 * 367. / 365.);
    const double sigma = std::sqrt(std::log1p(MARKET / scale));
    ShowShocks(*Model(sigma));

    const Script::ScriptProductData_ product("spread variance", {Cell_("BETA0"), Cell_(FIXING)},
                                             {"1.0014970098131177",
                                              "GROWTH = 1 + (91 / 360) * FIX(IR[USD,LIBOR_3M_LCH,2027-09-30]) "
                                              "CHANGE = GROWTH * FIX(IR[USD,DF,2027-12-30]) / FIX(IR[USD,DF,2027-09-30]) / BETA0 - 1 "
                                              "PAY PAYS 1000000 * CHANGE * CHANGE ON 2027-09-30"});
    const auto script = handle_cast<Script::ScriptProductData_>(JSON::ReadString(JSON::WriteString(product), false));
    const auto pv = [&](double vol, bool compiled) { return Price<double>(*script, vol, compiled).aggregated_ / PATHS; };
    const auto [interpreted, interpMs] = Examples::TimedOnce([&] { return pv(sigma, false); });
    const auto [compiled, compMs] = Examples::TimedMedian([&] { return pv(sigma, true); }, 1, 3);
    Script::ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const auto paired = Examples::MeasureFirstOrder("3M spread variance", *script, handle_cast<ModelData_>(Model(sigma)), PATHS, valuation);
    const auto& aad = paired.result_;
    const double risk = 1.e-4 * aad["g:basis3M:2026-09-28"];
    const double bump = 1.e-6;
    const auto [fd, fdMs] = Examples::TimedOnce([&] { return 1.e-4 * (pv(sigma + bump, true) - pv(sigma - bump, true)) / (2. * bump); });
    const double exact = 1.e-4 * scale * std::exp(sigma * sigma) * 2. * sigma;

    REQUIRE(std::abs(sigma - .0015) < 1.e-12, "Incorrect spread volatility");
    REQUIRE(std::abs(interpreted - compiled) < 1.e-9 && std::abs(aad.aggregated_ / PATHS - compiled) < 1.e-9, "Script price mismatch");
    REQUIRE(std::abs(compiled - MARKET) < .005 && std::abs(risk - exact) < .001, "Spread variance outside sampling budget");
    REQUIRE(std::abs(risk - fd) < 1.e-7, "Basis risk differs from common-path bumps");

    Examples::Table_ priceTable("3M spread variance valuation (" + std::to_string(PATHS) + " Sobol paths, fixed curves and correlation)",
                                {Examples::RightCol("Vol (bp)", 10), Examples::RightCol("Quote USD", 12), Examples::RightCol("Interpreted", 12),
                                 Examples::RightCol("Compiled", 12), Examples::RightCol("AAD JIT", 12), Examples::RightCol("Error USD", 12)});
    priceTable.AddRow({ExampleFloat(sigma * 1.e4), ExampleFloat(MARKET, 6), ExampleFloat(interpreted, 6), ExampleFloat(compiled, 6),
                       ExampleFloat(paired.pv_, 6), Examples::FmtSignedFixed(compiled - MARKET, 6)});
    priceTable.Print();

    Examples::Table_ riskTable("Basis volatility sensitivity (USD/bp)",
                               {Examples::LeftCol("Method", 20), Examples::RightCol("Sensitivity", 14), Examples::RightCol("vs Analytic", 14)});
    riskTable.AddRow({"Analytic", ExampleFloat(exact, 6), Examples::FmtFixed(0.0, 6)});
    riskTable.AddRow({"AAD (JIT)", ExampleFloat(risk, 6), Examples::FmtSignedFixed(risk - exact, 6)});
    riskTable.AddRow({"Central bump (FD)", ExampleFloat(fd, 6), Examples::FmtSignedFixed(fd - exact, 6)});
    riskTable.Print();

    Examples::PrintFirstOrderComparisonTable({paired});
    Examples::PrintPerformanceTable({{"MC tree double", "tree", std::to_string(PATHS) + " paths", interpMs, ""},
                                     {"MC compiled double", "bytecode", std::to_string(PATHS) + " paths", compMs, "median of 3"},
                                     {"MC 1st-order AAD", aad.aad_.engine_.c_str(), std::to_string(PATHS) + " paths", paired.jitMs_,
                                      Examples::Execution(aad.aad_)},
                                     {"Central FD bump (2x)", "bytecode", std::to_string(PATHS) + " x 2", fdMs, ""}});
    return 0;
}
