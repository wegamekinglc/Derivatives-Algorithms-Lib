#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include <dal/platform/platform.hpp>

#include <dal/math/distribution/black.hpp>
#include <dal/math/pde/earlyexercisepde.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/diagnostics.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>
#include <dal/utilities/timer.hpp>

#include "../../mccomparison.hpp"

using namespace std;
using namespace Dal;
using namespace Dal::Script;

namespace {
    //  Reference market of the LSMC acceptance suite: spot 100, vol 20%, rate 5%,
    //  no dividends, strike 100, maturity 18m. The zero-dividend grid keeps the
    //  early-exercise premium above half a percent of spot, so the checks below bite.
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

    //  Put exercisable on the given dates only (EXERCISE-only product, no PAYS)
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

    double GridCheck(const Vector_<Date_>& dates, const Comparison_& run) {
        const double coarse = PutPde(dates, run.coarseSteps_);
        const double fine = PutPde(dates, 2 * run.coarseSteps_);
        cout << "dates=" << dates.size() << " expiry=" << Date::ToString(dates.empty() ? MATURITY : dates.back())
             << " coarse=" << coarse << " fine=" << fine << " grid_change=" << fine - coarse << '\n';
        REQUIRE(std::fabs(fine - coarse) < 0.005, "PDE grid change exceeds the put fixture tolerance");
        return fine;
    }

    struct Estimate_ {
        double price_;
        double conditionalError_;
    };

    Estimate_ TrainAndPrice(const ScriptProductData_& product, const Comparison_& run, double spot, int degree, int seed) {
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
        return {value.aggregated_ / run.pricing_, *error};
    }

    void TrainingCheck(const Vector_<Date_>& dates, const Comparison_& run, double reference, int degree, double tolerance) {
        const auto product = PutOnExerciseDates(dates);
        Vector_<double> prices;
        for (int seed = 11; seed < 11 + run.seeds_; ++seed) {
            const auto estimate = TrainAndPrice(product, run, SPOT, degree, seed);
            cout << "dates=" << dates.size() << " degree=" << degree << " training_seed=" << seed << " price=" << estimate.price_
                 << " conditional_se=" << estimate.conditionalError_ << " price_minus_pde=" << estimate.price_ - reference << '\n';
            REQUIRE(std::fabs(estimate.price_ - reference) < tolerance, "LSMC put price disagrees with the same-calendar PDE");
            prices.push_back(estimate.price_);
        }
        const auto range = std::minmax_element(prices.begin(), prices.end());
        const double spread = *range.second - *range.first;
        cout << "dates=" << dates.size() << " degree=" << degree << " training_range=" << spread << '\n';
        REQUIRE(spread < 0.5 * tolerance, "Exercise training is unstable across seeds");
    }

    void SpotCheck(const Vector_<Date_>& dates, const Comparison_& run, double bump) {
        const auto product = PutOnExerciseDates(dates);
        const auto up = TrainAndPrice(product, run, SPOT + bump, 3, 11);
        const auto down = TrainAndPrice(product, run, SPOT - bump, 3, 11);
        const double delta = (up.price_ - down.price_) / (2.0 * bump);
        const int steps = 2 * run.coarseSteps_;
        const double reference = (PutPde(dates, steps, SPOT + bump) - PutPde(dates, steps, SPOT - bump)) / (2.0 * bump);
        cout << "dates=" << dates.size() << " spot_bump=" << bump << " retrained_delta=" << delta << " pde_delta=" << reference
             << " delta_difference=" << delta - reference << '\n';
        REQUIRE(std::fabs(delta - reference) < 0.01, "Retrained put delta disagrees with PDE repricing");
    }

