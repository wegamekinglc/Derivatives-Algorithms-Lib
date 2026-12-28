//
// Created by wegam on 2022/6/5.
//

#include <gtest/gtest.h>

#include <string>

#include <dal/math/buffercapacity.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/parser.hpp>
#include <dal/script/node.hpp>
#include <dal/script/visitor/all.hpp>

#include "scriptbudget.hpp"

using namespace Dal;
using namespace Dal::Script;
using namespace Dal::Script::TestSupport;

namespace {
    void AssertParserError(const String_& event, const String_& expected) {
        Parser_ parser;
        try {
            static_cast<void>(parser.Parse(event));
            FAIL() << "expected ScriptError_";
        } catch (const ScriptError_& error) {
            const std::string message(error.what());
            ASSERT_GE(message.size(), expected.size());
            ASSERT_EQ(message.substr(message.size() - expected.size()), std::string(expected.data(), expected.size()));
        }
    }

    template <class NodeType_> void AssertUnaryFunction(const String_& name) {
        SCOPED_TRACE(name);
        Parser_ parser;
        const auto event = parser.Parse("result = " + name + "(sPoT())");
        ASSERT_EQ(event.size(), 1);
        const auto* function = dynamic_cast<const NodeType_*>(event[0]->arguments_[1].get());
        ASSERT_NE(function, nullptr);
        ASSERT_EQ(function->arguments_.size(), 1);
        ASSERT_NE(dynamic_cast<const NodeSpot_*>(function->arguments_[0].get()), nullptr);
        for (const String_& arguments : {String_(""), String_("1, 2")})
            ASSERT_NO_FATAL_FAILURE(
                AssertParserError("result = " + name + "(" + arguments + ")", "Function " + name + ": wrong number of arguments_"));
        ASSERT_NO_FATAL_FAILURE(AssertParserError("result = " + name, "No opening ( following function name"));
    }

    template <class NodeType_> void AssertExtremumFunction(const String_& name) {
        SCOPED_TRACE(name);
        for (int count : {0, 2, 3, 1000, 1001}) {
            SCOPED_TRACE(count);
            String_ expression = "result = " + name + "(";
            for (int i = 1; i <= count; ++i)
                expression += (i == 1 ? "" : ",") + String_(std::to_string(i));
            expression += ")";
            if (count == 0 || count == 1001) {
                ASSERT_NO_FATAL_FAILURE(AssertParserError(expression, "Function " + name + ": wrong number of arguments_"));
                continue;
            }
            Parser_ parser;
            const auto event = parser.Parse(expression);
            const Node_* node = event[0]->arguments_[1].get();
            for (int i = count; i >= 2; --i) {
                const auto* extremum = dynamic_cast<const NodeType_*>(node);
                ASSERT_NE(extremum, nullptr);
                ASSERT_EQ(extremum->arguments_.size(), 2);
                const auto* right = dynamic_cast<const NodeConst_*>(extremum->arguments_[1].get());
                ASSERT_NE(right, nullptr);
                ASSERT_DOUBLE_EQ(right->constVal_, i);
                node = extremum->arguments_[0].get();
            }
            const auto* first = dynamic_cast<const NodeConst_*>(node);
            ASSERT_NE(first, nullptr);
            ASSERT_DOUBLE_EQ(first->constVal_, 1.0);
        }
    }

    // Validate the operand order of the NodeSub_ inside a comparison node.
    // The parser encodes both `<` and `>` as NodeSup_ (and both `<=`/`>=` as
    // NodeSupEqual_), distinguishing them only by swapping the subtraction
    // operands: `x > 2` becomes `x - 2`, while `x < 2` becomes `2 - x`. With
    // constFirst=true the subtraction is `c - v`; otherwise it is `v - c`.
    void AssertCmpSubOrder(const Node_* cmp, bool constFirst, double c, const String_& v) {
        ASSERT_NE(cmp, nullptr);
        auto sub = dynamic_cast<const NodeSub_*>(cmp->arguments_[0].get());
        ASSERT_NE(sub, nullptr);
        const Node_* lhs = sub->arguments_[0].get();
        const Node_* rhs = sub->arguments_[1].get();
        auto cn = dynamic_cast<const NodeConst_*>(constFirst ? lhs : rhs);
        auto vn = dynamic_cast<const NodeVar_*>(constFirst ? rhs : lhs);
        ASSERT_NE(cn, nullptr);
        ASSERT_NE(vn, nullptr);
        ASSERT_DOUBLE_EQ(cn->constVal_, c);
        ASSERT_EQ(vn->name_, v);
    }
} // namespace

TEST(ScriptTest, TestParseAssign) {
    Parser_ parser;
    String_ event = "x = 2";
    auto res = parser.Parse(event);
    ASSERT_EQ(res.size(), 1);
    auto toTest1 = dynamic_cast<NodeAssign_*>(res[0].get());
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest1->arguments_[0].get()), nullptr);
    auto toTest3 = dynamic_cast<NodeConst_*>(toTest1->arguments_[1].get());
    ASSERT_NEAR(toTest3->constVal_, 2.0, 1e-10);
}


TEST(ScriptTest, TestParseScientificNotationConstants) {
    Parser_ parser;
    ASSERT_NO_THROW(static_cast<void>(parser.Parse("x = 1e-7 + 2.5E+3")));
}

TEST(ScriptTest, TestNumericLiteralBoundariesForBothTokenSources) {
    const String_ text = "x=0000120 x=4294967295 x=4294967296 x=3.125 x=1e-7 x=.125 x=1.234567890123456789";
    Parser_ parser;
    const auto event = parser.Parse(text);
    const auto tokens = Lex(text);
    auto cur = tokens.begin();
    const double expected[] = {120.0, 4294967295.0, 4294967296.0, 3.125, 1e-7, 0.125, 1.234567890123456789};
    ASSERT_EQ(event.size(), std::size(expected));
    for (size_t i = 0; i < event.size(); ++i) {
        const auto statement = parser.ParseStatement(cur, tokens.end());
        ASSERT_DOUBLE_EQ(Downcast<NodeConst_>(statement->arguments_[1])->constVal_, expected[i]);
        ASSERT_DOUBLE_EQ(Downcast<NodeConst_>(event[i]->arguments_[1])->constVal_, expected[i]);
    }
    ASSERT_EQ(cur, tokens.end());
    ASSERT_THROW(parser.Parse("x=120bad"), Exception_);
    // A C numeric conversion could read the exponent across the separate '+' token.
    ASSERT_THROW(parser.Parse("x=0x1p+2"), Exception_);
    ASSERT_THROW(parser.Parse("x=1e999"), std::out_of_range);
}

TEST(ScriptTest, TestParseLog) {
    Parser_ parser;
    String_ event = R"(
        y = 2.0
        x = Log(y)
    )";
    auto res = parser.Parse(event);
    ASSERT_EQ(res.size(), 2);
    auto toTest1 = dynamic_cast<NodeLog_*>(res[1]->arguments_[1].get());
    ASSERT_NE(toTest1, nullptr);
}

TEST(ScriptTest, TestParseExp) {
    Parser_ parser;
    String_ event = R"(
        y = 2.0
        x = Exp(y)
    )";
    auto res = parser.Parse(event);
    ASSERT_EQ(res.size(), 2);
    auto toTest1 = dynamic_cast<NodeExp_*>(res[1]->arguments_[1].get());
    ASSERT_NE(toTest1, nullptr);
}

