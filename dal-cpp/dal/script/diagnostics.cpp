#include <dal/model/factory.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/script/amc.hpp>
#include <dal/script/amcsource.hpp>
#include <dal/script/diagnostics.hpp>
#include <dal/script/event.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/preparation.hpp>
#include <dal/script/simulation.hpp>
#include <dal/script/visitor/debugger.hpp>
#include <dal/storage/legacyidentity_internal.hpp>

namespace Dal::Script {
    namespace {
        template <class R_, class F_> void WriteArray(std::ostream& out, const R_& values, F_ write) {
            out << '[';
            size_t i = 0;
            for (const auto& value : values) {
                if (i)
                    out << ',';
                write(value, i++);
            }
            out << ']';
        }

        void WriteCell(std::ostream& out, const Cell_& value) {
            value.Visit([&](const auto& cell) {
                using T_ = std::decay_t<decltype(cell)>;
                if constexpr (std::is_same_v<T_, bool>)
                    out << (cell ? "true" : "false");
                else if constexpr (std::is_same_v<T_, double>)
                    out << DebugNumber(cell);
                else if constexpr (std::is_same_v<T_, Date_>)
                    JsonWriteString(Date::ToString(cell), out);
                else if constexpr (std::is_same_v<T_, DateTime_>)
                    JsonWriteString(LegacyIdentity::DateTimeString(cell), out);
                else if constexpr (std::is_same_v<T_, String_>)
                    JsonWriteString(cell, out);
                else
                    JsonWriteString("", out);
            });
        }

        void WriteOptionalInt(std::ostream& out, const std::optional<int>& value) {
            if (value)
                out << *value;
            else
                out << "null";
        }

        void WriteSimulationSettings(std::ostream& out, const MonteCarloSettings_& simulation) {
            out << ",\"simulation\":{\"rsg\":";
            JsonWriteString(simulation.rsg_, out);
            out << ",\"normal_precision\":";
            JsonWriteString(simulation.normalPrecision_, out);
            out << ",\"use_bb\":" << (simulation.useBb_ ? "true" : "false") << ",\"enable_aad\":" << (simulation.enableAad_ ? "true" : "false")
                << ",\"smooth\":" << DebugNumber(simulation.smooth_) << (simulation.autoSmoothing_ ? ",\"auto_smoothing\":true" : "")
                << ",\"compiled\":" << (simulation.compiled_.value_or(DEFAULT_COMPILED) ? "true" : "false")
                << ",\"lsmc_basis_degree\":" << simulation.lsmcBasisDegree_ << ",\"lsmc_training_paths\":";
            WriteOptionalInt(out, simulation.lsmcTrainingPaths_);
            out << ",\"lsmc_validation_paths\":";
            WriteOptionalInt(out, simulation.lsmcValidationPaths_);
            out << ",\"lsmc_rqmc_replicates\":";
            WriteOptionalInt(out, simulation.lsmcRqmcReplicates_);
            out << ",\"lsmc_training_seed\":";
            WriteOptionalInt(out, simulation.lsmcTrainingSeed_);
            out << ",\"lsmc_pricing_seed\":";
            WriteOptionalInt(out, simulation.lsmcPricingSeed_);
            out << ",\"lsmc_checkpoint_block_events\":";
            WriteOptionalInt(out, simulation.lsmcCheckpointBlockEvents_);
            out << ",\"lsmc_training_memory_mb\":";
            WriteOptionalInt(out, simulation.lsmcTrainingMemoryMb_);
            out << '}';
        }

        void
        WriteObservationRequest(std::ostream& out, const ObservationPlan_& plan, const ObservationRequest_& request, size_t id, bool allExpired) {
            out << "{\"request_id\":" << id << ",\"index_canonical\":";
            JsonWriteString(request.key_.canonicalIndex_, out);
            out << ",\"fixing_time\":";
            JsonWriteString(LegacyIdentity::DateTimeString(request.key_.fixingTime_), out);
            out << ",\"source\":\"" << (request.historical_ ? "Historical" : "Model") << "\",\"resolution\":\""
                << (allExpired ? "SkippedExpired" : "Resolved") << "\",\"uses\":";
            WriteArray(out, request.uses_, [&](const auto& use, size_t) {
                out << "{\"event_id\":" << use.eventId_ << ",\"statement_id\":" << use.statementId_ << ",\"node_id\":\"n" << use.nodeId_
                    << "\",\"source\":";
                JsonWriteSource(use.source_, out);
                out << ",\"index_original\":";
                JsonWriteString(use.indexOriginal_, out);
                JsonWriteFixingDate(use.fixingDate_, out);
                out << ",\"observation_type\":\"" << (use.legacySpot_ ? "Spot" : "Fix") << "\"}";
            });
            out << ",\"history_value_id\":";
            if (request.historyValueId_)
                out << *request.historyValueId_;
            else
                out << "null";
            out << ",\"value\":";
            if (request.historyValueId_)
                out << DebugNumber(plan.KnownValue(*request.historyValueId_));
            else
                out << "null";
            out << ",\"model_slot\":";
            if (request.modelSlot_)
                out << "{\"sample_id\":" << request.modelSlot_->sampleId_ << ",\"output_id\":" << request.modelSlot_->outputId_ << '}';
            else
                out << "null";
            out << '}';
        }
    } // namespace

