#include <charconv>
#include <cmath>
#include <limits>

#include <dal-public/src/valuationsnapshot.hpp>
#include <dal/storage/canonicaljson_internal.hpp>
#include <dal/storage/json.hpp>
#include <dal/time/dateutils.hpp>

namespace Dal {
    namespace {
        using CanonicalJson::Json_;
        using Kind_ = Json_::Kind_::Value_;
        using Values_ = std::map<String_, double>;

        void Transfer(Json_& node, bool read, String_& value) {
            if (!read)
                node = Json_::String(value);
            else {
                REQUIRE(node.kind_ == Kind_::STRING, "Expected a snapshot string");
                value = String_(node.string_);
            }
        }

        void Transfer(Json_& node, bool read, bool& value) {
            if (!read)
                node = Json_::Boolean(value);
            else {
                REQUIRE(node.kind_ == Kind_::BOOLEAN, "Expected a snapshot flag");
                value = node.boolean_;
            }
        }

        void Transfer(Json_& node, bool read, double& value) {
            if (!read)
                node = Json_::Number(value);
            else {
                REQUIRE(node.kind_ == Kind_::NUMBER && std::isfinite(node.number_), "Expected a finite snapshot value");
                value = node.number_;
            }
        }

        void Transfer(Json_& node, bool read, int& value) {
            double number = value;
            Transfer(node, read, number);
            REQUIRE(number == std::trunc(number) && number >= std::numeric_limits<int>::min() && number <= std::numeric_limits<int>::max(),
                    "Expected a snapshot integer");
            value = static_cast<int>(number);
        }

        void Transfer(Json_& node, bool read, size_t& value) {
            String_ text(std::to_string(value));
            Transfer(node, read, text);
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, value);
            REQUIRE(parsed.ec == std::errc() && parsed.ptr == end, "Invalid snapshot memory or work budget");
        }

        void Transfer(Json_& node, bool read, Date_& value) {
            String_ date = read ? String_() : Date::ToString(value);
            Transfer(node, read, date);
            if (read)
                value = Date::FromString(date);
        }

        template <class T_> void Transfer(Json_& node, bool read, std::optional<T_>& value) {
            if (read) {
                value.reset();
                if (node.kind_ != Kind_::NIL)
                    value.emplace();
            }
            if (value)
                Transfer(node, read, *value);
        }

        template <class T_> void Transfer(Json_& node, bool read, Vector_<T_>& values) {
            if (read) {
                REQUIRE(node.kind_ == Kind_::ARRAY, "Expected a snapshot array");
                values = Vector_<T_>(node.array_.size());
            } else {
                node = Json_::Array();
                node.array_.resize(values.size());
            }
            for (size_t i = 0; i < values.size(); ++i)
                Transfer(node.array_[i], read, values[i]);
        }

        class Fields_ {
            Json_ data_ = Json_::Object();
            bool read_ = false;
            size_t count_ = 0;

        public:
            Fields_() = default;
            explicit Fields_(Json_ data) : data_(std::move(data)), read_(true) {}

            template <class T_> void Field(const char* name, T_& value) {
                REQUIRE(!read_ || data_.object_.count(name), "Missing valuation field " + String_(name));
                Transfer(data_.object_[name], read_, value);
                ++count_;
            }

            void OptionalFlag(const char* name, bool& value) {
                if (read_ ? data_.object_.count(name) != 0 : value)
                    Field(name, value);
            }

            void Check() const { REQUIRE(data_.object_.size() == count_, "Unexpected valuation snapshot fields"); }

            ValuationSnapshot_ Finish(Values_ values) const {
                Check();
                const auto archive = CanonicalJson::Jcs(data_);
                REQUIRE(archive.size() <= JSONReadOptions_::DEFAULT_MAX_INPUT_BYTES, "Valuation snapshot exceeds the archive limit");
                return {String_(archive), CanonicalJson::FingerprintCanonical(archive), std::move(values)};
            }
        };