TEST(ScriptTest, TestParseSqrt) {
    Parser_ parser;
    String_ event = R"(
        y = 2.0
        x = Sqrt(y)
    )";
    auto res = parser.Parse(event);
    ASSERT_EQ(res.size(), 2);
    auto toTest1 = dynamic_cast<NodeSqrt_*>(res[1]->arguments_[1].get());
    ASSERT_NE(toTest1, nullptr);
}

TEST(ScriptTest, TestParseUnaryFunctionCaseArityAndErrorText) {
    for (const String_& name : {String_("LOG"), String_("log"), String_("lOg")})
        ASSERT_NO_FATAL_FAILURE(AssertUnaryFunction<NodeLog_>(name));
    for (const String_& name : {String_("SQRT"), String_("sqrt"), String_("sQrT")})
        ASSERT_NO_FATAL_FAILURE(AssertUnaryFunction<NodeSqrt_>(name));
    for (const String_& name : {String_("EXP"), String_("exp"), String_("eXp")})
        ASSERT_NO_FATAL_FAILURE(AssertUnaryFunction<NodeExp_>(name));

    Parser_ parser;
    const auto event = parser.Parse("result = lOg(sQrT(eXp(2)))");
    const auto* log = dynamic_cast<const NodeLog_*>(event[0]->arguments_[1].get());
    ASSERT_NE(log, nullptr);
    const auto* sqrt = dynamic_cast<const NodeSqrt_*>(log->arguments_[0].get());
    ASSERT_NE(sqrt, nullptr);
    ASSERT_NE(dynamic_cast<const NodeExp_*>(sqrt->arguments_[0].get()), nullptr);
}

TEST(ScriptTest, TestParseExtremumFunctionCaseArityAndLeftFold) {
    for (const String_& name : {String_("MIN"), String_("min"), String_("mIn")})
        ASSERT_NO_FATAL_FAILURE(AssertExtremumFunction<NodeMin_>(name));
    for (const String_& name : {String_("MAX"), String_("max"), String_("mAx")})
        ASSERT_NO_FATAL_FAILURE(AssertExtremumFunction<NodeMax_>(name));
}

TEST(ScriptTest, TestParseSingleExtremumArgumentKeepsVectorRouting) {
    for (const String_& name : {String_("mIn"), String_("mAx")}) {
        SCOPED_TRACE(name);
        Parser_ parser({}, {{"WEIGHTS", {3.0, 1.0, 2.0}}});
        const auto event = parser.Parse("a = " + name + "(weights) b = " + name + "(values)");
        const auto* constant = dynamic_cast<const NodeConst_*>(event[0]->arguments_[1].get());
        ASSERT_NE(constant, nullptr);
        ASSERT_DOUBLE_EQ(constant->constVal_, name == "MIN" ? 1.0 : 3.0);
        const auto* reduction = dynamic_cast<const NodeVectorReduce_*>(event[1]->arguments_[1].get());
        ASSERT_NE(reduction, nullptr);
        ASSERT_EQ(reduction->name_, "values");
        ASSERT_EQ(reduction->kind_, name == "MIN" ? NodeVectorReduce_::Kind_::Minimum : NodeVectorReduce_::Kind_::Maximum);
        const String_ numeric = "result = " + name + "(1)";
        ASSERT_NO_FATAL_FAILURE(AssertParserError(numeric, "InvalidVectorReduction: expected a vector name; " + Lex(numeric)[2].source_.Describe()));
        ASSERT_NO_FATAL_FAILURE(AssertParserError("result = " + name + "(values[0])", "Function " + name + ": wrong number of arguments_"));
    }
}

TEST(ScriptTest, TestParseBuiltinLookupKeepsSpecialFormsAndVariableFallback) {
    Parser_ parser({{"STRIKE", 100.0}});
    const Date_ date(2027, 1, 11);
    const Vector_<SourceOrigin_> origins{{0, 37, date}};
    const auto event = parser.Parse("result = sPoT()", origins);
    const auto* spot = dynamic_cast<const NodeSpot_*>(event[0]->arguments_[1].get());
    ASSERT_NE(spot, nullptr);
    ASSERT_EQ(spot->source_.row_, 37);
    ASSERT_EQ(spot->source_.eventDate_, date);
    ASSERT_EQ(spot->source_.offset_, 9);
    ASSERT_NO_FATAL_FAILURE(AssertParserError("result = sPoT(1)", "Function sPoT: wrong number of arguments_"));
    const auto variables = parser.Parse("result = logger + sqrtValue + expValue + minimum + maximum + STRIKE");
    VarIndexer_ indexer;
    variables[0]->Accept(indexer);
    ASSERT_EQ(indexer.VarNames(), (Vector_<String_>{"result", "logger", "sqrtValue", "expValue", "minimum", "maximum"}));
    const auto* constant = dynamic_cast<const NodeConstVar_*>(variables[0]->arguments_[1]->arguments_[1].get());
    ASSERT_NE(constant, nullptr);
    ASSERT_DOUBLE_EQ(constant->constVal_, 100.0);
    ASSERT_NO_FATAL_FAILURE(AssertParserError("result = dCf()", "missing `basis` for `DCF`"));
    ASSERT_NO_FATAL_FAILURE(AssertParserError("result = dCf(ACT365F, 2023-04-23, 2024-04-23, 2025-04-23)", "too many arguments for `DCF`"));
    const auto fixing = parser.Parse("result = fIx(EQ[DAL523], 2026-09-11)", origins);
    const auto* fix = dynamic_cast<const NodeFix_*>(fixing[0]->arguments_[1].get());
    ASSERT_NE(fix, nullptr);
    ASSERT_EQ(fix->literal_.raw_, "EQ[DAL523]");
    ASSERT_EQ(fix->fixingDate_, Date_(2026, 9, 11));
    ASSERT_EQ(fix->source_.row_, 37);
    ASSERT_EQ(fix->source_.eventDate_, date);
    ASSERT_EQ(parser.PreparationError(), fix->PreparationError());
}

TEST(ScriptTest, TestParserDCF) {
    Parser_ parser;
    String_ event = "x = DCF(ACT365F, 2023-04-23, 2024-04-23)";
    auto res = parser.Parse(event);
    const auto val = dynamic_cast<NodeConst_*>(res[0]->arguments_[1].get())->constVal_;
    ASSERT_NEAR(val, 1.00274, 1e-5);
}

TEST(ScriptTest, TestParserDCFRejectsExtraArguments) {
    Parser_ parser;
    ASSERT_THROW(parser.Parse("x = DCF(ACT365F, 2023-04-23, 2024-04-23, 2025-04-23)"), ScriptError_);
}

TEST(ScriptTest, TestDCFSeparatorsAndCursorPosition) {
    const String_ input = "x = DCF(ACT365F,, 2024-02-28,, 2024-03-01) y = 2";
    Parser_ parser;
    const auto tokens = Lex(input);
    auto cur = tokens.begin();
    const auto statement = parser.ParseStatement(cur, tokens.end());
    ASSERT_NE(cur, tokens.end());
    ASSERT_EQ(cur->Text(), "y");
    ASSERT_NEAR(Downcast<NodeConst_>(statement->arguments_[1])->constVal_, 2.0 / 365.0, 1e-10);
    ASSERT_NO_FATAL_FAILURE(AssertParserError("x = DCF(ACT365F,,)", "missing `start` for `DCF`"));
    ASSERT_NO_FATAL_FAILURE(AssertParserError("x = DCF(ACT365F, 2024-02-28)", "missing `end` for `DCF`"));
    ASSERT_NO_FATAL_FAILURE(AssertParserError("x = DCF(ACT365F, 2024-02-28, 2024-03-01,)", "too many arguments for `DCF`"));
}

