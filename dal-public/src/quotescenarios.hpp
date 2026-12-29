#pragma once

#include <dal-public/src/portfolioscenarios.hpp>
#include <dal/model/marketivlocalvol.hpp>

namespace Dal {
    struct ScenarioCurve_ {
        String_ componentKey_;
        CurveCalibrationSpec_ spec_;
        Vector_<String_> quoteIds_;
    };

    struct ScenarioSurface_ {
        String_ id_;
        MarketIvFitRequest_ fit_;
        MarketIvDupireRequest_ grid_;
        MarketIvLocalVolModelSettings_ settings_;
    };

    struct ScenarioScript_ {
        String_ id_, surfaceId_;
        Handle_<Script::ScriptProductData_> product_;
    };

    struct QuoteScenarioPortfolio_ {
        ScenarioPortfolio_ positions_;
        Vector_<ScenarioCurve_> curves_;
        Vector_<ScenarioSurface_> surfaces_;
        Vector_<ScenarioScript_> scripts_;
        int paths_ = 65536;
    };

    struct RateQuoteShift_ {
        String_ componentKey_, quoteId_;
        double amount_ = 0.0;
    };

    struct SurfaceQuoteShift_ {
        String_ surfaceId_, quoteId_;
        double amount_ = 0.0;
    };

    struct VolatilityShift_ {
        String_ optionId_;
        double amount_ = 0.0;
    };

    using QuoteShift_ = std::variant<RateQuoteShift_, SurfaceQuoteShift_, SpotShift_, VolatilityShift_>;

    struct QuoteScenarioStep_ {
        QuoteShift_ shift_;
        String_ unit_;
        double before_, after_;
    };

    struct QuoteScenarioReport_ {
        QuoteScenarioPortfolio_ base_;
        Vector_<QuoteScenarioStep_> steps_;
        Vector_<ScenarioTradeResult_> trades_;
        std::map<String_, double> changesByCurrency_;
        Vector_<String_> refittedCurves_, refittedSurfaces_, retrainedTrades_;
        bool recalibrated_ = false, retrained_ = false;
    };

    [[nodiscard]] QuoteScenarioReport_ RevaluePortfolioWithRefit(const QuoteScenarioPortfolio_& portfolio, const Vector_<QuoteShift_>& shifts);
    [[nodiscard]] Vector_<QuoteScenarioReport_> RevaluePortfolioWithRefitBatch(const QuoteScenarioPortfolio_& portfolio,
                                                                               const Vector_<Vector_<QuoteShift_>>& scenarios);
} // namespace Dal
