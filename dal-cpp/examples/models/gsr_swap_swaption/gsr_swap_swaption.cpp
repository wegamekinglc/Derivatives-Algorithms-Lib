#include <array>
#include <cmath>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <dal/platform/platform.hpp>

#include <dal/curve/curveblock.hpp>
#include <dal/curve/ratecashflowpricing.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/initall.hpp>
#include <dal/script/event.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/dateincrement.hpp>

#include "../../exampletable.hpp"
#include "../../mccomparison.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28);
    const Date_ EXPIRY(2027, 9, 28);
    const Date_ FIRST_FLOAT_COUPON(2027, 12, 28);
    const Date_ FIRST_COUPON(2028, 3, 28);
    const Date_ THIRD_FLOAT_COUPON(2028, 6, 28);
    const Date_ MATURITY(2028, 9, 28);
    constexpr double INPUT_RATE = 0.025;
    constexpr double STRIKE = 0.03;
    constexpr int PATHS = 1 << 16;

    double Price(const Script::ScriptProductData_& product, const Handle_<ModelData_>& model) {
        Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        Script::MonteCarloSettings_ simulation;
        simulation.compiled_ = true;
        return Script::MCSimulation<double>(product, model, PATHS, valuation, simulation).aggregated_ / PATHS;
    }

    void PrintScript(const char* name, const Script::ScriptProductData_& product) {
        auto parsed = product.Product();
        parsed.PartitionEvents(TODAY);
        parsed.IndexVariables();
        std::ostringstream out;
        parsed.DebugTree(out, true, 100);
        std::string tree = out.str();
        while (!tree.empty() && tree.back() == '\n')
            tree.pop_back();
        std::cout << "\n### " << name << "\n\n```text\n" << tree << "\n```\n";
    }

    Script::ScriptProductData_ StandardPayerSwap() {
        const std::array<Date_, 5> dates{EXPIRY, FIRST_FLOAT_COUPON, FIRST_COUPON, THIRD_FLOAT_COUPON, MATURITY};
        Vector_<Cell_> eventDates{Cell_("STRIKE")};
        Vector_<String_> scripts{String_(std::to_string(STRIKE))};
        for (size_t i = 1; i < dates.size(); ++i) {
            const String_ start = Date::ToString(dates[i - 1]);
            const String_ fixing = Date::ToString(Date::NBusDays(2, Holidays::None())->BackFrom(dates[i - 1]));
            const String_ floating =
                "(" + String_(std::to_string(dates[i] - dates[i - 1])) + ".0 / 360.0) * FIX(IR[USD,LIBOR_3M_CME," + start + "]," + fixing + ")";
            const String_ fixed = i % 2 == 0 ? " - 0.5 * STRIKE" : "";
            eventDates.push_back(Cell_(dates[i]));
            scripts.push_back("pay PAYS " + floating + fixed);
        }
        return {"payer_swap", eventDates, scripts};
    }

    double StaticSwapPrice(const Handle_<DiscountCurve_>& discountCurve) {
        FixedFloatTradeTerms_ terms;
        terms.notional_ = 1.0;
        terms.contractRate_ = STRIKE;
        terms.payFixed_ = true;
        terms.fixedLeg_.paymentFrequency_ = PeriodLength_("6M");
        terms.fixedLeg_.dayBasis_ = DayBasis_("30_360");
        terms.floatLeg_.paymentFrequency_ = PeriodLength_("3M");
        terms.floatLeg_.dayBasis_ = DayBasis_("ACT_360");
        terms.floatIndex_.forecastTenor_ = PeriodLength_("3M");
        terms.floatIndex_.fixingLag_ = 2;
        terms.floatIndex_.dayBasis_ = DayBasis_("ACT_360");
        terms.fixingIdentity_ = {"USD-LIBOR-3M", 11, 0};
        terms.forecastComponentKey_ = "curve";
        terms.discountComponentKey_ = "curve";
        const RateTradeDefinition_ trade{"forward_payer_swap", RateInstrumentType_("IRS"), TODAY, EXPIRY, MATURITY,
                                         Ccy_("USD"),          IrsTradeTerms_{terms}};
        RatePricingMarket_ market;
        market.valuationTime_ = DateTime_(TODAY, 9, 0);
        market.resultCurrency_ = Ccy_("USD");
        market.curveComponents_["curve"] = discountCurve;
        const auto result = PriceRateTrade(trade, market);
        REQUIRE(result.succeeded_, "Static IRS pricing failed: " + result.error_);
        return result.pv_;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(TODAY);

    const std::array<Date_, 4> nodes{TODAY, EXPIRY, FIRST_COUPON, MATURITY};
    Vector_<Date_> nodeDates(nodes.begin(), nodes.end());
    Vector_<> logDiscountFactors;
    for (const auto& date : nodes)
        logDiscountFactors.push_back(-INPUT_RATE * (date - TODAY) / DAYS_PER_YEAR);

    const Handle_<DiscountCurve_> discountCurve(
        NewDiscountLogDF("input_usd_ois", "USD", nodeDates, logDiscountFactors, DayBasis_("ACT_365F"), LogDfScheme_::Value_::LOG_LINEAR));
    const CurveBlock_ yieldCurve(discountCurve);
    const auto& oisCurve = yieldCurve.Discount(CollateralType_::Value_::OIS);
    Vector_<> snapshotLogDF;
    for (const auto& date : nodeDates)
        snapshotLogDF.push_back(std::log(oisCurve(TODAY, date)));
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("gsr_curve", TODAY, "USD", nodeDates, snapshotLogDF, {}, {}));
    const Handle_<GSRVolData_> vol(new GSRVolData_("gsr_vol", {TODAY}, {0.02}, {TODAY}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, vol));

    Examples::Table_ fitTable("GSR curve snapshot fit (USD OIS)",
                              {Examples::LeftCol("Curve node", 14), Examples::RightCol("Input DF", 14), Examples::RightCol("GSR P(0,T)", 14),
                               Examples::RightCol("Diff", 12)});
    for (size_t i = 1; i < nodes.size(); ++i) {
        const String_ maturity = Date::ToString(nodes[i]);
        const Script::ScriptProductData_ bond("bond", {Cell_(TODAY)}, {"pay PAYS FIX(IR[USD,DF," + maturity + "])"});
        const double inputDf = (*discountCurve)(TODAY, nodes[i]);
        const double modelDf = Price(bond, model);
        REQUIRE(std::abs(modelDf - inputDf) < 1e-10, "GSR did not fit the input discount curve at a node");
        fitTable.AddRow({maturity.c_str(), Examples::FmtFixed(inputDf, 9), Examples::FmtFixed(modelDf, 9),
                         Examples::FmtSci(modelDf - inputDf, 2)});
    }
    fitTable.Print(std::cout, true);

    Examples::Table_ volTable("GSR volatility parameters (supplied)",
                              {Examples::LeftCol("g knot", 14), Examples::RightCol("g", 10), Examples::LeftCol("H knot", 14),
                               Examples::RightCol("H", 10)});
    volTable.AddRow({Date::ToString(TODAY).c_str(), "0.020000", Date::ToString(TODAY).c_str(), "1.000000"});
    volTable.Print();

    const String_ annuity = "0.5 * FIX(IR[USD,DF,2028-03-28]) + 0.5 * FIX(IR[USD,DF,2028-09-28])";
    const String_ swapValue = "(FIX(IR[USD,SWAP,1Y,2027-09-28]) - STRIKE) * (" + annuity + ")";
    const auto swap = StandardPayerSwap();
    const Script::ScriptProductData_ swaption("payer_swaption", {Cell_("STRIKE"), Cell_(EXPIRY)}, {"0.03", "pay PAYS MAX(" + swapValue + ", 0)"});

    PrintScript("Standard forward payer swap", swap);
    PrintScript("Cash-settled European payer swaption", swaption);

    Script::ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    Script::MonteCarloSettings_ swaptionSim;
    swaptionSim.compiled_ = true;
    swaptionSim.smooth_ = 0.0001;

    const auto [swapPv, swapPlainMs] = Examples::TimedMedian([&] { return Price(swap, model); }, 1, 3);
    const auto swapFirst = Examples::MeasureFirstOrder("Payer swap", swap, model, PATHS, valuation);
    const auto swaptionFirst = Examples::MeasureFirstOrder("Payer swaption", swaption, model, PATHS, valuation, swaptionSim);

    swaptionSim.secondOrderInputs_ = {"STRIKE"};
    const auto [swaptionRisk, swaption2ndMs] =
        Examples::TimedMedian([&] { return Script::MCSimulation<AAD::Number_>(swaption, model, PATHS, valuation, swaptionSim); }, 1, 3);
    const double swaptionPv = swaptionRisk.aggregated_ / PATHS;
    REQUIRE(std::isfinite(swapPv) && swapPv < 0.0 && swaptionPv > 0.0, "Unexpected GSR swap or swaption price");

    const double staticSwapPv = StaticSwapPrice(discountCurve);
    const double curveIdentity = (*discountCurve)(TODAY, EXPIRY) - (*discountCurve)(TODAY, MATURITY) -
                                 STRIKE * 0.5 * ((*discountCurve)(TODAY, FIRST_COUPON) + (*discountCurve)(TODAY, MATURITY));
    REQUIRE(std::abs(staticSwapPv - curveIdentity) < 1e-10, "Static IRS PV differs from the yield-curve identity");
    REQUIRE(std::abs(swapPv - staticSwapPv) < 2e-4, "Standard swap GSR PV differs from its input-curve PV");

    Examples::Table_ prodTable("GSR swap and swaption valuation (forward start " + std::string(Date::ToString(EXPIRY).c_str()) +
                                   ", fixed rate 0.03, " + std::to_string(PATHS) + " paths)",
                               {Examples::LeftCol("Product", 38), Examples::RightCol("GSR MC PV", 14), Examples::RightCol("Static Curve PV", 16),
                                Examples::RightCol("Difference", 14), Examples::RightCol("d2_STRIKE", 14)});
    prodTable.AddRow({"Standard forward payer swap", Examples::FmtFixed(swapPv, 9), Examples::FmtFixed(staticSwapPv, 9),
                      Examples::FmtSignedFixed(swapPv - staticSwapPv, 9), "-"});
    prodTable.AddRow({"Cash-settled European payer swaption", Examples::FmtFixed(swaptionPv, 9), "N/A", "N/A",
                      Examples::FmtFixed(swaptionRisk.SecondOrder("STRIKE"), 6)});
    prodTable.Print();

    Examples::PrintFirstOrderComparisonTable({swapFirst, swaptionFirst});
    Examples::PrintPerformanceTable({{"Swap MC plain double", "scalar", std::to_string(PATHS) + " paths", swapPlainMs, "median of 3"},
                                     {"Swap 1st-order AAD", swapFirst.result_.aad_.engine_.c_str(), std::to_string(PATHS) + " paths",
                                      swapFirst.jitMs_, Examples::Execution(swapFirst.result_.aad_)},
                                     {"Swaption 1st-order AAD", swaptionFirst.result_.aad_.engine_.c_str(), std::to_string(PATHS) + " paths",
                                      swaptionFirst.jitMs_, Examples::Execution(swaptionFirst.result_.aad_)},
                                     {"Swaption 2nd-order AAD", Examples::EngineLabel(swaptionRisk.aad_), std::to_string(PATHS) + " paths", swaption2ndMs,
                                      "median of 3 (d2_STRIKE)"}});
    return 0;
}
