//
// Created by wegam on 2022/4/4.
//

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <type_traits>
#include <typeinfo>

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/indice/index.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/math/bufferallocation.hpp>
#include <dal/script/detail/eventtemplate.hpp>
#include <dal/script/detail/nodearena.hpp>
#include <dal/script/node.hpp>
#include <dal/script/parser.hpp>
#include <dal/script/visitor/all.hpp>
#include <dal/script/visitor/vectorops.hpp>
#include <dal/time/dateincrement.hpp>
#include <dal/time/dateutils.hpp>
#include <dal/time/daybasis.hpp>
#include <dal/time/holidays.hpp>
#include <dal/time/schedules.hpp>

namespace Dal::Script {
    namespace {
        bool IsIndex(const Detail::TokenView_& token) { return token.index_; }
        bool IsIndex(const Token_& token) { return std::holds_alternative<IndexLiteral_>(token.value_); }

        String_ CopyText(const Detail::TokenView_& token) { return token.Copy(); }
        String_ CopyText(const Token_& token) { return token.Text(); }

        struct BuiltinFunction_ {
            Detail::ScriptText_ name_;
            Expression_ (*factory_)();
            unsigned minArgs_, maxArgs_;
        };

        constexpr BuiltinFunction_ BUILTIN_FUNCTIONS[] = {{"LOG", &MakeBaseNode<NodeLog_>, 1, 1},
                                                          {"SQRT", &MakeBaseNode<NodeSqrt_>, 1, 1},
                                                          {"EXP", &MakeBaseNode<NodeExp_>, 1, 1},
                                                          {"MIN", &MakeBaseNode<NodeMin_>, 2, 1000},
                                                          {"MAX", &MakeBaseNode<NodeMax_>, 2, 1000}};

        const BuiltinFunction_* FindBuiltinFunction(Detail::ScriptText_ text) {
            for (const auto& function : BUILTIN_FUNCTIONS)
                if (text == function.name_)
                    return &function;
            return nullptr;
        }

        template <class... Words_> bool IsOneOf(Detail::ScriptText_ name, Words_... words) { return ((name == words) || ...); }

        bool StartsNumber(char c) { return c == '.' || (c >= '0' && c <= '9'); }

        // Tokens point into a null-terminated event or their own string. Reject conversions crossing the token boundary.
        std::optional<double> TryNumber(const char* first, const char* last) {
            char* end;
            const int previousError = errno;
            errno = 0;
            const double value = std::strtod(first, &end);
            const bool numeric = end != first && end == last && errno != ERANGE;
            errno = previousError;
            if (numeric)
                return value;
            return std::nullopt;
        }

        template <class TokIt_> bool IsVectorReduction(const TokIt_& cur, const TokIt_& end) {
            return end - cur >= 4 && cur[1].Text() == "(" && cur[3].Text() == ")" && !IsIndex(cur[2]) &&
                   IsOneOf(cur->Text(), "SUM", "AVERAGE", "MIN", "MAX");
        }

        bool IsReserved(Detail::ScriptText_ name) {
            switch (name.size()) {
            case 1:
                return false;
            case 2:
                return IsOneOf(name, "IF", "OR", "ON");
            case 3:
                return IsOneOf(name, "END", "DCF", "AND", "FIX", "FOR", "SUM") || FindBuiltinFunction(name);
            case 4:
                return IsOneOf(name, "THEN", "ELSE", "PAYS", "SPOT") || FindBuiltinFunction(name);
            default:
                return IsOneOf(name, "APPEND", "AVERAGE", "EXERCISE");
            }
        }

        template <class TokenType_> void RequireVariableName(const TokenType_& token) {
            const Detail::ScriptText_ name = token.Text();
            const char first = name.empty() ? 0 : name[0];
            REQUIRE2((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z'), "Variable name " + CopyText(token) + " is invalid",
                     ScriptError_);
            if (!IsReserved(name))
                return;
            REQUIRE2(name != "FIX", "ReservedIdentifier: FIX is a function; rename the variable; " + token.source_.Describe(), ScriptError_);
            REQUIRE2(name != "EXERCISE", "ReservedIdentifier: EXERCISE is a statement; rename the variable; " + token.source_.Describe(),
                     ScriptError_);
            THROW2("Variable name " + CopyText(token) + " is conflicted with an existing key word", ScriptError_);
        }

        // Downstream evaluators only read the first two operands of a flat extremum
        // node. Fold extra arguments left into nested binary nodes so every operand
        // participates while the existing source-left selection rule still applies.
        Expression_ FoldVariadicExtremum(Expression_ top, bool maximum) {
            Expression_ folded = std::move(top->arguments_[0]);
            for (size_t i = 1; i < top->arguments_.size(); ++i) {
                if (maximum)
                    folded = MakeBaseBinary<NodeMax_>(folded, top->arguments_[i]);
                else
                    folded = MakeBaseBinary<NodeMin_>(folded, top->arguments_[i]);
            }
            return folded;
        }
    } // namespace

    void Parser_::Parentheses_::Build() {
        close_.Resize(size_);
        // Scan backwards, using the slots of closing tokens as a stack of unmatched closers.
        size_t next = size_;
        for (size_t i = size_; i-- > 0;) {
            const char c = begin_[i].Text()[0];
            if (c == ')') {
                close_[i] = next;
                next = i;
            } else if (c == '(') {
                close_[i] = next;
                if (next != size_)
                    next = close_[next];
            }
        }
    }

    template <class TokIt_> TokIt_ Parser_::FindMatch(TokIt_ cur, const TokIt_& end) {
        if constexpr (std::is_same_v<TokIt_, ViewIt_>) {
            if (parentheses_) {
                auto& pairs = *parentheses_;
                if (pairs.close_.empty())
                    pairs.Build();
                const auto close = pairs.begin_ + pairs.close_[cur - pairs.begin_];
                REQUIRE2(close < end, "opening ( has no matching closing )", ScriptError_);
                return close;
            }
        }
        size_t depth = 1;
        while (++cur != end) {
            const char c = cur->Text()[0];
            if (c == '(')
                ++depth;
            else if (c == ')' && --depth == 0)
                return cur;
        }
        THROW2("opening ( has no matching closing )", ScriptError_);
    }