TEST(ScriptTest, TestDateLiteralsRetainStrictFixingAndFlexibleDayCount) {
    Parser_ parser;
    const auto event = parser.Parse("x = DCF(ACT365F, 02/28/2024, 2024-03-01) y = FIX(EQ[AAPL], 2024-02-29)");
    ASSERT_EQ(event.size(), 2);
    ASSERT_NEAR(Downcast<NodeConst_>(event[0]->arguments_[1])->constVal_, 2.0 / 365.0, 1e-12);
    ASSERT_EQ(Downcast<NodeFix_>(event[1]->arguments_[1])->fixingDate_, Date_(2024, 2, 29));
    for (const char* date : {"02/29/2024", "2024-2-29", "2024-02-2X", "2024 -02-29", "2023-02-29"})
        AssertScriptError([&] { parser.Parse("x = FIX(EQ[AAPL], " + String_(date) + ")"); }, {"InvalidFixingDate", "column=19"});
}

TEST(ScriptTest, TestParseIf) {
    Parser_ parser;
    String_ event = R"(
        IF x >= 2 THEN
            y = 3 + x
        END
    )";
    auto res = parser.Parse(event);
    ASSERT_EQ(res.size(), 1);
    auto toTest1 = dynamic_cast<NodeIf_*>(res[0].get());
    ASSERT_EQ(toTest1->firstElse_, -1);

    auto toTest2 = dynamic_cast<NodeSupEqual_*>(toTest1->arguments_[0].get());
    auto toTest3 = dynamic_cast<NodeSub_*>(toTest2->arguments_[0].get());
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest3->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(toTest3->arguments_[1].get()), nullptr);

    auto toTest6 = dynamic_cast<NodeAssign_*>(toTest1->arguments_[1].get());
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest6->arguments_[0].get()), nullptr);
    auto toTest8 = dynamic_cast<NodeAdd_*>(toTest6->arguments_[1].get());
    ASSERT_NE(dynamic_cast<NodeConst_*>(toTest8->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest8->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParseIfWithElse) {
    Parser_ parser;
    String_ event = R"(
        IF x >= 2 THEN
            y = 3 + x
        ELSE
            y = x
        END
    )";
    auto res = parser.Parse(event);
    ASSERT_EQ(res.size(), 1);
    auto toTest1 = dynamic_cast<NodeIf_*>(res[0].get());
    ASSERT_TRUE(toTest1);
    ASSERT_EQ(toTest1->firstElse_, 2);

    auto toTest2 = dynamic_cast<NodeSupEqual_*>(toTest1->arguments_[0].get());
    auto toTest3 = dynamic_cast<NodeSub_*>(toTest2->arguments_[0].get());
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest3->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(toTest3->arguments_[1].get()), nullptr);

    auto toTest6 = dynamic_cast<NodeAssign_*>(toTest1->arguments_[1].get());
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest6->arguments_[0].get()), nullptr);
    auto toTest8 = dynamic_cast<NodeAdd_*>(toTest6->arguments_[1].get());
    ASSERT_NE(dynamic_cast<NodeConst_*>(toTest8->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest8->arguments_[1].get()), nullptr);

    auto toTest11 = dynamic_cast<NodeAssign_*>(toTest1->arguments_[2].get());
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest11->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeVar_*>(toTest11->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParseForUnrollsConstantBounds) {
    Parser_ parser({{"COUNT", 3.0}});
    auto statements = parser.Parse("FOR(i, 0, COUNT) x = x + i END");
    ASSERT_EQ(statements.size(), 1);
    const auto* collected = dynamic_cast<const NodeCollect_*>(statements[0].get());
    ASSERT_NE(collected, nullptr);
    ASSERT_EQ(collected->arguments_.size(), 3);
    for (size_t i = 0; i < 3; ++i) {
        const auto* assign = dynamic_cast<const NodeAssign_*>(collected->arguments_[i].get());
        ASSERT_NE(assign, nullptr);
        const auto* add = dynamic_cast<const NodeAdd_*>(assign->arguments_[1].get());
        ASSERT_NE(add, nullptr);
        const auto* index = dynamic_cast<const NodeConst_*>(add->arguments_[1].get());
        ASSERT_NE(index, nullptr);
        ASSERT_DOUBLE_EQ(index->constVal_, static_cast<double>(i));
    }
}

TEST(ScriptTest, TestParserBudgetResetsAcrossOverloads) {
    for (bool withContext : {false, true}) {
        Parser_ parser;
        ParseContext_ context;
        for (int i = 0; i < 10; ++i) {
            const auto event = i % 2 ? parser.Parse(BUDGET_LOOP, {}, &context) : parser.Parse(BUDGET_LOOP);
            ASSERT_EQ(event.size(), 1);
            AssertBudgetLoop(*event[0], 10000);
        }
        const Vector_<SourceOrigin_> origins{{0, 42, Date_(2027, 1, 11)}};
        const auto event = withContext ? parser.Parse(SMALL_BUDGET_LOOP, origins, &context) : parser.Parse(SMALL_BUDGET_LOOP, origins);
        ASSERT_EQ(event.size(), 1);
        AssertBudgetLoop(*event[0], 1);
        Parser_ fresh;
        const auto control = fresh.Parse(SMALL_BUDGET_LOOP);
        ASSERT_EQ(control.size(), 1);
        AssertBudgetLoop(*control[0], 1);
        if (withContext) {
            ASSERT_EQ(context.statement_, 0);
            ASSERT_EQ(context.source_.row_, 42);
            ASSERT_EQ(context.source_.eventDate_, Date_(2027, 1, 11));
        }
    }
}

TEST(ScriptTest, TestParserBudgetRecoversAfterParseErrors) {
    for (const String_ failed : {String_(NESTED_BUDGET_LOOP), String_(FullEventBudget() + "x =")}) {
        Parser_ parser;
        AssertScriptError([&] { parser.Parse(failed); }, {failed == NESTED_BUDGET_LOOP ? BUDGET_ERROR : "unexpected end"});
        const auto small = parser.Parse(SMALL_BUDGET_LOOP);
        ASSERT_EQ(small.size(), 1);
        AssertBudgetLoop(*small[0], 1);
        const auto full = parser.Parse(FullEventBudget());
        ASSERT_EQ(full.size(), 10);
        for (const auto& node : full)
            AssertBudgetLoop(*node, 10000);
    }
}

TEST(ScriptTest, TestParserBudgetRecoveryPreservesFixedBindings) {
    const std::map<String_, double> scalars{{"COUNT", 2.}, {"K", 7.}};
    const std::map<String_, Vector_<>> vectors{{"WEIGHTS", {0.25, 0.75}}};
    Parser_ parser(scalars, vectors), fresh(scalars, vectors);
    AssertScriptError([&] { parser.Parse(NESTED_BUDGET_LOOP); }, {BUDGET_ERROR});
    const String_ input = "FOR(i, 0, COUNT) x = WEIGHTS[i] + K END";
    const auto recovered = parser.Parse(input);
    const auto control = fresh.Parse(input);
    for (const auto* event : {&recovered, &control}) {
        ASSERT_EQ(event->size(), 1);
        const auto* collection = dynamic_cast<const NodeCollect_*>((*event)[0].get());
        ASSERT_NE(collection, nullptr);
        ASSERT_EQ(collection->arguments_.size(), 2);
        for (size_t i = 0; i < 2; ++i) {
            const auto* assignment = dynamic_cast<const NodeAssign_*>(collection->arguments_[i].get());
            ASSERT_NE(assignment, nullptr);
            const auto* addition = dynamic_cast<const NodeAdd_*>(assignment->arguments_[1].get());
            ASSERT_NE(addition, nullptr);
            const auto* weight = dynamic_cast<const NodeConst_*>(addition->arguments_[0].get());
            const auto* parameter = dynamic_cast<const NodeConstVar_*>(addition->arguments_[1].get());
            ASSERT_NE(weight, nullptr);
            ASSERT_NE(parameter, nullptr);
            ASSERT_DOUBLE_EQ(weight->constVal_, i == 0 ? 0.25 : 0.75);
            ASSERT_EQ(parameter->name_, "K");
            ASSERT_DOUBLE_EQ(parameter->constVal_, 7.);
        }
    }
}

