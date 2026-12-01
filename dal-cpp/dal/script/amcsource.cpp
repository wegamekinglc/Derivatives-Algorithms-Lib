#include <algorithm>
#include <map>
#include <sstream>
#include <string_view>
#include <tuple>

#include <dal/platform/platform.hpp>
#include <dal/script/amcsource.hpp>
#include <dal/script/amcswap.hpp>
#include <dal/script/event.hpp>
#include <dal/script/parser.hpp>
#include <dal/script/preprocessor.hpp>
#include <dal/script/visitor/debugger.hpp>

namespace Dal::Script {
    namespace {
        constexpr char WHITESPACE[] = " \t\r\n\f\v";
        constexpr char STREAM_KEYWORD[] = "STREAM";
        const String_ INTERNAL_PREFIX = "AMC_INTERNAL_";

        String_ Row(size_t row) { return "; row=" + String_(std::to_string(row)); }

        String_ Trim(const String_& text) {
            const auto first = text.find_first_not_of(WHITESPACE);
            return first == String_::npos ? String_() : text.substr(first, text.find_last_not_of(WHITESPACE) - first + 1);
        }

        size_t StreamNameOffset(const String_& label) {
            const auto start = label.find_first_not_of(WHITESPACE);
            constexpr size_t keywordSize = sizeof(STREAM_KEYWORD) - 1;
            if (start == String_::npos || label.size() - start <= keywordSize || label.compare(start, keywordSize, STREAM_KEYWORD) != 0)
                return String_::npos;
            const auto end = start + keywordSize;
            if (std::string_view(WHITESPACE).find(label[end]) == std::string_view::npos)
                return String_::npos;
            return label.find_first_not_of(WHITESPACE, end);
        }

        bool IsInternal(const String_& name) { return name.compare(0, INTERNAL_PREFIX.size(), INTERNAL_PREFIX) == 0; }

        bool IsName(const String_& name) {
            static const String_ letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
            static const String_ identifier = letters + "0123456789_.";
            return !name.empty() && letters.find(name.front()) != String_::npos && name.find_first_not_of(identifier) == String_::npos;
        }

        struct AmcPreprocessor_ : Preprocessor_ {
            using Preprocessor_::ExpandMacros;
        };

        struct AmcDefinitions_ {
            std::map<String_, size_t> streamIds_, definitionRows_;
            std::map<String_, String_> macros_;
            std::map<String_, double> constants_;
            std::map<String_, Vector_<double>> vectors_;
            Vector_<std::optional<AmcSwapTemplate_>> swapTemplates_;
        };

        void AppendRow(AmcSource_* result, const Cell_& key, const String_& text, std::optional<size_t> coupon = {}) {
            result->dates_.push_back(key);
            result->events_.push_back(text);
            result->rowCoupons_.push_back(coupon);
        }

        void AddStream(AmcSource_* result, AmcDefinitions_* definitions, const String_& name, const String_& value, size_t row) {
            REQUIRE2(IsName(name) && !IsInternal(name), "InvalidAmcStream: expected a stream identifier" + Row(row), ScriptError_);
            REQUIRE2(definitions->streamIds_.emplace(name, result->streams_.size()).second, "DuplicateAmcStream: stream=" + name + Row(row),
                     ScriptError_);
            auto swap = ParseAmcSwapTemplate(value, row);
            if (swap) {
                result->streams_.push_back({name, swap->currency_, row});
                definitions->swapTemplates_.push_back(std::move(swap));
                return;
            }
            const auto currency = Trim(value);
            try {
                result->streams_.push_back({name, Ccy_(currency), row});
                definitions->swapTemplates_.push_back(std::nullopt);
            } catch (const Exception_& error) {
                THROW2("InvalidAmcCurrency: currency=" + currency + Row(row) + "; " + String_(error.what()), ScriptError_);
            }
        }

        void AddDefinition(AmcSource_* result, AmcDefinitions_* definitions, const Cell_& key, const String_& text, size_t row) {
            const auto& label = std::get<String_>(key.val_);
            REQUIRE2(!label.empty() && !IsInternal(Trim(label)) && label.find(':') == String_::npos,
                     "InvalidAmcDefinition: expected a definition or a dated cashflow; expand schedules into dated rows" + Row(row), ScriptError_);
            REQUIRE2(definitions->definitionRows_.emplace(label, row).second, "DuplicateAmcDefinition: definition=" + label + Row(row), ScriptError_);
            try {
                auto definition = AmcPreprocessor_().Process({{key, text}});
                if (definition.constVariables_.empty() && definition.numericVectors_.empty()) {
                    definitions->macros_.emplace(label, text);
                    return;
                }
                definitions->constants_.merge(definition.constVariables_);
                definitions->vectors_.merge(definition.numericVectors_);
                AppendRow(result, key, text);
            } catch (const Exception_& error) {
                THROW2("InvalidAmcDefinition: " + String_(error.what()) + Row(row), ScriptError_);
            }
        }