    template <class TokIt_> Expression_ Parser_::ParseExpr(TokIt_& cur, const TokIt_& end) {
        auto lhs = ParseExprL2(cur, end);
        while (cur != end && (cur->Text()[0] == '+' || cur->Text()[0] == '-')) {
            char op = cur->Text()[0];
            ++cur;
            REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
            auto rhs = ParseExprL2(cur, end);
            lhs = op == '+' ? MakeBaseBinary<NodeAdd_>(lhs, rhs) : MakeBaseBinary<NodeSub_>(lhs, rhs);
        }
        return lhs;
    }

    template <class TokIt_> Expression_ Parser_::ParseExprL2(TokIt_& cur, const TokIt_& end) {
        auto lhs = ParseExprL3(cur, end);
        while (cur != end && (cur->Text()[0] == '*' || cur->Text()[0] == '/')) {
            char op = cur->Text()[0];
            ++cur;
            REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
            auto rhs = ParseExprL3(cur, end);
            lhs = op == '*' ? MakeBaseBinary<NodeMulti_>(lhs, rhs) : MakeBaseBinary<NodeDiv_>(lhs, rhs);
        }
        return lhs;
    }

    template <class TokIt_> Expression_ Parser_::ParseExprL3(TokIt_& cur, const TokIt_& end) {
        auto lhs = ParseExprL4(cur, end);
        while (cur != end && cur->Text()[0] == '^') {
            ++cur;
            REQUIRE(cur != end, "unexpected end of statement");
            auto rhs = ParseExprL4(cur, end);
            lhs = MakeBaseBinary<NodePow_>(lhs, rhs);
        }
        return lhs;
    }

    template <class TokIt_> Expression_ Parser_::ParseExprL4(TokIt_& cur, const TokIt_& end) {
        if (cur != end && (cur->Text()[0] == '+' || cur->Text()[0] == '-')) {
            char op = cur->Text()[0];
            ++cur;
            REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
            auto rhs = ParseExprL4(cur, end);
            auto top = op == '+' ? MakeBaseNode<NodeUPlus_>() : MakeBaseNode<NodeUMinus_>();
            top->arguments_.Resize(1);
            top->arguments_[0] = std::move(rhs);
            return top;
        }
        return ParseParentheses<TokIt_, &Parser_::ParseExpr, &Parser_::ParseVarConstFunc>(cur, end);
    }

    template <class TokIt_> Expression_ Parser_::ParseVarConstFunc(TokIt_& cur, const TokIt_& end) {
        REQUIRE2(cur != end, "unexpected end of expression", ScriptError_);
        if (IsIndex(*cur))
            return ParseVectorEntry(cur);
        const Detail::ScriptText_ name = cur->Text();
        if (StartsNumber(name[0]))
            return ParseConst(cur);
        if (name == "SPOT") {
            auto spot = MakeNode<NodeSpot_>();
            spot->source_ = cur->source_;
            ++cur;
            const auto args = ParseFuncArg(cur, end);
            REQUIRE2(args.empty(), "Function " + String_(name.begin(), name.end()) + ": wrong number of arguments_", ScriptError_);
            return spot;
        }
        if (name == "FIX")
            return ParseFix(cur, end);
        if (name == "DCF") {
            ++cur;
            return MakeNode<NodeConst_>(ParseDCF(cur, end));
        }
        if (IsVectorReduction(cur, end))
            return ParseVectorReduction(cur, end);
        return ParseBuiltinOrVar(cur, end);
    }

    template <class TokIt_> Expression_ Parser_::ParseBuiltinOrVar(TokIt_& cur, const TokIt_& end) {
        const Detail::ScriptText_ name = cur->Text();
        const auto* function = FindBuiltinFunction(name);
        if (!function)
            return ParseVar(cur);
        ++cur;
        auto top = function->factory_();
        top->arguments_ = ParseFuncArg(cur, end);
        REQUIRE2(top->arguments_.size() >= function->minArgs_ && top->arguments_.size() <= function->maxArgs_,
                 "Function " + String_(name.begin(), name.end()) + ": wrong number of arguments_", ScriptError_);
        if (top->arguments_.size() > 2 && (name == "MIN" || name == "MAX"))
            return FoldVariadicExtremum(std::move(top), name == "MAX");
        return top;
    }

    template <class TokIt_> Expression_ Parser_::ParseConst(TokIt_& cur) {
        const Detail::ScriptText_ text = cur->Text();
        double value;
        if (text.size() == 1 && text[0] != '.') {
            value = text[0] - '0';
        } else {
            // Unsigned integers fitting 32 bits are exact in double.
            uint32_t integer;
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, integer);
            if (parsed.ec == std::errc{} && parsed.ptr == end)
                value = static_cast<double>(integer);
            else if (const auto number = TryNumber(text.data(), end))
                value = *number;
            else
                value = String::ToDouble(CopyText(*cur)); // Preserve the original syntax and range diagnostics.
        }
        ++cur;
        return MakeNode<NodeConst_>(value);
    }

    template <class TokIt_> Expression_ Parser_::ParseVar(TokIt_& cur) {
        if (IsIndex(*cur))
            return ParseVectorEntry(cur);
        RequireVariableName(*cur);
        if (constVariables_.empty() && numericVectors_.empty() && loopIndices_.empty()) {
            auto variable = MakeNode<NodeVar_>(CopyText(*cur));
            ++cur;
            return variable;
        }
        auto name = CopyText(*cur);
        REQUIRE2(!numericVectors_.count(name), "ImmutableVector: predefined vector requires indexed access; " + cur->source_.Describe(),
                 ScriptError_);
        Expression_ top;
        if (const auto loopIndex = loopIndices_.find(name); loopIndex != loopIndices_.end())
            top = MakeNode<NodeConst_>(loopIndex->second);
        else if (const auto constant = constVariables_.find(name); constant != constVariables_.end())
            top = MakeNode<NodeConstVar_>(std::move(name), constant->second);
        else
            top = MakeNode<NodeVar_>(std::move(name));
        ++cur;
        return top;
    }

    bool Parser_::IsVectorIdentifier(const String_& name) {
        static const String_ LETTERS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
        static const String_ NAME_CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.";
        return !name.empty() && LETTERS.find(name.front()) != String_::npos && name.find_first_not_of(NAME_CHARS) == String_::npos;
    }

