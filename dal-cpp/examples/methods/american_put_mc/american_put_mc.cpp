#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <dal/platform/platform.hpp>

#include <dal/math/aad/engine.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/pde/earlyexercisepde.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/diagnostics.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace std;
using namespace Dal;
using namespace Dal::Script;

namespace {
    constexpr double SPOT = 100.0;
    constexpr double VOL = 0.20;
    constexpr double RATE = 0.05;
    constexpr double DIV = 0.0;
    constexpr double STRIKE = 100.0;

    const Date_ EVAL_DATE(2026, 9, 20);
    const Date_ BERMUDAN_MID(2027, 9, 20);
    const Date_ MATURITY(2028, 3, 20);

    constexpr int DEFAULT_PRICING_PATHS = 1 << 17;
    constexpr int MIN_TRAINING_PATHS = 1 << 12;

    int DefaultTrainingPaths(int pricingPaths) { return std::max(MIN_TRAINING_PATHS, pricingPaths / 8); }

    std::optional<int> PathCount(std::string_view text) {
        int count = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), count);
        if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() || count <= 0)
            return std::nullopt;
        return count;
    }

    void Usage(std::ostream& out) {
        out << "Usage: american_put_mc [pricing_paths [training_paths]]\n"
            << "       american_put_mc --compare [--full]\n"
            << "  Positive integers; defaults: pricing_paths=" << DEFAULT_PRICING_PATHS << ", training_paths=max(pricing_paths/8, "
            << MIN_TRAINING_PATHS << ")\n";
    }

    struct PathCounts_ {
        int pricing_ = DEFAULT_PRICING_PATHS;
        int training_ = DefaultTrainingPaths(DEFAULT_PRICING_PATHS);
    };

    std::optional<PathCounts_> ParsePaths(int argc, char* argv[]) {
        PathCounts_ counts;
        for (int i = 1; i < argc; ++i) {
            const auto count = PathCount(argv[i]);
            const bool pricing = i == 1;
            if (!count) {
                cerr << "Invalid " << (pricing ? "pricing_paths: " : "training_paths: ") << argv[i] << "; expected an integer in 1..2147483647\n";
                Usage(cerr);
                return std::nullopt;
            }
            if (pricing) {
                counts.pricing_ = *count;
                counts.training_ = DefaultTrainingPaths(*count);
            } else {
                counts.training_ = *count;
            }
        }
        return counts;
    }

    double YearFracTo(const Date_& date) { return static_cast<double>(date - EVAL_DATE) / 365.0; }

    Handle_<ModelData_> Model() { return Handle_<ModelData_>(new BSModelData_("bs", SPOT, VOL, RATE, DIV)); }

    double EuropeanPut() {
        const double maturity = YearFracTo(MATURITY);
        const double fwd = SPOT * std::exp((RATE - DIV) * maturity);
        return std::exp(-RATE * maturity) * Distribution::BlackOpt(fwd, VOL * std::sqrt(maturity), STRIKE, OptionType_::Value_::PUT);
    }

    String_ PutPayoff() { return "MAX(" + String_(std::to_string(STRIKE)) + " - spot(), 0.0)"; }

    ScriptProductData_ PutOnExerciseDates(const Vector_<Date_>& dates) {
        Vector_<Cell_> cells;
        for (const auto& d : dates)
            cells.emplace_back(d);
        const String_ text = "EXERCISE " + PutPayoff();
        return {"", cells, Vector_<String_>(dates.size(), text)};
    }

    template <class T_> SimResults_ Simulate(const ScriptProductData_& product, int nPaths, const MonteCarloSettings_& simulation) {
        return MCSimulation<T_>(product, Model(), nPaths, ScriptValuationSettings_(), simulation);
    }

    Vector_<Date_> WeeklyDates() {
        Vector_<Date_> weekly;
        for (int i = 1; i <= (MATURITY - EVAL_DATE) / 7; ++i)
            weekly.push_back(EVAL_DATE.AddDays(7 * i));
        return weekly;
    }

    double PutPde(const Vector_<Date_>& dates, int steps, double spot = SPOT) {
        const Date_ expiry = dates.empty() ? MATURITY : dates.back();
        const EarlyExerciseStyle_ style(dates.empty() ? "AMERICAN" : "BERMUDAN");
        PDE::EarlyExercisePdeRequest_ request;
        request.contract_ = {EVAL_DATE, expiry, STRIKE, OptionType_("PUT"), style, dates};
        request.market_ = {spot, VOL, {{expiry, RATE, DIV}}};
        auto& settings = request.settings_;
        settings.gridPoints_ = steps + 1;
        settings.upper_ = 3.0 * STRIKE;
        settings.ordinarySteps_ = steps;
        settings.theta_ = 0.5;
        settings.rannacherIntervals_ = 0;
        settings.numericPayloadBudgetBytes_ = steps > 600 ? 2ULL * 1024 * 1024 * 1024 : 256 * 1024 * 1024;
        settings.maxWorkUnits_ = 1000000000;
        const auto result = PDE::EvaluateEarlyExercisePde(request);
        REQUIRE(result.IsSuccess(), "Put PDE benchmark failed");
        return result.Price();
    }

    struct Comparison_ {
        int coarseSteps_;
        int training_;
        int pricing_;
        int replicates_;
        int seeds_;
    };

    double GridCheck(const Vector_<Date_>& dates, const Comparison_& run, Examples::Table_* gridTable) {
        Examples::ScopedClock_ clock;
        const double coarse = PutPde(dates, run.coarseSteps_);
        const double fine = PutPde(dates, 2 * run.coarseSteps_);
        const double ms = clock.ElapsedMs();
        gridTable->AddRow({dates.empty() ? "continuous" : std::to_string(dates.size()),
                           Date::ToString(dates.empty() ? MATURITY : dates.back()).c_str(), Examples::FmtFixed(coarse, 6),
                           Examples::FmtFixed(fine, 6), Examples::FmtSignedFixed(fine - coarse, 6), Examples::FmtMs(ms)});
        REQUIRE(std::fabs(fine - coarse) < 0.005, "PDE grid change exceeds the put fixture tolerance");
        return fine;
    }

    struct Estimate_ {
        double price_;
        double conditionalError_;
        double elapsedMs_;
    };

    Estimate_ TrainAndPrice(const ScriptProductData_& product, const Comparison_& run, double spot, int degree, int seed) {
        Examples::ScopedClock_ clock;
        MonteCarloSettings_ simulation;
        simulation.lsmcBasisDegree_ = degree;
        simulation.lsmcTrainingPaths_ = run.training_;
        simulation.lsmcRqmcReplicates_ = run.replicates_;
        simulation.lsmcTrainingSeed_ = seed;
        simulation.lsmcPricingSeed_ = 2468;
        AAD::BlackScholes_<double> model(spot, VOL, RATE, DIV);
        auto prepared = PrepareScript(product, &model, ScriptValuationSettings_(), simulation);
        LsmcDiagnostics_ diagnostic;
        const auto value = MCLsmcSimulation(prepared, &model, run.pricing_, &diagnostic);
        const auto error = diagnostic.ReplicateMeanStandardError();
        REQUIRE(error && std::isfinite(*error) && *error > 0.0, "Missing conditional pricing uncertainty");
        return {value.aggregated_ / run.pricing_, *error, clock.ElapsedMs()};
    }

    void TrainingCheck(const Vector_<Date_>& dates,
                       const Comparison_& run,
                       double reference,
                       int degree,
                       double tolerance,
                       Examples::Table_* trainTable) {
        const auto product = PutOnExerciseDates(dates);
        Vector_<double> prices;
        for (int seed = 11; seed < 11 + run.seeds_; ++seed) {
            const auto estimate = TrainAndPrice(product, run, SPOT, degree, seed);
            trainTable->AddRow({std::to_string(dates.size()), std::to_string(degree), std::to_string(seed), Examples::FmtFixed(estimate.price_, 6),
                                Examples::FmtFixed(estimate.conditionalError_, 6), Examples::FmtSignedFixed(estimate.price_ - reference, 6),
                                Examples::FmtMs(estimate.elapsedMs_)});
            REQUIRE(std::fabs(estimate.price_ - reference) < tolerance, "LSMC put price disagrees with the same-calendar PDE");
            prices.push_back(estimate.price_);
        }
        const auto range = std::minmax_element(prices.begin(), prices.end());
        const double spread = *range.second - *range.first;
        REQUIRE(spread < 0.5 * tolerance, "Exercise training is unstable across seeds");
    }

    void SpotCheck(const Vector_<Date_>& dates, const Comparison_& run, double bump, Examples::Table_* deltaTable) {
        Examples::ScopedClock_ clock;
        const auto product = PutOnExerciseDates(dates);
        const auto up = TrainAndPrice(product, run, SPOT + bump, 3, 11);
        const auto down = TrainAndPrice(product, run, SPOT - bump, 3, 11);
        const double delta = (up.price_ - down.price_) / (2.0 * bump);
        const int steps = 2 * run.coarseSteps_;
        const double reference = (PutPde(dates, steps, SPOT + bump) - PutPde(dates, steps, SPOT - bump)) / (2.0 * bump);
        const double ms = clock.ElapsedMs();
        deltaTable->AddRow({std::to_string(dates.size()), Examples::FmtFixed(bump, 2), Examples::FmtFixed(delta, 6),
                            Examples::FmtFixed(reference, 6), Examples::FmtSignedFixed(delta - reference, 6), Examples::FmtMs(ms)});
        REQUIRE(std::fabs(delta - reference) < 0.01, "Retrained put delta disagrees with PDE repricing");
    }

    void CompareMethods(bool full) {
        Examples::ScopedClock_ totalClock;
        const Comparison_ run = full ? Comparison_{600, 16384, 65536, 16, 4} : Comparison_{300, 4096, 8192, 4, 2};
        Examples::Table_ gridTable("PDE grid convergence check (coarse=" + std::to_string(run.coarseSteps_) +
                                       ", fine=" + std::to_string(2 * run.coarseSteps_) + ")",
                                   {Examples::LeftCol("Dates", 12), Examples::LeftCol("Expiry", 12), Examples::RightCol("Coarse PV", 12),
                                    Examples::RightCol("Fine PV", 12), Examples::RightCol("Grid change", 13), Examples::RightCol("Elapsed (ms)", 13)});
        Examples::Table_ trainTable("LSMC training stability check (training=" + std::to_string(run.training_) +
                                        ", pricing=" + std::to_string(run.pricing_) + " x " + std::to_string(run.replicates_) + ")",
                                    {Examples::RightCol("Dates", 6), Examples::RightCol("Degree", 7), Examples::RightCol("Seed", 6),
                                     Examples::RightCol("LSMC PV", 12), Examples::RightCol("Cond. SE", 12), Examples::RightCol("PV - PDE", 12),
                                     Examples::RightCol("Elapsed (ms)", 13)});
        Examples::Table_ deltaTable("Retrained spot Delta vs PDE",
                                    {Examples::RightCol("Dates", 6), Examples::RightCol("Bump", 8), Examples::RightCol("Retrained Delta", 16),
                                     Examples::RightCol("PDE Delta", 12), Examples::RightCol("Diff", 12), Examples::RightCol("Elapsed (ms)", 13)});

        const double terminal = GridCheck({MATURITY}, run, &gridTable);
        const double closed = EuropeanPut();
        const ScriptProductData_ payment("", {Cell_(MATURITY)}, {"pay PAYS " + PutPayoff()});
        const double mc = Simulate<double>(payment, run.pricing_, MonteCarloSettings_()).aggregated_ / run.pricing_;
        REQUIRE(std::fabs(terminal - closed) < 0.001, "Terminal PDE disagrees with Black");
        REQUIRE(std::fabs(mc - closed) < 0.02, "Terminal MC disagrees with Black");

        const Vector_<Date_> twoDates{BERMUDAN_MID, MATURITY};
        TrainingCheck(twoDates, run, GridCheck(twoDates, run, &gridTable), 3, 0.01, &trainTable);
        for (double bump : {1.0, 0.5})
            SpotCheck(twoDates, run, bump, &deltaTable);

        auto weekly = WeeklyDates();
        REQUIRE(weekly.size() == 78 && weekly.back().AddDays(1) == MATURITY, "Weekly put must end one day before maturity");
        const double reference = GridCheck(weekly, run, &gridTable);
        for (int degree : {3, 5})
            TrainingCheck(weekly, run, reference, degree, full ? 0.05 : 0.15, &trainTable);
        weekly.push_back(MATURITY);
        const double extended = GridCheck(weekly, run, &gridTable);
        const double continuous = GridCheck({}, run, &gridTable);
        REQUIRE(reference < extended && extended < continuous, "Additional exercise rights lost value");

        gridTable.Print(std::cout, true);
        trainTable.Print();
        deltaTable.Print();
        Examples::PrintPerformanceTable(
            {{"Total method comparison", AAD::CurrentEngine().c_str(), full ? "full grid" : "smoke grid", totalClock.ElapsedMs(),
              "added_date=" + Examples::FmtFixed(extended - reference, 6) + ", cont_prem=" + Examples::FmtFixed(continuous - extended, 6)}});
    }

    int RunComparison(int argc, char* argv[]) {
        if (argc == 3 && std::string_view(argv[2]) != "--full") {
            Usage(cerr);
            return 1;
        }
        Dal::RegisterAll_::Init();
        Global::Dates_::SetEvaluationDate(EVAL_DATE);
        CompareMethods(argc == 3);
        return 0;
    }
} // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        Usage(cout);
        return 0;
    }
    if (argc > 3) {
        Usage(cerr);
        return 1;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "--compare")
        return RunComparison(argc, argv);
    const auto counts = ParsePaths(argc, argv);
    if (!counts)
        return 1;
    const int nPaths = counts->pricing_;
    const int trainingPaths = counts->training_;
    MonteCarloSettings_ simulation;
    simulation.lsmcTrainingPaths_ = trainingPaths;

    Dal::RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(EVAL_DATE);

    Examples::ScopedClock_ clock;
    const double european = EuropeanPut();
    const double europeanMs = clock.ElapsedMs();

    const ScriptProductData_ europeanProduct("", {Cell_(MATURITY)}, {"pay PAYS " + PutPayoff()});
    clock.Reset();
    const SimResults_ europeanMcRes = Simulate<double>(europeanProduct, nPaths, simulation);
    const double europeanMcMs = clock.ElapsedMs();
    const double europeanMc = europeanMcRes.aggregated_ / static_cast<double>(nPaths);

    const auto termFirst = Examples::MeasureFirstOrder("Terminal put", europeanProduct, Model(), nPaths, {}, simulation);
    auto europeanSecondOrder = simulation;
    europeanSecondOrder.secondOrderInputs_ = {"spot", "vol"};
    clock.Reset();
    const SimResults_ europeanAadRes = Simulate<AAD::Number_>(europeanProduct, nPaths, europeanSecondOrder);
    const double europeanAadMs = clock.ElapsedMs();
    const double europeanAad = europeanAadRes.aggregated_ / static_cast<double>(nPaths);

    const Vector_<Date_> bermudanDates = {BERMUDAN_MID, MATURITY};
    const ScriptProductData_ bermudanProduct = PutOnExerciseDates(bermudanDates);
    clock.Reset();
    const SimResults_ bermudanRes = Simulate<double>(bermudanProduct, nPaths, simulation);
    const double bermudanMs = clock.ElapsedMs();
    const double bermudan = bermudanRes.aggregated_ / static_cast<double>(nPaths);

    const auto bermFirst = Examples::MeasureFirstOrder("Bermudan put (2 dates)", bermudanProduct, Model(), nPaths, {}, simulation);
    const SimResults_& bermudanAadRes = bermFirst.result_;
    const double bermudanAad = bermFirst.pv_;

    const auto weekly = WeeklyDates();
    const ScriptProductData_ americanProduct = PutOnExerciseDates(weekly);
    clock.Reset();
    const SimResults_ americanRes = Simulate<double>(americanProduct, nPaths, simulation);
    const double americanMs = clock.ElapsedMs();
    const double american = americanRes.aggregated_ / static_cast<double>(nPaths);

    const auto weeklyFirst = Examples::MeasureFirstOrder("American put (78 weekly)", americanProduct, Model(), nPaths, {}, simulation);
    const SimResults_& aadRes = weeklyFirst.result_;
    const double americanAad = weeklyFirst.pv_;

    clock.Reset();
    const double pde = PutPde({}, 600);
    const double pdeMs = clock.ElapsedMs();

    constexpr double MC_TOL = 0.05;
    REQUIRE(std::fabs(europeanMc - european) < MC_TOL, "European Monte Carlo and closed-form values disagree");
    REQUIRE(std::fabs(europeanAad - european) < MC_TOL, "European AAD and closed-form values disagree");
    REQUIRE(europeanAadRes["spot"] < 0.0, "European put delta must be negative");
    REQUIRE(europeanAadRes["vol"] > 0.0, "European put vega must be positive");
    REQUIRE(europeanAadRes.SecondOrder("spot") > 0.0 && std::isfinite(europeanAadRes.SecondOrder("vol")),
            "European put second-order risks must be finite and Gamma positive");
    REQUIRE(bermudan >= european - 1e-3, "Bermudan put below the European closed form");
    REQUIRE(std::fabs(bermudanAad - bermudan) < MC_TOL, "Bermudan AAD and non-AAD values disagree");
    REQUIRE(bermudanAadRes["spot"] < 0.0, "Bermudan put delta must be negative");
    REQUIRE(bermudanAadRes["vol"] > 0.0, "Bermudan put vega must be positive");
    REQUIRE(american >= bermudan - 1e-3, "weekly-exercise put below the two-date Bermudan");
    REQUIRE(american - european > 0.005 * SPOT, "early-exercise premium under the benchmark floor");
    REQUIRE(american <= STRIKE * std::exp(-RATE * YearFracTo(EVAL_DATE.AddDays(7))), "put above the discounted-strike bound");
    REQUIRE(pde >= bermudan - 1e-3, "PDE put below the two-date Bermudan");
    REQUIRE(std::fabs(american - pde) < MC_TOL, "weekly Monte Carlo and PDE values disagree");
    REQUIRE(std::fabs(americanAad - american) < MC_TOL, "AAD and non-AAD values disagree");
    REQUIRE(aadRes["spot"] < 0.0, "put delta must be negative");
    REQUIRE(aadRes["vol"] > 0.0, "put vega must be positive");

    const String_ diagnostic = ExplainScriptSimulation(bermudanProduct, Model(), nPaths, ScriptValuationSettings_(), simulation);
    const string needle = "\"schema\":\"dal.script-simulation/1\"";
    REQUIRE(string(diagnostic.data(), diagnostic.size()).find(needle) != string::npos, "simulation diagnostic schema missing");

    Examples::Table_ table("American put pricing comparison",
                           {Examples::LeftCol("Method", 24), Examples::RightCol("Ex dates", 10), Examples::RightCol("Pricing", 9),
                            Examples::RightCol("Training", 9), Examples::RightCol("Price", 10), Examples::RightCol("Premium", 10),
                            Examples::RightCol("dP/dS", 10), Examples::RightCol("dP/dV", 10), Examples::RightCol("dP/dR", 10),
                            Examples::RightCol("dP/dDiv", 10), Examples::RightCol("Time (ms)", 11)});
    const auto fmt = [](double v) { return Examples::FmtFixed(v, 4); };
    table.AddRow({"European (closed form)", "-", "-", "-", fmt(european), "-", "-", "-", "-", "-", Examples::FmtMs(europeanMs)});
    table.AddRow({"European (MC)", "0", std::to_string(nPaths), "-", fmt(europeanMc), "-", "-", "-", "-", "-", Examples::FmtMs(europeanMcMs)});
    table.AddRow({"European (MC AAD JIT)", "0", std::to_string(nPaths), "-", fmt(termFirst.pv_), "-", fmt(termFirst.result_["spot"]),
                  fmt(termFirst.result_["vol"]), fmt(termFirst.result_["rate"]), fmt(termFirst.result_["div"]), Examples::FmtMs(termFirst.jitMs_)});
    table.AddRow({"European (MC AAD + d2)", "0", std::to_string(nPaths), "-", fmt(europeanAad), "-", fmt(europeanAadRes["spot"]),
                  fmt(europeanAadRes["vol"]), fmt(europeanAadRes["rate"]), fmt(europeanAadRes["div"]), Examples::FmtMs(europeanAadMs)});
    table.AddRow({"Bermudan (2 dates)", std::to_string(bermudanDates.size()), std::to_string(nPaths), std::to_string(trainingPaths), fmt(bermudan),
                  fmt(bermudan - european), "-", "-", "-", "-", Examples::FmtMs(bermudanMs)});
    table.AddRow({"Bermudan (2 dates JIT)", std::to_string(bermudanDates.size()), std::to_string(nPaths), std::to_string(trainingPaths),
                  fmt(bermudanAad), fmt(bermudanAad - european), fmt(bermudanAadRes["spot"]), fmt(bermudanAadRes["vol"]),
                  fmt(bermudanAadRes["rate"]), fmt(bermudanAadRes["div"]), Examples::FmtMs(bermFirst.jitMs_)});
    table.AddRow({"American (78 weekly)", std::to_string(weekly.size()), std::to_string(nPaths), std::to_string(trainingPaths), fmt(american),
                  fmt(american - european), "-", "-", "-", "-", Examples::FmtMs(americanMs)});
    table.AddRow({"American (78 weekly JIT)", std::to_string(weekly.size()), std::to_string(nPaths), std::to_string(trainingPaths),
                  fmt(americanAad), fmt(americanAad - european), fmt(aadRes["spot"]), fmt(aadRes["vol"]), fmt(aadRes["rate"]), fmt(aadRes["div"]),
                  Examples::FmtMs(weeklyFirst.jitMs_)});
    table.AddRow({"American (PDE)", "continuous", "-", "-", fmt(pde), fmt(pde - european), "-", "-", "-", "-", Examples::FmtMs(pdeMs)});
    table.Print(std::cout, true);

    Examples::Table_ secTable("European MC selected second-order risk",
                              {Examples::LeftCol("Measure", 18), Examples::RightCol("Value", 16)});
    secTable.AddRow({"Gamma (d2PV/dS2)", ExampleFloat(europeanAadRes.SecondOrder("spot"), 8)});
    secTable.AddRow({"Volga (d2PV/dV2)", ExampleFloat(europeanAadRes.SecondOrder("vol"), 8)});
    secTable.Print();

    Examples::PrintFirstOrderComparisonTable({termFirst, bermFirst, weeklyFirst});
    return 0;
}