        AmcDefinitions_ ReadDefinitions(const ScriptProductData_& data, AmcSource_* result) {
            AmcDefinitions_ definitions;
            bool seenDate = false;
            for (size_t index = 0; index < data.Dates().size(); ++index) {
                const auto& key = data.Dates()[index];
                const auto& text = data.EventTexts()[index];
                const auto row = index + 1;
                if (Cell::IsDate(key)) {
                    REQUIRE2(Cell::ToDate(key).IsValid(), "InvalidAmcDate: expected a valid event date" + Row(row), ScriptError_);
                    seenDate = true;
                    continue;
                }
                REQUIRE2(Cell::IsString(key), "InvalidAmcRow: expected a date or a text definition" + Row(row), ScriptError_);
                const auto& label = std::get<String_>(key.val_);
                const auto streamName = StreamNameOffset(label);
                if (streamName != String_::npos)
                    AddStream(result, &definitions, Trim(label.substr(streamName)), text, row);
                else {
                    REQUIRE2(!seenDate, "InvalidAmcDefinition: constants and macros must precede dated rows" + Row(row), ScriptError_);
                    AddDefinition(result, &definitions, key, text, row);
                }
            }
            for (const auto& stream : result->streams_)
                REQUIRE2(definitions.definitionRows_.count(stream.name_) == 0,
                         "InvalidAmcStream: stream name conflicts with a definition; stream=" + stream.name_ + Row(stream.sourceRow_), ScriptError_);
            return definitions;
        }

        size_t StreamId(const AmcDefinitions_& definitions, const String_& name, size_t row) {
            const auto stream = definitions.streamIds_.find(name);
            REQUIRE2(stream != definitions.streamIds_.end(), "UnknownAmcStream: stream=" + name + Row(row), ScriptError_);
            return stream->second;
        }

        void CollectFixings(const Node_& node, AmcCoupon_* coupon) {
            if (const auto* variable = dynamic_cast<const NodeVar_*>(&node))
                THROW2("InvalidAmcCoupon: expected a constant or a market expression; unknown scalar=" + variable->name_ + Row(coupon->sourceRow_),
                       ScriptError_);
            REQUIRE2(!dynamic_cast<const NodeSpot_*>(&node), "InvalidAmcCoupon: use FIX to name the observation" + Row(coupon->sourceRow_),
                     ScriptError_);
            if (const auto* fix = dynamic_cast<const NodeFix_*>(&node)) {
                const auto date = fix->fixingDate_.value_or(coupon->amountDate_);
                REQUIRE2(date <= coupon->amountDate_, "LookAheadObservation: fixing date exceeds coupon amount date" + Row(coupon->sourceRow_),
                         ScriptError_);
                coupon->fixings_.push_back({fix->literal_.raw_, date});
            }
            for (const auto& argument : node.arguments_)
                CollectFixings(*argument, coupon);
        }

        void AddCoupon(AmcSource_* result,
                       Parser_* parser,
                       const AmcDefinitions_& definitions,
                       const Date_& date,
                       const String_& text,
                       const Vector_<Token_>& tokens,
                       size_t row,
                       bool generated = false) {
            REQUIRE2(tokens.size() > 2 && tokens[1].Text() == "PAYS",
                     "InvalidAmcEvent: expected stream PAYS amount [ON date] or EXERCISE INTO stream" + Row(row), ScriptError_);
            const auto stream = StreamId(definitions, tokens[0].Text(), row);
            REQUIRE2(generated || !definitions.swapTemplates_[stream], "InvalidAmcCoupon: SWAP template supplies the stream's coupon rows" + Row(row),
                     ScriptError_);
            const auto amountOffset = tokens[2].source_.offset_;
            const auto on = std::find_if(tokens.begin() + 2, tokens.end(), [](const Token_& token) { return token.Text() == "ON"; });
            const auto onOffset = on == tokens.end() ? text.size() : on->source_.offset_;
            const auto expression =
                Trim(AmcPreprocessor_().ExpandMacros(Trim(text.substr(amountOffset, onOffset - amountOffset)), definitions.macros_));
            REQUIRE2(!expression.empty(), "InvalidAmcCoupon: expected a coupon amount expression" + Row(row), ScriptError_);

            const auto& receiver = result->streams_[stream].name_;
            const auto parsed = parser->Parse(receiver + " PAYS " + expression + " " + text.substr(onOffset), {{0, row, date}});
            const auto* pays = parsed.size() == 1 ? dynamic_cast<const NodePays_*>(parsed.front().get()) : nullptr;
            REQUIRE2(pays, "InvalidAmcCoupon: expected one PAYS statement per row" + Row(row), ScriptError_);
            const auto payment = pays->paymentDate_.value_or(date);
            REQUIRE2(payment >= date, "InvalidAmcPaymentDate: payment date must be on or after the amount date" + Row(row), ScriptError_);
            const auto couponIndex = result->coupons_.size();
            const String_ variable = INTERNAL_PREFIX + "AMOUNT_" + String_(std::to_string(couponIndex + 1));

            AmcCoupon_ coupon{stream, date, payment, variable, row, false, {}, expression};
            CollectFixings(*pays->arguments_[1], &coupon);
            coupon.containsFixing_ = !coupon.fixings_.empty();
            result->coupons_.push_back(std::move(coupon));
            AppendRow(result, Cell_(date), variable + " = " + expression, couponIndex);
            AppendRow(result, Cell_(payment), receiver + " PAYS " + variable, couponIndex);
        }