    bool Parser_::IsFreshLoopIndex(const String_& name) const {
        return IsVectorIdentifier(name) && !IsReserved(name) && !constVariables_.count(name) && !numericVectors_.count(name) &&
               !loopIndices_.count(name);
    }

    std::optional<double> Parser_::NumericConstant(const String_& key) const {
        if (const auto value = TryNumber(key.data(), key.data() + key.size()))
            return value;
        if (const auto constant = constVariables_.find(key); constant != constVariables_.end())
            return constant->second;
        if (const auto loopIndex = loopIndices_.find(key); loopIndex != loopIndices_.end())
            return loopIndex->second;
        return std::nullopt;
    }

    bool Parser_::IsNonnegativeInteger(double value) {
        return std::isfinite(value) && value >= 0.0 && value <= 1000000.0 && std::floor(value) == value;
    }

    template <class TokIt_>
    String_ Parser_::ParseVectorName(TokIt_& cur, const TokIt_& end, const SourceLocation_& source, const String_& operation) {
        const auto name = cur != end && !IsIndex(*cur) ? CopyText(*cur) : String_();
        REQUIRE2(IsVectorIdentifier(name) && !IsReserved(name), operation + ": expected a vector name; " + source.Describe(), ScriptError_);
        REQUIRE2(!loopIndices_.count(name), "InvalidFor: loop index cannot name a vector; " + source.Describe(), ScriptError_);
        REQUIRE2(!constVariables_.count(name), operation + ": scalar constant is not a vector; " + source.Describe(), ScriptError_);
        ++cur;
        return name;
    }

    template <class TokIt_> Expression_ Parser_::ParseVectorEntry(TokIt_& cur) {
        const Detail::ScriptText_ raw = cur->Text();
        const auto& source = cur->source_;
        const auto open = raw.find('[');
        const auto close = raw.find(']');
        REQUIRE2(open != String_::npos && open > 0 && close == raw.size() - 1,
                 "InvalidVectorEntry: expected name[constant-index]; " + source.Describe(), ScriptError_);
        String_ name(raw.begin(), raw.begin() + open);
        const String_ key(raw.begin() + open + 1, raw.begin() + close);
        REQUIRE2(IsVectorIdentifier(name), "InvalidVectorEntry: invalid vector name; " + source.Describe(), ScriptError_);
        REQUIRE2(!loopIndices_.count(name), "InvalidFor: loop index cannot name a vector; " + source.Describe(), ScriptError_);
        REQUIRE2(!IsReserved(name), "InvalidVectorEntry: reserved vector name; " + source.Describe(), ScriptError_);
        REQUIRE2(!constVariables_.count(name), "InvalidVectorEntry: scalar constant is not a vector; " + source.Describe(), ScriptError_);
        const auto value = NumericConstant(key);
        REQUIRE2(value, "InvalidVectorEntry: index must be an integer constant; " + source.Describe(), ScriptError_);
        REQUIRE2(IsNonnegativeInteger(*value), "InvalidVectorEntry: index must be a nonnegative integer at most 1000000; " + source.Describe(),
                 ScriptError_);
        const auto entry = static_cast<size_t>(*value);
        ++cur;
        if (const auto predefined = numericVectors_.find(name); predefined != numericVectors_.end()) {
            const auto& values = predefined->second;
            return MakeNode<NodeConst_>(ReadVectorEntry(values, entry, entry >= values.size() ? name + "; " + source.Describe() : String_()));
        }
        return MakeNode<NodeVectorEntry_>(std::move(name), entry, source);
    }

    template <class TokIt_> Expression_ Parser_::ParseVectorReduction(TokIt_& cur, const TokIt_& end) {
        const Detail::ScriptText_ function = cur->Text();
        const auto source = cur->source_;
        ++cur;
        REQUIRE2(cur != end && cur->Text() == "(", "InvalidVectorReduction: expected '('; " + source.Describe(), ScriptError_);
        ++cur;
        const String_ name = ParseVectorName(cur, end, source, "InvalidVectorReduction");
        REQUIRE2(cur != end && cur->Text() == ")", "InvalidVectorReduction: expected ')'; " + source.Describe(), ScriptError_);
        ++cur;
        const auto kind = function == "SUM"       ? NodeVectorReduce_::Kind_::Sum
                          : function == "AVERAGE" ? NodeVectorReduce_::Kind_::Average
                          : function == "MIN"     ? NodeVectorReduce_::Kind_::Minimum
                                                  : NodeVectorReduce_::Kind_::Maximum;
        if (const auto predefined = numericVectors_.find(name); predefined != numericVectors_.end()) {
            const auto& values = predefined->second;
            return MakeNode<NodeConst_>(ReduceVectorValues(values, kind, values.empty() ? name + "; " + source.Describe() : String_()));
        }
        return MakeNode<NodeVectorReduce_>(name, kind, source);
    }

    template <class TokIt_> Statement_ Parser_::ParseVectorAppend(TokIt_& cur, const TokIt_& end) {
        const auto source = cur->source_;
        ++cur;
        REQUIRE2(cur != end && cur->Text() == "(", "InvalidVectorAppend: expected '('; " + source.Describe(), ScriptError_);
        auto close = FindMatch(cur, end);
        ++cur;
        auto append = MakeNode<NodeVectorAppend_>(ParseVectorName(cur, close, source, "InvalidVectorAppend"), source);
        REQUIRE2(!numericVectors_.count(append->name_), "ImmutableVector: APPEND cannot modify a predefined vector; " + source.Describe(),
                 ScriptError_);
        REQUIRE2(cur != close && cur->Text() == ",", "InvalidVectorAppend: expected ','; " + source.Describe(), ScriptError_);
        ++cur;
        REQUIRE2(cur != close, "InvalidVectorAppend: expected a value; " + source.Describe(), ScriptError_);
        append->arguments_.Resize(1);
        append->arguments_[0] = ParseExpr(cur, close);
        REQUIRE2(cur == close, "InvalidVectorAppend: unexpected tokens after value; " + source.Describe(), ScriptError_);
        cur = ++close;
        return append;
    }

