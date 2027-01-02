#include <cmath>
#include <iostream>
#include <string>

#include <dal/platform/platform.hpp>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/portfolioscenarios.hpp>
#include <dal-public/src/scenariodetail.hpp>
#include <dal/benchmarks/bench.hpp>
#include <dal/indice/indexpath.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/script/preparation.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2025, 1, 15), END(2026, 1, 15);

    template <class F_> void Measure(const std::string& label, int count, const F_& evaluate) {
        Bench::Print(Bench::Run(label, [&]() {
            const auto value = evaluate();
            Bench::DoNotOptimize(&value);
        }, 3, 10, count));
    }

    void History(int size) {
        IndexPathHistorical_ path;
        for (int i = 0; i < size; ++i)
            path.fixings_.emplace(DateTime_(TODAY.AddDays(i), 0.0), 100.0 + i);
        const MarketFixingSnapshot_::values_t values{{"EQ[A]", path.fixings_}};
        const auto suffix = " N=" + std::to_string(size);
        const DateTime_ start(TODAY, 0.0), end(TODAY.AddDays(size), 0.0);
        const auto maximum = [&]() { return path.Extremum(true, start, end, 1.0, {0.0, 1000.0}); };
        const auto snapshot = [&]() { return MarketFixingSnapshot_(values); };
        REQUIRE(maximum() == 99.0 + size && snapshot().Require("EQ[A]", start, "history") == 100.0, "Invalid historical inputs");
        Measure("Historical maximum" + suffix, 100000 / size, maximum);
        Measure("Fixing snapshot" + suffix, 20000 / size, snapshot);
    }

    void Preparation(bool historical) {
        const Date_ event = TODAY.AddDays(historical ? -1 : 1);
        const Script::ScriptProductData_ product("", {Cell_(event)}, {"pay PAYS FIX(EQ[A]) ON 2026-01-15"});
        Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        if (historical)
            valuation.fixings_ = Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_({{"EQ[A]", {{DateTime_(event), 77.0}}}}));
        AAD::BlackScholes_<double> model(100.0, 0.2, 0.05, 0.0);
        const auto prepare = [&]() { return Script::PrepareScript(product, &model, valuation, {}); };
        const auto prepared = prepare();
        REQUIRE(prepared.EventDates().size() == 1 && prepared.EventDates().front() == (historical ? TODAY : event), "Wrong settlement row");
        Measure(historical ? "Prepare fixed unpaid" : "Prepare future fixing", 100, prepare);
    }

    ScenarioPortfolio_ Portfolio(int count) {
        ScenarioPortfolio_ portfolio;
        portfolio.market_.valuationTime_ = DateTime_(TODAY, 9);
        portfolio.market_.resultCurrency_ = Ccy_("USD");
        portfolio.market_.curveComponents_["usd"] = DiscountLogDFNew("usd", "USD", {TODAY, END}, {0., -0.02});
        RateLegConvention_ leg;
        leg.paymentFrequency_ = PeriodLength_("1M");
        leg.businessDayConvention_ = leg.paymentConvention_ = BizDayConvention_("Unadjusted");
        RateIndexConvention_ index;
        index.forecastTenor_ = leg.paymentFrequency_;
        const FixedFloatTradeTerms_ terms{100000., 0.05, true, leg, leg, index, {"USD-1M", 11, 0}, "usd", "usd"};
        const auto model = NewBSModelData("BS", 100., 0.2, 0.05, 0.);
        for (int i = 0; i < count; ++i) {
            const auto label = String::FromInt(i);
            portfolio.swaps_.push_back({"swap" + label, RateInstrumentType_("IRS"), TODAY, TODAY.AddDays(15), Date_(2025, 4, 30),
                                        Ccy_("USD"), IrsTradeTerms_{terms}});
            portfolio.options_.push_back({"put" + label, Ccy_("USD"), {OptionType_("PUT"), 100., {END}}, model});
        }
        return portfolio;
    }

    void Scenarios(int count) {
        const auto portfolio = Portfolio(count);
        const Vector_<ScenarioShift_> shifts{LogDiscountShift_{"usd", END, 1.e-7}, SpotShift_{"put0", 1., 1.e-5}};
        const auto estimate = [&]() { return EstimatePortfolioChange(portfolio, shifts); };
        const auto full = [&]() { return RevaluePortfolio(portfolio, shifts); };
        const double change = full().changesByCurrency_.at("USD");
        REQUIRE(std::abs(change) > 1.e-6 && std::abs(estimate().changesByCurrency_.at("USD") - change) < 1.e-7, "Unreconciled scenario");
        const auto suffix = " IRS + put pairs=" + std::to_string(count);
        Measure("Estimate" + suffix, 64 / count, estimate);
        Measure("Revalue" + suffix, 64 / count, full);
    }

    void CheckScenarioPrices(const ScenarioReport_& actual, const ScenarioReport_& expected, size_t count) {
        REQUIRE(actual.trades_.size() == count && expected.trades_.size() == count, "Missing option price");
        for (size_t i = 0; i < count; ++i) {
            const auto& row = actual.trades_[i];
            const auto& reference = expected.trades_[i];
            REQUIRE(row.id_ == reference.id_ && row.value_ && reference.value_ && std::abs(*row.value_ - *reference.value_) <= 1e-11,
                    "Batch price differs from single scenario for " + reference.id_);
        }
    }

    void BatchScenarios(size_t count, double vol, const std::string& path) {
        ScenarioPortfolio_ portfolio;
        portfolio.market_.valuationTime_ = DateTime_(TODAY, 9);
        portfolio.market_.resultCurrency_ = Ccy_("USD");
        Vector_<Vector_<ScenarioShift_>> scenarios(2);
        for (size_t i = 0; i < count; ++i) {
            const auto id = "opt" + String::FromInt(static_cast<int>(i));
            const double strike = 100.0 + i;
            const auto model = NewBSModelData("BS", strike - 1.0, vol, 0.0, 0.0);
            portfolio.options_.push_back({id, Ccy_("USD"), {OptionType_(i % 2 ? "PUT" : "CALL"), strike, {END}}, model});
            scenarios[0].push_back(SpotShift_{id, 1.0, 1.0});
        }
        const auto batch = [&]() { return RevaluePortfolioBatch(portfolio, scenarios); };
        const auto separate = [&]() {
            Vector_<ScenarioReport_> reports;
            reports.reserve(scenarios.size());
            for (const auto& shifts : scenarios)
                reports.push_back(RevaluePortfolio(portfolio, shifts));
            return reports;
        };
        const auto actual = batch();
        const auto expected = separate();
        REQUIRE(actual.size() == scenarios.size(), "Missing batch scenario");
        for (size_t s = 0; s < scenarios.size(); ++s)
            CheckScenarioPrices(actual[s], expected[s], count);
        const auto suffix = " options=" + std::to_string(count) + (IsZero(vol) ? " near-zero vol" : " vol=0.2");
        Measure("Batch " + path + suffix, 64, batch);
        Measure("Separate" + suffix, 64, separate);
    }
} // namespace

int main(int argc, char* argv[]) {
    const std::string mode = argc == 2 ? argv[1] : "";
    if (mode != "history" && mode != "preparation" && mode != "portfolio" && mode != "batch") {
        std::cerr << "Usage: valuation_perf history|preparation|portfolio|batch\n";
        return 1;
    }
    InitGlobalData();
    Bench::PrintHeader();
    if (mode == "history") {
        History(1);
        History(250);
    } else if (mode == "preparation") {
        Preparation(false);
        Preparation(true);
    } else if (mode == "batch") {
        const auto* kernel = ScenarioDetail::CachedBlackBatchKernel();
        const size_t lanes = kernel ? kernel->lanes_ : sizeof(AAD::Jit::Pack_) / sizeof(double);
        BatchScenarios(lanes - 1, 0.2, "scalar");
        BatchScenarios(lanes + 1, 0.2, kernel ? "SIMD" : "scalar");
        BatchScenarios(lanes + 1, 1e-14, "fallback");
    } else {
        Scenarios(1);
        Scenarios(32);
    }
}
