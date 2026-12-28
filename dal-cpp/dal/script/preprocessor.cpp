//
// Created by wegam on 2026/5/30.
//

#include <algorithm>
#include <cmath>
#include <optional>
#include <regex>
#include <utility>

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/script/event/schedule.hpp>
#include <dal/script/lexer.hpp>
#include <dal/script/preprocessor.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Script {
    namespace {
        template <class F_> auto ExpandWithSource(F_ expand, size_t row, std::optional<Date_> date) {
            try {
                return expand();
            } catch (const ScriptError_& error) {
                String_ context("; row=" + std::to_string(row));
                if (date)
                    context += ", event=" + Date::ToString(*date);
                THROW2(String_(error.what()) + context, ScriptError_);
            }
        }

        void AppendEvent(PreprocessedEvents_* result, const Date_& date, String_ statement, size_t row) {
            // try_emplace leaves the statement intact when two rows share a date.
            const auto [event, inserted] = result->events_.try_emplace(date, std::move(statement));
            const size_t offset = inserted ? 0 : event->second.size() + 1;
            auto source = result->sources_.try_emplace(result->sources_.end(), date);
            source->second.push_back({offset, row, date});
            if (!inserted) {
                event->second.push_back('\n');
                event->second += statement;
            }
        }

        //  An identifier pattern with a replacement free of '$' format escapes makes the
        //  case-insensitive regex replace a literal one; String_ already compares
        //  case-insensitively, so the literal path skips compiling a regex per call
        bool IsIdentifierChar(char c) {
            const auto byte = static_cast<unsigned char>(c);
            return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || c == '_';
        }

        bool IsLiteralReplacement(const String_& pattern, const String_& replacement) {
            return !pattern.empty() && std::all_of(pattern.begin(), pattern.end(), IsIdentifierChar) && replacement.find('$') == String_::npos;
        }

        String_ ReplaceLiteral(const String_& text, const String_& pattern, const String_& replacement) {
            String_ result;
            size_t start = 0;
            for (size_t found = text.find(pattern); found != String_::npos; found = text.find(pattern, start)) {
                result.append(text, start, found - start);
                result += replacement;
                start = found + pattern.size();
            }
            result.append(text, start, String_::npos);
            return result;
        }

        String_ ReplaceOutsideIndices(const String_& statement, const String_& pattern, const String_& replacement) {
            const bool literal = IsLiteralReplacement(pattern, replacement);
            if (literal && statement.find(pattern) == String_::npos)
                return statement;
            std::optional<std::regex> expression;
            if (!literal)
                expression.emplace(pattern.c_str(), std::regex_constants::icase);
            const auto replace = [&](const String_& text) {
                return literal ? ReplaceLiteral(text, pattern, replacement) : String_(std::regex_replace(text, *expression, replacement));
            };
            String_ result;
            size_t start = 0;
            for (const auto& range : IndexLiteralRanges(statement)) {
                result += replace(String_(statement.substr(start, range.first - start)));
                result += statement.substr(range.first, range.second - range.first);
                start = range.second;
            }
            return result + replace(String_(statement.substr(start)));
        }

        String_ TrimVectorToken(const String_& token) {
            const auto first = token.find_first_not_of(" \t\r\n");
            if (first == String_::npos)
                return {};
            const auto last = token.find_last_not_of(" \t\r\n");
            return String_(token.substr(first, last - first + 1));
        }

        Vector_<double> ParseNumericVector(const String_& definition, size_t row) {
            const String_ text = TrimVectorToken(definition);
            REQUIRE2(text.size() >= 2 && text.front() == '[' && text.back() == ']',
                     "InvalidVectorDefinition: expected [number, ...]; row=" + String_(std::to_string(row)), ScriptError_);
            Vector_<double> values;
            if (text.size() == 2)
                return values;
            const String_ body(text.substr(1, text.size() - 2));
            size_t begin = 0;
            while (begin <= body.size()) {
                const auto comma = body.find(',', begin);
                const auto token = TrimVectorToken(String_(body.substr(begin, comma == String_::npos ? String_::npos : comma - begin)));
                REQUIRE2(!token.empty() && String::IsNumber(token),
                         "InvalidVectorDefinition: expected finite numeric entries; row=" + String_(std::to_string(row)), ScriptError_);
                const double value = String::ToDouble(token);
                REQUIRE2(std::isfinite(value), "InvalidVectorDefinition: entries must be finite; row=" + String_(std::to_string(row)), ScriptError_);
                values.push_back(value);
                if (comma == String_::npos)
                    break;
                begin = comma + 1;
            }
            return values;
        }
    } // namespace

    bool Preprocessor_::IsSchedule(const String_& desc) const {
        return desc.find(":") != String_::npos;
    }

    bool Preprocessor_::IsConstVariable(const String_& value) const {
        return String::IsNumber(value);
    }

    String_ Preprocessor_::ExpandMacros(const String_& statement,
                                        const std::map<String_, String_>& macros) const {
        String_ replaced = statement;
        for (const auto& macro : macros)
            replaced = ReplaceOutsideIndices(replaced, macro.first, macro.second);
        return replaced;
    }

    String_ Preprocessor_::ExpandSchedulePlaceholders(const String_& statement, const Date_& begin, const Date_& end) const {
        // Matching value categories avoid an extra copy per period on MSVC.
        auto result = statement.find("PeriodBegin") == String_::npos ? String_(statement)
                                                                     : ReplaceOutsideIndices(statement, "PeriodBegin", Date::ToString(begin));
        if (result.find("PeriodEnd") != String_::npos)
            return ReplaceOutsideIndices(result, "PeriodEnd", Date::ToString(end));
        return result;
    }

    PreprocessedEvents_ Preprocessor_::Process(const Vector_<std::pair<Cell_, String_>>& events) const {
        std::map<String_, String_> macros;
        PreprocessedEvents_ result;
        auto& constVariables = result.constVariables_;
        auto& processedEvents = result.events_;

        size_t row = 0;
        for (const auto& event : events) {
            ++row;
            const Cell_& cell = event.first;
            if (!Cell::IsDate(cell)) {
                // distinguish macro/const-variable definitions from schedules
                auto desc = Cell::ToString(cell);
                if (IsSchedule(desc)) {
                    const auto schedule = ExpandWithSource([&] { return ParseSchedule(Tokenize(desc)); }, row, std::nullopt);
                    String_ replaced = ExpandWithSource([&] { return ExpandMacros(event.second, macros); }, row, std::nullopt);

                    for (const auto& period : schedule) {
                        const auto startDate = std::get<0>(period);
                        const auto endDate = std::get<1>(period);
                        const auto fixDate = std::get<2>(period);
                        auto statement = ExpandWithSource([&] { return ExpandSchedulePlaceholders(replaced, startDate, endDate); }, row, fixDate);
                        AppendEvent(&result, fixDate, std::move(statement), row);
                    }
                } else {
                    REQUIRE2(desc != "FIX", String_("ReservedIdentifier: FIX is a function; rename the definition; row=" + std::to_string(row)),
                             ScriptError_);
                    REQUIRE2(desc != "EXERCISE",
                             String_("ReservedIdentifier: EXERCISE is a statement; rename the definition; row=" + std::to_string(row)),
                             ScriptError_);
                    REQUIRE2(desc != "FOR" && desc != "APPEND" && desc != "SUM" && desc != "AVERAGE",
                             "ReservedIdentifier: vector/loop keyword cannot name a definition; row=" + String_(std::to_string(row)), ScriptError_);
                    REQUIRE2(macros.find(desc) == macros.end(), "macro name has already registered", ScriptError_);
                    REQUIRE2(constVariables.find(desc) == constVariables.end(), "const macro name has already registered", ScriptError_);
                    REQUIRE2(result.numericVectors_.find(desc) == result.numericVectors_.end(), "vector name has already registered", ScriptError_);
                    REQUIRE2(processedEvents.empty(), "macros should always at the front", ScriptError_);

                    const auto definition = TrimVectorToken(event.second);
                    if (!definition.empty() && definition.front() == '[')
                        result.numericVectors_[desc] = ParseNumericVector(definition, row);
                    else if (IsConstVariable(definition))
                        constVariables[desc] = String::ToDouble(definition);
                    else
                        macros[desc] = event.second;
                }
            } else {
                auto d = Cell::ToDate(cell);
                String_ replaced = ExpandWithSource([&] { return ExpandMacros(event.second, macros); }, row, d);
                AppendEvent(&result, d, std::move(replaced), row);
            }
        }
        return result;
    }
} // namespace Dal::Script
