#pragma once

#include <dal/model/marketivlocalvol.hpp>
#include <dal/script/preparation.hpp>

namespace Dal::Script {
    struct MarketIvScriptRefitBudget_ {
        size_t maxSelectedQuotes_ = 32, maxScenarios_ = 65, maxTotalPaths_ = 1U << 26;
        size_t maxModelRowEvaluations_ = 320000000, workspaceBudgetBytes_ = 1U << 30;
    };

    struct MarketIvScriptRefitRequest_ {
        MarketIvCalibrationSnapshot_ snapshot_;
        MarketIvDupireRequest_ grid_;
        MarketIvLocalVolModelSettings_ model_;
        Handle_<ScriptProductData_> product_;
        ScriptValuationSettings_ valuation_;
        MonteCarloSettings_ simulation_ = [] {
            MonteCarloSettings_ settings;
            settings.rsg_ = "mrg32";
            settings.normalPrecision_ = "Precise";
            return settings;
        }();
        size_t blocks_ = 16, pathsPerBlock_ = 1024;
        Vector_<String_> quoteIds_;
        Vector_<> steps_;
        MarketIvScriptRefitBudget_ budget_;
    };

    struct MarketIvScriptRefitRow_ {
        size_t quoteIndex_;
        String_ id_;
        MarketIvQuoteType_ quoteType_;
        String_ inputUnit_;
        double step_, forward_, discount_;
    };

    struct MarketIvScriptRiskSide_ {
        std::optional<double> pv_;
        std::optional<int> selectedStart_;
        std::optional<bool> regimeChanged_;
        String_ fitStatus_, failureStage_, failure_, modelIdentity_;
    };

    struct MarketIvScriptRiskRow_ {
        MarketIvScriptRefitRow_ quote_;
        String_ currency_, status_;
        double basePv_ = 0.;
        MarketIvScriptRiskSide_ plus_, minus_;
        std::optional<double> slope_, standardError_;
    };

    struct MarketIvScriptRefitExecution_ {
        size_t blocks_, pathsPerBlock_, refits_, grids_, scenarios_, totalPaths_, samplingPeakWorkspaceBytes_;
    };

    struct MarketIvScriptRefitRiskResult_ {
        Vector_<MarketIvScriptRiskRow_> rows_;
        Vector_<> baseBlockMeans_;
        MarketIvScriptRefitExecution_ execution_{};
    };

    [[nodiscard]] MarketIvScriptRefitRiskResult_ EvaluateMarketIvScriptRefitRisk(const MarketIvScriptRefitRequest_& request);

    struct MarketIvScriptPortfolioRefitTrade_ {
        String_ id_;
        Handle_<ScriptProductData_> product_;
        double weight_ = 1.;
    };

    struct MarketIvScriptPortfolioRefitBudget_ : MarketIvScriptRefitBudget_ {
        size_t maxTrades_ = 256;
        size_t maxProductEvaluations_ = 1U << 28;
    };

    struct MarketIvScriptPortfolioRefitRequest_ {
        MarketIvCalibrationSnapshot_ snapshot_;
        MarketIvDupireRequest_ grid_;
        MarketIvLocalVolModelSettings_ model_;
        Vector_<MarketIvScriptPortfolioRefitTrade_> trades_;
        ScriptValuationSettings_ valuation_;
        MonteCarloSettings_ simulation_ = [] {
            MonteCarloSettings_ settings;
            settings.rsg_ = "mrg32";
            settings.normalPrecision_ = "Precise";
            return settings;
        }();
        size_t blocks_ = 16, pathsPerBlock_ = 1024;
        Vector_<String_> quoteIds_;
        Vector_<> steps_;
        MarketIvScriptPortfolioRefitBudget_ budget_;
    };

    struct MarketIvScriptPortfolioRefitRiskRow_ {
        MarketIvScriptRiskRow_ risk_;
        String_ plusFailureTradeId_, minusFailureTradeId_, pairedStatisticsFailure_;
    };

    struct MarketIvScriptPortfolioRefitExecution_ : MarketIvScriptRefitExecution_ {
        size_t activeTrades_ = 0, productEvaluations_ = 0;
        size_t plannedRefits_ = 0, plannedScenarios_ = 0, plannedPaths_ = 0, plannedProductEvaluations_ = 0;
    };

    struct MarketIvScriptPortfolioRefitRiskResult_ {
        double basePv_ = 0.;
        String_ currency_;
        Vector_<MarketIvScriptPortfolioRefitRiskRow_> rows_;
        Vector_<> baseBlockMeans_, simulationTimes_;
        MarketIvScriptPortfolioRefitExecution_ execution_{};
    };

    [[nodiscard]] MarketIvScriptPortfolioRefitRiskResult_
    EvaluateMarketIvScriptPortfolioRefitRisk(const MarketIvScriptPortfolioRefitRequest_& request);
} // namespace Dal::Script