        void Simulation(Fields_& fields, MonteCarloSettings_& s) {
            fields.Field("generator", s.rsg_);
            fields.Field("bridge", s.useBb_);
            fields.Field("aad", s.enableAad_);
            fields.Field("smoothing", s.smooth_);
            fields.OptionalFlag("autoSmoothing", s.autoSmoothing_);
            fields.OptionalFlag("adaptiveJit", s.adaptiveJit_);
            fields.OptionalFlag("jitCheckpoint", s.jitCheckpoint_);
            fields.OptionalFlag("fullHessian", s.fullHessian_);
            fields.Field("compiled", s.compiled_);
            fields.Field("basisDegree", s.lsmcBasisDegree_);
            fields.Field("trainingPaths", s.lsmcTrainingPaths_);
            fields.Field("validationPaths", s.lsmcValidationPaths_);
            fields.Field("replicates", s.lsmcRqmcReplicates_);
            fields.Field("trainingSeed", s.lsmcTrainingSeed_);
            fields.Field("pricingSeed", s.lsmcPricingSeed_);
            fields.Field("policyRisk", s.lsmcPolicyRiskMode_);
            fields.Field("policyBump", s.lsmcPolicyBumpRelative_);
            fields.Field("precision", s.normalPrecision_);
            fields.Field("checkpoint", s.lsmcCheckpointBlockEvents_);
            fields.Field("trainingMemory", s.lsmcTrainingMemoryMb_);
            fields.Field("passiveConstants", s.usePassiveConstants_);
            fields.Field("secondOrder", s.secondOrderInputs_);
            fields.Field("recordingBudget", s.lsmcSecondOrderRecordingCapacityBudgetBytes_);
        }

        struct ScriptState_ {
            String_ product_, todayPolicy_, stream_;
            std::optional<Date_> history_;
            Vector_<String_> indices_;
            Vector_<Date_> dates_;
            Vector_<> fractions_, values_;
            MonteCarloSettings_ simulation_;

            void TransferFields(Fields_& fields) {
                fields.Field("product", product_);
                fields.Field("todayPolicy", todayPolicy_);
                fields.Field("historyThrough", history_);
                fields.Field("exercisedStream", stream_);
                fields.Field("indices", indices_);
                fields.Field("dates", dates_);
                fields.Field("fractions", fractions_);
                fields.Field("fixings", values_);
                Simulation(fields, simulation_);
            }

            ScriptValuationSettings_ Valuation(const Date_& date) const {
                const auto count = indices_.size();
                REQUIRE(count == dates_.size() && count == fractions_.size() && count == values_.size(), "Mismatched historical fixing arrays");
                MarketFixingSnapshot_::values_t history;
                for (size_t i = 0; i < count; ++i) {
                    const DateTime_ time(dates_[i], fractions_[i]);
                    const auto entry = history[indices_[i]].emplace(time, values_[i]);
                    REQUIRE(entry.second || entry.first->second == values_[i], "Conflicting historical observations");
                }
                ScriptValuationSettings_ settings;
                settings.evaluationDate_ = date;
                settings.fixings_.reset(new MarketFixingSnapshot_(history));
                settings.todayFixingPolicy_ = TodayFixingPolicy_(todayPolicy_);
                settings.amcExerciseHistoryThrough_ = history_;
                settings.amcExercisedStream_ = stream_;
                return settings;
            }
        };

        void Equity(Fields_& fields, PricingRequest_& request) {
            auto& contract = std::get<EquityVanilla_>(request.contract_);
            String_ type = contract.type_.String() ? contract.type_.String() : "";
            fields.Field("type", type);
            contract.type_ = OptionType_(type);
            fields.Field("strike", contract.strike_);
            fields.Field("dates", contract.exerciseDates_);
            fields.Field("method", request.method_);
            fields.Field("order", request.riskOrder_);
            auto& pde = request.pde_;
            fields.Field("grid", pde.gridPoints_);
            fields.Field("upper", pde.upper_);
            fields.Field("steps", pde.ordinarySteps_);
            fields.Field("theta", pde.theta_);
            fields.Field("rannacher", pde.rannacherIntervals_);
            fields.Field("penalty", pde.penaltyFactor_);
            fields.Field("absoluteTolerance", pde.absoluteTolerance_);
            fields.Field("relativeTolerance", pde.relativeTolerance_);
            fields.Field("backwardError", pde.linearBackwardErrorLimit_);
            fields.Field("maxIterations", pde.maxIterationsPerStep_);
            fields.Field("maxSteps", pde.maxActualSteps_);
            fields.Field("work", pde.maxWorkUnits_);
            fields.Field("payload", pde.numericPayloadBudgetBytes_);
            fields.Field("workspace", pde.workspaceBudgetBytes_);
        }

        struct Header_ {
            String_ schema_, engine_, model_;
            Date_ date_;
            int paths_ = 0;

            void TransferFields(Fields_& fields) {
                fields.Field("schema", schema_);
                fields.Field("engine", engine_);
                fields.Field("model", model_);
                fields.Field("valuationDate", date_);
                fields.Field("paths", paths_);
            }
        };

