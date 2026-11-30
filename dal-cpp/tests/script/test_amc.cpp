#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include <dal/platform/platform.hpp>

#include <dal/currency/currencydata.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsreuropean.hpp>
#include <dal/script/amc.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/json.hpp>
#include <dal/time/dateutils.hpp>

using namespace Dal;
using namespace Dal::Script;

namespace {
    const Date_ TODAY(2026, 10, 1);
    const Date_ FIRST_EXERCISE(2027, 10, 1);
    const Date_ SECOND_EXERCISE(2028, 4, 1);
    const Date_ FINAL_PAYMENT(2028, 10, 1);
    constexpr double RATE = 0.03;

    double Time(const Date_& date) { return (date - TODAY) / 365.0; }

    Handle_<GSRModelData_> FlatGsr(double g, const Date_& anchor = TODAY) {
        const Date_ horizon(2033, 10, 1);
        const Handle_<GSRCurveData_> curve(
            new GSRCurveData_("cashflow-curve", anchor, "USD", {anchor, horizon}, {0.0, -RATE * (horizon - anchor) / 365.0}, {}, Matrix_<>(0, 0)));
        const Handle_<GSRVolData_> volatility(new GSRVolData_("cashflow-volatility", {anchor}, {g}, {anchor}, {1.0}));
        return Handle_<GSRModelData_>(new GSRModelData_("cashflow-gsr", curve, volatility));
    }

    double Price(const ScriptProductData_& product, const Handle_<GSRModelData_>& model, size_t nPaths, bool compiled = true) {
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        MonteCarloSettings_ simulation;
        simulation.compiled_ = compiled;
        return MCSimulation<double>(product, Handle_<ModelData_>(model), nPaths, valuation, simulation).aggregated_ / static_cast<double>(nPaths);
    }

    double Discount(const Date_& date) { return std::exp(-RATE * Time(date)); }

    double IndexAccrual(const Date_& start, const Date_& end) { return Ccy::Conventions::LiborDayBasis()(Ccy_("USD"))(start, end, nullptr); }

    String_ FloatCoupon(const String_& stream, const Date_& start, const Date_& end) {
        const auto accrual = std::to_string(IndexAccrual(start, end));
        return stream + " PAYS " + String_(accrual) + " * FIX(IR[USD,LIBOR_6M_LCH," + Date::ToString(start) + "]) ON " + Date::ToString(end);
    }

    String_ FixedCoupon(const String_& stream) { return stream + " PAYS -0.5 * K"; }

