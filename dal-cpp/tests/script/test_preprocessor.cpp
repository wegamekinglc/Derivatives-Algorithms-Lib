//
// Created by wegam on 2026/5/30.
//

#include <gtest/gtest.h>
#include <regex>
#include <dal/platform/platform.hpp>
#include <dal/script/preprocessor.hpp>
#include <dal/utilities/algorithms.hpp>

using namespace Dal;
using namespace Dal::Script;

namespace {
    Vector_<std::pair<Cell_, String_>> MakeTable(const Vector_<Cell_>& dates, const Vector_<String_>& events) {
        return Zip(dates, events);
    }
} // namespace

TEST(ScriptPreprocessorTest, TestConstVariableDefinition) {
    Vector_<Cell_> dates = {Cell_("STRIKE")};
    Vector_<String_> events = {"110.0"};

    Preprocessor_ preprocessor;
    auto result = preprocessor.Process(MakeTable(dates, events));

    ASSERT_EQ(result.constVariables_.size(), 1);
    ASSERT_NEAR(result.constVariables_["STRIKE"], 110.0, 1e-10);
    ASSERT_TRUE(result.events_.empty());
}


TEST(ScriptPreprocessorTest, TestConstVariableDefinitionTrimsWhitespace) {
    Preprocessor_ preprocessor;
    auto result = preprocessor.Process({{Cell_("STRIKE"), " 110.0 "}});
    ASSERT_EQ(result.constVariables_.size(), 1);
    ASSERT_NEAR(result.constVariables_.at("STRIKE"), 110.0, 1e-10);
    ASSERT_TRUE(result.events_.empty());
}

TEST(ScriptPreprocessorTest, TestNumericVectorDefinition) {
    Vector_<Cell_> dates = {Cell_("STRIKES"), Cell_(Date_(2026, 10, 1))};
    Vector_<String_> events = {"[100, 120, 150]", "pay PAYS STRIKES[1]"};
    Preprocessor_ preprocessor;
    const auto result = preprocessor.Process(MakeTable(dates, events));
    ASSERT_EQ(result.numericVectors_.size(), 1);
    ASSERT_EQ(result.numericVectors_.at("STRIKES").size(), 3);
    ASSERT_DOUBLE_EQ(result.numericVectors_.at("STRIKES")[1], 120.0);
    ASSERT_EQ(result.events_.at(Date_(2026, 10, 1)), "pay PAYS STRIKES[1]");
}

TEST(ScriptPreprocessorTest, TestVectorAndLoopKeywordsCannotBeDefinitions) {
    Preprocessor_ preprocessor;
    for (const String_ keyword : {"FOR", "APPEND", "SUM", "AVERAGE"})
        ASSERT_THROW((void)preprocessor.Process({{Cell_(keyword), "1"}}), ScriptError_);
}

TEST(ScriptPreprocessorTest, TestMacroExpansionIntoDatedEvent) {
    Vector_<Cell_> dates = {Cell_("PAYOFF"), Cell_(Date_(2023, 12, 1))};
    Vector_<String_> events = {"MAX(spot() - 100.0, 0.0)", "call PAYS PAYOFF"};

    Preprocessor_ preprocessor;
    auto result = preprocessor.Process(MakeTable(dates, events));

    // The macro itself is not emitted as a constant variable.
    ASSERT_TRUE(result.constVariables_.empty());
    ASSERT_EQ(result.events_.size(), 1);

    const auto& statement = result.events_.at(Date_(2023, 12, 1));
    ASSERT_NE(statement.find("MAX(spot() - 100.0, 0.0)"), String_::npos);
    ASSERT_EQ(statement.find("PAYOFF"), String_::npos);
}

TEST(ScriptPreprocessorTest, TestConstVariableNotExpandedAsMacro) {
    // A const variable must stay symbolic in the event text; only its value is
    // recorded so the parser can fold it later.
    Vector_<Cell_> dates = {Cell_("STRIKE"), Cell_(Date_(2023, 12, 1))};
    Vector_<String_> events = {"110.0", "x = STRIKE"};

    Preprocessor_ preprocessor;
    auto result = preprocessor.Process(MakeTable(dates, events));

    ASSERT_NEAR(result.constVariables_["STRIKE"], 110.0, 1e-10);
    const auto& statement = result.events_.at(Date_(2023, 12, 1));
    ASSERT_NE(statement.find("STRIKE"), String_::npos);
}