TEST(ScriptTest, TestParserBudgetRecoveryKeepsCurrentOriginsAndContext) {
    Parser_ parser;
    parser.Parse(FullEventBudget());
    ParseContext_ context;
    const Date_ oldDate(2027, 1, 1), currentDate(2027, 1, 2);
    const Vector_<SourceOrigin_> oldOrigins{{0, 90, oldDate}}, currentOrigins{{0, 42, currentDate}};
    AssertScriptError([&] { parser.Parse("x = 1\n@", oldOrigins, &context); },
                      {"InvalidScript", "row=90", "event=2027-01-01", "line=2", "column=1", "offset=6"});
    ASSERT_EQ(context.source_.row_, 90);
    ASSERT_EQ(context.source_.offset_, 6);
    const auto event = parser.Parse(SMALL_BUDGET_LOOP, currentOrigins, &context);
    ASSERT_EQ(event.size(), 1);
    AssertBudgetLoop(*event[0], 1);
    Parser_ fresh;
    ParseContext_ control;
    fresh.Parse(SMALL_BUDGET_LOOP, currentOrigins, &control);
    ASSERT_EQ(context.statement_, control.statement_);
    ASSERT_EQ(context.source_.row_, control.source_.row_);
    ASSERT_EQ(context.source_.eventDate_, control.source_.eventDate_);
    ASSERT_EQ(context.source_.line_, control.source_.line_);
    ASSERT_EQ(context.source_.column_, control.source_.column_);
    ASSERT_EQ(context.source_.offset_, control.source_.offset_);
    AssertScriptError([&] { parser.Parse("FOR(i, 0, 10001) x = i END", currentOrigins, &context); },
                      {"InvalidFor: range must contain at most 10000 iterations", "row=42", "event=2027-01-02"});
    ASSERT_EQ(context.source_.row_, 42);
    ASSERT_EQ(context.source_.eventDate_, currentDate);
}

TEST(ScriptTest, TestParserBudgetIsIndependentPerInstance) {
    Parser_ first, second;
    ASSERT_EQ(first.Parse(FullEventBudget()).size(), 10);
    ASSERT_EQ(second.Parse(FullEventBudget()).size(), 10);
    AssertScriptError([&] { first.Parse(NESTED_BUDGET_LOOP); }, {BUDGET_ERROR});
    const auto event = second.Parse(SMALL_BUDGET_LOOP);
    ASSERT_EQ(event.size(), 1);
    AssertBudgetLoop(*event[0], 1);
}

TEST(ScriptTest, TestRepeatedEventsRebindOriginsAndOwnTheirTrees) {
    Parser_ parser;
    ParseContext_ context;
    const String_ text = "rate = spot()\npay PAYS rate ON 2D";
    const Date_ first(2027, 1, 4), next(2027, 1, 11);
    const auto a = parser.Parse(text, {{0, 7, first}});
    const auto b = parser.Parse(text, {{0, 9, next}}, &context);
    ASSERT_EQ(a.size(), 2);
    ASSERT_EQ(b.size(), 2);
    ASSERT_NE(a[0].get(), b[0].get());
    ASSERT_EQ(Downcast<NodePays_>(a[1])->paymentDate_, first.AddDays(2));
    ASSERT_EQ(Downcast<NodePays_>(b[1])->paymentDate_, next.AddDays(2));
    ASSERT_EQ(Downcast<NodeSpot_>(a[0]->arguments_[1])->source_.row_, 7);
    ASSERT_EQ(Downcast<NodeSpot_>(b[0]->arguments_[1])->source_.eventDate_, next);
    ASSERT_EQ(context.statement_, 1);
    ASSERT_EQ(context.source_.row_, 9);
    ASSERT_EQ(context.source_.line_, 2);
    ASSERT_EQ(context.source_.eventDate_, next);

    const auto merged = parser.Parse(text, {{0, 11, next}, {text.find("pay"), 12, next}});
    ASSERT_EQ(Downcast<NodeAssign_>(merged[0])->source_.row_, 11);
    ASSERT_EQ(Downcast<NodePays_>(merged[1])->source_.row_, 12);
    AssertScriptError([&] { parser.Parse(text, {}, &context); }, {"InvalidPaymentDate", "line=2"});
    ASSERT_FALSE(context.source_.eventDate_);
    ASSERT_EQ(context.source_.row_, 0);
    ASSERT_EQ(parser.Parse(text, {{0, 10, first}}).size(), 2);
}

TEST(ScriptTest, TestRepeatedEventsPreserveExactSpelling) {
    Parser_ parser;
    for (int i = 0; i < 2; ++i)
        ASSERT_EQ(parser.Parse("x = FIX(EQ[Aapl])").size(), 1);
    const auto a = parser.Parse("x = FIX(EQ[Aapl])");
    const auto b = parser.Parse("X = FIX(EQ[AAPL])");
    ASSERT_STREQ(Downcast<NodeVar_>(a[0]->arguments_[0])->name_.c_str(), "x");
    ASSERT_STREQ(Downcast<NodeVar_>(b[0]->arguments_[0])->name_.c_str(), "X");
    ASSERT_STREQ(Downcast<NodeFix_>(a[0]->arguments_[1])->literal_.raw_.c_str(), "EQ[Aapl]");
    ASSERT_STREQ(Downcast<NodeFix_>(b[0]->arguments_[1])->literal_.raw_.c_str(), "EQ[AAPL]");
    for (int i = 0; i < 3; ++i)
        ASSERT_EQ(parser.Parse("lowercase = SPOT()").size(), 1);
    const auto upper = parser.Parse("LOWERCASE = SPOT()");
    ASSERT_STREQ(Downcast<NodeVar_>(upper[0]->arguments_[0])->name_.c_str(), "LOWERCASE");
}