    ScriptProductData_ SwaptionScript(bool bermudan) {
        Vector_<Cell_> dates{
            Cell_("K"),          Cell_("STREAM Swap2Y"), Cell_(FIRST_EXERCISE), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(SECOND_EXERCISE),
            Cell_(FINAL_PAYMENT)};
        Vector_<String_> events{"0.03",
                                "USD",
                                "EXERCISE INTO Swap2Y",
                                FloatCoupon("Swap2Y", FIRST_EXERCISE, SECOND_EXERCISE),
                                FixedCoupon("Swap2Y"),
                                FloatCoupon("Swap2Y", SECOND_EXERCISE, FINAL_PAYMENT),
                                FixedCoupon("Swap2Y")};
        if (bermudan) {
            dates.Append(Vector_<Cell_>{Cell_("STREAM Swap1Y"), Cell_(SECOND_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(FINAL_PAYMENT)});
            events.Append(
                Vector_<String_>{"USD", "EXERCISE INTO Swap1Y", FloatCoupon("Swap1Y", SECOND_EXERCISE, FINAL_PAYMENT), FixedCoupon("Swap1Y")});
        }
        return {"exercise-into-swap", dates, events};
    }

    template <class F_> double NormalIntegral(int steps, const F_& function) {
        constexpr double cutoff = 8.0;
        constexpr double invRootTwoPi = 0.39894228040143267794;
        const double step = 2.0 * cutoff / steps;
        double value = 0.0;
        for (int index = 0; index < steps; ++index) {
            const double normal = -cutoff + step * (index + 0.5);
            value += std::exp(-0.5 * normal * normal) * function(normal);
        }
        return step * invRootTwoPi * value;
    }

    double BermudanReference(double g, int steps) {
        const double firstTime = Time(FIRST_EXERCISE), secondTime = Time(SECOND_EXERCISE), terminal = Time(FINAL_PAYMENT);
        const auto terminalMeasureBond = [g, terminal](double exercise, double maturity, double w) {
            const double loading = g * (terminal - maturity);
            return std::exp(RATE * (terminal - maturity) + loading * w - 0.5 * loading * loading * exercise);
        };
        // Under the terminal-bond measure, normalized bonds use a Brownian state with independent increments.
        const double value = NormalIntegral(steps, [&](double outer) {
            const double firstW = std::sqrt(firstTime) * outer;
            const double entry =
                terminalMeasureBond(firstTime, firstTime, firstW) - 1.015 - 0.015 * terminalMeasureBond(firstTime, secondTime, firstW);
            const double wait = NormalIntegral(steps, [&](double inner) {
                const double secondW = firstW + std::sqrt(secondTime - firstTime) * inner;
                return std::max(terminalMeasureBond(secondTime, secondTime, secondW) - 1.015, 0.0);
            });
            return std::max(entry, wait);
        });
        return Discount(FINAL_PAYMENT) * value;
    }
} // namespace

TEST(ScriptAmericanCashflowTest, TestExercisePaysSignedCashflowsOnTheirActualDates) {
    const Date_ amountDate(2027, 9, 29);
    const ScriptProductData_ option(
        "signed", {Cell_("STREAM Swap2Y"), Cell_(amountDate), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(SECOND_EXERCISE)},
        {"USD", "Swap2Y PAYS 50 ON 2028-04-01", "EXERCISE INTO Swap2Y", "Swap2Y PAYS 4", "Swap2Y PAYS -17 ON 2028-10-01"});
    const auto model = FlatGsr(0.0);
    const double expected = 54 * std::exp(-RATE * Time(SECOND_EXERCISE)) - 17 * std::exp(-RATE * Time(FINAL_PAYMENT));
    const double compiled = Price(option, model, 64);
    ASSERT_NEAR(compiled, expected, 1e-12);
    ASSERT_DOUBLE_EQ(Price(option, model, 64, false), compiled);
}

TEST(ScriptAmericanCashflowTest, TestEuropeanSwaptionMatchesGaussianReference) {
    constexpr double g = 0.02;
    const auto model = FlatGsr(g);
    Swaption_ reference;
    reference.expiry_ = FIRST_EXERCISE;
    reference.strike_ = 0.03;
    reference.fixed_ = {{SECOND_EXERCISE, 0.5}, {FINAL_PAYMENT, 0.5}};
    for (const auto& dates : {std::make_pair(FIRST_EXERCISE, SECOND_EXERCISE), std::make_pair(SECOND_EXERCISE, FINAL_PAYMENT)}) {
        const double accrual = IndexAccrual(dates.first, dates.second);
        reference.floating_.push_back({dates.first, dates.first, dates.second, dates.second, accrual, accrual, "6M"});
    }
    const double expected = PriceGSREuropeanOption(*model, reference).price_;
    ASSERT_NEAR(Price(SwaptionScript(false), model, 32768), expected, 8e-5);
}

TEST(ScriptAmericanCashflowTest, TestBermudanSwaptionMatchesIndependentGaussianRollback) {
    constexpr double g = 0.02;
    const double expected = BermudanReference(g, 640);
    ASSERT_NEAR(BermudanReference(g, 320), expected, 6e-7);
    ASSERT_NEAR(Price(SwaptionScript(true), FlatGsr(g), 32768), expected, 1.2e-4);
}

TEST(ScriptAmericanCashflowTest, TestExerciseUsesEstimatedValueAndRetainsNegativePathPayments) {
    constexpr double g = 0.045;
    const Date_ settled(2028, 10, 1), maturity(2031, 10, 1);
    constexpr double strike = 0.91;
    const ScriptProductData_ option("future-bond", {Cell_("STREAM bond"), Cell_(FIRST_EXERCISE), Cell_(settled)},
                                    {"USD", "EXERCISE INTO bond", "bond PAYS FIX(IR[USD,DF,2031-10-01]) - 0.91"});
    const auto model = FlatGsr(g);
    const double forward = Discount(maturity) / Discount(settled);
    const auto value = [&](double exerciseTime) {
        const double vol = g * (Time(maturity) - Time(settled)) * std::sqrt(exerciseTime);
        return Discount(settled) * Distribution::BlackOpt(forward, vol, strike, OptionType_("CALL"));
    };
    const double actual = Price(option, model, 65536);
    ASSERT_NEAR(actual, value(Time(FIRST_EXERCISE)), 7e-4);
    ASSERT_GT(value(Time(settled)) - actual, 0.015);
}

TEST(ScriptAmericanCashflowTest, TestEarlierDeclarationRespectsLaterExerciseInformation) {
    constexpr double g = 0.04;
    const Date_ amountDate(2027, 2, 1), shortPayment(2029, 10, 1), longPayment(2032, 10, 1);
    const ScriptProductData_ option(
        "exchange-payment",
        {Cell_("STREAM longLeg"), Cell_("STREAM shortLeg"), Cell_(amountDate), Cell_(amountDate), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE)},
        {"USD", "USD", "longLeg PAYS 110 ON 2032-10-01", "shortLeg PAYS 100 ON 2029-10-01", "EXERCISE INTO longLeg", "EXERCISE INTO shortLeg"});
    const double forward = 110.0 * Discount(longPayment) / Discount(shortPayment);
    const double vol = g * (Time(longPayment) - Time(shortPayment)) * std::sqrt(Time(FIRST_EXERCISE));
    const double expected = Discount(shortPayment) * (100.0 + Distribution::BlackOpt(forward, vol, 100.0, OptionType_("CALL")));
    ASSERT_NEAR(Price(option, FlatGsr(g), 65536), expected, 0.08);
}