    void CompareMethods(bool full) {
        const Comparison_ run = full ? Comparison_{600, 16384, 65536, 16, 4} : Comparison_{300, 4096, 8192, 4, 2};
        cout << setprecision(10) << "coarse_steps=" << run.coarseSteps_ << " fine_steps=" << 2 * run.coarseSteps_
             << " training=" << run.training_ << " paths_per_replicate=" << run.pricing_ << " replicates=" << run.replicates_
             << " pricing_seed=2468\n";
        const double terminal = GridCheck({MATURITY}, run);
        const double closed = EuropeanPut();
        const ScriptProductData_ payment("", {Cell_(MATURITY)}, {"pay PAYS " + PutPayoff()});
        const double mc = Simulate<double>(payment, run.pricing_, MonteCarloSettings_()).aggregated_ / run.pricing_;
        cout << "dates=1 closed_form=" << closed << " ordinary_mc=" << mc << '\n';
        REQUIRE(std::fabs(terminal - closed) < 0.001, "Terminal PDE disagrees with Black");
        REQUIRE(std::fabs(mc - closed) < 0.02, "Terminal MC disagrees with Black");

        const Vector_<Date_> twoDates{BERMUDAN_MID, MATURITY};
        TrainingCheck(twoDates, run, GridCheck(twoDates, run), 3, 0.01);
        for (double bump : {1.0, 0.5})
            SpotCheck(twoDates, run, bump);

        auto weekly = WeeklyDates();
        REQUIRE(weekly.size() == 78 && weekly.back().AddDays(1) == MATURITY, "Weekly put must end one day before maturity");
        const double reference = GridCheck(weekly, run);
        for (int degree : {3, 5})
            TrainingCheck(weekly, run, reference, degree, full ? 0.05 : 0.15);
        weekly.push_back(MATURITY);
        const double extended = GridCheck(weekly, run);
        const double continuous = GridCheck({}, run);
        cout << "added_date_value=" << extended - reference << " continuous_premium=" << continuous - extended << '\n';
        REQUIRE(reference < extended && extended < continuous, "Additional exercise rights lost value");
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

    Timer_ timer;

    timer.Reset();
    const double european = EuropeanPut();
    const int64_t europeanMs = timer.Elapsed<milliseconds>();

    //  A terminal PAYS uses ordinary Monte Carlo; no exercise-policy training is needed.
    const ScriptProductData_ europeanProduct("", {Cell_(MATURITY)}, {"pay PAYS " + PutPayoff()});
    timer.Reset();
    const SimResults_ europeanMcRes = Simulate<double>(europeanProduct, nPaths, simulation);
    const int64_t europeanMcMs = timer.Elapsed<milliseconds>();
    const double europeanMc = europeanMcRes.aggregated_ / static_cast<double>(nPaths);

    Examples::CompareFirstOrder("Terminal put", europeanProduct, Model(), nPaths, {}, simulation);
    auto europeanSecondOrder = simulation;
    europeanSecondOrder.secondOrderInputs_ = {"spot", "vol"};
    timer.Reset();
    const SimResults_ europeanAadRes = Simulate<AAD::Number_>(europeanProduct, nPaths, europeanSecondOrder);
    const int64_t europeanAadMs = timer.Elapsed<milliseconds>();
    const double europeanAad = europeanAadRes.aggregated_ / static_cast<double>(nPaths);

    const Vector_<Date_> bermudanDates = {BERMUDAN_MID, MATURITY};
    const ScriptProductData_ bermudanProduct = PutOnExerciseDates(bermudanDates);
    timer.Reset();
    const SimResults_ bermudanRes = Simulate<double>(bermudanProduct, nPaths, simulation);
    const int64_t bermudanMs = timer.Elapsed<milliseconds>();
    const double bermudan = bermudanRes.aggregated_ / static_cast<double>(nPaths);

    timer.Reset();
    const SimResults_ bermudanAadRes = Simulate<AAD::Number_>(bermudanProduct, nPaths, simulation);
    const int64_t bermudanAadMs = timer.Elapsed<milliseconds>();
    const double bermudanAad = bermudanAadRes.aggregated_ / static_cast<double>(nPaths);

    const auto weekly = WeeklyDates();
    const ScriptProductData_ americanProduct = PutOnExerciseDates(weekly);

    timer.Reset();
    const SimResults_ americanRes = Simulate<double>(americanProduct, nPaths, simulation);
    const int64_t americanMs = timer.Elapsed<milliseconds>();
    const double american = americanRes.aggregated_ / static_cast<double>(nPaths);

    timer.Reset();
    const SimResults_ aadRes = Simulate<AAD::Number_>(americanProduct, nPaths, simulation);
    const int64_t aadMs = timer.Elapsed<milliseconds>();
    const double americanAad = aadRes.aggregated_ / static_cast<double>(nPaths);
    Examples::CompareFirstOrder("Bermudan put", bermudanProduct, Model(), nPaths, {}, simulation);
    Examples::CompareFirstOrder("Weekly put", americanProduct, Model(), nPaths, {}, simulation);

    timer.Reset();
    const double pde = PutPde({}, 600);
    const int64_t pdeMs = timer.Elapsed<milliseconds>();

    //  The weekly grid and the two-date set are not nested, so their ordering is
    //  not a theorem — with these fixed seeds the gap is ~0.4; the guards catch
    //  gross regressions. The weekly premium over the European put clears the
    //  half-a-percent-of-spot bar, and immediate exercise at the first
    //  opportunity bounds the value from above. The PDE value prices continuous
    //  exercise, and the AAD replay must reproduce the weekly price within the
    //  simulation-noise tolerance, with one-sided greeks.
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

    //  The simulation diagnostic runs the same valuation and reports per-date
    //  regression and exercise statistics (dal.script-simulation/1).
    const String_ diagnostic = ExplainScriptSimulation(bermudanProduct, Model(), nPaths, ScriptValuationSettings_(), simulation);
    const string needle = "\"schema\":\"dal.script-simulation/1\"";
    REQUIRE(string(diagnostic.data(), diagnostic.size()).find(needle) != string::npos, "simulation diagnostic schema missing");

    Vector_<int> widths = {22, 14, 16, 12, 12, 12, 12, 12, 12, 14};
    cout << '\n' << string(70, '=') << "\n  American put pricing comparison\n" << string(70, '=') << "\n\n";
    cout << fixed << setprecision(4);
    cout << setw(widths[0]) << left << "Method" << setw(widths[1]) << right << "# of ex dates" << setw(widths[2]) << right << "Pricing paths"
         << setw(widths[2]) << right << "Training paths" << setw(widths[3]) << right << "price" << setw(widths[4]) << right << "premium"
         << setw(widths[5]) << right << "dP/dS" << setw(widths[6]) << right << "dP/dV" << setw(widths[7]) << right << "dP/dR" << setw(widths[8])
         << right << "dP/dDiv" << setw(widths[9]) << right << "Elapsed (ms)" << endl;
    cout << string(154, '-') << '\n';
    cout << setw(widths[0]) << left << "European (closed form)" << setw(widths[1]) << right << "-" << setw(widths[2]) << right << "-"
         << setw(widths[2]) << right << "-" << setw(widths[3]) << right << european << setw(widths[4]) << right << "-" << setw(widths[5]) << right
         << "-" << setw(widths[6]) << right << "-" << setw(widths[7]) << right << "-" << setw(widths[8]) << right << "-" << setw(widths[9]) << right
         << europeanMs << endl;
    cout << setw(widths[0]) << left << "European (MC)" << setw(widths[1]) << right << 0 << setw(widths[2]) << right << nPaths << setw(widths[2])
         << right << "-" << setw(widths[3]) << right << europeanMc << setw(widths[4]) << right << "-" << setw(widths[5]) << right << "-"
         << setw(widths[6]) << right << "-" << setw(widths[7]) << right << "-" << setw(widths[8]) << right << "-" << setw(widths[9]) << right
         << europeanMcMs << endl;
    cout << setw(widths[0]) << left << "European (MC AAD)" << setw(widths[1]) << right << 0 << setw(widths[2]) << right << nPaths << setw(widths[2])
         << right << "-" << setw(widths[3]) << right << europeanAad << setw(widths[4]) << right << "-" << setw(widths[5]) << right
         << europeanAadRes["spot"] << setw(widths[6]) << right << europeanAadRes["vol"] << setw(widths[7]) << right << europeanAadRes["rate"]
         << setw(widths[8]) << right << europeanAadRes["div"] << setw(widths[9]) << right << europeanAadMs << endl;
    cout << setw(widths[0]) << left << "Bermudan (2 dates)" << setw(widths[1]) << right << bermudanDates.size() << setw(widths[2]) << right << nPaths
         << setw(widths[2]) << right << trainingPaths << setw(widths[3]) << right << bermudan << setw(widths[4]) << right << bermudan - european
         << setw(widths[5]) << right << "-" << setw(widths[6]) << right << "-" << setw(widths[7]) << right << "-" << setw(widths[8]) << right << "-"
         << setw(widths[9]) << right << bermudanMs << endl;
    cout << setw(widths[0]) << left << "Bermudan (2 dates AAD)" << setw(widths[1]) << right << bermudanDates.size() << setw(widths[2]) << right
         << nPaths << setw(widths[2]) << right << trainingPaths << setw(widths[3]) << right << bermudanAad << setw(widths[4]) << right
         << bermudanAad - european << setw(widths[5]) << right << bermudanAadRes["spot"] << setw(widths[6]) << right << bermudanAadRes["vol"]
         << setw(widths[7]) << right << bermudanAadRes["rate"] << setw(widths[8]) << right << bermudanAadRes["div"] << setw(widths[9]) << right
         << bermudanAadMs << endl;
    cout << setw(widths[0]) << left << "American (weekly)" << setw(widths[1]) << right << weekly.size() << setw(widths[2]) << right << nPaths
         << setw(widths[2]) << right << trainingPaths << setw(widths[3]) << right << american << setw(widths[4]) << right << american - european
         << setw(widths[5]) << right << "-" << setw(widths[6]) << right << "-" << setw(widths[7]) << right << "-" << setw(widths[8]) << right << "-"
         << setw(widths[9]) << right << americanMs << endl;
    cout << setw(widths[0]) << left << "American (weekly AAD)" << setw(widths[1]) << right << weekly.size() << setw(widths[2]) << right << nPaths
         << setw(widths[2]) << right << trainingPaths << setw(widths[3]) << right << americanAad << setw(widths[4]) << right << americanAad - european
         << setw(widths[5]) << right << aadRes["spot"] << setw(widths[6]) << right << aadRes["vol"] << setw(widths[7]) << right << aadRes["rate"]
         << setw(widths[8]) << right << aadRes["div"] << setw(widths[9]) << right << aadMs << endl;
    cout << setw(widths[0]) << left << "American (PDE)" << setw(widths[1]) << right << "continuous" << setw(widths[2]) << right << "-"
         << setw(widths[2]) << right << "-" << setw(widths[3]) << right << pde << setw(widths[4]) << right << pde - european << setw(widths[5])
         << right << "-" << setw(widths[6]) << right << "-" << setw(widths[7]) << right << "-" << setw(widths[8]) << right << "-" << setw(widths[9])
         << right << pdeMs << endl;
    cout << string(154, '-') << "\n\n";
    cout << "European MC second order: Gamma=" << europeanAadRes.SecondOrder("spot") << ", Volga=" << europeanAadRes.SecondOrder("vol") << "\n";
    cout << "\nSimulation diagnostic (" << nPaths << " pricing paths, " << trainingPaths << " training paths, two-date Bermudan):\n"
         << string(diagnostic.data(), diagnostic.size()) << endl;

    return 0;
}
