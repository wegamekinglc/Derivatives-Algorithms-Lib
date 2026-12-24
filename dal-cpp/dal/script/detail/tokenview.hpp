#pragma once

#include <string_view>

#include <dal/script/lexer.hpp>

namespace Dal::Script::Detail {
    using ScriptText_ = std::basic_string_view<char, ci_traits>;

    struct TokenView_ {
        SourceLocation_ source_;
        ScriptText_ text_;
        bool index_;

        [[nodiscard]] ScriptText_ Text() const { return text_; }
        [[nodiscard]] String_ Copy() const { return String_(text_.begin(), text_.end()); }
    };

    // Views borrow the event. Public Lex returns independently owned strings.
    Vector_<TokenView_> LexViews(const String_& event, const Vector_<SourceOrigin_>& origins, SourceLocation_* failure);
} // namespace Dal::Script::Detail
