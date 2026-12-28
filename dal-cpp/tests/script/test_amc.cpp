#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

#include <dal/platform/platform.hpp>

#include <dal/currency/currencydata.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsreuropean.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/protocol/cashflowexplanation.hpp>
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

    String_ FloatCoupon(const String_& stream, const Date_& start, const Date_& end, std::optional<double> couponAccrual = std::nullopt) {
        const auto accrual = std::to_string(couponAccrual.value_or(IndexAccrual(start, end)));
        return stream + " PAYS " + String_(accrual) + " * FIX(IR[USD,LIBOR_6M_LCH," + Date::ToString(start) + "]) ON " + Date::ToString(end);
    }

    String_ FixedCoupon(const String_& stream) { return stream + " PAYS -0.5 * K"; }

    ScriptProductData_ SwaptionScript(bool bermudan, std::optional<double> couponAccrual = std::nullopt) {
        Vector_<Cell_> dates{
            Cell_("K"),          Cell_("STREAM Swap2Y"), Cell_(FIRST_EXERCISE), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(SECOND_EXERCISE),
            Cell_(FINAL_PAYMENT)};
        Vector_<String_> events{"0.03",
                                "USD",
                                "EXERCISE INTO Swap2Y",
                                FloatCoupon("Swap2Y", FIRST_EXERCISE, SECOND_EXERCISE, couponAccrual),
                                FixedCoupon("Swap2Y"),
                                FloatCoupon("Swap2Y", SECOND_EXERCISE, FINAL_PAYMENT, couponAccrual),
                                FixedCoupon("Swap2Y")};
        if (bermudan) {
            dates.Append(Vector_<Cell_>{Cell_("STREAM Swap1Y"), Cell_(SECOND_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(FINAL_PAYMENT)});
            events.Append(Vector_<String_>{"USD", "EXERCISE INTO Swap1Y", FloatCoupon("Swap1Y", SECOND_EXERCISE, FINAL_PAYMENT, couponAccrual),
                                           FixedCoupon("Swap1Y")});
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

TEST(ScriptAmericanCashflowTest, TestExplainBermudanCashflowsReconcilesPathwiseExercise) {
    const auto product = SwaptionScript(true);
    const Handle_<ModelData_> model(FlatGsr(0.02));
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    for (bool compiled : {false, true}) {
        MonteCarloSettings_ simulation;
        simulation.compiled_ = compiled;
        const auto report = ExplainCashflows(product, model, 2048, valuation, simulation);
        ASSERT_EQ(report.rows_.size(), 6u);
        ASSERT_EQ(report.pendingExercises_.size(), 2u);
        ASSERT_EQ(report.pendingExercises_[0].date_, FIRST_EXERCISE);
        ASSERT_EQ(report.pendingExercises_[1].date_, SECOND_EXERCISE);
        ASSERT_EQ(report.instrumentId_, product.Name());
        ASSERT_STREQ(report.currency_.String(), "USD");
        const auto& first = report.rows_.front();
        ASSERT_EQ(first.stream_, "Swap2Y");
        ASSERT_EQ(first.fixings_.size(), 1u);
        ASSERT_EQ(first.fixings_[0].time_.Date(), FIRST_EXERCISE);
        ASSERT_EQ(first.fixings_[0].source_, "PROJECTED");
        ASSERT_GT(first.deliveryProbability_.value(), 0.0);
        ASSERT_LT(first.deliveryProbability_.value(), 1.0);
        ASSERT_EQ(first.deliveryProbability_, report.rows_[1].deliveryProbability_);
        ASSERT_DOUBLE_EQ(*first.deliveryProbability_, report.pendingExercises_[0].probability_);
        ASSERT_LT(report.rows_[1].expectedAmount_.value(), 0.0);
        ASSERT_LE(*first.deliveryProbability_ + *report.rows_.back().deliveryProbability_, 1.0);
        double total = 0.0;
        for (const auto& row : report.rows_) {
            ASSERT_EQ(row.entitlement_, "CONDITIONAL");
            ASSERT_EQ(row.paymentState_, "FUTURE");
            total += row.pv_.value();
        }
        ASSERT_NEAR(total, report.pv_.value(), 1e-13);
        ASSERT_NEAR(total, MCSimulation<double>(product, model, 2048, valuation, simulation).aggregated_ / 2048.0, 1e-12);
    }
}

TEST(ScriptAmericanCashflowTest, TestExplanationSeparatesTwoElectionsIntoOneStream) {
    const ScriptProductData_ option("repeated", {Cell_("STREAM A"), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(FINAL_PAYMENT)},
                                    {"USD", "EXERCISE INTO A", "EXERCISE INTO A", "A PAYS 0.04"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const Handle_<ModelData_> model(FlatGsr(0.02));
    const auto report = ExplainCashflows(option, model, 512, valuation);
    ASSERT_EQ(report.pendingExercises_.size(), 2u);
    ASSERT_EQ(report.rows_.size(), 1u);
    ASSERT_DOUBLE_EQ(report.pendingExercises_[0].probability_ + report.pendingExercises_[1].probability_,
                     report.rows_[0].deliveryProbability_.value());
    ASSERT_NEAR(report.pv_.value(), Price(option, FlatGsr(0.02), 512), 1e-12);
    ASSERT_THROW(static_cast<void>(ExplainCashflows(option, model, 0, valuation)), Exception_);
    MonteCarloSettings_ simulation;
    simulation.enableAad_ = true;
    ASSERT_THROW(static_cast<void>(ExplainCashflows(option, model, 512, valuation, simulation)), Exception_);
}

TEST(ScriptAmericanCashflowTest, TestExplainHistoryIncludesDueTodayAndSkipsInactiveFixings) {
    const ScriptProductData_ option(
        "history", {Cell_("STREAM A"), Cell_("STREAM B"), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE), Cell_(FIRST_EXERCISE),
                    Cell_(SECOND_EXERCISE), Cell_(FINAL_PAYMENT), Cell_(FIRST_EXERCISE)},
        {"USD", "USD", "EXERCISE INTO A", "EXERCISE INTO B", "A PAYS -0.02 ON 2028-04-01", "A PAYS 0.1 ON 2028-10-01",
         "A PAYS 0.04", "B PAYS FIX(IR[USD,DF,2031-10-01]) ON 2028-10-01"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = SECOND_EXERCISE;
    const auto explain = [&]() {
        return ExplainCashflows(option, Handle_<ModelData_>(FlatGsr(0.0, *valuation.evaluationDate_)), 64, valuation);
    };
    ASSERT_THROW(explain(), Exception_);
    valuation.amcExerciseHistoryThrough_ = SECOND_EXERCISE;
    const auto lapsed = explain();
    ASSERT_DOUBLE_EQ(lapsed.pv_.value(), 0.0);
    ASSERT_EQ(lapsed.rows_[0].entitlement_, "LAPSED");
    valuation.amcExercisedStream_ = "A";
    const auto report = explain();
    ASSERT_EQ(report.rows_.size(), 4u);
    ASSERT_TRUE(report.pendingExercises_.empty());
    ASSERT_EQ(report.rows_[0].paymentState_, "DUE_TODAY");
    ASSERT_EQ(report.rows_[0].entitlement_, "HELD");
    ASSERT_EQ(report.rows_[0].amountDate_, FIRST_EXERCISE);
    ASSERT_NEAR(report.rows_[0].pv_.value(), -0.02, 1e-14);
    ASSERT_EQ(report.rows_[3].entitlement_, "CANCELLED");
    ASSERT_FALSE(report.rows_[3].expectedAmount_);
    ASSERT_NEAR(report.pv_.value(), 0.14 * std::exp(-RATE * (FINAL_PAYMENT - SECOND_EXERCISE) / 365.0) - 0.02, 1e-12);
    valuation.evaluationDate_ = FINAL_PAYMENT.AddDays(1);
    const auto settled = explain();
    ASSERT_EQ(settled.rows_[0].paymentState_, "PAST");
    ASSERT_FALSE(settled.rows_[0].expectedAmount_);
    ASSERT_DOUBLE_EQ(settled.pv_.value(), 0.0);
}

TEST(ScriptAmericanCashflowTest, TestExplainFixingTodayUsesValuationPolicy) {
    const String_ index("IR[USD,LIBOR_6M_LCH,2027-10-01]");
    const ScriptProductData_ product("fixing today", {Cell_("STREAM swap"), Cell_(TODAY), Cell_(TODAY)},
                                     {"USD", "EXERCISE INTO swap", "swap PAYS FIX(" + index + ") ON 2028-10-01"});
    const Handle_<ModelData_> model(FlatGsr(0.0));
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = valuation.amcExerciseHistoryThrough_ = TODAY;
    valuation.amcExercisedStream_ = "swap";
    valuation.fixings_.reset(new MarketFixingSnapshot_({{Index::Parse(index)->Name(), {{DateTime_(TODAY), -0.012}}}}));
    const auto projected = ExplainCashflows(product, model, 64, valuation);
    ASSERT_EQ(projected.rows_.front().fixings_.front().source_, "PROJECTED");
    ASSERT_GT(projected.rows_.front().expectedAmount_.value(), 0.0);
    valuation.todayFixingPolicy_ = TodayFixingPolicy_::Value_::REQUIREHISTORICAL;
    const auto fixed = ExplainCashflows(product, model, 64, valuation);
    ASSERT_EQ(fixed.rows_.front().fixings_.front().source_, "FIXING");
    ASSERT_NEAR(fixed.pv_.value(), -0.012 * Discount(FINAL_PAYMENT), 1e-12);
    valuation.fixings_.reset(new MarketFixingSnapshot_());
    ASSERT_THROW(static_cast<void>(ExplainCashflows(product, model, 64, valuation)), Exception_);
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
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const auto report = ExplainCashflows(*restored, Handle_<ModelData_>(model), 64, valuation);
    ASSERT_NEAR(report.pv_.value(), expected, 1e-12);
    ASSERT_FALSE(report.rows_.empty());
    for (const auto& row : report.rows_)
        ASSERT_EQ(row.sourceRow_.value(), 1u);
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

namespace {
    Handle_<ModelData_> NamedGsr(const Date_& today, const MultiFactorGSRVolSettings_& settings) {
        const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", settings));
        return Handle_<ModelData_>(new MultiFactorGSRModelData_("named rates", FlatGsr(0.02, today)->curve_, vol));
    }

    MultiFactorGSRVolSettings_ TwoFactorSettings(const Date_& today, double rho = 0.35) {
        MultiFactorGSRVolSettings_ vol;
        vol.factorNames_ = {"level", "slope"};
        vol.gKnotDates_ = vol.hKnotDates_ = {today};
        vol.gValues_ = Matrix_<>(2, 1, 0.02);
        vol.gValues_(1, 0) = 0.013;
        vol.hValues_ = Matrix_<>(2, 1, 1.0);
        vol.hValues_(1, 0) = -0.4;
        vol.correlations_ = Matrix_<>(2, 2, rho);
        vol.correlations_(0, 0) = vol.correlations_(1, 1) = 1.0;
        return vol;
    }

    ScriptProductData_ TwoFactorSwaption(const Date_& first, const Date_& second, const Date_& last, int direction, bool bermudan) {
        const auto floating = [&](const String_& stream, const Date_& start, const Date_& payment) {
            return stream + " PAYS " + String::FromInt(direction * (payment - start)) + " / 360 * FIX(IR[USD,LIBOR_6M_LCH," + Date::ToString(start) +
                   "]) ON " + Date::ToString(payment);
        };
        const auto fixed = [direction](const String_& stream) { return stream + (direction == 1 ? " PAYS -0.015" : " PAYS 0.015"); };
        Vector_<Cell_> dates{Cell_("STREAM Early"), Cell_(first), Cell_(first), Cell_(second), Cell_(second), Cell_(last)};
        Vector_<String_> events{"USD",          "EXERCISE INTO Early",           floating("Early", first, second),
                                fixed("Early"), floating("Early", second, last), fixed("Early")};
        if (bermudan) {
            dates.Append(Vector_<Cell_>{Cell_("STREAM Late"), Cell_(second), Cell_(second), Cell_(last)});
            events.Append(Vector_<String_>{"USD", "EXERCISE INTO Late", floating("Late", second, last), fixed("Late")});
        }
        return {"two-factor-swaption", dates, events};
    }

    struct SwaptionReferences_ {
        double european_;
        double bermudan_;
    };

    SwaptionReferences_ TwoFactorReference(double first, double second, double last, int direction, int steps, double cutoff) {
        constexpr double g1 = 0.02, g2 = 0.013, rho = 0.35;
        const double independent = std::sqrt(1.0 - rho * rho);
        const auto loading = [&](double maturity) {
            const double length = last - maturity;
            const double slope = -0.4 * std::max(second - maturity, 0.0) + 0.65 * (last - std::max(maturity, second));
            return std::array<double, 2>{length * g1 + slope * g2 * rho, slope * g2 * independent};
        };
        const auto early = loading(first), late = loading(second);
        const auto square = [](const auto& row) { return row[0] * row[0] + row[1] * row[1]; };
        const double earlyIntercept = RATE * (last - first) - 0.5 * first * square(early);
        const double lateIntercept = RATE * (last - second) - 0.5 * first * square(late);
        const double lateStdDev = std::sqrt((second - first) * square(late));
        constexpr double strike = 1.015;
        const double width = cutoff / steps * 2.0;
        const double rootTime = std::sqrt(first);
        const auto cdf = [](double x) { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
        Vector_<> points(steps), weights(steps);
        for (int i = 0; i < steps; ++i) {
            const double z = -cutoff + (i + 0.5) * width;
            points[i] = rootTime * z;
            weights[i] = width * std::exp(-0.5 * z * z) / std::sqrt(2.0 * std::acos(-1.0));
        }
        SwaptionReferences_ pv{};
        // Terminal-bond units and the exact conditional lognormal payoff at the second exercise.
        for (int i = 0; i < steps; ++i)
            for (int j = 0; j < steps; ++j) {
                const double logLateForward = lateIntercept + late[0] * points[i] + late[1] * points[j];
                const double lateForward = std::exp(logLateForward);
                const double d2 = (logLateForward - std::log(strike)) / lateStdDev - 0.5 * lateStdDev;
                const double wait = direction * (lateForward * cdf(direction * (d2 + lateStdDev)) - strike * cdf(direction * d2));
                const double take =
                    direction * (std::exp(earlyIntercept + early[0] * points[i] + early[1] * points[j]) - 0.015 * lateForward - strike);
                const double weight = weights[i] * weights[j];
                pv.european_ += weight * std::max(take, 0.0);
                pv.bermudan_ += weight * std::max(take, wait);
            }
        pv.european_ *= std::exp(-RATE * last);
        pv.bermudan_ *= std::exp(-RATE * last);
        return pv;
    }
} // namespace

TEST(ScriptAmericanCashflowTest, TestTwoFactorSwaptionsMatchIndependentGaussianRollback) {
    const Date_ today(2026, 10, 2), first(2027, 10, 4), second(2028, 4, 4), last(2028, 10, 4);
    auto vol = TwoFactorSettings(today);
    vol.hKnotDates_.push_back(second);
    vol.hValues_ = Matrix_<>(2, 2, 1.0);
    vol.hValues_(1, 0) = -0.4;
    vol.hValues_(1, 1) = 0.65;
    const auto model = NamedGsr(today, vol);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    MonteCarloSettings_ simulation;
    simulation.lsmcTrainingPaths_ = 32768;
    simulation.lsmcValidationPaths_ = 8192;
    simulation.lsmcRqmcReplicates_ = 8;
    simulation.lsmcTrainingSeed_ = 17;
    simulation.lsmcPricingSeed_ = 29;
    simulation.lsmcBasisDegree_ = 3;
    constexpr size_t pricing = 32768;

    for (const int direction : {1, -1}) {
        const auto integrate = [&](int steps, double cutoff) {
            return TwoFactorReference((first - today) / 365.0, (second - today) / 365.0, (last - today) / 365.0, direction, steps, cutoff);
        };
        const auto coarse = integrate(192, 8.0), medium = integrate(384, 8.0);
        const auto fine = integrate(768, 8.0), extended = integrate(960, 10.0);
        for (const bool bermudan : {false, true}) {
            SCOPED_TRACE(testing::Message() << "direction=" << direction << " bermudan=" << bermudan);
            const auto pv = [&](const SwaptionReferences_& refs) { return bermudan ? refs.bermudan_ : refs.european_; };
            const double budget = bermudan ? 2e-6 : 2e-7;
            ASSERT_LE(std::abs(pv(medium) - pv(coarse)) + std::abs(pv(fine) - pv(medium)) + std::abs(pv(extended) - pv(fine)), budget);
            const auto product = TwoFactorSwaption(first, second, last, direction, bermudan);
            LsmcDiagnostics_ diagnostics;
            const auto result =
                MCAmericanCashflowSimulation(product, *ParseAmcSource(product), model, pricing, valuation, simulation, {}, &diagnostics, nullptr);
            const auto error = diagnostics.ReplicateMeanStandardError();
            ASSERT_TRUE(error);
            ASSERT_LE(*error, 2e-5);
            const double estimate = result.aggregated_ / pricing;
            std::cout << std::setprecision(12) << "direction=" << direction << " bermudan=" << bermudan << " PV=" << estimate
                      << " reference=" << pv(coarse) << ", " << pv(medium) << ", " << pv(fine) << ", " << pv(extended)
                      << " diff=" << estimate - pv(extended) << " SE=" << *error << '\n';
            ASSERT_NEAR(estimate, pv(extended), budget + 3.0 * *error);
            ASSERT_EQ(diagnostics.events_.front().regressionFeatures_.size(), 3u);
            ASSERT_EQ(diagnostics.events_.front().regressionFeatures_[0], "GSR state level");
            ASSERT_EQ(diagnostics.events_.front().regressionFeatures_[1], "GSR state slope");
        }
    }
}

TEST(ScriptAmericanCashflowTest, TestTwoFactorFeatureBudgetCountsKnownCouponsAndDropsOnlyDuplicatesOrConstants) {
    const Date_ today(2026, 10, 2), earlier(2027, 9, 24), first(2027, 10, 4);
    const auto product = [&](bool twoCoupons) {
        Vector_<Cell_> dates{Cell_("STREAM Swap"), Cell_(earlier), Cell_(first), Cell_(first)};
        Vector_<String_> events{"USD", "Swap PAYS FIX(IR[USD,DF,2028-10-04]) ON 2028-10-04", "EXERCISE INTO Swap", "PV(Swap)"};
        if (twoCoupons) {
            dates.push_back(Cell_(earlier));
            events.push_back("Swap PAYS FIX(IR[USD,DF,2028-04-04]) ON 2028-10-04");
        }
        return ScriptProductData_("feature-budget", dates, events);
    };
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    auto vol = TwoFactorSettings(today);
    const auto run = [&](bool twoCoupons, const auto& settings, size_t expectedFeatures) {
        const auto option = product(twoCoupons);
        LsmcDiagnostics_ diagnostics;
        Vector_<AmcPvStats_> queries;
        const auto ret =
            MCAmericanCashflowSimulation(option, *ParseAmcSource(option), NamedGsr(today, settings), 128, valuation, {}, {}, &diagnostics, &queries);
        ASSERT_GT(ret.aggregated_, 0.0);
        ASSERT_EQ(diagnostics.events_.front().regressionFeatures_.size(), expectedFeatures);
        ASSERT_EQ(queries.front().features_, diagnostics.events_.front().regressionFeatures_);
    };
    const auto reject = [&](const auto& settings) {
        const auto option = product(true);
        try {
            static_cast<void>(MCSimulation<double>(option, NamedGsr(today, settings), 128, valuation));
            FAIL() << "Expected feature budget error";
        } catch (const ScriptError_& error) {
            const std::string message = error.what();
            ASSERT_NE(message.find("InvalidAmcFeatureBudget"), std::string::npos);
            ASSERT_NE(message.find("2027-10-04"), std::string::npos);
            ASSERT_NE(message.find("4 effective features"), std::string::npos);
        }
    };
    run(false, vol, 3);
    reject(vol);
    vol.correlations_(0, 1) = vol.correlations_(1, 0) = 1.0;
    reject(vol); // The second state is proportional to the first, so it still counts.
    vol.gValues_(1, 0) = vol.gValues_(0, 0);
    run(true, vol, 3); // An identical state is removed.
    vol.gValues_(1, 0) = 0.0;
    run(true, vol, 3);
}

TEST(ScriptAmericanCashflowTest, TestTwoFactorRiskRejectsSingularGridBeforeTrainingAndModeBeforeSettlement) {
    const Date_ today(2026, 10, 2), fixing(2027, 1, 30), exercise(2027, 10, 4), pay(2028, 10, 4);
    const ScriptProductData_ product("singular", {Cell_("STREAM Swap"), Cell_(fixing), Cell_(exercise), Cell_(pay)},
                                     {"USD", "Swap PAYS FIX(IR[USD,DF,2028-10-04]) ON 2028-10-04", "EXERCISE INTO Swap", "Swap PAYS 0.03"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    const auto check = [](auto&& price, const char* code, const char* context) {
        try {
            price();
            FAIL() << "Expected " << code;
        } catch (const ScriptError_& error) {
            const std::string message = error.what();
            ASSERT_NE(message.find(code), std::string::npos);
            ASSERT_NE(message.find(context), std::string::npos);
        }
    };
    for (double rho : {-1.0, 1.0}) {
        const auto model = NamedGsr(today, TwoFactorSettings(today, rho));
        ASSERT_GT(MCSimulation<double>(product, model, 64, valuation).aggregated_, 0.0);
        bool prepared = false;
        MonteCarloSettings_ simulation;
        simulation.enableAad_ = true;
        simulation.lsmcBasisDegree_ = 4; // Training would reject a multivariate fourth-degree request.
        check(
            [&] {
                static_cast<void>(MCAmericanCashflowSimulation(product, *ParseAmcSource(product), model, 64, valuation, simulation, {}, nullptr,
                                                               nullptr, [&](const auto&) { prepared = true; }));
            },
            "UnsupportedAmcSingularStepRisk", "2026-10-02 to 2027-01-30");
        ASSERT_FALSE(prepared);
    }

    const auto settled = pay.AddDays(1);
    valuation.evaluationDate_ = valuation.amcExerciseHistoryThrough_ = settled;
    const auto model = NamedGsr(settled, TwoFactorSettings(settled, 1.0));
    MonteCarloSettings_ simulation;
    const auto price = [&] { static_cast<void>(MCSimulation<AAD::Number_>(product, model, 64, valuation, simulation)); };
    ASSERT_NO_THROW(price());
    simulation.lsmcPolicyRiskMode_ = "RetrainedBump";
    check(price, "UnsupportedAmcRiskMode", "RetrainedBump");
    simulation.lsmcPolicyRiskMode_ = "Frozen";
    simulation.secondOrderInputs_ = {"g:level:2028-10-05"};
    check(price, "UnsupportedSecondOrder", "two-factor");
    simulation.secondOrderInputs_.clear();
    simulation.lsmcSecondOrderRecordingCapacityBudgetBytes_ = 1048576;
    check(price, "UnsupportedSecondOrder", "lsmcSecondOrderRecordingCapacityBudgetBytes_");

    const ScriptProductData_ dueToday("same-day settlement", {Cell_("STREAM Swap"), Cell_(exercise), Cell_(pay)},
                                      {"USD", "EXERCISE INTO Swap", "Swap PAYS 0.03"});
    valuation.evaluationDate_ = valuation.amcExerciseHistoryThrough_ = pay;
    valuation.amcExercisedStream_ = "Swap";
    const auto result = MCSimulation<AAD::Number_>(dueToday, NamedGsr(pay, TwoFactorSettings(pay, 1.0)), 64, valuation);
    ASSERT_NEAR(result.aggregated_ / 64.0, 0.03, 1e-12);
}

namespace {
    std::pair<double, double> FirstExerciseWaitingBondTerms(const MultiFactorGSRVolSettings_& vol, double rho) {
        // Independent bond at the first decision under piecewise vol and constant H.
        double variance = 0.0, shiftOfMean = 0.0;
        for (int k = 0; k < 2; ++k) {
            const double start = k == 0 ? 0.0 : 180.0 / 365.0, end = k == 0 ? 180.0 / 365.0 : 1.0;
            const double local = vol.gValues_(0, k) - 0.4 * rho * vol.gValues_(1, k);
            variance += (end - start) * local * local;
            shiftOfMean += (end - start) * (1.0 - 0.5 * (start + end)) * local * local;
        }
        return {variance, shiftOfMean};
    }

    template <class SmoothPrice_>
    void CheckFrozenReplayBumps(const SimResults_& risk,
                                AAD::GSR_<double>* gsr,
                                size_t pricing,
                                double shift,
                                double takeCoupon,
                                const SmoothPrice_& smoothPrice) {
        ASSERT_NEAR(risk.aggregated_ / pricing, smoothPrice(takeCoupon), 1e-12);
        constexpr double bump = 1e-6;
        ASSERT_NEAR(risk["K"], (smoothPrice(takeCoupon + bump) - smoothPrice(takeCoupon - bump)) / (2.0 * bump), 1e-8);
        for (size_t axis = 0; axis < gsr->Parameters().size(); ++axis) {
            auto* parameter = gsr->Parameters()[axis];
            const auto& label = gsr->ParameterLabels()[axis];
            if (shift < 0.001 && label.find("g:") == 0)
                continue; // Use the interior bucket fixture for central g differences.
            const double initial = *parameter;
            *parameter = initial + bump;
            const double upper = smoothPrice(takeCoupon);
            *parameter = initial - bump;
            const double lower = smoothPrice(takeCoupon);
            *parameter = initial;
            ASSERT_NEAR(risk[label], (upper - lower) / (2.0 * bump), 1e-7) << label;
        }
    }

    void CheckNearCollinearWaitingValueAndReplay(double rho, double shift) {
        const Date_ today(2026, 10, 2), first = today.AddDays(365), second = today.AddDays(730), pay = today.AddDays(1095);
        const ScriptProductData_ product("near-collinear-wait",
                                         {Cell_("K"), Cell_("STREAM Early"), Cell_("STREAM Late"), Cell_(first), Cell_(second), Cell_(pay), Cell_(pay)},
                                         {"0.021", "USD", "USD", "EXERCISE INTO Early", "EXERCISE INTO Late", "Early PAYS K", "Late PAYS 0.02"});
        constexpr double takeCoupon = 0.021, waitCoupon = 0.02;
        constexpr size_t training = 1024, heldOut = 256, pricing = 256;
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = today;
        MonteCarloSettings_ simulation;
        simulation.lsmcTrainingPaths_ = training;
        simulation.lsmcValidationPaths_ = heldOut;
        simulation.lsmcBasisDegree_ = 1;
        simulation.smooth_ = 0.006;

        auto vol = TwoFactorSettings(today, rho);
        vol.gKnotDates_ = {today, today.AddDays(180), today.AddDays(540), today.AddDays(900)};
        vol.gValues_ = Matrix_<>(2, 4, 0.02);
        for (int k = 0; k < 4; ++k)
            vol.gValues_(1, k) = 0.013 + (k % 2) * shift;
        const auto data = NamedGsr(today, vol);
        const auto source = *ParseAmcSource(product);
        Vector_<> timeline;
        Vector_<AAD::SampleDef_> definitions;
        Vector_<size_t> samples;
        LsmcDiagnostics_ diagnostics;
        MCAmericanCashflowSimulation(product, source, data, pricing, valuation, simulation, {}, &diagnostics, nullptr,
                                     [&](const PreparedScript_& prepared) {
                                         timeline = prepared.TimeLine();
                                         definitions = prepared.DefLine();
                                         const auto& sampleDates = prepared.Plan().SampleDates();
                                         for (const auto& exercise : {first, second})
                                             samples.push_back(std::find(sampleDates.begin(), sampleDates.end(), exercise) - sampleDates.begin());
                                     });
        ASSERT_EQ(diagnostics.events_.size(), 2u);
        const size_t expectedRank = shift < 1e-12 ? 2 : 3;
        for (const auto& event : diagnostics.events_)
            ASSERT_EQ(event.effectiveRank_, expectedRank);
        ASSERT_TRUE(diagnostics.events_[0].continuationFit_);
        const auto& wait = *diagnostics.events_[0].continuationFit_;
        ASSERT_EQ(wait.effectiveRank_, expectedRank);
        const auto takeFit = [](const ExerciseEventStats_& stats) {
            ExerciseRegression_ fit;
            fit.coefficients_ = stats.coefficients_;
            fit.means_ = stats.normalizationMeans_;
            fit.sigmas_ = stats.normalizationSigmas_;
            fit.powers_ = stats.basisPowers_;
            fit.basisDegree_ = stats.basisDegree_;
            return fit;
        };
        const auto early = takeFit(diagnostics.events_[0]), late = takeFit(diagnostics.events_[1]);

        auto model = Dal::CreateModel<double>(data);
        auto* gsr = dynamic_cast<AAD::GSR_<double>*>(model.get());
        ASSERT_NE(gsr, nullptr);
        gsr->Allocate(timeline, definitions);
        gsr->Init(timeline, definitions);
        AAD::Scenario_<> path;
        AAD::AllocatePath(definitions, path);
        Vector_<> states, normals(gsr->SimDim());
        auto rng = CreateRNG(simulation.rsg_, *model, simulation.useBb_);
        const auto values = [&] {
            return std::array<double, 3>{RegressionPredict(early, std::array<double, 3>{states[0], states[1], 0.0}),
                                         RegressionPredict(wait, std::array<double, 3>{states[0], states[1], 0.0}),
                                         RegressionPredict(late, std::array<double, 3>{states[2], states[3], 0.0})};
        };
        const auto [variance, shiftOfMean] = FirstExerciseWaitingBondTerms(vol, rho);
        double maxWaitError = 0.0, minGap = 1.0;
        rng->SkipTo(training);
        for (size_t i = 0; i < heldOut; ++i) {
            rng->FillNormal(&normals);
            gsr->GenerateAmcPath(normals, &path, samples, &states);
            const auto [take, estimatedWait, later] = values();
            const double bond = std::exp(-2.0 * RATE - 2.0 * (states[0] - 0.4 * states[1] + shiftOfMean) - 2.0 * variance);
            const double expectedGap = (takeCoupon - waitCoupon) * bond;
            maxWaitError = std::max(maxWaitError, std::abs(estimatedWait - waitCoupon * bond));
            minGap = std::min(minGap, take - estimatedWait);
            ASSERT_GT(later, 0.0);
            ASSERT_NEAR(estimatedWait, waitCoupon * bond, 4e-4);
            ASSERT_NEAR(take - estimatedWait, expectedGap, 2e-4);
            ASSERT_EQ(take > estimatedWait, expectedGap > 0.0);
        }
        std::cout << "rho=" << rho << " shift=" << shift << " take/wait ranks=" << diagnostics.events_[0].effectiveRank_ << "/"
                  << wait.effectiveRank_ << " max held-out wait error=" << maxWaitError << " min held-out gap=" << minGap << '\n';

        if (shift == 0.0)
            return; // The dedicated singular-grid test covers rejection of all-axis AAD.
        const auto ramp = [](double x) {
            const double u = std::clamp(x, 0.0, 1.0);
            return u * u * u * (10.0 - u * (15.0 - 6.0 * u));
        };
        const auto smoothPrice = [&](double coupon) {
            gsr->Init(timeline, definitions);
            rng->SkipTo(training + heldOut);
            double sum = 0.0;
            for (size_t i = 0; i < pricing; ++i) {
                rng->FillNormal(&normals);
                gsr->GenerateAmcPath(normals, &path, samples, &states);
                const auto [take, waitValue, later] = values();
                const double cont = waitCoupon * ramp(later / simulation.smooth_) * ramp(later / simulation.smooth_ + 0.5);
                const double weight = ramp(take / simulation.smooth_) * ramp((take - waitValue) / simulation.smooth_ + 0.5);
                sum += (cont + weight * (coupon - cont)) / path.back().numeraire_;
            }
            return sum / pricing;
        };
        const auto risk = MCSimulation<AAD::Number_>(product, data, pricing, valuation, simulation);
        CheckFrozenReplayBumps(risk, gsr, pricing, shift, takeCoupon, smoothPrice);
    }
} // namespace

TEST(ScriptAmericanCashflowTest, TestTwoFactorFrozenReplayMatchesBumpsAndHeldOutWaitingValueNearCollinearity) {
    for (const double rho : {-1.0, 1.0}) {
        for (const double shift : {0.0, 1e-13, 4e-10, 0.005}) {
            SCOPED_TRACE(testing::Message() << "rho=" << rho << " shift=" << shift);
            ASSERT_NO_FATAL_FAILURE(CheckNearCollinearWaitingValueAndReplay(rho, shift));
        }
    }
}

TEST(ScriptAmericanCashflowTest, TestZeroSecondFactorMatchesBridgePolicyAndHistoryCashflows) {
    const Date_ today(2026, 10, 2), past(2026, 10, 1), fixing(2027, 3, 4), first(2027, 10, 4), second(2028, 4, 4), pay(2028, 10, 4);
    const String_ index("IR[USD,LIBOR_6M_LCH,2027-03-04]"), liveIndex("IR[USD,LIBOR_6M_LCH,2027-04-05]");
    const ScriptProductData_ product(
        "zero-slope-with-history",
        {Cell_("STREAM Early"), Cell_("STREAM Late"), Cell_(past), Cell_(fixing), Cell_(first), Cell_(second), Cell_(pay), Cell_(pay)},
        {"USD", "USD", "Early PAYS FIX(" + index + ") ON 2028-10-04", "Early PAYS FIX(" + liveIndex + ") - 0.033 ON 2028-10-04",
         "EXERCISE INTO Early", "EXERCISE INTO Late", "Early PAYS -0.01", "Late PAYS 0.022"});
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = today;
    valuation.fixings_.reset(new MarketFixingSnapshot_({{Index::Parse(index)->Name(), {{DateTime_(past, 0.0), 0.035}}}}));
    MonteCarloSettings_ simulation;
    simulation.useBb_ = true;
    simulation.lsmcTrainingPaths_ = 512;
    simulation.lsmcValidationPaths_ = 128;
    simulation.lsmcRqmcReplicates_ = 3;
    simulation.lsmcTrainingSeed_ = 17;
    simulation.lsmcPricingSeed_ = 29;
    auto vol = TwoFactorSettings(today);
    vol.gValues_(1, 0) = 0.0;
    const auto one = FlatGsr(0.02, today);
    const auto two = NamedGsr(today, vol);
    const auto source = *ParseAmcSource(product);
    LsmcDiagnostics_ single, degenerate;
    constexpr size_t paths = 512;
    const auto a = MCAmericanCashflowSimulation(product, source, Handle_<ModelData_>(one), paths, valuation, simulation, {}, &single);
    const auto b = MCAmericanCashflowSimulation(product, source, two, paths, valuation, simulation, {}, &degenerate);
    ASSERT_NEAR(a.aggregated_ / paths, b.aggregated_ / paths, 1e-12);
    const auto report = ExplainCashflows(product, two, paths, valuation, simulation);
    ASSERT_NEAR(report.pv_.value(), b.aggregated_ / paths, 1e-12);
    ASSERT_EQ(report.rows_.size(), 4u);
    ASSERT_EQ(report.rows_[0].fixings_.front().source_, "FIXING");
    ASSERT_EQ(report.rows_[1].fixings_.front().source_, "PROJECTED");
    ASSERT_NEAR(report.rows_[0].expectedAmount_.value(), 0.035 * report.rows_[0].deliveryProbability_.value(), 1e-12);
    ASSERT_EQ(single.events_.size(), 2u);
    ASSERT_EQ(degenerate.events_.size(), 2u);
    for (size_t i = 0; i < single.events_.size(); ++i) {
        ASSERT_DOUBLE_EQ(single.events_[i].exerciseRate_, degenerate.events_[i].exerciseRate_);
        ASSERT_EQ(single.events_[i].basisDegree_, degenerate.events_[i].basisDegree_);
    }
    ASSERT_GT(single.events_[0].exerciseRate_, 0.0);
    ASSERT_LT(single.events_[0].exerciseRate_, 1.0);
    ASSERT_NEAR(report.rows_[0].deliveryProbability_.value(), degenerate.events_[0].exerciseRate_, 1e-12);
    for (size_t i = 0; i < single.replicateMeans_.size(); ++i)
        ASSERT_NEAR(single.replicateMeans_[i], degenerate.replicateMeans_[i], 1e-12);

    const auto afterExercise = first.AddDays(1);
    valuation.evaluationDate_ = afterExercise;
    valuation.amcExerciseHistoryThrough_ = first;
    valuation.amcExercisedStream_ = "Early";
    Vector_<String_> indices{Index::Parse(index)->Name(), Index::Parse(liveIndex)->Name()};
    valuation.fixings_.reset(
        new MarketFixingSnapshot_({{indices[0], {{DateTime_(past, 0.0), 0.035}}}, {indices[1], {{DateTime_(fixing, 0.0), 0.05}}}}));
    const auto replay = NamedGsr(afterExercise, TwoFactorSettings(afterExercise));
    const double actual = MCSimulation<double>(product, replay, 32768, valuation, simulation).aggregated_ / 32768.0;
    const double expected = (0.035 + 0.05 - 0.033 - 0.01) * std::exp(-RATE * (pay - afterExercise) / 365.0);
    ASSERT_NEAR(actual, expected, 2e-7);
}

TEST(ScriptAmericanCashflowTest, TestFrozenJitMatchesAadetForRepeatedLiborCoupons) {
    const auto product = SwaptionScript(true, 0.5);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", TODAY, "USD", {TODAY, FINAL_PAYMENT}, {0.0, -0.06}, {}, {}));
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {TODAY}, {0.02}, {TODAY}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, vol));
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    MonteCarloSettings_ sim;
    sim.lsmcTrainingPaths_ = 4096;
    sim.smooth_ = 1e-3;
    constexpr size_t paths = 16384;
    sim.aadEngine_ = "AADET";
    const auto aadet = MCSimulation<AAD::Number_>(product, model, paths, valuation, sim);
    sim.aadEngine_ = "JIT";
    const auto jit = MCSimulation<AAD::Number_>(product, model, paths, valuation, sim);
    ASSERT_EQ(aadet.aad_.Backend(), "AADET");
    if (AAD::JitAvailable())
        ASSERT_TRUE(jit.aad_.WholePath()) << jit.aad_.fallback_.c_str();
    ASSERT_EQ(jit.names_, aadet.names_);
    ASSERT_EQ(jit.risks_.size(), aadet.risks_.size());
    ASSERT_NEAR(jit["logdf:OIS:2028-10-01"], aadet["logdf:OIS:2028-10-01"], 1e-8);
    ASSERT_NEAR(jit.aggregated_ / paths, aadet.aggregated_ / paths, 1e-9);
    for (size_t i = 0; i < aadet.risks_.size(); ++i)
        ASSERT_NEAR(jit.risks_[i], aadet.risks_[i], 1e-8) << aadet.names_[i];
}

TEST(ScriptAmericanCashflowTest, TestJitMatchesAadetAcrossPrimalFrozenAadTwoFactorAndRetrainedBump) {
    const auto product = SwaptionScript(true);
    ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    const auto model1f = Handle_<ModelData_>(FlatGsr(0.02));

    MonteCarloSettings_ sim;
    sim.compiled_ = true;
    sim.lsmcTrainingPaths_ = 512;
    sim.aadEngine_ = "AADET";
    const auto aadetFwd = MCSimulation<double>(product, model1f, 512, valuation, sim);
    sim.aadEngine_ = "JIT";
    JitDiagnostics_ trace;
    const ScopedJitDiagnostics_ observe(&trace);
    const auto jitFwd = MCSimulation<double>(product, model1f, 512, valuation, sim);
    if (AAD::JitAvailable()) {
        ASSERT_GE(trace.size(), 2U);
        ASSERT_EQ(trace.front().phase_, "AMC.Training");
        ASSERT_EQ(trace.back().phase_, "AMC.Price");
        ASSERT_TRUE(trace.front().execution_.WholePath());
        ASSERT_TRUE(jitFwd.aad_.WholePath());
    }
    ASSERT_NEAR(jitFwd.aggregated_ / 512.0, aadetFwd.aggregated_ / 512.0, 1e-12);

    sim.enableAad_ = true;
    sim.smooth_ = 1e-3;
    sim.aadEngine_ = "AADET";
    const auto aadetAad = MCSimulation<AAD::Number_>(product, model1f, 512, valuation, sim);
    const size_t beforeJit = AAD::SweepStatistics().jit_;
    sim.aadEngine_ = "JIT";
    const auto jitAad = MCSimulation<AAD::Number_>(product, model1f, 512, valuation, sim);
    if (AAD::JitAvailable())
        ASSERT_GT(AAD::SweepStatistics().jit_, beforeJit);
    ASSERT_EQ(aadetAad.aad_.Backend(), "AADET");
    ASSERT_TRUE(aadetAad.aad_.fallback_.empty());
    if (AAD::JitAvailable()) {
        ASSERT_TRUE(jitAad.aad_.WholePath()) << jitAad.aad_.fallback_.c_str();
        ASSERT_GT(jitAad.aad_.workspaceBytesPerWorker_, 0U);
        ASSERT_EQ(trace.back().phase_, "AMC.AAD");
        ASSERT_EQ(jitAad.aad_.lanes_, trace.back().execution_.lanes_);
    }
    ASSERT_NEAR(jitAad.aggregated_ / 512.0, aadetAad.aggregated_ / 512.0, 1e-12);
    for (size_t i = 0; i < aadetAad.risks_.size(); ++i)
        ASSERT_NEAR(jitAad.risks_[i], aadetAad.risks_[i], 1e-8);

    sim.lsmcPolicyRiskMode_ = "RetrainedBump";
    sim.aadEngine_ = "AADET";
    const auto aadetRetrain = MCSimulation<AAD::Number_>(product, model1f, 256, valuation, sim);
    sim.aadEngine_ = "JIT";
    const auto jitRetrain = MCSimulation<AAD::Number_>(product, model1f, 256, valuation, sim);
    ASSERT_NEAR(jitRetrain.aggregated_ / 256.0, aadetRetrain.aggregated_ / 256.0, 1e-12);
    for (size_t i = 0; i < aadetRetrain.risks_.size(); ++i)
        ASSERT_NEAR(jitRetrain.risks_[i], aadetRetrain.risks_[i], 1e-7);

    // Use an earlier fixing date so the known coupon is genuinely independent of the 2F state at FIRST_EXERCISE.
    const Date_ earlyFixing = TODAY.AddDays(180);
    const ScriptProductData_ product2f(
        "exercise-into-2f-swap",
        {Cell_("K"), Cell_("STREAM Swap2Y"), Cell_("STREAM Swap1Y"), Cell_(earlyFixing), Cell_(FIRST_EXERCISE), Cell_(SECOND_EXERCISE),
         Cell_(SECOND_EXERCISE), Cell_(FINAL_PAYMENT), Cell_(FINAL_PAYMENT), Cell_(FINAL_PAYMENT)},
        {"0.03", "USD", "USD", FloatCoupon("Swap2Y", earlyFixing, SECOND_EXERCISE), "EXERCISE INTO Swap2Y", "EXERCISE INTO Swap1Y",
         FixedCoupon("Swap2Y"), FixedCoupon("Swap2Y"), "Swap1Y PAYS 0.017", FixedCoupon("Swap1Y")});
    auto vol2f = TwoFactorSettings(TODAY);
    vol2f.hKnotDates_.push_back(SECOND_EXERCISE);
    vol2f.hValues_ = Matrix_<>(2, 2, 1.0);
    vol2f.hValues_(1, 0) = -0.4;
    vol2f.hValues_(1, 1) = 0.65;
    const auto model2f = NamedGsr(TODAY, vol2f);
    sim.lsmcPolicyRiskMode_ = "Frozen";
    sim.lsmcBasisDegree_ = 2;
    sim.aadEngine_ = "AADET";
    const auto aadet2f = MCSimulation<AAD::Number_>(product2f, model2f, 512, valuation, sim);
    sim.aadEngine_ = "JIT";
    const auto jit2f = MCSimulation<AAD::Number_>(product2f, model2f, 512, valuation, sim);
    ASSERT_NEAR(jit2f.aggregated_ / 512.0, aadet2f.aggregated_ / 512.0, 1e-11);
    for (size_t i = 0; i < aadet2f.risks_.size(); ++i)
        ASSERT_NEAR(jit2f.risks_[i], aadet2f.risks_[i], 1e-8 * (1.0 + std::abs(aadet2f.risks_[i])));
}