    template <class TokIt_> int Parser_::ParseForBound(TokIt_& cur, const TokIt_& end, const String_& context) {
        REQUIRE2(cur != end, "InvalidFor: missing loop bound" + context, ScriptError_);
        int sign = 1;
        if (cur->Text() == "-" || cur->Text() == "+") {
            sign = cur->Text() == "-" ? -1 : 1;
            ++cur;
        }
        REQUIRE2(cur != end, "InvalidFor: missing loop bound" + context, ScriptError_);
        const auto bound = NumericConstant(CopyText(*cur));
        REQUIRE2(bound, "InvalidFor: bound must be an integer constant" + context, ScriptError_);
        ++cur;
        const double value = sign * *bound;
        REQUIRE2(IsNonnegativeInteger(value), "InvalidFor: bound must be a nonnegative integer at most 1000000" + context, ScriptError_);
        return static_cast<int>(value);
    }

    template <class TokIt_> Parser_::ForHeader_ Parser_::ParseForHeader(TokIt_& cur, const TokIt_& end, const String_& context) {
        ++cur;
        REQUIRE2(cur != end && cur->Text() == "(", "InvalidFor: expected '('" + context, ScriptError_);
        ++cur;
        const auto indexName = cur != end && !IsIndex(*cur) ? CopyText(*cur) : String_();
        REQUIRE2(IsFreshLoopIndex(indexName), "InvalidFor: expected a fresh loop index" + context, ScriptError_);
        ++cur;
        REQUIRE2(cur != end && cur->Text() == ",", "InvalidFor: expected ',' after loop index" + context, ScriptError_);
        ++cur;
        const int first = ParseForBound(cur, end, context);
        REQUIRE2(cur != end && cur->Text() == ",", "InvalidFor: expected ',' between bounds" + context, ScriptError_);
        ++cur;
        const int last = ParseForBound(cur, end, context);
        REQUIRE2(cur != end && cur->Text() == ")", "InvalidFor: expected ')'" + context, ScriptError_);
        REQUIRE2(last >= first && last - first <= 10000, "InvalidFor: range must contain at most 10000 iterations" + context, ScriptError_);
        ++cur;
        return {indexName, first, last};
    }

    template <class TokIt_>
    TokIt_ Parser_::ParseForIteration(TokIt_ body, const TokIt_& end, bool emit, NodeCollect_* collected, const String_& context) {
        while (body != end && body->Text() != "END") {
            REQUIRE2(parsedStatements_ < 100000, "InvalidFor: expanded program exceeds 100000 parsed statements" + context, ScriptError_);
            ++parsedStatements_;
            auto statement = ReadStatement(body, end);
            if (emit) {
                ++expandedStatements_;
                collected->arguments_.push_back(std::move(statement));
            }
        }
        REQUIRE2(body != end, "InvalidFor: missing END" + context, ScriptError_);
        return body;
    }

    template <class TokIt_> Statement_ Parser_::ParseFor(TokIt_& cur, const TokIt_& end) {
        const String_ context = "; " + cur->source_.Describe();
        const auto header = ParseForHeader(cur, end, context);
        const TokIt_ bodyStart = cur;
        TokIt_ bodyEnd = end;
        auto collected = MakeNode<NodeCollect_>();
        const bool hadPays = hasPays_;
        const bool hadExercise = hasExercise_;
        const String_ previousPreparationError = preparationError_;
        const size_t previousExpandedStatements = expandedStatements_;
        ++forLevel_;
        for (int i = header.first_; i < std::max(header.last_, header.first_ + 1); ++i) {
            loopIndices_[header.indexName_] = static_cast<double>(i);
            const TokIt_ body = ParseForIteration(bodyStart, end, i < header.last_, collected.get(), context);
            if (bodyEnd == end)
                bodyEnd = body;
            else
                REQUIRE2(body == bodyEnd, "InvalidFor: inconsistent loop body" + context, ScriptError_);
        }
        --forLevel_;
        loopIndices_.erase(header.indexName_);
        if (header.first_ == header.last_) {
            hasPays_ = hadPays;
            hasExercise_ = hadExercise;
            preparationError_ = previousPreparationError;
            expandedStatements_ = previousExpandedStatements;
        }
        cur = ++bodyEnd;
        return collected;
    }

    template <class TokIt_> Statement_ Parser_::ParseIf(TokIt_& cur, const TokIt_& end) {
        ++cur;
        REQUIRE2(cur != end, "`if` is not followed by `then`", ScriptError_);
        auto cond = ParseCond(cur, end);
        if (cur == end || cur->Text() != "then")
            THROW2("`if` is not followed by `then`", ScriptError_);
        ++cur;
        auto top = MakeNode<NodeIf_>();
        top->arguments_.reserve(2);
        top->arguments_.push_back(std::move(cond));
        ++ifLevel_;
        const auto readBranch = [&] {
            while (cur != end && cur->Text() != "ELSE" && cur->Text() != "END")
                top->arguments_.push_back(ReadStatement(cur, end));
        };
        readBranch();
        REQUIRE2(cur != end, "`if/then` is not followed by `else` or `end`", ScriptError_);
        if (cur->Text() == "ELSE") {
            top->firstElse_ = static_cast<int>(top->arguments_.size());
            ++cur;
            readBranch();
            REQUIRE2(cur != end, "`if/then/else` is not followed by `end`", ScriptError_);
            REQUIRE2(cur->Text() != "ELSE", "DuplicateElse: `if/then/else` admits a single `else` clause; " + cur->source_.Describe(), ScriptError_);
        }
        --ifLevel_;
        ++cur;
        return top;
    }

    template <class TokIt_> Statement_ Parser_::ParseAssign(TokIt_& cur, const TokIt_& end, Expression_& lhs, bool scalar) {
        const auto source = cur->source_;
        ++cur;
        REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
        auto rhs = ParseExpr(cur, end);
        if (!scalar)
            return MakeBaseBinary<NodeVectorAssign_>(lhs, rhs);
        auto top = MakeBaseBinary<NodeAssign_>(lhs, rhs);
        Downcast<NodeAssign_>(top)->source_ = source;
        return top;
    }

