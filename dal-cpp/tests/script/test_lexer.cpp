//
// Created by wegam on 2026/5/30.
//

#include <gtest/gtest.h>

#include <locale>

#include <dal/math/buffercapacity.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/lexer.hpp>
#include <dal/utilities/exceptions.hpp>

using namespace Dal;
using namespace Dal::Script;

namespace {
    void AssertNonAsciiRejected() {
        std::string text("x = ");
        text += static_cast<char>(0xE9); //  Non-ASCII byte: e.g. e-acute in Latin-1
        try {
            static_cast<void>(Tokenize(String_(text)));
            FAIL() << "bytes >= 0x80 must not lex as word characters";
        } catch (const ScriptError_& error) {
            ASSERT_NE(std::string(error.what()).find("InvalidScript: unexpected character"), std::string::npos) << error.what();
        }
    }

    struct LocaleScope_ {
        const std::locale previous_;
        explicit LocaleScope_(const char* name) : previous_(std::locale::global(std::locale(name))) {}
        ~LocaleScope_() { std::locale::global(previous_); }
    };
} // namespace

TEST(ScriptLexerTest, TestTokenizeAssignment) {
    auto tokens = Tokenize("x = 2");
    ASSERT_EQ(tokens.size(), 3);
    ASSERT_EQ(tokens[0], "x");
    ASSERT_EQ(tokens[1], "=");
    ASSERT_EQ(tokens[2], "2");
}