TEST(ScriptTest, TestRepeatedBranchesRebuildPristineNodesAndContext) {
    Parser_ parser({{"K", 95.0}});
    const String_ text = "IF SPOT() > K:0.1 THEN alive = 1 ELSE alive = 0 END\npay PAYS MAX(SPOT() - K, 0)";
    const Date_ date(2027, 3, 1);
    for (size_t i = 0; i < 4; ++i) {
        ParseContext_ context;
        const auto current = date.AddDays(static_cast<int>(i));
        auto event = parser.Parse(text, {{0, i + 1, current}}, i == 0 ? nullptr : &context);
        ASSERT_EQ(event.size(), 2);
        ASSERT_TRUE(parser.HasPays());
        ASSERT_FALSE(parser.HasExercise());
        if (i != 0) {
            ASSERT_EQ(context.statement_, 1);
            ASSERT_EQ(context.source_.line_, 2);
            ASSERT_EQ(context.source_.column_, 1);
            ASSERT_EQ(context.source_.row_, i + 1);
            ASSERT_EQ(context.source_.eventDate_, current);
        }
        auto* branch = Downcast<NodeIf_>(event.front());
        ASSERT_EQ(branch->firstElse_, 2);
        ASSERT_FALSE(branch->alwaysTrue_);
        ASSERT_EQ(branch->arguments_.size(), 3);
        auto* comparison = Downcast<NodeSup_>(branch->arguments_[0]);
        ASSERT_DOUBLE_EQ(comparison->eps_, 0.1);
        auto* spot = Downcast<NodeSpot_>(comparison->arguments_[0]->arguments_[0]);
        ASSERT_FALSE(spot->observationId_);
        ASSERT_EQ(spot->source_.eventDate_, current);
        ASSERT_EQ(Downcast<NodeAssign_>(branch->arguments_[2])->source_.row_, i + 1);
        ASSERT_EQ(Downcast<NodePays_>(event.back())->source_.row_, i + 1);
        spot->observationId_ = 42;
        branch->alwaysTrue_ = true;
        branch->arguments_.clear();
    }
    Parser_ copy = parser;
    ASSERT_EQ(parser.Parse("x = 1").size(), 1);
    ASSERT_FALSE(parser.HasPays());
    ParseContext_ context;
    const auto event = copy.Parse(text, {}, &context);
    ASSERT_EQ(context.source_.row_, 0);
    ASSERT_FALSE(Downcast<NodePays_>(event.back())->source_.eventDate_);
    ASSERT_TRUE(copy.HasPays());
}

TEST(ScriptTest, TestRepeatedExerciseVectorsAndDynamicFixings) {
    Parser_ parser;
    const Date_ date(2027, 4, 2);
    const String_ vector = "APPEND(samples, SPOT()) samples[0] = 2 EXERCISE SUM(samples) IF samples[0] >= 1:0.25";
    for (size_t row = 1; row <= 4; ++row) {
        const auto event = parser.Parse(vector, {{0, row, date}});
        ASSERT_EQ(event.size(), 3);
        ASSERT_TRUE(parser.HasExercise());
        ASSERT_FALSE(parser.HasPays());
        ASSERT_EQ(Downcast<NodeVectorAppend_>(event[0])->source_.row_, row);
        ASSERT_EQ(Downcast<NodeVectorEntry_>(event[1]->arguments_[0])->source_.row_, row);
        const auto* exercise = Downcast<NodeExercise_>(event[2]);
        ASSERT_EQ(exercise->source_.row_, row);
        ASSERT_DOUBLE_EQ(exercise->eps_, 0.25);
        ASSERT_EQ(Downcast<NodeVectorReduce_>(exercise->arguments_[0])->source_.row_, row);
    }
    for (size_t row = 1; row <= 4; ++row) {
        const auto current = date.AddDays(static_cast<int>(row));
        const auto event = parser.Parse("pay PAYS FIX(EQ[Abc]) ON 2D", {{0, row, current}});
        ASSERT_EQ(Downcast<NodePays_>(event[0])->paymentDate_, current.AddDays(2));
        const auto* fix = Downcast<NodeFix_>(event[0]->arguments_[1]);
        ASSERT_EQ(fix->source_.row_, row);
        ASSERT_EQ(parser.PreparationError(), fix->PreparationError());
        ASSERT_FALSE(parser.HasExercise());
    }
}

TEST(ScriptTest, TestOwnedTokenCursorUsesBoundedSpacePerStatement) {
    String_ text;
    for (int i = 0; i < 512; ++i)
        text += "x=1 ";
    const auto tokens = Lex(text);
    auto it = tokens.begin();
    Parser_ parser;
    BufferCapacityBudget_ budget(4096);
    {
        BufferCapacityScope_ scope(&budget);
        for (size_t i = 0; i < 512; ++i) {
            const auto statement = parser.ParseStatement(it, tokens.end());
            ASSERT_EQ(it - tokens.begin(), 3 * (i + 1));
            ASSERT_EQ(Downcast<NodeAssign_>(statement)->source_.offset_, 4 * i + 1);
            ASSERT_DOUBLE_EQ(Downcast<NodeConst_>(statement->arguments_[1])->constVal_, 1.0);
        }
    }
    ASSERT_EQ(it, tokens.end());
    ASSERT_EQ(budget.CapacityBytes(), 0u);
}

TEST(ScriptTest, TestOwnedTokenCursorAndIndependentNames) {
    const auto tokens = Lex("a = 2\nlong_variable_name = FIX(EQ[Example]) b = (1 + )");
    auto it = tokens.begin();
    Parser_ parser;
    ASSERT_NE(parser.ParseStatement(it, tokens.end()), nullptr);
    ASSERT_EQ(it->Text(), "long_variable_name");
    const auto second = parser.ParseStatement(it, tokens.end());
    ASSERT_EQ(Downcast<NodeVar_>(second->arguments_[0])->name_, "long_variable_name");
    ASSERT_EQ(Downcast<NodeFix_>(second->arguments_[1])->literal_.raw_, "EQ[Example]");
    ASSERT_EQ(it->Text(), "b");
    ASSERT_THROW(parser.ParseStatement(it, tokens.end()), ScriptError_);
    ASSERT_EQ(it->Text(), ")");
}

TEST(ScriptTest, TestOwnedTokenCursorRespectsSubrangeAndNestedStatements) {
    const Date_ date(2027, 2, 4);
    const auto tokens = Lex("FOR(i, 0, 2) v[i] = MAX((i+1), 0) END pay PAYS SUM(v) ON 2D x = (2+3)", {{0, 7, date}});
    Parser_ parser;
    auto it = tokens.begin();
    const auto loop = parser.ParseStatement(it, tokens.end());
    ASSERT_EQ(loop->arguments_.size(), 2u);
    ASSERT_EQ(it->Text(), "pay");
    const auto payment = parser.ParseStatement(it, tokens.end());
    ASSERT_EQ(Downcast<NodePays_>(payment)->paymentDate_, date.AddDays(2));
    ASSERT_EQ(Downcast<NodePays_>(payment)->source_.row_, 7u);
    ASSERT_EQ(it->Text(), "x");
    const auto start = it;
    ASSERT_THROW(parser.ParseStatement(it, tokens.end() - 1), ScriptError_);
    ASSERT_EQ(it->Text(), "(");
    it = start;
    ASSERT_NE(parser.ParseStatement(it, tokens.end()), nullptr);
    ASSERT_EQ(it, tokens.end());
}

TEST(ScriptTest, TestAlternatingEventsKeepIndependentBindingsAndLocations) {
    Parser_ parser;
    const String_ first = "lower = SPOT() pay PAYS lower";
    const String_ second = "LOWER = SPOT() EXERCISE LOWER";
    const Date_ date(2027, 2, 4);
    for (size_t row = 1; row <= 10; ++row) {
        const bool pays = row % 2 != 0;
        const auto current = date.AddDays(static_cast<int>(row));
        ParseContext_ context;
        const auto event = parser.Parse(pays ? first : second, {{0, row, current}}, &context);
        ASSERT_EQ(event.size(), 2u);
        ASSERT_EQ(parser.HasPays(), pays);
        ASSERT_EQ(parser.HasExercise(), !pays);
        ASSERT_STREQ(Downcast<NodeVar_>(event.front()->arguments_[0])->name_.c_str(), pays ? "lower" : "LOWER");
        ASSERT_EQ(Downcast<NodeSpot_>(event.front()->arguments_[1])->source_.eventDate_, current);
        ASSERT_EQ(context.statement_, 1u);
        ASSERT_EQ(context.source_.row_, row);
        ASSERT_EQ(context.source_.eventDate_, current);
    }
    Parser_ copy = parser;
    for (int i = 0; i < 4; ++i)
        ASSERT_EQ(parser.Parse("pay PAYS 7").size(), 1u);
    ASSERT_EQ(copy.Parse(first).size(), 2u);
    ASSERT_TRUE(copy.HasPays());
    ASSERT_EQ(copy.Parse(second).size(), 2u);
    ASSERT_TRUE(copy.HasExercise());
}