        void AddSwapCoupons(AmcSource_* result, Parser_* parser, const AmcDefinitions_& definitions) {
            for (size_t i = 0; i < result->streams_.size(); ++i)
                if (const auto& swap = definitions.swapTemplates_[i])
                    for (const auto& [date, text] : AmcSwapCouponRows(result->streams_[i].name_, *swap))
                        AddCoupon(result, parser, definitions, date, text, Lex(text, {{0, swap->sourceRow_, date}}), swap->sourceRow_, true);
        }

        void AddExercise(AmcSource_* result, const AmcDefinitions_& definitions, const Date_& date, const Vector_<Token_>& tokens, size_t row) {
            REQUIRE2(tokens.size() == 3 && tokens[1].Text() == "INTO", "InvalidAmcExercise: expected EXERCISE INTO stream" + Row(row), ScriptError_);
            result->exercises_.push_back({date, StreamId(definitions, tokens[2].Text(), row), row});
            AppendRow(result, Cell_(date), INTERNAL_PREFIX + "EVENT = 0");
        }

        void AddPvQuery(AmcSource_* result, const AmcDefinitions_& definitions, const Date_& date, const Vector_<Token_>& tokens, size_t row) {
            REQUIRE2(tokens.size() == 4 && tokens[3].Text() == ")", "InvalidAmcPv: expected PV(stream)" + Row(row), ScriptError_);
            result->pvs_.push_back({date, StreamId(definitions, tokens[2].Text(), row), row, result->dates_.size()});
            AppendRow(result, Cell_(date), INTERNAL_PREFIX + "EVENT = 0");
        }

        void
        AddDatedRow(AmcSource_* result, Parser_* parser, const AmcDefinitions_& definitions, const Date_& date, const String_& text, size_t row) {
            const auto tokens = Lex(text, {{0, row, date}});
            const auto keyword = tokens.empty() ? String_() : tokens.front().Text();
            if (keyword == "EXERCISE")
                AddExercise(result, definitions, date, tokens, row);
            else if (keyword == "PV" && tokens.size() > 1 && tokens[1].Text() == "(")
                AddPvQuery(result, definitions, date, tokens, row);
            else
                AddCoupon(result, parser, definitions, date, text, tokens, row);
        }

        void ReadDatedRows(const ScriptProductData_& data, AmcSource_* result, Parser_* parser, const AmcDefinitions_& definitions) {
            for (size_t i = 0; i < data.Dates().size(); ++i)
                if (Cell::IsDate(data.Dates()[i]))
                    AddDatedRow(result, parser, definitions, Cell::ToDate(data.Dates()[i]), data.EventTexts()[i], i + 1);
        }

        void ValidateBranches(AmcSource_* result) {
            REQUIRE2(!result->exercises_.empty(), "MissingAmcExercise: expected at least one dated EXERCISE INTO row", ScriptError_);
            std::sort(result->exercises_.begin(), result->exercises_.end(), [](const auto& left, const auto& right) {
                return std::tie(left.date_, left.sourceRow_) < std::tie(right.date_, right.sourceRow_);
            });
            std::sort(result->pvs_.begin(), result->pvs_.end(), [](const auto& left, const auto& right) {
                return std::tie(left.date_, left.stream_, left.sourceRow_) < std::tie(right.date_, right.stream_, right.sourceRow_);
            });
            const auto duplicatePv = std::adjacent_find(result->pvs_.begin(), result->pvs_.end(), [](const auto& left, const auto& right) {
                return left.date_ == right.date_ && left.stream_ == right.stream_;
            });
            REQUIRE2(duplicatePv == result->pvs_.end(), "DuplicateAmcPv: expected one PV query per date and stream" + Row(duplicatePv->sourceRow_),
                     ScriptError_);
            Vector_<std::optional<AmcExercise_>> lastExercise(result->streams_.size());
            Vector_<bool> hasCoupon(result->streams_.size(), false);
            for (size_t i = 0; i < result->exercises_.size(); ++i) {
                const auto& exercise = result->exercises_[i];
                REQUIRE2(i == 0 || exercise.date_ != result->exercises_[i - 1].date_,
                         "DuplicateAmcExercise: expected one exercise per date" + Row(exercise.sourceRow_), ScriptError_);
                lastExercise[exercise.stream_] = exercise;
            }
            for (const auto& coupon : result->coupons_) {
                const auto& exercise = lastExercise[coupon.stream_];
                REQUIRE2(exercise && coupon.paymentDate_ > exercise->date_,
                         "InvalidAmcPaymentDate: expected payment after the final exercise for the stream" + Row(coupon.sourceRow_), ScriptError_);
                hasCoupon[coupon.stream_] = true;
            }
            for (size_t stream = 0; stream < result->streams_.size(); ++stream)
                REQUIRE2(lastExercise[stream] && hasCoupon[stream],
                         "EmptyAmcStream: expected payments and an exercise; stream=" + result->streams_[stream].name_ +
                             Row(result->streams_[stream].sourceRow_),
                         ScriptError_);
        }

