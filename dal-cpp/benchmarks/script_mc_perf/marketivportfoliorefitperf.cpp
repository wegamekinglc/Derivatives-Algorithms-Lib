#include <cmath>
#include <iostream>
#include <string_view>

#include <dal/benchmarks/bench.hpp>
#include <dal/script/marketivscriptrefit.hpp>

#include "../../examples/models/market_iv_local_vol/marketivexample.hpp"
#include "marketivportfoliorefitperf.hpp"

namespace {
    using namespace Dal;
    using namespace Dal::Script;

    MarketIvScriptPortfolioRefitRequest_ Request(bool portfolio) {
        const auto fit = MarketIvExample::Fit();
        REQUIRE(fit.IsSuccess(), fit.Failure());
        const auto grid = MarketIvExample::Grid(fit.Snapshot(), 7, 5);
        REQUIRE(grid.IsSuccess(), grid.Failure());
        MarketIvScriptPortfolioRefitRequest_ request{fit.Snapshot(), grid.Request(), MarketIvExample::Settings(20), {}};
        request.valuation_.evaluationDate_ = MarketIvExample::Today();
        request.blocks_ = 4;
        request.pathsPerBlock_ = 128;
        request.quoteIds_ = portfolio ? Vector_<String_>{"0", "4", "10"} : Vector_<String_>{"4"};
        const size_t trades = portfolio ? 8 : 1;
        for (size_t i = 0; i < trades; ++i) {
            const String_ id(std::to_string(i));
            const String_ strike(std::to_string(96 + 2 * i));
            const auto product = Handle_<ScriptProductData_>(
                new ScriptProductData_(id, {Cell_(MarketIvExample::Today().AddDays(365))}, {"pay PAYS MAX(FIX(EQ[A]) - " + strike + ", 0)"}));
            request.trades_.push_back({id, product, i % 2 == 0 ? 1. : -.5});
        }
        return request;
    }

    Vector_<MarketIvScriptRefitRiskResult_> Independent(const MarketIvScriptPortfolioRefitRequest_& portfolio) {
        Vector_<MarketIvScriptRefitRiskResult_> results;
        results.reserve(portfolio.trades_.size());
        for (const auto& trade : portfolio.trades_) {
            const MarketIvScriptRefitRequest_ request{portfolio.snapshot_,  portfolio.grid_,       portfolio.model_,  trade.product_,
                                                      portfolio.valuation_, portfolio.simulation_, portfolio.blocks_, portfolio.pathsPerBlock_,
                                                      portfolio.quoteIds_,  portfolio.steps_,      portfolio.budget_};
            results.push_back(EvaluateMarketIvScriptRefitRisk(request));
        }
        return results;
    }

    void Verify(const MarketIvScriptPortfolioRefitRequest_& request,
                const MarketIvScriptPortfolioRefitRiskResult_& shared,
                const Vector_<MarketIvScriptRefitRiskResult_>& independent) {
        REQUIRE(shared.execution_.refits_ == shared.execution_.plannedRefits_ && shared.execution_.totalPaths_ == shared.execution_.plannedPaths_,
                "Portfolio quote sides were not all sampled");
        REQUIRE(shared.execution_.productEvaluations_ == shared.execution_.totalPaths_ * request.trades_.size(), "Wrong trade work count");
        for (size_t b = 0; b < request.blocks_; ++b) {
            double expected = 0.;
            for (size_t trade = 0; trade < independent.size(); ++trade)
                expected += request.trades_[trade].weight_ * independent[trade].baseBlockMeans_[b];
            REQUIRE(std::abs(shared.baseBlockMeans_[b] - expected) < 1e-10, "Shared paths disagree with individual base valuations");
        }
        for (size_t i = 0; i < shared.rows_.size(); ++i) {
            double expected = 0.;
            for (size_t trade = 0; trade < independent.size(); ++trade) {
                const auto& row = independent[trade].rows_[i];
                REQUIRE(row.slope_, "Individual quote slope unavailable");
                expected += request.trades_[trade].weight_ * *row.slope_;
            }
            const auto& row = shared.rows_[i].risk_;
            REQUIRE(row.slope_ && row.standardError_ && std::abs(*row.slope_ - expected) < 1e-8,
                    "Shared quote slope disagrees with individual refits");
        }
    }

    bool ValidArguments(int argc, char** argv) {
        if (argc != 4)
            return false;
        const std::string_view size = argv[2], mode = argv[3];
        return (size == "singleton" || size == "multiple") && (mode == "shared" || mode == "independent");
    }

    void PrintWork(const MarketIvScriptPortfolioRefitExecution_& work, size_t trades, bool shared) {
        const size_t factor = shared ? 1 : trades;
        std::cout << "WORK refits=" << work.refits_ * factor << " grids=" << work.grids_ * factor << " paths=" << work.totalPaths_ * factor
                  << " product_evaluations=" << work.productEvaluations_;
        if (shared)
            std::cout << " sampling_peak_workspace_bytes=" << work.samplingPeakWorkspaceBytes_;
        std::cout << '\n';
    }
} // namespace

int RunMarketIvPortfolioRefitProfile(int argc, char** argv) {
    if (!ValidArguments(argc, argv)) {
        std::cerr << "usage: script_mc_perf --market-iv-portfolio-refit singleton|multiple shared|independent\n";
        return 2;
    }
    const std::string_view size = argv[2], mode = argv[3];
    const auto request = Request(size == "multiple");
    const auto result = EvaluateMarketIvScriptPortfolioRefitRisk(request);
    Verify(request, result, Independent(request));
    const bool shared = mode == "shared";
    PrintWork(result.execution_, request.trades_.size(), shared);
    Bench::PrintHeader();
    Bench::Print(Bench::Run(std::string("market IV portfolio refit ") + std::string(size), [&] {
        if (shared) {
            const auto priced = EvaluateMarketIvScriptPortfolioRefitRisk(request);
            Bench::DoNotOptimize(&priced);
        } else {
            const auto priced = Independent(request);
            Bench::DoNotOptimize(&priced);
        }
    }));
    return 0;
}