TEST(ScriptTest, TestAlternatingTokenCacheSurvivesCopyAndEviction) {
    const String_ lagged = "pay PAYS FIX(EQ[Abc]) ON 2D";
    const String_ simple = "pay PAYS 3";
    const Date_ date(2027, 2, 4);
    Parser_ parser;
    for (int i = 0; i < 2; ++i) {
        ASSERT_EQ(parser.Parse(lagged, {{0, 1, date}}).size(), 1u);
        ASSERT_EQ(parser.Parse(simple).size(), 1u);
    }
    Parser_ copy = parser;
    AssertScriptError([&] { copy.Parse(lagged); }, {"InvalidPaymentDate"});
    for (int i = 0; i < 2; ++i)
        ASSERT_EQ(parser.Parse("pay PAYS 7").size(), 1u);
    const auto next = date.AddDays(10);
    const auto payment = copy.Parse(lagged, {{0, 9, next}});
    ASSERT_EQ(Downcast<NodePays_>(payment.front())->paymentDate_, next.AddDays(2));
    ASSERT_EQ(Downcast<NodeFix_>(payment.front()->arguments_[1])->source_.row_, 9u);
    ASSERT_DOUBLE_EQ(Downcast<NodeConst_>(copy.Parse(simple).front()->arguments_[1])->constVal_, 3.0);
}

TEST(ScriptTest, TestParserReleasesScopedTokenStorageWithEvent) {
    Parser_ parser;
    BufferCapacityBudget_ budget(16384);
    BufferCapacityScope_ scope(&budget);
    ASSERT_EQ(parser.Parse("x = SPOT()").size(), 1);
    ASSERT_EQ(budget.CapacityBytes(), 0);
}

TEST(ScriptTest, TestDetachedSubtreesOutliveParserAndSiblings) {
    Expression_ first, last;
    {
        Parser_ parser;
        auto event = parser.Parse("FOR(i, 0, 64) values[i] = SPOT() + i END pay PAYS SUM(values)");
        auto& iterations = event[0]->arguments_;
        ASSERT_EQ(iterations.size(), 64);
        first = std::move(iterations.front()->arguments_[0]);
        last = std::move(iterations.back()->arguments_[1]);
        iterations.clear();
        ASSERT_THROW(parser.Parse("x = MAX(1, 2) y = (3 + )"), ScriptError_);
        ASSERT_EQ(parser.Parse("y = 4").size(), 1);
    }
    ASSERT_EQ(Downcast<NodeVectorEntry_>(first)->name_, "values");
    ASSERT_EQ(Downcast<NodeVectorEntry_>(first)->entry_, 0);
    first.reset();
    ASSERT_EQ(last->arguments_.size(), 2);
    ASSERT_DOUBLE_EQ(Downcast<NodeConst_>(last->arguments_[1])->constVal_, 63.0);
}

TEST(ScriptTest, TestParserUsesCompactTokenStorage) {
    const String_ text = "long_variable_name = SPOT() + 1";
    Parser_ parser;
    BufferCapacityBudget_ budget(16 * sizeof(Token_));
    BufferCapacityScope_ scope(&budget);
    {
        const auto event = parser.Parse(text);
        ASSERT_EQ(event.size(), 1);
        ASSERT_EQ(Downcast<NodeVar_>(event[0]->arguments_[0])->name_, "long_variable_name");
    }
    ASSERT_EQ(budget.CapacityBytes(), 0);
}

TEST(ScriptTest, TestParserBudgetAllowsExactSingleEventLimit) {
    Parser_ parser;
    const auto event = parser.Parse(FullEventBudget());
    ASSERT_EQ(event.size(), 10);
    for (const auto& node : event)
        AssertBudgetLoop(*node, 10000);
}

TEST(ScriptTest, TestParserBudgetRejectsSingleEventOverflow) {
    Parser_ parser;
    const auto full = FullEventBudget();
    const Vector_<SourceOrigin_> origins{{0, 1, Date_(2027, 1, 1)}, {full.size(), 11, Date_(2027, 1, 1)}};
    AssertScriptError([&] { parser.Parse(full + SMALL_BUDGET_LOOP, origins); }, MergedBudgetErrorFields());
}

TEST(ScriptTest, TestParserBudgetCountsNestedAndDiscardedWork) {
    for (const String_ text : {String_(NESTED_BUDGET_LOOP), String_("FOR(z, 0, 0) " + String_(NESTED_BUDGET_LOOP) + " END")}) {
        Parser_ parser;
        AssertScriptError([&] { parser.Parse(text); }, {BUDGET_ERROR, "line=1", "column=", "offset="});
    }
}

TEST(ScriptTest, TestParserBudgetRetainsEmptyAndRangeLimits) {
    {
        Parser_ parser;
        const auto event = parser.Parse("FOR(z, 0, 0) x = z END");
        ASSERT_EQ(event.size(), 1);
        AssertBudgetLoop(*event[0], 0);
    }
    {
        Parser_ parser;
        AssertScriptError([&] { parser.Parse(FullEventBudget() + "FOR(z, 0, 0) x = z END"); }, {BUDGET_ERROR, "line=11", "column=1"});
    }
    {
        Parser_ parser;
        const auto event = parser.Parse(BUDGET_LOOP);
        ASSERT_EQ(event.size(), 1);
        AssertBudgetLoop(*event[0], 10000);
    }
    {
        Parser_ parser;
        AssertScriptError([&] { parser.Parse("FOR(i, 0, 10001) x = i END"); },
                          {"InvalidFor: range must contain at most 10000 iterations", "line=1", "column=1", "offset=0"});
    }
}

TEST(ScriptTest, TestParseForRejectsInvalidBounds) {
    Parser_ parser;
    ASSERT_THROW(parser.Parse("FOR(i, 0.5, 3) x = i END"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, n) x = i END"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, 2) x = i"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, 2) i = 5 END"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, 2) i[0] = 5 END"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, 2) APPEND(i, 5) END"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, 2) x PAYS SUM(i) END"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, 1) EXERCISE 1 END"), ScriptError_);
    ASSERT_THROW(parser.Parse("FOR(i, 0, 0) EXERCISE 1 END"), ScriptError_);
}

TEST(ScriptTest, TestParseForNestedAndEmptyRanges) {
    Parser_ parser;
    auto statements = parser.Parse("FOR(i, 0, 2) FOR(j, i, 2) x = i + j END END FOR(k, 3, 3) x = 99 END");
    ASSERT_EQ(statements.size(), 2);
    const auto* outer = dynamic_cast<const NodeCollect_*>(statements[0].get());
    ASSERT_NE(outer, nullptr);
    ASSERT_EQ(outer->arguments_.size(), 2);
    const auto* first = dynamic_cast<const NodeCollect_*>(outer->arguments_[0].get());
    const auto* second = dynamic_cast<const NodeCollect_*>(outer->arguments_[1].get());
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(first->arguments_.size(), 2);
    ASSERT_EQ(second->arguments_.size(), 1);
    const auto* empty = dynamic_cast<const NodeCollect_*>(statements[1].get());
    ASSERT_NE(empty, nullptr);
    ASSERT_TRUE(empty->arguments_.empty());
    parser.Parse("FOR(i, 0, 0) x PAYS FIX(EQ[AAPL]) END");
    ASSERT_FALSE(parser.HasPays());
    ASSERT_TRUE(parser.PreparationError().empty());
}