    template <class TokIt_> Statement_ Parser_::ParsePays(TokIt_& cur, const TokIt_& end, Expression_& lhs) {
        const auto source = cur->source_;
        hasPays_ = true;
        ++cur;
        REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
        auto rhs = ParseExpr(cur, end);
        auto top = MakeBaseBinary<NodePays_>(lhs, rhs);
        if (cur != end && cur->Text() == "ON") {
            const auto onSource = cur->source_;
            ++cur;
            Downcast<NodePays_>(top)->paymentDate_ = ParsePaymentDate(cur, end, onSource);
        }
        Downcast<NodePays_>(top)->source_ = source;
        return top;
    }

    template <class TokIt_> Expression_ Parser_::ParseCond(TokIt_& cur, const TokIt_& end) {
        auto lhs = ParseCondL2(cur, end);
        while (cur != end && cur->Text() == "OR") {
            ++cur;
            REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
            auto rhs = ParseCondL2(cur, end);
            lhs = MakeBaseBinary<NodeOr_>(lhs, rhs);
        }
        return lhs;
    }

    template <class TokIt_> Expression_ Parser_::ParseCondL2(TokIt_& cur, const TokIt_& end) {
        auto lhs = ParseParentheses<TokIt_, &Parser_::ParseCond, &Parser_::ParseCondElem>(cur, end);
        while (cur != end && cur->Text() == "AND") {
            ++cur;
            REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
            auto rhs = ParseParentheses<TokIt_, &Parser_::ParseCond, &Parser_::ParseCondElem>(cur, end);
            lhs = MakeBaseBinary<NodeAnd_>(lhs, rhs);
        }
        return lhs;
    }

    template <class TokIt_> Expression_ Parser_::ParseCondElem(TokIt_& cur, const TokIt_& end) {
        auto lhs = ParseExpr(cur, end);
        REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
        const Detail::ScriptText_ comparator = cur->Text();
        ++cur;
        REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
        auto rhs = ParseExpr(cur, end);

        double eps;
        ParseCondOptionals(cur, end, eps);

        if (comparator == "=")
            return BuildEqual(lhs, rhs, eps);
        else if (comparator == "!=")
            return BuildDifferent(lhs, rhs, eps);
        else if (comparator == "<")
            return BuildSuperior(rhs, lhs, eps);
        else if (comparator == ">")
            return BuildSuperior(lhs, rhs, eps);
        else if (comparator == "<=")
            return BuildSupEqual(rhs, lhs, eps);
        else if (comparator == ">=")
            return BuildSupEqual(lhs, rhs, eps);
        else
            THROW2("elementary condition has no valid comparator", ScriptError_);
    }

    template <class TokIt_> void Parser_::ParseCondOptionals(TokIt_& cur, const TokIt_& end, double& eps) {
        eps = -1.0;
        while (cur != end && (cur->Text() == ";" || cur->Text() == ":")) {
            ++cur;
            REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
            eps = String::ToDouble(CopyText(*cur));
            //  a zero width divides by zero in CSpr at the kink; a negative one would
            //  silently read as "unset" against the -1 sentinel
            REQUIRE2(std::isfinite(eps) && eps > 0.0,
                     "InvalidSmoothing: the ;eps option expects a finite positive width, got '" + CopyText(*cur) + "'; " + cur->source_.Describe(),
                     ScriptError_);
            ++cur;
        }
    }

    namespace {
        std::optional<Date_> ReadIsoDate(const String_& text) {
            if (text.size() != 10 || text[4] != '-' || text[7] != '-')
                return std::nullopt;
            const auto* p = text.data();
            unsigned year, month, day;
            if (std::from_chars(p, p + 4, year).ptr != p + 4 || std::from_chars(p + 5, p + 7, month).ptr != p + 7 ||
                std::from_chars(p + 8, p + 10, day).ptr != p + 10)
                return std::nullopt;
            try {
                return Date_(year, month, day);
            } catch (const Exception_&) {
                // Retain the date reader's diagnostic context for invalid calendar dates.
                return Date::FromString(text);
            }
        }

        Date_ ReadScriptDate(const String_& text) {
            if (const auto date = ReadIsoDate(text))
                return *date;
            return Date::FromString(text);
        }

        template <class TokIt_> String_ ReadDCFField(TokIt_* cur, const TokIt_& close) {
            String_ text;
            while (*cur != close && (*cur)->Text()[0] != ',') {
                text += (*cur)->Text();
                ++*cur;
            }
            return text;
        }

        template <class TokIt_> String_ ReadDCFDateText(TokIt_* cur, const TokIt_& close, const char* missing) {
            // Preserve the existing acceptance of repeated separators before dates.
            while (*cur != close && (*cur)->Text()[0] == ',')
                ++*cur;
            REQUIRE2(*cur != close, missing, ScriptError_);
            return ReadDCFField(cur, close);
        }
    } // namespace

    template <class TokIt_> double Parser_::ParseDCF(TokIt_& cur, const TokIt_& end) {
        REQUIRE2(cur != end && cur->Text()[0] == '(', "missing opening '(' after `DCF`", ScriptError_);
        const auto close = FindMatch(cur, end);
        ++cur;
        REQUIRE2(cur != close, "missing `basis` for `DCF`", ScriptError_);
        const auto basis = ReadDCFField(&cur, close);
        const auto startDate = ReadDCFDateText(&cur, close, "missing `start` for `DCF`");
        const auto endDate = ReadDCFDateText(&cur, close, "missing `end` for `DCF`");
        REQUIRE2(cur == close, "too many arguments for `DCF`", ScriptError_);
        cur = close + 1;
        return DayBasis_(basis)(ReadScriptDate(startDate), ReadScriptDate(endDate), nullptr);
    }