TEST(ScriptLexerTest, TestScientificNotationTokens) {
    const auto tokens = Tokenize("1e-7 + 2.5E+3 - .5e-2");
    Vector_<String_> expected = {"1e-7", "+", "2.5E+3", "-", ".5e-2"};
    ASSERT_EQ(tokens.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        ASSERT_EQ(tokens[i], expected[i]);
}

TEST(ScriptLexerTest, TestTokenizeOperatorsAndParens) {
    auto tokens = Tokenize("MAX(spot()-K,0.0)");
    Vector_<String_> expected = {"MAX", "(", "spot", "(", ")", "-", "K", ",", "0.0", ")"};
    ASSERT_EQ(tokens.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        ASSERT_EQ(tokens[i], expected[i]);
}

TEST(ScriptLexerTest, TestDenseExpressionFitsSingleTokenBuffer) {
    const String_ text = "x=((1+2))";
    BufferCapacityBudget_ budget(text.size() * sizeof(Token_));
    {
        BufferCapacityScope_ scope(&budget);
        const auto tokens = Lex(text);
        ASSERT_EQ(tokens.size(), text.size());
        for (size_t i = 0; i < text.size(); ++i) {
            ASSERT_EQ(tokens[i].Text(), String_(1, text[i]));
            ASSERT_EQ(tokens[i].source_.offset_, i);
        }
    }
    ASSERT_EQ(budget.CapacityBytes(), 0);
}

TEST(ScriptLexerTest, TestTokenizeComparators) {
    auto tokens = Tokenize("a >= b != c <= d");
    Vector_<String_> expected = {"a", ">=", "b", "!=", "c", "<=", "d"};
    ASSERT_EQ(tokens.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        ASSERT_EQ(tokens[i], expected[i]);
}

TEST(ScriptLexerTest, TestTokenizeScheduleColon) {
    auto tokens = Tokenize("START: 2022-05-07");
    Vector_<String_> expected = {"START", ":", "2022", "-", "05", "-", "07"};
    ASSERT_EQ(tokens.size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        ASSERT_EQ(tokens[i], expected[i]);
}

TEST(ScriptLexerTest, TestScheduleTokensNeedNoPositionBuffer) {
    const String_ text = "START: 2027-02-15 FREQ: 1W";
    BufferCapacityBudget_ budget(64);
    BufferCapacityScope_ scope(&budget);
    const auto tokens = Tokenize(text);
    ASSERT_EQ(tokens.size(), 10);
    ASSERT_EQ(tokens.front(), "START");
    ASSERT_EQ(tokens.back(), "1W");
    ASSERT_EQ(budget.PeakCapacityBytes(), 0);
}

TEST(ScriptLexerTest, TestIndexLiteralTokens) {
    const auto tokens = Tokenize("x = FIX(FX[EUR/USD]) + FIX(EQ[Aapl]@2026-12-31, 2026-09-11)");
    ASSERT_EQ(tokens[4], "FX[EUR/USD]");
    ASSERT_EQ(tokens[9], "EQ[Aapl]@2026-12-31");
    const auto positioned = Lex("FIX(FX[EUR/USD])");
    const auto* literal = std::get_if<IndexLiteral_>(&positioned[2].value_);
    ASSERT_NE(literal, nullptr);
    ASSERT_EQ(literal->raw_, "FX[EUR/USD]");
    ASSERT_EQ(positioned[2].source_.offset_, 4);
}

TEST(ScriptLexerTest, TestNonAsciiBytesAreNotWordCharacters) {
    AssertNonAsciiRejected();
    //  In a Latin-1 locale std::isalnum(0xE9) is true; explicit ASCII ranges must hold anyway
    for (const auto* name : {"en_US.ISO8859-1", "en_US.iso88591", "fr_FR.ISO8859-1", "de_DE.ISO8859-1"}) {
        try {
            const LocaleScope_ extended(name);
            AssertNonAsciiRejected();
        } catch (const std::runtime_error&) {
            //  Locale not installed on this host; the default-locale check above still pins the behavior
        }
    }
}

namespace {
    void AssertUnexpectedCharacterMessage(const std::string& text, const std::string& expectedCharacter) {
        try {
            static_cast<void>(Tokenize(String_(text)));
            FAIL() << "the script must be rejected";
        } catch (const ScriptError_& error) {
            const std::string expected("InvalidScript: unexpected character '" + expectedCharacter + "'");
            ASSERT_NE(std::string(error.what()).find(expected), std::string::npos) << error.what();
        }
    }
} // namespace

TEST(ScriptLexerTest, TestNonAsciiUnexpectedCharacterQuotesFullUtf8Sequence) {
    //  what() must stay valid UTF-8 so binding layers can decode it (issue #492)
    AssertUnexpectedCharacterMessage("x = \xC3\xA9", "\xC3\xA9");         //  e-acute
    AssertUnexpectedCharacterMessage("x = \xE4\xB8\xAD", "\xE4\xB8\xAD"); //  CJK ideograph
    AssertUnexpectedCharacterMessage("x = \xC2\xA9", "\xC2\xA9");         //  copyright sign
    //  RFC 3629 boundary code points on either side of the rejected ranges
    AssertUnexpectedCharacterMessage("x = \xE0\xA0\x80", "\xE0\xA0\x80");         //  U+0800
    AssertUnexpectedCharacterMessage("x = \xED\x9F\xBF", "\xED\x9F\xBF");         //  U+D7FF
    AssertUnexpectedCharacterMessage("x = \xF0\x90\x80\x80", "\xF0\x90\x80\x80"); //  U+10000
    AssertUnexpectedCharacterMessage("x = \xF4\x8F\xBF\xBF", "\xF4\x8F\xBF\xBF"); //  U+10FFFF
}

TEST(ScriptLexerTest, TestNonAsciiUnexpectedCharacterEscapesMalformedSequence) {
    //  A sequence RFC 3629 rejects must not enter the message: escape its lead byte as \xNN
    AssertUnexpectedCharacterMessage("x = \xC3", "\\xC3");             //  2-byte lead without continuation
    AssertUnexpectedCharacterMessage("x = \xA9", "\\xA9");             //  continuation byte without a lead
    AssertUnexpectedCharacterMessage("x = \xE0\x80\x80", "\\xE0");     //  overlong 3-byte form
    AssertUnexpectedCharacterMessage("x = \xED\xA0\x80", "\\xED");     //  UTF-16 surrogate
    AssertUnexpectedCharacterMessage("x = \xF0\x80\x80\x80", "\\xF0"); //  overlong 4-byte form
    AssertUnexpectedCharacterMessage("x = \xF4\x90\x80\x80", "\\xF4"); //  above U+10FFFF
}
