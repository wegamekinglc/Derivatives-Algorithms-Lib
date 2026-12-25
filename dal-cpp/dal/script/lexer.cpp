//
// Created by wegam on 2026/5/30.
//

#include <algorithm>
#include <array>
#include <string_view>

#include <dal/math/bufferallocation.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/script/detail/tokenview.hpp>
#include <dal/script/lexer.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Script {
    namespace {
        //  Explicit ASCII ranges: the replaced regex \w was ASCII-only, so bytes >= 0x80 must never lex as word chars
        bool IsWord(char c) {
            const auto byte = static_cast<unsigned char>(c);
            return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || c == '_' || c == '.';
        }
        bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

        bool IsDigit(char c) {
            const auto byte = static_cast<unsigned char>(c);
            return byte >= '0' && byte <= '9';
        }

        size_t WordEnd(const String_& str, size_t start) {
            if (!IsWord(str[start]))
                return start;
            const size_t tokenStart = start++;
            const bool numeric = IsDigit(str[tokenStart]) || str[tokenStart] == '.';
            while (start < str.size()) {
                if (IsWord(str[start])) {
                    ++start;
                    continue;
                }
                if (numeric && (str[start] == '+' || str[start] == '-') && (str[start - 1] == 'e' || str[start - 1] == 'E') &&
                    start + 1 < str.size() && IsDigit(str[start + 1])) {
                    ++start;
                    continue;
                }
                break;
            }
            return start;
        }

        void AdvanceSource(const String_& str, size_t offset, SourceLocation_* source) {
            while (source->offset_ < offset) {
                if (str[source->offset_++] == '\n') {
                    ++source->line_;
                    source->column_ = 1;
                } else
                    ++source->column_;
            }
        }

        String_ IndexContext(const String_& str, const SourceLocation_& source) {
            return "; " + source.Describe() + "; input=" + str.substr(source.offset_);
        }

        size_t IndexBodyEnd(const String_& str, size_t start, const SourceLocation_& source) {
            const auto close = str.find(']', start);
            REQUIRE2(close != String_::npos, "InvalidIndex: missing closing ']'" + IndexContext(str, source), ScriptError_);
            REQUIRE2(str.find_first_of("[\"'", start) >= close, "InvalidIndex: malformed index literal" + IndexContext(str, source), ScriptError_);
            return close + 1;
        }

        size_t IndexSuffixEnd(const String_& str, size_t start, const SourceLocation_& source) {
            if (start == str.size() || (str[start] != '@' && str[start] != '>'))
                return start;
            auto end = str.find_first_of(",)", start);
            if (end == String_::npos)
                end = str.size();
            REQUIRE2(str.find_first_of("[]\"'", start) >= end, "InvalidIndex: malformed index suffix" + IndexContext(str, source), ScriptError_);
            while (end > start && IsSpace(str[end - 1]))
                --end;
            return end;
        }

        size_t IndexLiteralEnd(const String_& str, size_t start, size_t open, const SourceLocation_& source) {
            if (open == start || open == str.size() || str[open] != '[')
                return start;
            return IndexSuffixEnd(str, IndexBodyEnd(str, open + 1, source), source);
        }

        void ApplyOrigins(const Vector_<SourceOrigin_>& origins, size_t pos, size_t* origin, SourceLocation_* source) {
            while (*origin < origins.size() && origins[*origin].offset_ <= pos) {
                source->row_ = origins[*origin].row_;
                source->eventDate_ = origins[*origin].eventDate_;
                ++*origin;
            }
        }

        //  UTF-8 sequence length by lead byte (RFC 3629): 0 returns for bytes that can
        //  never start a valid sequence (continuation bytes, C0/C1 overlong leads, F5..FF)
        size_t Utf8Length(unsigned char lead) {
            if (lead < 0x80)
                return 1;
            if (lead >= 0xC2 && lead <= 0xDF)
                return 2;
            if (lead >= 0xE0 && lead <= 0xEF)
                return 3;
            if (lead >= 0xF0 && lead <= 0xF4)
                return 4;
            return 0;
        }

        //  The second byte carries code-point boundaries that plain 80..BF checks miss
        bool SecondByteInRange(unsigned char lead, unsigned char second) {
            unsigned char lowest = 0x80;
            unsigned char highest = 0xBF;
            if (lead == 0xE0)
                lowest = 0xA0; //  reject overlong 3-byte sequences
            else if (lead == 0xED)
                highest = 0x9F; //  reject UTF-16 surrogates
            else if (lead == 0xF0)
                lowest = 0x90; //  reject overlong 4-byte sequences
            else if (lead == 0xF4)
                highest = 0x8F; //  reject code points above U+10FFFF
            return second >= lowest && second <= highest;
        }

        bool HasContinuationBytes(const String_& str, size_t start, size_t end) {
            for (size_t i = start; i < end; ++i) {
                const auto byte = static_cast<unsigned char>(str[i]);
                if (byte < 0x80 || byte > 0xBF)
                    return false;
            }
            return true;
        }

        bool IsValidUtf8Sequence(const String_& str, size_t pos, size_t length) {
            if (pos + length > str.size())
                return false;
            const auto lead = static_cast<unsigned char>(str[pos]);
            return SecondByteInRange(lead, static_cast<unsigned char>(str[pos + 1])) && HasContinuationBytes(str, pos + 2, pos + length);
        }

        //  Messages must stay valid UTF-8 so binding layers can decode what(): quote a
        //  complete sequence when RFC 3629 accepts it, escape the lead byte as \xNN otherwise
        String_ QuotedCharacter(const String_& str, size_t pos) {
            const auto lead = static_cast<unsigned char>(str[pos]);
            const size_t length = Utf8Length(lead);
            if (length == 1)
                return String_(1, str[pos]);
            if (length != 0 && IsValidUtf8Sequence(str, pos, length))
                return str.substr(pos, length);
            static const char* hexDigits = "0123456789ABCDEF";
            return String_("\\x") + hexDigits[lead >> 4] + hexDigits[lead & 0x0F];
        }

        size_t OperatorEnd(const String_& str, size_t pos, const SourceLocation_& source) {
            static constexpr auto OPERATORS = [] {
                std::array<bool, 256> table{};
                for (const char op : std::string_view("/-,;:()+*^<>="))
                    table[static_cast<unsigned char>(op)] = true;
                return table;
            }();
            const char c = str[pos];
            const size_t end = pos + 1;
            if ((c == '!' || c == '<' || c == '>') && end < str.size() && str[end] == '=')
                return end + 1;
            REQUIRE2(OPERATORS[static_cast<unsigned char>(c)],
                     "InvalidScript: unexpected character '" + QuotedCharacter(str, pos) + "'; " + source.Describe(), ScriptError_);
            return end;
        }
    } // namespace

    String_ SourceLocation_::Describe() const {
        String_ result("line=" + std::to_string(line_) + ", column=" + std::to_string(column_) + ", offset=" + std::to_string(offset_));
        if (row_)
            result += String_(", row=" + std::to_string(row_));
        if (eventDate_)
            result += ", event=" + Date::ToString(*eventDate_);
        return result;
    }

    Vector_<std::pair<size_t, size_t>> IndexLiteralRanges(const String_& str) {
        if (str.find('[') == String_::npos)
            return {};
        Vector_<std::pair<size_t, size_t>> result;
        SourceLocation_ source;
        for (size_t pos = 0; pos < str.size();) {
            AdvanceSource(str, pos, &source);
            const auto wordEnd = WordEnd(str, pos);
            const auto end = IndexLiteralEnd(str, pos, wordEnd, source);
            if (end != pos) {
                result.emplace_back(pos, end);
                pos = end;
            } else if (wordEnd != pos)
                pos = wordEnd;
            else
                ++pos;
        }
        return result;
    }

    Vector_<Token_> Lex(const String_& str, const Vector_<SourceOrigin_>& origins) { return Lex(str, origins, nullptr); }

    namespace {
        constexpr size_t INITIAL_TOKENS = 16;
        constexpr size_t INITIAL_VIEWS = 32;

        template <size_t Sample_, class T_> void ReserveDenseTokens(Vector_<T_>* result, size_t bytes, size_t offset) {
            if (result->size() != Sample_ || Dal::Detail::CurrentBufferBudget())
                return;
            // Estimate density once, with a bounded projection for long input.
            constexpr size_t PROJECTION_BYTES = 2048;
            const size_t estimate = std::min(bytes, PROJECTION_BYTES) * Sample_ / offset;
            // Round up so a short estimate cannot trigger two consecutive reallocations.
            size_t capacity = 2 * Sample_;
            while (capacity < estimate)
                capacity *= 2;
            result->reserve(capacity);
        }

        template <class Emit_> void Scan(const String_& str, const Vector_<SourceOrigin_>& origins, SourceLocation_* failureSource, Emit_ emit) {
            SourceLocation_ source;
            size_t origin = 0;
            for (size_t pos = 0; pos < str.size();) {
                if (IsSpace(str[pos])) {
                    ++pos;
                    continue;
                }
                AdvanceSource(str, pos, &source);
                ApplyOrigins(origins, pos, &origin, &source);
                if (failureSource)
                    *failureSource = source;
                const auto wordEnd = WordEnd(str, pos);
                const auto literalEnd = IndexLiteralEnd(str, pos, wordEnd, source);
                if (literalEnd != pos) {
                    emit(source, str.data() + pos, literalEnd - pos, true);
                    pos = literalEnd;
                    continue;
                }
                const auto end = wordEnd != pos ? wordEnd : OperatorEnd(str, pos, source);
                emit(source, str.data() + pos, end - pos, false);
                // Only whitespace and index literals can contain newlines.
                source.column_ += end - pos;
                source.offset_ = end;
                pos = end;
            }
        }
    } // namespace

    Vector_<Token_> Lex(const String_& str, const Vector_<SourceOrigin_>& origins, SourceLocation_* failureSource) {
        Vector_<Token_> result;
        result.reserve(std::min(str.size(), INITIAL_TOKENS));
        Scan(str, origins, failureSource, [&](const SourceLocation_& source, const char* data, size_t size, bool index) {
            ReserveDenseTokens<INITIAL_TOKENS>(&result, str.size(), source.offset_);
            result.emplace_back();
            auto& token = result.back();
            token.source_ = source;
            auto& text = index ? token.value_.emplace<IndexLiteral_>().raw_ : std::get<String_>(token.value_);
            text.assign(data, size);
        });
        return result;
    }

    Vector_<Detail::TokenView_> Detail::LexViews(const String_& event, const Vector_<SourceOrigin_>& origins, SourceLocation_* failure) {
        Vector_<TokenView_> result;
        // A single dated payment often needs more than 16 views. Preserve the caller's scoped capacity behavior.
        const size_t initial = Dal::Detail::CurrentBufferBudget() ? INITIAL_TOKENS : INITIAL_VIEWS;
        result.reserve(std::min(event.size(), initial));
        Scan(event, origins, failure, [&](const SourceLocation_& source, const char* data, size_t length, bool index) {
            ReserveDenseTokens<INITIAL_VIEWS>(&result, event.size(), source.offset_);
            result.push_back({source, {data, length}, index});
        });
        return result;
    }

    Vector_<String_> Tokenize(const String_& str) {
        Vector_<String_> result;
        result.reserve(std::min<size_t>(str.size(), 16));
        Scan(str, {}, nullptr, [&](const SourceLocation_&, const char* data, size_t length, bool) { result.emplace_back(data, data + length); });
        return result;
    }
} // namespace Dal::Script
