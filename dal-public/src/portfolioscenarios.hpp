#pragma once

#include <dal-public/src/curvepricing.hpp>
#include <dal-public/src/pricingmethods.hpp>

namespace Dal {
    struct ScenarioOption_ {
        String_ id_;
        Ccy_ currency_;
        EquityVanilla_ contract_;
        Handle_<ModelData_> model_;
    };

    struct ScenarioPortfolio_ {
        RatePricingMarket_ market_;
        Vector_<RateTradeDefinition_> swaps_;
        Vector_<ScenarioOption_> options_;
    };

    struct SpotShift_ {
        String_ optionId_;
        double multiplier_ = 1.0;
        double amount_ = 0.0;
    };

    struct LogDiscountShift_ {
        String_ componentKey_;
        Date_ nodeDate_;
        double amount_ = 0.0;
    };

    using ScenarioShift_ = std::variant<SpotShift_, LogDiscountShift_>;

    struct ScenarioStep_ {
        ScenarioShift_ shift_;
        double before_, after_;
    };

    struct ScenarioTradeResult_ {
        String_ id_;
        Ccy_ currency_;
        std::optional<double> base_, value_, change_;
        String_ error_;
    };

    struct ScenarioReport_ {
        ScenarioPortfolio_ base_;
        bool firstOrder_ = false, recalibrated_ = false, retrained_ = false;
        Vector_<ScenarioStep_> steps_;
        Vector_<ScenarioTradeResult_> trades_;
        std::map<String_, double> changesByCurrency_;
    };

    [[nodiscard]] ScenarioReport_ EstimatePortfolioChange(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts);
    [[nodiscard]] ScenarioReport_ RevaluePortfolio(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts);
    [[nodiscard]] Vector_<ScenarioReport_> EstimatePortfolioChangeBatch(const ScenarioPortfolio_& portfolio,
                                                                        const Vector_<Vector_<ScenarioShift_>>& scenarios);
    [[nodiscard]] Vector_<ScenarioReport_> RevaluePortfolioBatch(const ScenarioPortfolio_& portfolio,
                                                                 const Vector_<Vector_<ScenarioShift_>>& scenarios);
} // namespace Dal
