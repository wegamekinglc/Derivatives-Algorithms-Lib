#include <dal/platform/platform.hpp>

#include <dal-public/src/scriptcurvequoterisk.hpp>

namespace Dal {
    namespace {
        using Row_ = Vector_<Cell_>;
        template <class T_> Cell_ Cell(const T_& value) {
            Cell_ result;
            result = value;
            return result;
        }
        template <class... T_> Row_ Row(const T_&... values) { return {Cell(values)...}; }
        Matrix_<Cell_> Cells(const Vector_<Row_>& rows) {
            Matrix_<Cell_> result(static_cast<int>(rows.size()), static_cast<int>(rows.front().size()));
            for (int i = 0; i < result.Rows(); ++i)
                for (int j = 0; j < result.Cols(); ++j)
                    result(i, j) = rows[i][j];
            return result;
        }
        template <class T_> Cell_ Optional(const std::optional<T_>& value) { return value ? Cell(*value) : Cell_(); }
        Matrix_<Cell_> Quotes(const Vector_<ScriptCurveQuoteRiskQuote_>& quotes) {
            Vector_<Row_> rows{Row("ordinal", "id", "value", "unit", "convention", "convention_version")};
            for (const auto& q : quotes)
                rows.push_back(Row(q.ordinal_, q.id_, q.value_, q.unit_.Token(), q.convention_.id_.String(), q.convention_.version_));
            return Cells(rows);
        }
        Matrix_<Cell_> Diagnostics(const Vector_<CalibrationDiagnostic_>& diagnostics) {
            Vector_<Row_> rows{Row("code", "message", "stage", "field", "expected", "actual", "observation_id", "instrument_id", "quote_id",
                                   "measure_id", "parameter_key", "source_row", "event_date", "statement")};
            for (const auto& d : diagnostics)
                rows.push_back(Row(d.code_, d.message_, d.stage_.String(), Optional(d.field_), Optional(d.expected_), Optional(d.actual_),
                                   Optional(d.observationId_), Optional(d.instrumentId_), Optional(d.quoteId_), Optional(d.measureId_),
                                   Optional(d.parameterKey_), Optional(d.sourceRow_), Optional(d.eventDate_), Optional(d.statement_)));
            return Cells(rows);
        }
        Matrix_<Cell_> Observations(const Vector_<ScriptCurveQuoteRiskObservation_>& observations) {
            Vector_<Row_> rows{Row("ordinal", "id", "quote_ordinal", "instrument_id", "measure_id", "error_scale", "source_identity",
                                   "definition_identity", "binding_identity")};
            for (const auto& o : observations)
                rows.push_back(Row(o.ordinal_, o.id_, o.quoteOrdinal_, o.instrumentId_, o.measureId_, o.errorScale_, o.sourceIdentity_,
                                   o.definitionIdentity_, o.bindingIdentity_));
            return Cells(rows);
        }
        Matrix_<Cell_> Parameters(const Vector_<ScriptCurveQuoteRiskParameter_>& parameters) {
            Vector_<Row_> rows{Row("ordinal", "id", "unit", "value", "date", "component")};
            for (const auto& p : parameters)
                rows.push_back(Row(p.ordinal_, p.id_, p.unit_, Optional(p.value_), p.coordinate_.date_, p.coordinate_.component_.String()));
            return Cells(rows);
        }
        Matrix_<Cell_> Sensitivities(const ScriptCurveQuoteRiskResult_& result) {
            Vector_<Row_> rows{Row("ordinal", "id", "unit", "currency", "raw_sensitivity", "dv01")};
            for (size_t i = 0; i < result.Axes().quotes_.size(); ++i) {
                const auto& q = result.Axes().quotes_[i];
                rows.push_back(Row(q.ordinal_, q.id_, q.unit_.Token(), result.Currency().String(),
                                   result.Available() ? Cell_(result.RawSensitivity()[i]) : Cell_(),
                                   result.Available() ? Cell_(result.DV01()[i]) : Cell_()));
            }
            return Cells(rows);
        }
        String_ Status(bool available) { return available ? "Available" : "Unavailable"; }
    } // namespace

    CompoundedOisParRateRiskResult_ ValueCompoundedOisParRateWithQuoteRisk(const Handle_<CalibrationInstrument_>& instrument,
                                                                           const Handle_<PreparedCompoundedOis_>& tables,
                                                                           const ScriptCurveQuoteRiskSnapshot_& snapshot,
                                                                           const CurveInstrumentCalibrationSpec_& context,
                                                                           const CompoundedOisParRateRequest_& request) {
        return snapshot.ValueCompoundedOisParRateWithQuoteRisk(instrument, tables, context, request);
    }

    Matrix_<Cell_> ScriptCurveQuoteRiskTable(const CompoundedOisParRateRiskResult_& result, const String_& table) {
        if (table == "Diagnostics")
            return Diagnostics(result.Diagnostics());
        if (table == "Sensitivity") {
            Vector_<Row_> rows{Row("ordinal", "id", "sensitivity_bp_per_bp")};
            for (size_t i = 0; i < result.QuoteAxis().size(); ++i) {
                const auto& q = result.QuoteAxis()[i];
                rows.push_back(Row(q.ordinal_, q.id_, result.Available() ? Cell_(result.SensitivityBpPerBp()[i]) : Cell_()));
            }
            return Cells(rows);
        }
        REQUIRE(table == "Summary", "Compounded OIS par-rate risk: expected Summary, Sensitivity or Diagnostics");
        return Cells({Row("field", "value"), Row("status", Status(result.Available())),
                      Row("par_rate_decimal", result.Available() ? Cell_(result.ParRate()) : Cell_()),
                      Row("snapshot_identity", result.SnapshotIdentity())});
    }

