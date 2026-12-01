#include <cmath>
#include <iostream>
#include <type_traits>

#ifdef DAL_TEST_PUBLIC_PDE_RISK
#include <dal-public/src/earlyexercisepderisk.hpp>
#include <dal-public/src/marketivearlyexercisepde.hpp>
using namespace Dal;
static_assert(std::is_same_v<EarlyExercisePdeRiskRecord_, Dal::PDE::EarlyExercisePdeRiskRecord_>);
#else
#include <dal/math/pde/earlyexercisepderisk.hpp>
#include <dal/math/pde/marketivearlyexercisepde.hpp>
using namespace Dal;
using namespace Dal::PDE;
#endif

namespace {
    bool MarketIvPrice(Date_ today, Date_ maturity, const EarlyExercisePdeRequest_& legacy) {
        const auto market = NewFlatMarketIvMarket(today, 100., 0.05, 0.03, {maturity});
        MarketIvQuote_ quote;
        quote.id_ = "atm";
        quote.expiry_ = maturity;
        quote.strike_ = market.Terms()[0].forward_;
        quote.optionType_ = OptionType_("CALL");
        quote.quoteType_ = MarketIvQuoteType_("DECIMAL_IV");
        quote.mid_ = 0.2;
        const auto fit = FitMarketIvSurface({market, {quote}, {}});
        if (!fit.IsSuccess())
            return false;
        const auto grid = CalibrateMarketIvDupire(fit.Snapshot(), {{80., 100., 120.}, {1.}, {}});
        if (!grid.IsSuccess())
            return false;
        const auto result = EvaluateMarketIvEarlyExercisePde({legacy.contract_, grid, legacy.settings_});
        if (!result.IsSuccess() || result.CoefficientEvaluations() != 78)
            return false;
        return std::abs(result.Price() - EvaluateEarlyExercisePde(legacy).Price()) <= 1e-10;
    }
} // namespace

int main() {
    EarlyExercisePdeRiskRequest_ request;
    const Date_ today(2026, 10, 18), maturity(2027, 10, 18);
    request.valuation_.contract_ = {today, maturity, 100.0, OptionType_("PUT"), EarlyExerciseStyle_("BERMUDAN"), {maturity}};
    request.valuation_.market_ = {100.0, 0.2, {{maturity, 0.05, 0.03}}};
    request.valuation_.settings_.gridPoints_ = 41;
    request.valuation_.settings_.ordinarySteps_ = 2;
    request.valuation_.settings_.rannacherIntervals_ = 0;
    ValidateEarlyExercisePdeRiskSettings(request.risk_);
    ValidateEarlyExercisePdeRiskRequest(request);
    const auto result = EvaluateEarlyExercisePdeRisk(request);
    if (!result.PriceAvailable() || result.SchemaVersion() != 1 || result.Scenarios().size() != 17 || result.Risks().size() != 5 ||
        result.Execution().workUnits_ != 1326 || result.AadUsed())
        return 1;
    if (!MarketIvPrice(today, maturity, request.valuation_))
        return 2;
    std::cout << result.Status().String() << ' ' << result.Price() << '\n';
    return 0;
}