    String_ DescribeScriptProductData(const ScriptProductData_& data) {
        if (data.HasAmcSource())
            return DescribeAmcSource(*ParseAmcSource(data), data.Name());
        auto product = data.Product();
        product.IndexVariables();
        const auto& defaultName = data.Settings().defaultIndex_;
        const auto defaultIndex = defaultName.empty() ? Handle_<Index_>() : ParseSettingIndex(defaultName, "product.defaultIndex_");
        std::ostringstream out;
        out << "{\"schema\":\"dal.script-product/2\",\"name\":";
        JsonWriteString(data.Name(), out);
        out << ",\"default_index\":{\"original\":";
        JsonWriteString(defaultName, out);
        out << ",\"canonical\":";
        if (defaultIndex)
            JsonWriteString(defaultIndex->Name(), out);
        else
            out << "null";
        out << "},\"regression_features\":";
        WriteArray(out, data.Settings().regressionFeatures_, [&](const auto& name, size_t) { JsonWriteString(name, out); });
        out << ",\"input_rows\":";
        WriteArray(out, data.Dates(), [&](const auto& date, size_t i) {
            out << "{\"row\":" << i + 1 << ",\"date_or_definition\":";
            WriteCell(out, date);
            out << ",\"text\":";
            JsonWriteString(data.EventTexts()[i], out);
            out << '}';
        });
        out << ",\"variables\":";
        WriteArray(out, product.VarNames(), [&](const auto& name, size_t i) {
            out << "{\"index\":" << i << ",\"name\":";
            JsonWriteString(name, out);
            out << '}';
        });
        out << ",\"constants\":";
        WriteArray(out, product.ConstVarNames(), [&](const auto& name, size_t i) {
            out << "{\"index\":" << i << ",\"name\":";
            JsonWriteString(name, out);
            out << ",\"value\":" << DebugNumber(product.ConstVarValues()[i]) << '}';
        });
        out << ",\"payoff_index\":";
        // The receiver slot exists only when a PAYS statement defines it; EXERCISE-only
        // products keep the null key (the LSMC driver aggregates the path payoff itself)
        if (product.HasPays() && !product.VarNames().empty())
            out << product.PayOffIdx();
        else
            out << "null";
        out << ",\"events\":";
        size_t nodeId = 0;
        WriteArray(out, product.Events(), [&](const auto& event, size_t i) {
            out << "{\"event_id\":" << i << ",\"date\":";
            JsonWriteString(Date::ToString(product.EventDates()[i]), out);
            out << ",\"origins\":";
            WriteArray(out, product.ParsedEventSources()[i], [&](const auto& source, size_t) {
                out << "{\"row\":" << source.row_ << ",\"offset\":" << source.offset_ << ",\"event_date\":";
                JsonWriteString(Date::ToString(source.eventDate_), out);
                out << '}';
            });
            out << ",\"statements\":";
            WriteArray(out, event, [&](const auto& statement, size_t statementId) {
                Debugger_ debugger(defaultName, defaultIndex, statementId);
                statement->Accept(debugger);
                DebugNodeJson(debugger.Top(), nodeId, out);
            });
            out << '}';
        });
        out << '}';
        return String_(out.str());
    }

    String_ ExplainExpiredAmcValuation(const ScriptValuationSettings_& settings) {
        std::ostringstream out;
        out << "{\"schema\":\"dal.script-valuation/1\",\"evaluation_date\":";
        JsonWriteString(Date::ToString(*settings.evaluationDate_), out);
        out << ",\"today_fixing\":\"" << (settings.todayFixingPolicy_ == TodayFixingPolicy_::Value_::MODEL ? "Model" : "RequireHistorical")
            << "\",\"source_kind\":\"" << FixingSourceKind(settings) << '"';
        WriteSimulationSettings(out, MonteCarloSettings_());
        out << ",\"all_expired\":true,\"observation_mode\":\"Legacy\",\"model_bindings\":[],\"requests\":[],\"sample_dates\":[],"
               "\"timeline\":[],\"event_to_sample\":[],\"live_events\":[],\"sample_definitions\":[],\"numeraire_requests\":[]}";
        return String_(out.str());
    }