        template <class R_, class W_> void WriteArray(std::ostream& out, const char* name, const R_& rows, const W_& write) {
            out << ",\"" << name << "\":[";
            bool first = true;
            for (const auto& row : rows) {
                if (!first)
                    out << ',';
                write(row);
                first = false;
            }
            out << ']';
        }

        void WriteStream(std::ostream& out, const AmcStream_& stream) {
            out << "{\"name\":";
            JsonWriteString(stream.name_, out);
            out << ",\"currency\":";
            JsonWriteString(String_(stream.currency_.String()), out);
            out << ",\"source_row\":" << stream.sourceRow_ << '}';
        }

        void WriteFixing(std::ostream& out, const AmcFixing_& fixing) {
            out << "{\"index\":";
            JsonWriteString(fixing.index_, out);
            out << ",\"date\":";
            JsonWriteString(Date::ToString(fixing.date_), out);
            out << '}';
        }

        void WriteCoupon(std::ostream& out, const AmcSource_& source, const AmcCoupon_& coupon) {
            out << "{\"stream\":";
            JsonWriteString(source.streams_[coupon.stream_].name_, out);
            out << ",\"amount_date\":";
            JsonWriteString(Date::ToString(coupon.amountDate_), out);
            out << ",\"payment_date\":";
            JsonWriteString(Date::ToString(coupon.paymentDate_), out);
            out << ",\"amount_expression\":";
            JsonWriteString(coupon.amountExpression_, out);
            out << ",\"source_row\":" << coupon.sourceRow_;
            WriteArray(out, "fixings", coupon.fixings_, [&](const auto& fixing) { WriteFixing(out, fixing); });
            out << '}';
        }

        template <class R_> void WriteStreamDate(std::ostream& out, const AmcSource_& source, const R_& row) {
            out << "{\"stream\":";
            JsonWriteString(source.streams_[row.stream_].name_, out);
            out << ",\"date\":";
            JsonWriteString(Date::ToString(row.date_), out);
            out << ",\"source_row\":" << row.sourceRow_ << '}';
        }
    } // namespace

    bool HasAmcSource(const Vector_<Cell_>& dates) {
        return std::any_of(dates.begin(), dates.end(), [](const Cell_& key) {
            const auto* label = std::get_if<String_>(&key.val_);
            return label && StreamNameOffset(*label) != String_::npos;
        });
    }

    std::optional<AmcSource_> ParseAmcSource(const ScriptProductData_& data) {
        if (!data.HasAmcSource())
            return {};
        AmcSource_ result;
        const auto definitions = ReadDefinitions(data, &result);
        Parser_ parser(definitions.constants_, definitions.vectors_);
        AddSwapCoupons(&result, &parser, definitions);
        ReadDatedRows(data, &result, &parser, definitions);
        ValidateBranches(&result);
        return result;
    }

    String_ DescribeAmcSource(const AmcSource_& source, const String_& name) {
        std::ostringstream out;
        out << "{\"schema\":\"dal.script-amc-product/1\",\"name\":";
        JsonWriteString(name, out);
        WriteArray(out, "streams", source.streams_, [&](const auto& stream) { WriteStream(out, stream); });
        WriteArray(out, "coupons", source.coupons_, [&](const auto& coupon) { WriteCoupon(out, source, coupon); });
        const auto writeStreamDate = [&](const auto& row) { WriteStreamDate(out, source, row); };
        WriteArray(out, "exercises", source.exercises_, writeStreamDate);
        WriteArray(out, "pv_queries", source.pvs_, writeStreamDate);
        out << '}';
        return String_(out.str());
    }
} // namespace Dal::Script