TEST(ScriptTest, TestParseVectorAppendEntryAndAverage) {
    Parser_ parser;
    auto statements = parser.Parse("APPEND(fixings, SPOT()) FOR(i, 0, 2) fixings[i] = fixings[i] + 1 END payoff PAYS AVERAGE(fixings)");
    ASSERT_EQ(statements.size(), 3);
    ASSERT_NE(dynamic_cast<const NodeVectorAppend_*>(statements[0].get()), nullptr);
    const auto* loop = dynamic_cast<const NodeCollect_*>(statements[1].get());
    ASSERT_NE(loop, nullptr);
    ASSERT_EQ(loop->arguments_.size(), 2);
    const auto* assignment = dynamic_cast<const NodeVectorAssign_*>(loop->arguments_[1].get());
    ASSERT_NE(assignment, nullptr);
    const auto* entry = dynamic_cast<const NodeVectorEntry_*>(assignment->arguments_[0].get());
    ASSERT_NE(entry, nullptr);
    ASSERT_EQ(entry->entry_, 1);
    const auto* payment = dynamic_cast<const NodePays_*>(statements[2].get());
    ASSERT_NE(payment, nullptr);
    ASSERT_NE(dynamic_cast<const NodeVectorReduce_*>(payment->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestPredefinedNumericVectorIsImmutable) {
    Parser_ parser({}, {{"STRIKES", {100.0, 120.0, 150.0}}});
    auto statements = parser.Parse("x = STRIKES[1] y = AVERAGE(STRIKES)");
    ASSERT_EQ(statements.size(), 2);
    const auto* entry = dynamic_cast<const NodeConst_*>(statements[0]->arguments_[1].get());
    const auto* mean = dynamic_cast<const NodeConst_*>(statements[1]->arguments_[1].get());
    ASSERT_NE(entry, nullptr);
    ASSERT_NE(mean, nullptr);
    ASSERT_DOUBLE_EQ(entry->constVal_, 120.0);
    ASSERT_DOUBLE_EQ(mean->constVal_, 370.0 / 3.0);
    ASSERT_THROW(parser.Parse("APPEND(STRIKES, 1)"), ScriptError_);
    ASSERT_THROW(parser.Parse("STRIKES[0] = 99"), ScriptError_);
    ASSERT_THROW(parser.Parse("STRIKES = 99"), ScriptError_);
    ASSERT_THROW(parser.Parse("x = STRIKES[3]"), ScriptError_);
}

TEST(ScriptTest, TestVectorEntryRejectsInvalidIdentifier) {
    Parser_ parser;
    ASSERT_THROW(parser.Parse("x = 1bad[0]"), ScriptError_);
    ASSERT_THROW(parser.Parse("x = _bad[0]"), ScriptError_);
}

TEST(ScriptTest, TestIndexAndLoopNumbersKeepValidationAndLocations) {
    Parser_ parser;
    const auto event = parser.Parse("FOR(i, 0, 2e0) v[i] = v[1e+1] END");
    ASSERT_EQ(event[0]->arguments_.size(), 2);
    const auto& last = event[0]->arguments_[1];
    ASSERT_EQ(Downcast<NodeVectorEntry_>(last->arguments_[0])->entry_, 1);
    ASSERT_EQ(Downcast<NodeVectorEntry_>(last->arguments_[1])->entry_, 10);
    for (const char* key : {"", "i", "1x", "1e999", "1e-999"})
        AssertScriptError([&] { parser.Parse("x = v[" + String_(key) + "]"); }, {"index must be an integer constant", "column=5"});
    for (const char* key : {"-1", "1.5", "1000001", "NaN", "INF"})
        AssertScriptError([&] { parser.Parse("x = v[" + String_(key) + "]"); }, {"nonnegative integer", "column=5"});
    Parser_ fixed({}, {{"K", {3.0}}});
    AssertScriptError([&] { fixed.Parse("x = K[1]"); }, {"VectorIndexOutOfRange: K", "column=5"});
}

TEST(ScriptTest, TestVectorNodesHaveDebugRepresentation) {
    Parser_ parser;
    auto statements = parser.Parse("APPEND(v, 2) v[0] = v[0] + 1 x = SUM(v)");
    Debugger_ debugger;
    statements[0]->Accept(debugger);
    ASSERT_EQ(debugger.Top().kind, "vector_append");
    ASSERT_EQ(debugger.Top().name, "v");
}

TEST(ScriptTest, TestParserWithInvaildVaribaleName) {
    Parser_ parser;
    String_ event = R"(
        0X12 = 2.0;
    )";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestParserWithConflictVariableName) {
    Parser_ parser;
    String_ event = R"(
        PAYS = 2.0;
    )";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestParsePrecedenceAddMul) {
    Parser_ parser;
    String_ event = "x = 2 + 3 * 4";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto add = dynamic_cast<NodeAdd_*>(assign->arguments_[1].get());
    ASSERT_NE(add, nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(add->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeMulti_*>(add->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParsePrecedenceMulAdd) {
    Parser_ parser;
    String_ event = "x = 2 * 3 + 4";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto add = dynamic_cast<NodeAdd_*>(assign->arguments_[1].get());
    ASSERT_NE(add, nullptr);
    ASSERT_NE(dynamic_cast<NodeMulti_*>(add->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(add->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParsePrecedencePowOverMul) {
    Parser_ parser;
    String_ event = "x = 2 * 3 ^ 4";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto mul = dynamic_cast<NodeMulti_*>(assign->arguments_[1].get());
    ASSERT_NE(mul, nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(mul->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodePow_*>(mul->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParseParenthesesOverridePrecedence) {
    Parser_ parser;
    String_ event = "x = (2 + 3) * 4";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto mul = dynamic_cast<NodeMulti_*>(assign->arguments_[1].get());
    ASSERT_NE(mul, nullptr);
    ASSERT_NE(dynamic_cast<NodeAdd_*>(mul->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(mul->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParseUnaryMinus) {
    Parser_ parser;
    String_ event = "x = -3";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto uminus = dynamic_cast<NodeUMinus_*>(assign->arguments_[1].get());
    ASSERT_NE(uminus, nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(uminus->arguments_[0].get()), nullptr);
}

TEST(ScriptTest, TestParseUnaryPlus) {
    Parser_ parser;
    String_ event = "x = +3";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto uplus = dynamic_cast<NodeUPlus_*>(assign->arguments_[1].get());
    ASSERT_NE(uplus, nullptr);
}


TEST(ScriptTest, TestParseMin) {
    Parser_ parser;
    String_ event = "x = MIN(2, 3)";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto min = dynamic_cast<NodeMin_*>(assign->arguments_[1].get());
    ASSERT_NE(min, nullptr);
    ASSERT_EQ(min->arguments_.size(), 2);
}

TEST(ScriptTest, TestParseMax) {
    Parser_ parser;
    String_ event = "x = MAX(2, 3, 4)";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    // Variadic extrema fold left into nested binary nodes
    auto max = dynamic_cast<NodeMax_*>(assign->arguments_[1].get());
    ASSERT_NE(max, nullptr);
    ASSERT_EQ(max->arguments_.size(), 2);
    auto inner = dynamic_cast<NodeMax_*>(max->arguments_[0].get());
    ASSERT_NE(inner, nullptr);
    ASSERT_EQ(inner->arguments_.size(), 2);
    ASSERT_NE(dynamic_cast<NodeConst_*>(max->arguments_[1].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(inner->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(inner->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParseVariadicExtremaArityLimit) {
    String_ accepted = "x = MAX(1";
    for (int i = 1; i < 1000; ++i)
        accepted += ", 1";
    accepted += ")";
    Parser_ parser;
    ASSERT_NO_THROW(parser.Parse(accepted));

    String_ rejected = "x = MAX(1";
    for (int i = 0; i < 1000; ++i)
        rejected += ", 1";
    rejected += ")";
    Parser_ rejectingParser;
    ASSERT_THROW(rejectingParser.Parse(rejected), ScriptError_);
}

TEST(ScriptTest, TestParseMinWrongArgCountThrows) {
    Parser_ parser;
    String_ event = "x = MIN(2)";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestParsePow) {
    Parser_ parser;
    String_ event = "x = 2 ^ 3";
    auto res = parser.Parse(event);
    auto assign = dynamic_cast<NodeAssign_*>(res[0].get());
    auto pow = dynamic_cast<NodePow_*>(assign->arguments_[1].get());
    ASSERT_NE(pow, nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(pow->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeConst_*>(pow->arguments_[1].get()), nullptr);
}


TEST(ScriptTest, TestParseCondGreater) {
    Parser_ parser;
    String_ event = "IF x > 2 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    ASSERT_NE(dynamic_cast<NodeSup_*>(ifNode->arguments_[0].get()), nullptr);
}

TEST(ScriptTest, TestParseCondLess) {
    Parser_ parser;
    String_ event = "IF x < 2 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    auto sup = dynamic_cast<NodeSup_*>(ifNode->arguments_[0].get());
    ASSERT_NE(sup, nullptr);
    AssertCmpSubOrder(sup, true, 2.0, "x"); // x < 2  ->  2 - x > 0
}

TEST(ScriptTest, TestParseCondLessEqual) {
    Parser_ parser;
    String_ event = "IF x <= 2 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    auto supEq = dynamic_cast<NodeSupEqual_*>(ifNode->arguments_[0].get());
    ASSERT_NE(supEq, nullptr);
    AssertCmpSubOrder(supEq, true, 2.0, "x"); // x <= 2  ->  2 - x >= 0
}

TEST(ScriptTest, TestParseCondEqual) {
    Parser_ parser;
    String_ event = "IF x = 2 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    ASSERT_NE(dynamic_cast<NodeEqual_*>(ifNode->arguments_[0].get()), nullptr);
}

TEST(ScriptTest, TestParseCondNotEqual) {
    Parser_ parser;
    String_ event = "IF x != 2 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    auto notNode = dynamic_cast<NodeNot_*>(ifNode->arguments_[0].get());
    ASSERT_NE(notNode, nullptr);
    ASSERT_NE(dynamic_cast<NodeEqual_*>(notNode->arguments_[0].get()), nullptr);
}


TEST(ScriptTest, TestParseCondAnd) {
    Parser_ parser;
    String_ event = "IF x > 2 AND x < 5 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    auto andNode = dynamic_cast<NodeAnd_*>(ifNode->arguments_[0].get());
    ASSERT_NE(andNode, nullptr);
    auto greater = dynamic_cast<NodeSup_*>(andNode->arguments_[0].get());
    auto less = dynamic_cast<NodeSup_*>(andNode->arguments_[1].get());
    ASSERT_NE(greater, nullptr);
    ASSERT_NE(less, nullptr);
    AssertCmpSubOrder(greater, false, 2.0, "x"); // x > 2  ->  x - 2 > 0
    AssertCmpSubOrder(less, true, 5.0, "x");      // x < 5  ->  5 - x > 0
}

TEST(ScriptTest, TestParseCondOr) {
    Parser_ parser;
    String_ event = "IF x > 2 OR x < 5 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    auto orNode = dynamic_cast<NodeOr_*>(ifNode->arguments_[0].get());
    ASSERT_NE(orNode, nullptr);
}

TEST(ScriptTest, TestParseCondAndBindsTighterThanOr) {
    Parser_ parser;
    String_ event = "IF x > 1 OR x > 2 AND x > 3 THEN y = 1 END";
    auto res = parser.Parse(event);
    auto ifNode = dynamic_cast<NodeIf_*>(res[0].get());
    auto orNode = dynamic_cast<NodeOr_*>(ifNode->arguments_[0].get());
    ASSERT_NE(orNode, nullptr);
    ASSERT_NE(dynamic_cast<NodeSup_*>(orNode->arguments_[0].get()), nullptr);
    ASSERT_NE(dynamic_cast<NodeAnd_*>(orNode->arguments_[1].get()), nullptr);
}

TEST(ScriptTest, TestParseUnbalancedParenThrows) {
    Parser_ parser;
    String_ event = "x = (2 + 3";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestNestedDelimitersAndRecovery) {
    Parser_ parser;
    const String_ nested = String_(64, '(') + "MAX(1, SQRT(4))" + String_(64, ')');
    const auto event = parser.Parse("IF (x > 1 OR y < 0) THEN APPEND(v, " + nested + ") END");
    const auto& append = event[0]->arguments_[1];
    ASSERT_NE(dynamic_cast<const NodeVectorAppend_*>(append.get()), nullptr);
    ASSERT_NE(dynamic_cast<const NodeMax_*>(append->arguments_[0].get()), nullptr);
    AssertScriptError([&] { parser.Parse("x = (" + nested); }, {"opening ( has no matching closing )"});
    AssertScriptError([&] { parser.Parse("x = (" + nested + " 2)"); }, {"unexpected trailing tokens in parentheses"});
    const auto tokens = Lex("x = (1 + 2)");
    auto it = tokens.begin();
    ASSERT_NE(parser.ParseStatement(it, tokens.end()), nullptr);
    ASSERT_EQ(it, tokens.end());
}

TEST(ScriptTest, TestParseDanglingPlusThrows) {
    Parser_ parser;
    String_ event = "x = 2 +";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestParseTerminalFunctionAndConditionTokensThrow) {
    Parser_ parser;
    for (const String_& event : {String_("x = DCF"), String_("x = LOG"), String_("IF x > 1")}) {
        SCOPED_TRACE(event.c_str());
        ASSERT_THROW(parser.Parse(event), ScriptError_);
    }
}

TEST(ScriptTest, TestParseIfWithoutThenThrows) {
    Parser_ parser;
    String_ event = "IF x > 2 y = 1 END";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestParseStatementWithoutInstructionThrows) {
    Parser_ parser;
    String_ event = "x 2";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestParseCondInvalidComparatorThrows) {
    Parser_ parser;
    String_ event = "IF x + 2 THEN y = 1 END";
    ASSERT_THROW(parser.Parse(event), ScriptError_);
}

TEST(ScriptTest, TestParseIfRejectsRepeatedElse) {
    Parser_ parser;
    try {
        (void)parser.Parse("IF x > 2 THEN y = 1 ELSE y = 2 ELSE y = 3 END");
        FAIL() << "expected DuplicateElse";
    } catch (const ScriptError_& error) {
        ASSERT_NE(std::string(error.what()).find("DuplicateElse"), std::string::npos) << error.what();
    }
}

TEST(ScriptTest, TestParseVarRequiresLeadingLetter) {
    Parser_ parser;
    ASSERT_THROW((void)parser.Parse("^ = 1"), ScriptError_);
    ASSERT_THROW((void)parser.Parse("x = ^"), ScriptError_);
    ASSERT_THROW((void)parser.Parse("_x = 1"), ScriptError_);
    ASSERT_NO_THROW((void)parser.Parse("x_1 = 1"));
    ASSERT_NO_THROW((void)parser.Parse("Zeta = zeta + 1"));
}