    Matrix_<Cell_> ScriptCurveQuoteRiskTable(const ScriptCurveQuoteRiskSnapshot_& snapshot, const String_& table) {
        if (table == "QuoteAxis")
            return Quotes(snapshot.QuoteAxis());
        if (table == "Diagnostics")
            return Diagnostics(snapshot.Diagnostics());
        if (table == "ObservationAxis")
            return Observations(snapshot.ObservationAxis());
        if (table == "ParameterAxis")
            return Parameters(snapshot.ParameterAxis());
        REQUIRE(table == "Summary", "ScriptCurveQuoteRiskTable: expected Summary, QuoteAxis, ObservationAxis, ParameterAxis or Diagnostics");
        return Cells({Row("field", "value"), Row("status", Status(snapshot.RiskAvailable())), Row("structure_valid", snapshot.StructureValid()),
                      Row("mapping_available", snapshot.MappingAvailable()), Row("snapshot_identity", snapshot.Identity()),
                      Row("context_identity", snapshot.ContextIdentity()),
                      Row("reciprocal_condition", Optional(snapshot.Numerics().reciprocalCondition_)),
                      Row("factorization_count", snapshot.Numerics().factorizationCount_)});
    }
    Matrix_<Cell_> ScriptCurveQuoteRiskTable(const ScriptCurveQuoteRiskResult_& result, const String_& table) {
        if (table == "QuoteAxis")
            return Quotes(result.Axes().quotes_);
        if (table == "Diagnostics")
            return Diagnostics(result.Diagnostics());
        if (table == "ObservationAxis")
            return Observations(result.Axes().observations_);
        if (table == "ParameterAxis")
            return Parameters(result.Axes().parameters_);
        if (table == "Sensitivity")
            return Sensitivities(result);
        REQUIRE(table == "Summary",
                "ScriptCurveQuoteRiskTable: expected Summary, QuoteAxis, ObservationAxis, ParameterAxis, Diagnostics or Sensitivity");
        return Cells({Row("field", "value"), Row("status", Status(result.Available())), Row("currency", result.Currency().String()),
                      Row("pv", result.Available() ? Cell_(result.PV()) : Cell_()), Row("method", result.Method()),
                      Row("snapshot_identity", result.SnapshotIdentity()), Row("context_identity", result.ContextIdentity()),
                      Row("source_identity", result.SourceIdentity()), Row("definition_identity", result.DefinitionIdentity()),
                      Row("binding_identity", result.BindingIdentity()),
                      Row("reciprocal_condition", Optional(result.Numerics().reciprocalCondition_))});
    }

    namespace {
        Matrix_<Cell_> ScriptCurveQuoteRiskBatchSummaryTable(const Vector_<ScriptCurveQuoteRiskResult_>& results) {
            Vector_<Row_> rows{Row("index", "status", "currency", "pv", "method", "binding_identity")};
            for (size_t i = 0; i < results.size(); ++i) {
                const auto& r = results[i];
                rows.push_back(Row(static_cast<int>(i), Status(r.Available()), r.Currency().String(), r.Available() ? Cell_(r.PV()) : Cell_(),
                                   r.Method(), r.BindingIdentity()));
            }
            return Cells(rows);
        }

        Cell_ BatchSensitivityCell(const ScriptCurveQuoteRiskResult_& result, size_t quoteIndex, bool isDv01) {
            const auto& values = isDv01 ? result.DV01() : result.RawSensitivity();
            if (result.Available() && quoteIndex < values.size())
                return Cell_(values[quoteIndex]);
            return Cell_();
        }

        Matrix_<Cell_> ScriptCurveQuoteRiskBatchSensitivityTable(const Vector_<ScriptCurveQuoteRiskResult_>& results, bool isDv01) {
            Row_ header = Row("index", "status", "currency");
            if (!results.empty())
                for (const auto& q : results.front().Axes().quotes_)
                    header.push_back(Cell_(q.id_));
            Vector_<Row_> rows{std::move(header)};
            const size_t qCount = results.empty() ? 0 : results.front().Axes().quotes_.size();
            for (size_t i = 0; i < results.size(); ++i) {
                const auto& r = results[i];
                Row_ row = Row(static_cast<int>(i), Status(r.Available()), r.Currency().String());
                for (size_t q = 0; q < qCount; ++q)
                    row.push_back(BatchSensitivityCell(r, q, isDv01));
                rows.push_back(std::move(row));
            }
            return Cells(rows);
        }
    } // namespace

    Matrix_<Cell_> ScriptCurveQuoteRiskBatchTable(const Vector_<ScriptCurveQuoteRiskResult_>& results, const String_& table) {
        if (table == "Summary")
            return ScriptCurveQuoteRiskBatchSummaryTable(results);
        REQUIRE(table == "DV01" || table == "RawSensitivity", "ScriptCurveQuoteRiskBatchTable: expected Summary, DV01 or RawSensitivity");
        return ScriptCurveQuoteRiskBatchSensitivityTable(results, table == "DV01");
    }
} // namespace Dal