    String_ ExplainPreparedScript(const PreparedScript_& prepared) {
        prepared.RequireExecutable();
        const auto& plan = prepared.Plan();
        const auto& settings = prepared.Settings();
        const auto& simulation = prepared.Simulation();
        std::ostringstream out;
        out << "{\"schema\":\"dal.script-valuation/1\",\"evaluation_date\":";
        JsonWriteString(Date::ToString(prepared.EvaluationDate()), out);
        out << ",\"today_fixing\":\"" << (settings.todayFixingPolicy_ == TodayFixingPolicy_::Value_::MODEL ? "Model" : "RequireHistorical")
            << "\",\"source_kind\":\"" << FixingSourceKind(settings) << "\"";
        WriteSimulationSettings(out, simulation);
        out << ",\"all_expired\":" << (prepared.AllExpired() ? "true" : "false") << ",\"observation_mode\":\""
            << (plan.Requests().empty() ? "Legacy" : "Named") << "\",\"model_bindings\":";
        WriteArray(out, plan.ModelBindingNames(), [&](const auto& canonical, size_t) {
            out << "{\"asset\":";
            JsonWriteString(plan.ModelBindingNames().size() == 1 ? "spot" : canonical, out);
            out << ",\"index_original\":";
            JsonWriteString(canonical, out);
            out << ",\"index_canonical\":";
            JsonWriteString(canonical, out);
            out << '}';
        });
        out << ",\"requests\":";
        WriteArray(out, plan.Requests(),
                   [&](const auto& request, size_t id) { WriteObservationRequest(out, plan, request, id, prepared.AllExpired()); });
        out << ",\"sample_dates\":";
        WriteArray(out, plan.SampleDates(), [&](const auto& date, size_t) { JsonWriteString(Date::ToString(date), out); });
        out << ",\"timeline\":";
        WriteArray(out, plan.TimeLine(), [&](double time, size_t) { out << DebugNumber(time); });
        out << ",\"event_to_sample\":";
        WriteArray(out, plan.EventToSample(), [&](size_t sample, size_t) { out << sample; });
        out << ",\"live_events\":";
        WriteArray(out, plan.LiveEventIds(),
                   [&](size_t event, size_t i) { out << "{\"event_id\":" << event << ",\"future_event_index\":" << i << '}'; });
        out << ",\"sample_definitions\":";
        WriteArray(out, plan.DefLine(), [&](const auto& def, size_t id) {
            out << "{\"sample_id\":" << id << ",\"numeraire\":" << (def.numeraire_ ? "true" : "false") << ",\"index_names\":";
            WriteArray(out, def.indexNames_, [&](const auto& name, size_t) { JsonWriteString(name, out); });
            out << ",\"discount_maturities\":";
            WriteArray(out, def.discountMats_, [&](double time, size_t) { out << DebugNumber(time); });
            out << ",\"forward_maturities\":";
            WriteArray(out, def.forwardMats_,
                       [&](const auto& row, size_t) { WriteArray(out, row, [&](double time, size_t) { out << DebugNumber(time); }); });
            out << ",\"libor_definitions\":";
            WriteArray(out, def.liborDefs_, [&](const auto& rate, size_t) {
                out << "{\"start\":" << DebugNumber(rate.start_) << ",\"end\":" << DebugNumber(rate.end_) << ",\"curve\":";
                JsonWriteString(rate.curve_, out);
                out << '}';
            });
            out << '}';
        });
        out << ",\"numeraire_requests\":";
        WriteArray(out, plan.EventToSample(), [&](size_t sample, size_t i) {
            out << "{\"event_id\":" << plan.LiveEventIds()[i] << ",\"future_event_index\":" << i << ",\"sample_id\":" << sample << '}';
        });
        out << '}';
        return String_(out.str());
    }

    namespace {
        //  The diagnostic deliberately runs the double valuation path (tree-walk or
        //  compiled) only: the fuzzy AAD driver reports no per-event statistics, and
        //  enable_aad settings are rejected at the entry.  Only exercise products
        //  burn a simulation: the LSMC driver is the sole writer of LsmcDiagnostics_,
        //  so the double run's SimResults_ would be discarded for plain products
        void RunSimulationDiagnostic(const PreparedScript_& prepared, AAD::Model_<double>* model, size_t nPaths, LsmcDiagnostics_* diagnostics) {
            if (prepared.AllExpired() || !prepared.Product().ContainsExercise())
                return;
            MCLsmcSimulation(prepared, model, nPaths, diagnostics);
        }