TEST(ScriptPreprocessorTest, TestMultipleEventsSameDateConcatenated) {
    Vector_<Cell_> dates = {Cell_(Date_(2023, 12, 1)), Cell_(Date_(2023, 12, 1))};
    Vector_<String_> events = {"x = 1", "y = 2"};

    Preprocessor_ preprocessor;
    auto result = preprocessor.Process(MakeTable(dates, events));

    ASSERT_EQ(result.events_.size(), 1);
    const auto& statement = result.events_.at(Date_(2023, 12, 1));
    ASSERT_EQ(statement, "x = 1\ny = 2");
    const auto& sources = result.sources_.at(Date_(2023, 12, 1));
    ASSERT_EQ(sources.size(), 2u);
    ASSERT_EQ(sources[0].offset_, 0u);
    ASSERT_EQ(sources[0].row_, 1u);
    ASSERT_EQ(sources[1].offset_, statement.find("y = 2"));
    ASSERT_EQ(sources[1].row_, 2u);
}

TEST(ScriptPreprocessorTest, TestMacroNotAtFrontThrows) {
    Vector_<Cell_> dates = {Cell_(Date_(2023, 12, 1)), Cell_("STRIKE")};
    Vector_<String_> events = {"call PAYS MAX(spot() - STRIKE, 0.0)", "110.0"};

    Preprocessor_ preprocessor;
    ASSERT_THROW(static_cast<void>(preprocessor.Process(MakeTable(dates, events))), ScriptError_);
}

TEST(ScriptPreprocessorTest, TestDuplicateDefinitionThrows) {
    Vector_<Cell_> dates = {Cell_("STRIKE"), Cell_("STRIKE")};
    Vector_<String_> events = {"110.0", "120.0"};

    Preprocessor_ preprocessor;
    ASSERT_THROW(static_cast<void>(preprocessor.Process(MakeTable(dates, events))), ScriptError_);
}

TEST(ScriptPreprocessorTest, TestScheduleExpansion) {
    Vector_<Cell_> dates = {Cell_("START: 2022-05-07 END: 2023-05-07 FREQ: 1m CALENDAR: CN.SSE")};
    Vector_<String_> events = {"STRIKE = 110.0"};

    Preprocessor_ preprocessor;
    auto result = preprocessor.Process(MakeTable(dates, events));

    ASSERT_EQ(result.events_.size(), 12);
}

TEST(ScriptPreprocessorTest, TestScheduleAcceptsFixingBeforeFrequency) {
    const Preprocessor_ preprocessor;
    const Cell_ schedule("FIXING: BEGIN START: 2025-01-30 END: 2025-04-30 FREQ: 1M CALENDAR: CN.SSE BIZRULE: Unadjusted");
    const auto result = preprocessor.Process({{schedule, "x = DCF(ACT365F, PeriodBegin, PeriodEnd)"}});
    ASSERT_EQ(result.events_.size(), 3U);
    ASSERT_EQ(result.events_.at(Date_(2025, 1, 30)), "x = DCF(ACT365F, 2025-01-30, 2025-02-28)");
    ASSERT_EQ(result.events_.at(Date_(2025, 2, 28)), "x = DCF(ACT365F, 2025-02-28, 2025-03-30)");
}

TEST(ScriptPreprocessorTest, TestScheduleRejectsMalformedFieldsWithRow) {
    const Preprocessor_ preprocessor;
    for (const char* text : {"START: 2025-01-01 END: 2025-03-01 FREQ: 1M FREQ: 1M",
                             "START: 2025-01-01 END: 2025-03-01 FREQ: 1M FIXING:",
                             "START: 2025-01-01 END: 2025-03-01 FREQ: 1M FIXING: UNKNOWN",
                             "START: 2025-01-01 END: 2025-03-01 FREQ: 1M BAD: X",
                             "START: 2025-01-01 END: 2025-03-01 FREQ: 0M",
                             "START: 2025-01-01 END: 2025-03-01 FREQ: EOM",
                             "START: 2025-01-01 END: 2025-03-01 FREQ: 1",
                             "START: 2025-01-01 END: 2025-03-01 FREQ: 999999999999Y",
                             "START: 2025-01-01 END: 2025-03-01",
                             "END: 2025-03-01 FREQ: 1M",
                             "START: 2025-03-01 FREQ: 1M",
                             "START: 2025-03-01 END: 2025-01-01 FREQ: 1M",
                             "START: 2025-01-01 END: 2025-02",
                             "START: 2025-01-",
                             "START:",
                             ":"}) {
        try {
            (void)preprocessor.Process({{Cell_("STRIKE"), "100"}, {Cell_(text), "x = 1"}});
            FAIL() << text;
        } catch (const ScriptError_& error) {
            ASSERT_NE(String_(error.what()).find("row=2"), String_::npos) << text;
        }
    }
}