    template <class TokIt_> Expression_ Parser_::ParseFix(TokIt_& cur, const TokIt_& end) {
        const auto functionSource = cur->source_;
        ++cur;
        REQUIRE2(cur != end && cur->Text() == "(",
                 "ReservedIdentifier: FIX is a function; use FIX(index[,date]) or rename the variable; " + functionSource.Describe(), ScriptError_);
        ++cur;
        REQUIRE2(cur != end && IsIndex(*cur), "InvalidIndex: FIX requires an unquoted index literal; " + functionSource.Describe(), ScriptError_);
        IndexLiteral_ literal{CopyText(*cur)};
        const auto source = cur->source_;
        Handle_<Index_> index;
        try {
            index = Handle_<Index_>(Index::Parse(literal.raw_));
        } catch (const Exception_& error) {
            THROW2(String_(error.what()) + "; " + source.Describe() + "; input=" + literal.raw_, ScriptError_);
        }
        REQUIRE2(!index.IsEmpty(), "InvalidIndex: parser returned an empty index; " + source.Describe(), ScriptError_);
        ++cur;
        std::optional<Date_> fixingDate;
        if (cur != end && cur->Text() == ",") {
            ++cur;
            fixingDate = ParseFixingDate(cur, end, source);
        }
        REQUIRE2(cur != end && cur->Text() == ")", "InvalidIndex: FIX requires one index and an optional date; " + functionSource.Describe(),
                 ScriptError_);
        ++cur;
        auto node = MakeNode<NodeFix_>(std::move(literal), index, fixingDate, source);
        if (preparationError_.empty())
            preparationError_ = node->PreparationError();
        return node;
    }

    template <class TokIt_> Date_ Parser_::ParseFixingDate(TokIt_& cur, const TokIt_& end, const SourceLocation_& fallback) {
        const auto dateSource = cur == end ? fallback : cur->source_;
        String_ date;
        size_t nextOffset = dateSource.offset_;
        bool contiguous = true;
        while (cur != end && cur->Text() != ")") {
            contiguous = contiguous && cur->source_.offset_ == nextOffset;
            date += cur->Text();
            nextOffset = cur->source_.offset_ + cur->Text().size();
            ++cur;
        }
        try {
            if (contiguous)
                if (const auto fixingDate = ReadIsoDate(date))
                    return *fixingDate;
        } catch (const Exception_& error) {
            THROW2("InvalidFixingDate: " + date + "; " + dateSource.Describe() + "; " + String_(error.what()), ScriptError_);
        }
        THROW2("InvalidFixingDate: FIX requires a strict YYYY-MM-DD date literal; input=" + date + "; " + dateSource.Describe(), ScriptError_);
    }

    namespace {
        struct PaymentLag_ {
            int days_ = 0;
            bool businessDays_ = false;

            [[nodiscard]] Date_ Apply(const Date_& base, const Holidays_& calendar) const {
                // NBusDays(0) can roll a holiday. Only BIZRULE should roll a zero lag.
                if (days_ == 0)
                    return base;
                REQUIRE(days_ <= Date::Maximum() - base, "payment lag exceeds the supported date range");
                return businessDays_ ? Date::NBusDays(days_, calendar)->FwdFrom(base) : base.AddDays(days_);
            }
        };

        PaymentLag_ ReadPaymentLag(const String_& text, bool implicitBusinessDays) {
            const auto* end = text.data() + text.size();
            int days = 0;
            const auto parsed = std::from_chars(text.data(), end, days);
            const String_ unit(parsed.ptr, end);
            const bool businessDays = unit == "BD" || (implicitBusinessDays && unit.empty());
            REQUIRE(parsed.ec == std::errc{} && days >= 0 && (businessDays || unit == "D" || unit == "CD"),
                    "expected a nonnegative payment lag in D, CD or BD");
            return {days, businessDays};
        }

        template <class PaymentIt_> bool NextIs(PaymentIt_ cur, PaymentIt_ end, const char* text) { return end - cur >= 2 && cur[1].Text() == text; }

        template <class PaymentIt_> Date_ ReadPaymentLiteral(PaymentIt_ cur, PaymentIt_ end) {
            REQUIRE(end - cur >= 5 && cur[0].Text().size() == 4 && cur[1].Text() == "-" && cur[2].Text().size() == 2 && cur[3].Text() == "-" &&
                        cur[4].Text().size() == 2 && cur[4].source_.offset_ == cur[0].source_.offset_ + 8,
                    "PAYS expects a contiguous YYYY-MM-DD date literal");
            return ReadScriptDate(CopyText(cur[0]) + "-" + CopyText(cur[2]) + "-" + CopyText(cur[4]));
        }

        struct PaymentTerms_ {
            Date_ base_;
            PaymentLag_ lag_;
        };

        template <class PaymentIt_> PaymentTerms_ ReadPaymentTerms(PaymentIt_* position, PaymentIt_ end, const SourceLocation_& onSource) {
            auto& cur = *position;
            const bool fromT = cur->Text() == "T";
            Date_ base;
            if (!fromT && NextIs(cur, end, "-")) {
                base = ReadPaymentLiteral(cur, end);
                cur += 5;
                if (cur == end || cur->Text() != "+")
                    return {base, {}};
                ++cur;
            } else {
                REQUIRE(onSource.eventDate_ && onSource.eventDate_->IsValid(), "a relative payment lag requires a dated event");
                base = *onSource.eventDate_;
                if (fromT) {
                    REQUIRE(NextIs(cur, end, "+"), "expected T+lag");
                    cur += 2;
                }
            }
            REQUIRE(cur != end, "missing payment lag");
            const auto lag = ReadPaymentLag(CopyText(*cur), fromT);
            ++cur;
            return {base, lag};
        }

        struct PaymentOptions_ {
            std::optional<Holidays_> calendar_;
            std::optional<BizDayConvention_> rule_;

            [[nodiscard]] Date_ Resolve(const PaymentTerms_& terms) const {
                const auto& holidays = calendar_ ? *calendar_ : Holidays::None();
                const auto date = terms.lag_.Apply(terms.base_, holidays);
                return rule_ ? Holidays::Adjust(holidays, date, *rule_) : date;
            }
        };

        template <class PaymentIt_> PaymentOptions_ ReadPaymentOptions(PaymentIt_* position, PaymentIt_ end) {
            auto& cur = *position;
            PaymentOptions_ options;
            while (NextIs(cur, end, ":")) {
                const auto field = CopyText(*cur);
                REQUIRE(field == "CALENDAR" || field == "BIZRULE", "unknown payment date option");
                REQUIRE(end - cur >= 3, "missing value for " + field);
                cur += 2;
                if (field == "CALENDAR") {
                    REQUIRE(!options.calendar_, "duplicate payment CALENDAR");
                    options.calendar_.emplace(CopyText(*cur));
                } else {
                    REQUIRE(!options.rule_, "duplicate payment BIZRULE");
                    options.rule_.emplace(CopyText(*cur));
                }
                ++cur;
            }
            REQUIRE(cur == end || (cur->Text() != "+" && cur->Text() != "-"), "PAYS allows only one nonnegative payment lag");
            return options;
        }
    } // namespace