TEST(ScriptAmericanCashflowTest, TestHistoricalFixingIsRetainedUntilActualPayment) {
    const Date_ fixing(2026, 9, 30);
    const String_ observation("IR[USD,LIBOR_6M_LCH,2027-10-01]");
    const ScriptProductData_ option("historical-coupon", {Cell_("STREAM swap"), Cell_(fixing), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE)},
                                    {"USD", "swap PAYS 0.5 * FIX(" + observation + ") ON 2028-04-01", "EXERCISE INTO swap", "swap PAYS -0.015"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    valuation.fixings_.reset(new MarketFixingSnapshot_({{Index::Parse(observation)->Name(), {{DateTime_(fixing, 0.0), 0.05}}}}));
    const auto model = Handle_<ModelData_>(FlatGsr(0.0));
    for (bool compiled : {false, true}) {
        MonteCarloSettings_ simulation;
        simulation.compiled_ = compiled;
        const double pv = MCSimulation<double>(option, model, 64, valuation, simulation).aggregated_ / 64.0;
        ASSERT_NEAR(pv, 0.01 * Discount(SECOND_EXERCISE), 1e-12);
    }
}

TEST(ScriptAmericanCashflowTest, TestExplicitEarlierFixingCountsAsExerciseInformation) {
    const Date_ fixing(2027, 4, 1);
    const ScriptProductData_ atFixing("determine-on-fixing", {Cell_("STREAM swap"), Cell_(fixing), Cell_(FIRST_EXERCISE)},
                                      {"USD", "swap PAYS FIX(IR[USD,DF,2031-10-01]) - 0.87 ON 2028-10-01", "EXERCISE INTO swap"});
    const ScriptProductData_ atPayment("determine-on-payment", {Cell_("STREAM swap"), Cell_(FIRST_EXERCISE), Cell_(FINAL_PAYMENT)},
                                       {"USD", "EXERCISE INTO swap", "swap PAYS FIX(IR[USD,DF,2031-10-01],2027-04-01) - 0.87"});
    const auto model = FlatGsr(0.04);
    ASSERT_NEAR(Price(atFixing, model, 16384), Price(atPayment, model, 16384), 1e-12);
}

TEST(ScriptAmericanCashflowTest, TestHistoricalElectionChoosesTheHoldingAndClosesFutureRights) {
    const ScriptProductData_ option(
        "historical-election",
        {Cell_("STREAM entered"), Cell_("STREAM later"), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(FINAL_PAYMENT), Cell_(FINAL_PAYMENT)},
        {"USD", "USD", "EXERCISE INTO entered", "EXERCISE INTO later", "entered PAYS -0.02", "later PAYS 0.03"});
    const auto anchor = FIRST_EXERCISE.AddDays(1);
    const Handle_<ModelData_> model(FlatGsr(0.0, anchor));
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = anchor;
    ASSERT_THROW(MCSimulation<double>(option, model, 64, valuation), Dal::Exception_);

    valuation.amcExerciseHistoryThrough_ = FIRST_EXERCISE;
    const double discount = std::exp(-RATE * (FINAL_PAYMENT - anchor) / 365.0);
    ASSERT_NEAR(MCSimulation<double>(option, model, 64, valuation).aggregated_ / 64.0, 0.03 * discount, 1e-12);

    valuation.amcExercisedStream_ = "entered";
    ASSERT_NEAR(MCSimulation<double>(option, model, 64, valuation).aggregated_ / 64.0, -0.02 * discount, 1e-12);
}

TEST(ScriptAmericanCashflowTest, TestFrozenFirstOrderRiskDifferentiatesDeliveredCoupon) {
    const auto option = [](const String_& strike) {
        return ScriptProductData_("cashflow-strike-risk", {Cell_("K"), Cell_("STREAM swap"), Cell_(FIRST_EXERCISE), Cell_(FINAL_PAYMENT)},
                                  {strike, "USD", "EXERCISE INTO swap", "swap PAYS 0.06 - 0.5 * K"});
    };
    const Handle_<ModelData_> model(FlatGsr(0.0));
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    MonteCarloSettings_ simulation;
    simulation.smooth_ = 0.001;
    for (bool compiled : {false, true}) {
        simulation.compiled_ = compiled;
        const auto result = MCSimulation<AAD::Number_>(option("0.03"), model, 64, valuation, simulation);
        ASSERT_NEAR(result.aggregated_ / 64.0, 0.045 * Discount(FINAL_PAYMENT), 1e-12);
        ASSERT_NEAR(result["K"], -0.5 * Discount(FINAL_PAYMENT), 1e-12);

        const auto lapsed = MCSimulation<AAD::Number_>(option("0.20"), model, 64, valuation, simulation);
        ASSERT_DOUBLE_EQ(lapsed.aggregated_, 0.0);
        ASSERT_DOUBLE_EQ(lapsed["K"], 0.0);
    }
}

TEST(ScriptAmericanCashflowTest, TestSwapTemplateRoundTripsAndMatchesIndependentPv) {
    const Date_ start(2027, 9, 28);
    const Date_ end(2029, 9, 28);
    const ScriptProductData_ option("swap-template", {Cell_("STREAM Swap2Y"), Cell_(start)},
                                    {"SWAP USD 2027-09-28 2029-09-28 PAYER 1 0.02", "EXERCISE INTO Swap2Y"});
    const auto blob = JSON::WriteString(option);
    const auto restored = handle_cast<ScriptProductData_>(JSON::ReadString(blob, false));
    ASSERT_TRUE(restored);
    ASSERT_EQ(restored->Dates().size(), option.Dates().size());
    for (size_t i = 0; i < option.Dates().size(); ++i)
        ASSERT_TRUE(restored->Dates()[i] == option.Dates()[i]);
    ASSERT_EQ(restored->EventTexts(), option.EventTexts());

    double discountAnnuity = 0.0;
    for (const auto& payment : {Date_(2028, 3, 28), Date_(2028, 9, 28), Date_(2029, 3, 28), end})
        discountAnnuity += 0.5 * Discount(payment);
    const double expected = Discount(start) - Discount(end) - 0.02 * discountAnnuity;
    const auto model = FlatGsr(0.0);
    ASSERT_NEAR(Price(option, model, 64), expected, 1e-12);
    ASSERT_DOUBLE_EQ(Price(*restored, model, 64), Price(option, model, 64));
}

TEST(ScriptAmericanCashflowTest, TestPvQueryOnlyValuesPaymentsAfterItsDate) {
    const Date_ paid(2027, 12, 30);
    Vector_<Cell_> dates{Cell_("STREAM Swap2Y"), Cell_(FIRST_EXERCISE), Cell_(paid), Cell_(SECOND_EXERCISE), Cell_(FINAL_PAYMENT)};
    Vector_<String_> events{"USD", "EXERCISE INTO Swap2Y", "Swap2Y PAYS 50", "Swap2Y PAYS 4", "Swap2Y PAYS -17"};
    const ScriptProductData_ withoutQuery("without-query", dates, events);
    dates.push_back(Cell_(SECOND_EXERCISE));
    events.push_back("PV(Swap2Y)");
    const ScriptProductData_ option("pv-query", dates, events);
    const auto source = ParseAmcSource(option);
    ASSERT_TRUE(source);

    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const auto model = FlatGsr(0.0);
    Vector_<AmcPvStats_> stats;
    const auto result = MCAmericanCashflowSimulation(option, *source, Handle_<ModelData_>(model), 64, valuation, {}, {}, nullptr, &stats);
    ASSERT_NEAR(result.aggregated_ / 64.0, Price(withoutQuery, model, 64), 1e-12);
    ASSERT_EQ(stats.size(), 1u);
    ASSERT_EQ(stats.front().date_, SECOND_EXERCISE);
    ASSERT_EQ(stats.front().stream_, "Swap2Y");
    const double expected = -17 * std::exp(-RATE * (FINAL_PAYMENT - SECOND_EXERCISE) / 365.0);
    ASSERT_NEAR(stats.front().estimateMean_, expected, 1e-12);
    ASSERT_NEAR(stats.front().realizedMean_, expected, 1e-12);
    ASSERT_NEAR(stats.front().rootMeanSquareError_, 0.0, 1e-12);
}