TEST(ScriptPreprocessorTest, TestSchedulePlaceholderReplacement) {
    Vector_<Cell_> dates = {Cell_("START: 2022-05-07 END: 2023-05-07 FREQ: 1m CALENDAR: CN.SSE")};
    Vector_<String_> events = {"acc = DCF(ACT365F, PeriodBegin, PeriodEnd)"};

    Preprocessor_ preprocessor;
    auto result = preprocessor.Process(MakeTable(dates, events));

    ASSERT_EQ(result.events_.size(), 12);
    for (const auto& dateEvent : result.events_) {
        ASSERT_EQ(dateEvent.second.find("PeriodBegin"), String_::npos);
        ASSERT_EQ(dateEvent.second.find("PeriodEnd"), String_::npos);
    }
}

namespace {
    // A preprocessor that refuses to classify any definition value as a const
    // variable, so even a numeric value is registered as a textual macro. The
    // base class records "0.05" as a const variable, so this override
    // demonstrably changes the classification Process() performs.
    class NoConstPreprocessor_ : public Preprocessor_ {
    protected:
        bool IsConstVariable(const String_&) const override { return false; }
    };
} // namespace

TEST(ScriptPreprocessorTest, TestExtensibilityViaOverride) {
    // "0.05" is numeric, so the base class would record RATE as a const variable
    // and leave the later event symbolic. The override forces RATE to be treated
    // as a macro instead: constVariables_ stays empty and RATE expands into the
    // dated event. Both assertions fail if the override is removed, so the test
    // genuinely verifies the extension point.
    Vector_<Cell_> dates = {Cell_("RATE"), Cell_(Date_(2023, 12, 1))};
    Vector_<String_> events = {"0.05", "x = RATE"};

    NoConstPreprocessor_ preprocessor;
    auto result = preprocessor.Process(MakeTable(dates, events));

    ASSERT_TRUE(result.constVariables_.empty());
    const auto& statement = result.events_.at(Date_(2023, 12, 1));
    ASSERT_NE(statement.find("0.05"), String_::npos);
    ASSERT_EQ(statement.find("RATE"), String_::npos);
}

namespace {
    //  Reference macro expansion: the case-insensitive regex replacement outside index literals
    String_ RegexReplacement(const String_& text, const String_& pattern, const String_& replacement) {
        return String_(std::regex_replace(text, std::regex(pattern.c_str(), std::regex_constants::icase), replacement));
    }

    String_ ExpandedAt(const Vector_<Cell_>& dates, const Vector_<String_>& events, const Date_& date) {
        return Preprocessor_().Process(MakeTable(dates, events)).events_.at(date);
    }
} // namespace

TEST(ScriptPreprocessorTest, TestMacroExpansionMatchesRegexReplacement) {
    const Date_ date(2023, 12, 1);
    const String_ statement = "x PAYS PAYOFF + payoff+PAYOFFPAYOFF y = PayOff2 z = EQ[PAYOFF] w = FIX(EQ[PAYOFF]@2023-11-30)";
    const String_ expanded = ExpandedAt({Cell_("PAYOFF"), Cell_(date)}, {"MAX(spot() - 100, 0)", statement}, date);
    const auto index = statement.find("z = EQ[");
    const String_ expected =
        RegexReplacement(String_(statement.substr(0, index)), "PAYOFF", "MAX(spot() - 100, 0)") + "z = EQ[PAYOFF] w = FIX(EQ[PAYOFF]@2023-11-30)";
    ASSERT_EQ(expanded, expected);
    ASSERT_NE(expanded.find("EQ[PAYOFF]"), String_::npos);
}

TEST(ScriptPreprocessorTest, TestMacroExpansionKeepsRegexSemanticsForSpecialCharacters) {
    const Date_ date(2023, 12, 1);
    //  '$' format escapes in the replacement and regex metacharacters in the name keep the regex path
    ASSERT_EQ(ExpandedAt({Cell_("M"), Cell_(date)}, {"$&_$$", "x = M + m"}, date), RegexReplacement("x = M + m", "M", "$&_$$"));
    ASSERT_EQ(ExpandedAt({Cell_("A.B"), Cell_(date)}, {"B.A", "x = AxB + A.B"}, date), RegexReplacement("x = AxB + A.B", "A.B", "B.A"));
}

TEST(ScriptPreprocessorTest, TestSchedulePlaceholdersAreCaseInsensitive) {
    Vector_<Cell_> dates = {Cell_("START: 2023-01-02 END: 2023-03-02 FREQ: 1M")};
    Vector_<String_> events = {"acc = DCF(ACT365F, periodbegin, PERIODEND) + EQ[PeriodBegin]"};
    const auto result = Preprocessor_().Process(MakeTable(dates, events));
    ASSERT_EQ(result.events_.size(), 2);
    ASSERT_EQ(result.events_.at(Date_(2023, 2, 2)), "acc = DCF(ACT365F, 2023-01-02, 2023-02-02) + EQ[PeriodBegin]");
    ASSERT_EQ(result.events_.at(Date_(2023, 3, 2)), "acc = DCF(ACT365F, 2023-02-02, 2023-03-02) + EQ[PeriodBegin]");
}