    template <class TokIt_> Date_ Parser_::ParsePaymentDate(TokIt_& cur, const TokIt_& end, const SourceLocation_& onSource) {
        REQUIRE2(cur != end, "InvalidPaymentDate: expected a date or payment lag after ON; " + onSource.Describe(), ScriptError_);
        auto next = cur;
        try {
            const auto terms = ReadPaymentTerms(&next, end, onSource);
            const auto lastTerm = next - 1;
            const auto options = ReadPaymentOptions(&next, end);
            cur = next;
            next = lastTerm;
            return options.Resolve(terms);
        } catch (const Exception_& error) {
            cur = next == end ? next - 1 : next;
            THROW2("InvalidPaymentDate: input=" + CopyText(*cur) + "; " + cur->source_.Describe() + "; " + String_(error.what()), ScriptError_);
        }
    }

    template <class TokIt_> Vector_<Expression_> Parser_::ParseFuncArg(TokIt_& cur, const TokIt_& end) {
        REQUIRE2(cur != end && cur->Text()[0] == '(', "No opening ( following function name", ScriptError_);
        if (end - cur >= 2 && cur[1].Text()[0] == ')') {
            cur += 2;
            return {};
        }
        auto closeIt = FindMatch(cur, end);

        //  Parse expressions between parentheses
        Vector_<Expression_> args;
        args.reserve(2);
        ++cur;
        while (cur != closeIt) {
            args.push_back(ParseExpr(cur, end));
            if (cur != end && cur->Text()[0] == ',')
                ++cur;
            else if (cur != closeIt)
                THROW2("Arguments must be separated by commas", ScriptError_);
        }
        cur = ++closeIt;
        return args;
    }

    Expression_ Parser_::BuildEqual(Expression_& lhs, Expression_& rhs, double eps) {
        auto expr = MakeBaseBinary<NodeSub_>(lhs, rhs);
        auto top = MakeNode<NodeEqual_>();
        top->arguments_.Resize(1);
        top->arguments_[0] = std::move(expr);
        top->eps_ = eps;
        return top;
    }

    Expression_ Parser_::BuildDifferent(Expression_& lhs, Expression_& rhs, double eps) {
        auto eq = BuildEqual(lhs, rhs, eps);
        auto top = std::make_unique<NodeNot_>();
        top->arguments_.Resize(1);
        top->arguments_[0] = std::move(eq);
        return top;
    }

    Expression_ Parser_::BuildSuperior(Expression_& lhs, Expression_& rhs, double eps) {
        auto eq = MakeBaseBinary<NodeSub_>(lhs, rhs);
        auto top = MakeNode<NodeSup_>();
        top->arguments_.Resize(1);
        top->arguments_[0] = std::move(eq);
        top->eps_ = eps;
        return top;
    }

    Expression_ Parser_::BuildSupEqual(Expression_& lhs, Expression_& rhs, double eps) {
        auto eq = MakeBaseBinary<NodeSub_>(lhs, rhs);
        auto top = MakeNode<NodeSupEqual_>();
        top->arguments_.Resize(1);
        top->arguments_[0] = std::move(eq);
        top->eps_ = eps;
        return top;
    }

    template <class TokIt_> Expression_ Parser_::ParseExerciseCondition(TokIt_& cur, const TokIt_& end, const SourceLocation_& source) {
        ++cur; // the IF introducer, greedily bound to the exercise statement
        REQUIRE2(cur != end, "unexpected end of statement; EXERCISE requires a condition after IF; " + source.Describe(), ScriptError_);
        auto cond = ParseCond(cur, end);
        if (cur != end && IsReserved(cur->Text()))
            THROW2("InvalidExerciseCondition: EXERCISE condition ends on the statement keyword '" + CopyText(*cur) + "'; " + cur->source_.Describe(),
                   ScriptError_);
        return cond;
    }

    template <class TokIt_> Statement_ Parser_::ParseExercise(TokIt_& cur, const TokIt_& end) {
        const auto source = cur->source_;
        hasExercise_ = true;
        ++cur;
        // Legacy assignment/payment to a variable named `exercise` reads better as a reserved-word conflict
        if (cur != end && (cur->Text() == "=" || cur->Text() == "PAYS"))
            THROW2("ReservedIdentifier: EXERCISE is a statement; rename the variable; " + source.Describe(), ScriptError_);
        REQUIRE2(cur != end, "unexpected end of statement; EXERCISE requires a value expression; " + source.Describe(), ScriptError_);
        auto top = MakeNode<NodeExercise_>();
        top->source_ = source;
        top->arguments_.Resize(1);
        top->arguments_[0] = ParseExpr(cur, end);
        if (cur != end && cur->Text() == "IF") {
            auto cond = ParseExerciseCondition(cur, end, source);
            if (const auto* comparison = FindFirstComparison(*cond))
                top->eps_ = comparison->eps_;
            top->arguments_.Resize(2);
            top->arguments_[1] = std::move(cond);
        }
        return top;
    }

    Statement_ Parser_::ParseStatement(OwnedIt_& cur, const OwnedIt_& end) {
        Detail::NodeArena_ arena(5 * sizeof(Node_));
        return ReadStatement(cur, end);
    }