        void JsonWriteStringOrNull(const String_& text, std::ostream& out) {
            if (text.empty())
                out << "null";
            else
                JsonWriteString(text, out);
        }

        void WriteExerciseEvent(std::ostream& out, const ExerciseEventStats_& event) {
            out << "{\"event_id\":" << event.eventId_ << ",\"date\":";
            JsonWriteString(Date::ToString(event.date_), out);
            out << ",\"basis_degree\":" << event.basisDegree_ << ",\"basis\":";
            JsonWriteString(event.basisDegree_ == 0 ? "Constant" : "NormalizedMonomial", out);
            out << ",\"effective_rank\":" << event.effectiveRank_ << ",\"solver\":";
            JsonWriteString(event.solver_, out);
            out << ",\"fallback_reason\":";
            JsonWriteStringOrNull(event.fallbackReason_, out);
            out << ",\"validation_mse\":";
            if (event.validationMse_)
                out << DebugNumber(*event.validationMse_);
            else
                out << "null";
            out << ",\"regressor_index\":";
            JsonWriteStringOrNull(event.regressorIndex_, out);
            out << ",\"regression_features\":";
            WriteArray(out, event.regressionFeatures_, [&](const auto& name, size_t) { JsonWriteString(name, out); });
            out << ",\"normalization_means\":";
            WriteArray(out, event.normalizationMeans_, [&](double value, size_t) { out << DebugNumber(value); });
            out << ",\"normalization_sigmas\":";
            WriteArray(out, event.normalizationSigmas_, [&](double value, size_t) { out << DebugNumber(value); });
            out << ",\"basis_powers\":";
            WriteArray(out, event.basisPowers_, [&](const auto& powers, size_t) {
                out << '[';
                for (size_t i = 0; i < event.regressionFeatures_.size(); ++i) {
                    if (i)
                        out << ',';
                    out << static_cast<int>(powers[i]);
                }
                out << ']';
            });
            out << ",\"num_cond_true_paths\":" << event.numCondTruePaths_ << ",\"num_coefficients\":" << event.coefficients_.size()
                << ",\"coefficients\":";
            WriteArray(out, event.coefficients_, [&](double coefficient, size_t) { out << DebugNumber(coefficient); });
            out << ",\"degenerate\":" << (event.degenerate_ ? "true" : "false") << ",\"degenerate_reason\":";
            JsonWriteStringOrNull(event.degenerateReason_, out);
            out << ",\"exercise_rate\":" << DebugNumber(event.exerciseRate_);
            if (event.continuationFit_) {
                out << ",\"continuation_effective_rank\":" << event.continuationFit_->effectiveRank_ << ",\"continuation_fallback_reason\":";
                JsonWriteStringOrNull(event.continuationFit_->fallbackReason_, out);
            }
            out << '}';
        }

        void WriteCashflowPv(std::ostream& out, const AmcPvStats_& pv) {
            out << "{\"source_row\":" << pv.sourceRow_ << ",\"date\":";
            JsonWriteString(Date::ToString(pv.date_), out);
            out << ",\"stream\":";
            JsonWriteString(pv.stream_, out);
            out << ",\"pricing_paths\":" << pv.nPricingPaths_ << ",\"estimated_mean_at_date\":" << DebugNumber(pv.estimateMean_)
                << ",\"realized_mean_at_date\":" << DebugNumber(pv.realizedMean_) << ",\"rmse_at_date\":" << DebugNumber(pv.rootMeanSquareError_)
                << ",\"basis_degree\":" << pv.fit_.basisDegree_ << ",\"features\":";
            WriteArray(out, pv.features_, [&](const auto& feature, size_t) { JsonWriteString(feature, out); });
            out << ",\"coefficients\":";
            WriteArray(out, pv.fit_.coefficients_, [&](double value, size_t) { out << DebugNumber(value); });
            const auto normalization = [&](const Vector_<>& values, double scalar) {
                if (values.empty() && pv.features_.size() == 1)
                    out << '[' << DebugNumber(scalar) << ']';
                else
                    WriteArray(out, values, [&](double value, size_t) { out << DebugNumber(value); });
            };
            out << ",\"normalization_means\":";
            normalization(pv.fit_.means_, pv.fit_.mean_);
            out << ",\"normalization_sigmas\":";
            normalization(pv.fit_.sigmas_, pv.fit_.sigma_);
            out << ",\"basis_powers\":";
            WriteArray(out, pv.fit_.powers_, [&](const auto& powers, size_t) {
                out << '[';
                for (size_t i = 0; i < pv.features_.size(); ++i) {
                    if (i)
                        out << ',';
                    out << static_cast<int>(powers[i]);
                }
                out << ']';
            });
            out << '}';
        }