        template <class T_> Handle_<T_> Restore(const String_& archive) {
            const auto data = handle_cast<T_>(JSON::ReadString(archive.data(), archive.size(), {}));
            REQUIRE(data, "Wrong valuation snapshot object type");
            return data;
        }

        Values_ EquityValues(MethodValue_ value) {
            value.risks_["PV"] = value.price_;
            return std::move(value.risks_);
        }
    } // namespace

    ValuationSnapshot_ CaptureScriptValuation(const Handle_<ScriptProductData_>& product,
                                              const Handle_<ModelData_>& model,
                                              int paths,
                                              const ScriptValuationSettings_& valuation,
                                              const MonteCarloSettings_& simulation) {
        const auto contract = product;
        const auto result = ValueByMonteCarloWithRisk(contract, model, paths, {}, valuation, simulation);
        const auto& source = result.Provenance();
        REQUIRE(source.execution_ && source.evaluationDate_, "No replayable script execution");
        const auto& exec = *source.execution_;
        Fields_ fields;
        Header_ header{"dal.script/1", source.method_, exec.modelSnapshotJson_, *source.evaluationDate_, paths};
        header.TransferFields(fields);
        ScriptState_ state;
        state.product_ = JSON::WriteString(*contract);
        state.simulation_ = exec.simulation_;
        state.todayPolicy_ = exec.todayFixingPolicy_;
        state.history_ = exec.amcExerciseHistoryThrough_;
        state.stream_ = exec.amcExercisedStream_;
        for (const auto& observation : exec.observations_) {
            if (!observation.historical_)
                continue;
            REQUIRE(observation.value_, "Missing historical observation in valuation snapshot");
            state.indices_.push_back(observation.index_);
            state.dates_.push_back(observation.fixingTime_.Date());
            state.fractions_.push_back(observation.fixingTime_.Frac());
            state.values_.push_back(*observation.value_);
        }
        state.TransferFields(fields);
        return fields.Finish(result.LegacyValues());
    }

    ValuationSnapshot_ CaptureEquityValuation(const PricingRequest_& request) {
        REQUIRE(std::holds_alternative<EquityVanilla_>(request.contract_), "Use script capture for physical exercise");
        const auto result = ValueByPricingMethod(request);
        Fields_ fields;
        Header_ header{"dal.equity/1", result.engine_, JSON::WriteString(*request.model_), request.evaluationDate_, request.paths_};
        header.TransferFields(fields);
        auto selected = request;
        selected.method_ = result.method_;
        Equity(fields, selected);
        return fields.Finish(EquityValues(result));
    }

    Values_ ReplayValuation(const String_& archive, const String_& fingerprint) {
        REQUIRE(archive.size() <= JSONReadOptions_::DEFAULT_MAX_INPUT_BYTES, "Valuation snapshot exceeds the archive limit");
        REQUIRE(CanonicalJson::FingerprintCanonical(std::string(archive.data(), archive.size())) == fingerprint, "Valuation fingerprint mismatch");
        rapidjson::Document document;
        document.Parse<rapidjson::kParseFullPrecisionFlag | rapidjson::kParseValidateEncodingFlag>(archive.data(), archive.size());
        REQUIRE(!document.HasParseError() && document.IsObject(), "Invalid valuation snapshot");
        Fields_ fields(CanonicalJson::FromRapidJson(document));
        Header_ header;
        header.TransferFields(fields);
        if (header.schema_ == "dal.script/1") {
            ScriptState_ state;
            state.TransferFields(fields);
            fields.Check();
            const auto result = ValueByMonteCarloWithRisk(Restore<ScriptProductData_>(state.product_), Restore<ModelData_>(header.model_),
                                                          header.paths_, {}, state.Valuation(header.date_), state.simulation_);
            REQUIRE(result.Provenance().method_ == header.engine_, "Script risk method changed during replay");
            return result.LegacyValues();
        }
        REQUIRE(header.schema_ == "dal.equity/1", "Unsupported valuation snapshot schema");
        PricingRequest_ request;
        request.evaluationDate_ = header.date_;
        request.paths_ = header.paths_;
        Equity(fields, request);
        fields.Check();
        request.model_ = Restore<ModelData_>(header.model_);
        const auto result = ValueByPricingMethod(request);
        REQUIRE(result.engine_ == header.engine_, "Pricing engine changed during replay");
        return EquityValues(result);
    }
} // namespace Dal