    template <class TokIt_> Statement_ Parser_::ReadStatement(TokIt_& cur, const TokIt_& end) {
        REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
        if (cur->Text() == "IF")
            return ParseIf(cur, end);
        if (cur->Text() == "FOR")
            return ParseFor(cur, end);
        if (cur->Text() == "APPEND")
            return ParseVectorAppend(cur, end);
        if (cur->Text() == "EXERCISE") {
            REQUIRE2(CanExercise(), "UnsupportedExerciseNesting: EXERCISE must be a top-level statement outside IF/FOR; " + cur->source_.Describe(),
                     ScriptError_);
            REQUIRE2(!hasExercise_, "DuplicateExercise: an event admits at most one EXERCISE statement; " + cur->source_.Describe(), ScriptError_);
            return ParseExercise(cur, end);
        }
        const auto source = cur->source_;
        auto lhs = ParseVar(cur);
        const bool scalar = typeid(*lhs) == typeid(NodeVar_);
        REQUIRE2(scalar || typeid(*lhs) == typeid(NodeVectorEntry_),
                 "InvalidAssignmentTarget: expected a mutable variable or vector entry; " + source.Describe(), ScriptError_);
        REQUIRE2(cur != end, "unexpected end of statement", ScriptError_);
        if (cur->Text() == "=")
            return ParseAssign(cur, end, lhs, scalar);
        if (cur->Text() == "PAYS") {
            REQUIRE2(scalar, "InvalidPaymentTarget: expected a scalar variable; " + source.Describe(), ScriptError_);
            return ParsePays(cur, end, lhs);
        }
        THROW2("statement without an instruction", ScriptError_);
    }

    size_t Parser_::StatementAtLexFailure(const String_& event, const Vector_<SourceOrigin_>& origins, const SourceLocation_& failure) const {
        Parser_ probe(constVariables_, numericVectors_);
        ParseContext_ prefix;
        try {
            const auto parsed = probe.Parse(event.substr(0, failure.offset_), origins, &prefix);
            return parsed.empty() ? 0 : parsed.size() - 1;
        } catch (const std::exception&) {
            // Prefix probing must preserve the original lexical exception.
            return prefix.statement_;
        }
    }

    Vector_<Detail::TokenView_> Parser_::ReadTokens(const String_& event, const Vector_<SourceOrigin_>& origins, ParseContext_* context) {
        if (!context)
            return Detail::LexViews(event, origins, nullptr);
        SourceLocation_ failure;
        try {
            return Detail::LexViews(event, origins, &failure);
        } catch (const ScriptError_&) {
            context->source_ = failure;
            context->statement_ = StatementAtLexFailure(event, origins, failure);
            throw;
        }
    }

    namespace {
        bool CanCache(const String_& event, const Vector_<SourceOrigin_>& origins) {
            // Merged rows need the full origin map. Scoped buffers must not survive the caller's budget.
            constexpr size_t MAX_CACHED_BYTES = 1024;
            return event.size() <= MAX_CACHED_BYTES && (origins.empty() || (origins.size() == 1 && origins.front().offset_ == 0)) &&
                   !Dal::Detail::CurrentBufferBudget();
        }
    } // namespace

    Event_ Parser_::Parse(const String_& event, const Vector_<SourceOrigin_>& origins) { return Parse(event, origins, nullptr); }

    Event_ Parser_::Parse(const String_& event, const Vector_<SourceOrigin_>& origins, ParseContext_* context) {
        preparationError_.clear();
        hasExercise_ = false;
        hasPays_ = false;
        ifLevel_ = 0;
        forLevel_ = 0;
        expandedStatements_ = 0;
        parsedStatements_ = 0;
        loopIndices_.clear();
        if (context)
            *context = {};

        if (!CanCache(event, origins))
            return ParseTokens(ReadTokens(event, origins, context), context);
        for (auto& cached : cache_) {
            if (cached.text_ && std::equal(event.begin(), event.end(), cached.text_->begin(), cached.text_->end()))
                return ParseCached(cached, origins.empty() ? nullptr : &origins.front(), context);
        }

        if (ShouldCache(event))
            return ParseAndCache(event, origins, context);
        return ParseTokens(ReadTokens(event, origins, context), context);
    }

    bool Parser_::ShouldCache(const String_& event) {
        // Remember two misses for alternating schedules. Only exact text matches can reuse an entry.
        const auto hash = std::hash<std::string_view>{}({event.data(), event.size()});
        if (previousHash_ == hash || olderHash_ == hash)
            return true;
        olderHash_ = previousHash_;
        previousHash_ = hash;
        return false;
    }

    Event_ Parser_::ParseAndCache(const String_& event, const Vector_<SourceOrigin_>& origins, ParseContext_* context) {
        auto text = std::make_shared<const String_>(event);
        auto tokens = ReadTokens(*text, origins, context);
        ParseContext_ last;
        if (!context)
            context = &last;
        auto result = ParseTokens(tokens, context);
        CachedEvent_ entry;
        entry.template_ = Detail::EventTemplate_::Compile(result, context->source_);
        entry.text_ = std::move(text);
        if (!entry.template_)
            entry.tokens_ = std::move(tokens);
        cache_[nextSlot_] = std::move(entry);
        nextSlot_ = (nextSlot_ + 1) % cache_.size();
        return result;
    }

    Event_ Parser_::ParseCached(CachedEvent_& cached, const SourceOrigin_* origin, ParseContext_* context) {
        if (cached.template_) {
            auto result = cached.template_->Instantiate(origin);
            hasPays_ = cached.template_->hasPays_;
            hasExercise_ = cached.template_->hasExercise_;
            if (context)
                *context = {cached.template_->LastStatement(origin), result.size() - 1};
            return result;
        }
        const size_t row = origin ? origin->row_ : 0;
        const std::optional<Date_> date = origin ? std::optional<Date_>(origin->eventDate_) : std::nullopt;
        for (auto& token : cached.tokens_) {
            token.source_.row_ = row;
            token.source_.eventDate_ = date;
        }
        return ParseTokens(cached.tokens_, context);
    }

    Event_ Parser_::ParseTokens(const Vector_<Detail::TokenView_>& tokens, ParseContext_* context) {
        Detail::NodeArena_ arena(std::clamp<size_t>(tokens.size(), 5, 16) * sizeof(Node_));
        Event_ e;
        auto it = tokens.begin();
        // Build the index on the first matching request. Long sequences of assignments may never need it.
        if (tokens.size() > 32)
            parentheses_.emplace(tokens);
        try {
            while (it != tokens.end()) {
                if (context)
                    *context = {it->source_, e.size()};
                e.push_back(ReadStatement(it, tokens.end()));
            }
        } catch (...) {
            parentheses_.reset();
            if (context && !tokens.empty())
                context->source_ = (it == tokens.end() ? tokens.back() : *it).source_;
            throw;
        }
        parentheses_.reset();
        return e;
    }
} // namespace Dal::Script