        void WriteUncertainty(std::ostream& out, const LsmcDiagnostics_& diagnostics) {
            out << "{\"mode\":";
            JsonWriteString(diagnostics.nPaths_ == 0              ? "not_applicable"
                            : diagnostics.replicateMeans_.empty() ? "deterministic"
                                                                  : "rqmc_conditional_policy",
                            out);
            out << ",\"scramble\":";
            JsonWriteString(diagnostics.scrambleIdentity_.empty() ? "none" : diagnostics.scrambleIdentity_, out);
            out << ",\"replicate_count\":" << diagnostics.replicateCount_ << ",\"training_seed\":";
            if (diagnostics.trainingSeed_)
                out << *diagnostics.trainingSeed_;
            else
                out << "null";
            out << ",\"pricing_seed\":";
            if (diagnostics.pricingSeed_)
                out << *diagnostics.pricingSeed_;
            else
                out << "null";
            out << ",\"training_paths\":" << diagnostics.trainingPaths_ << ",\"validation_paths\":" << diagnostics.validationPaths_
                << ",\"pricing_paths_per_replicate\":" << diagnostics.pricingPathsPerReplicate_ << ",\"pricing_paths_total\":" << diagnostics.nPaths_
                << ",\"replicate_means\":";
            WriteArray(out, diagnostics.replicateMeans_, [&](double value, size_t) { out << DebugNumber(value); });
            out << ",\"replicate_mean_se\":";
            if (const auto error = diagnostics.ReplicateMeanStandardError())
                out << DebugNumber(*error);
            else
                out << "null";
            out << ",\"payoff_dispersion_se\":";
            if (diagnostics.nPaths_)
                out << DebugNumber(diagnostics.StandardError());
            else
                out << "null";
            out << '}';
        }
    } // namespace

    String_ ExplainScriptSimulation(const ScriptProductData_& data,
                                    const Handle_<ModelData_>& modelData,
                                    size_t nPaths,
                                    const ScriptValuationSettings_& valuation,
                                    const MonteCarloSettings_& requestedSimulation) {
        REQUIRE2(modelData, "InvalidSetting: modelData=null; expected a non-null model", ScriptError_);
        REQUIRE2(nPaths > 0, "InvalidPathCount: number of Monte Carlo paths must be positive", ScriptError_);
        if (requestedSimulation.enableAad_)
            RequireMarketIvLocalVolPassive(*modelData, "/simulation/enable_aad");
        //  The diagnostic runs the full three-phase valuation for exercise products,
        //  so its cost is the cost of a simulation; it runs the double valuation
        //  path only, and plain products skip the run entirely (their
        //  exercise_events array is empty either way)
        REQUIRE2(!requestedSimulation.enableAad_,
                 "UnsupportedExecutionMode: the simulation diagnostic runs the double valuation path (tree-walk or compiled); enable_aad is not "
                 "supported here",
                 ScriptError_);
        const auto simulation = requestedSimulation;
        const auto settings = ResolveValuationSettings(valuation);

        LsmcDiagnostics_ diagnostics;
        Vector_<AmcPvStats_> pvDiagnostics;
        if (data.HasAmcSource()) {
            static_cast<void>(MCCashflowSimulation(data, modelData, nPaths, settings, simulation, {}, &diagnostics, &pvDiagnostics));
        } else {
            auto model = CreateModel<double>(modelData);
            const auto prepared = PrepareScript(data, model.get(), settings, simulation);
            ValidateSimulationSettings(simulation);
            RunSimulationDiagnostic(prepared, model.get(), nPaths, &diagnostics);
        }

        std::ostringstream out;
        out << "{\"schema\":\"dal.script-simulation/1\",\"evaluation_date\":";
        JsonWriteString(Date::ToString(*settings.evaluationDate_), out);
        WriteSimulationSettings(out, simulation);
        out << ",\"n_paths\":" << nPaths << ",\"uncertainty\":";
        WriteUncertainty(out, diagnostics);
        out << ",\"exercise_events\":";
        WriteArray(out, diagnostics.events_, [&](const auto& event, size_t) { WriteExerciseEvent(out, event); });
        if (data.HasAmcSource()) {
            out << ",\"cashflow_pv_queries\":";
            WriteArray(out, pvDiagnostics, [&](const auto& pv, size_t) { WriteCashflowPv(out, pv); });
        }
        out << '}';
        return String_(out.str());
    }
} // namespace Dal::Script
