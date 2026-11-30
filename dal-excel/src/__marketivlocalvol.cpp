#include "__marketivlocalvol.hpp"

#include <set>

#include <dal-public/src/repository.hpp>

#include "__marketivinput.hpp"
#include "__platform.hpp"
#include "__riskrequestrows.hpp"

// clang-format off
/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelSettings_New
    Same-source market IV local-volatility model
&inputs
name is string
    name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "InvalidMarketIvLocalVolRequest: /name");
+Excel::ValidateMarketIvLocalVolSettingsInput(xl_settings);
+const Excel::ScriptSettingsInput_ normalized(xl_settings); xl_settings = normalized.Get();
settings is cell[][]+
    settings
&outputs
settingsHandle is handle StorableMarketIvLocalVolModelSettings
    settingsHandle
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelSettings_Get_Configuration
    Same-source market IV local-volatility model
&inputs
settings is handle StorableMarketIvLocalVolModelSettings
    settings
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_New
    Same-source market IV local-volatility model
&inputs
name is string
    name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "InvalidMarketIvLocalVolRequest: /name");
grid is handle StorableMarketIvDupireResult
    grid
settings is handle StorableMarketIvLocalVolModelSettings
    settings
&outputs
model is handle MarketIvLocalVolModelData
    model
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_Get_Configuration
    Same-source market IV local-volatility model
&inputs
model is handle MarketIvLocalVolModelData
    model
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_Get_Summary
    Same-source market IV local-volatility model
&inputs
model is handle MarketIvLocalVolModelData
    model
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_Get_Carry
    Same-source market IV local-volatility model
&inputs
model is handle MarketIvLocalVolModelData
    model
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_Get_Capabilities
    Same-source market IV local-volatility model
&inputs
model is handle MarketIvLocalVolModelData
    model
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_Get_Warnings
    Same-source market IV local-volatility model
&inputs
model is handle MarketIvLocalVolModelData
    model
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_Get_ConstructionExecution
    Same-source market IV local-volatility model
&inputs
model is handle MarketIvLocalVolModelData
    model
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvLocalVolModelData_Get_Execution
    Same-source market IV local-volatility model
&inputs
product is handle ScriptProductData
    product
model is handle MarketIvLocalVolModelData
    model
&optional
valuation is handle StorableScriptValuationSettings
    valuation
simulation is handle StorableMonteCarloSettings
    simulation
&outputs
table is cell[][]
    table
-IF-------------------------------------------------------------------------*/
/*IF--------------------------------------------------------------------------
public MarketIvScriptRefitRequest_New
    Script PV risk from complete local-volatility quote refits
&inputs
name is string
    Request name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "InvalidMarketIvLocalVolRequest: /name");
+Excel::ValidateMarketIvRange(xl_quote_ids, "quote_ids");
+const Excel::ScriptSettingsInput_ normalized_ids(xl_quote_ids); xl_quote_ids = normalized_ids.Get();
+Excel::ValidateMarketIvRange(xl_steps, "steps");
+const Excel::ScriptSettingsInput_ normalized_steps(xl_steps); xl_steps = normalized_steps.Get();
+Excel::ValidateMarketIvRange(xl_settings, "settings", true);
+const Excel::ScriptSettingsInput_ normalized_settings(xl_settings); xl_settings = normalized_settings.Get();
snapshot is handle StorableMarketIvCalibrationSnapshot
    Certified base fit
grid is handle StorableMarketIvDupireRequest
    Dupire grid axes and settings
model is handle StorableMarketIvLocalVolModelSettings
    Local-volatility model settings
product is handle ScriptProductData
    Script product
quote_ids is cell[][]+
    Row or column of original quote IDs
&optional
steps is cell[][]+
    Positive bump sizes in requested ID order
valuation is handle StorableScriptValuationSettings
    Valuation date and fixings
simulation is handle StorableMonteCarloSettings
    MRG32 Precise simulation settings
settings is cell[][]+
    Two columns of sampling counts and budget limits
&outputs
request is handle StorableMarketIvScriptRefitRequest
    Owning refit request
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvScriptRefitRiskResult_New
    Evaluate script PV on the base and independently refitted sides
&inputs
name is string
    Result name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "InvalidMarketIvLocalVolRequest: /name");
request is handle StorableMarketIvScriptRefitRequest
    Typed quote-refit request
&outputs
result is handle StorableMarketIvScriptRefitRiskResult
    Owning risk result
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvScriptRefitRiskResult_Get_Rows
    Quote PVs, paired slope and standard error, fit branches and failures
&inputs
result is handle StorableMarketIvScriptRefitRiskResult
    Script quote-refit result
&outputs
rows is cell[][]
    One row per selected quote in snapshot order
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvScriptRefitRiskResult_Get_Execution
    Return refit, grid, sampling and workspace counts
&inputs
result is handle StorableMarketIvScriptRefitRiskResult
    Script quote-refit result
&outputs
table is cell[][]
    Execution fields and their values
-IF-------------------------------------------------------------------------*/
/*IF--------------------------------------------------------------------------
public MarketIvScriptRefitRiskResult_Get_BaseBlocks
    Base mean PV of each sampling block in path order
&inputs
result is handle StorableMarketIvScriptRefitRiskResult
    Script quote-refit result
&outputs
means is number[]
    One base PV mean per independent block
-IF-------------------------------------------------------------------------*/
/*IF--------------------------------------------------------------------------
public MarketIvScriptPortfolioRefitRequest_New
    Ordered script trades sharing market quote refits and simulation paths
&inputs
name is string
    Request name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "InvalidMarketIvLocalVolRequest: /name");
+Excel::ValidateMarketIvRange(xl_trades, "trades");
+Excel::ValidateMarketIvRange(xl_quote_ids, "quote_ids");
+const Excel::ScriptSettingsInput_ normalized_ids(xl_quote_ids); xl_quote_ids = normalized_ids.Get();
+Excel::ValidateMarketIvRange(xl_steps, "steps");
+const Excel::ScriptSettingsInput_ normalized_steps(xl_steps); xl_steps = normalized_steps.Get();
+Excel::ValidateMarketIvRange(xl_settings, "settings", true);
+const Excel::ScriptSettingsInput_ normalized_settings(xl_settings); xl_settings = normalized_settings.Get();
snapshot is handle StorableMarketIvCalibrationSnapshot
    Certified base fit
grid is handle StorableMarketIvDupireRequest
    Dupire grid axes and settings
model is handle StorableMarketIvLocalVolModelSettings
    Local-volatility model settings
trades is cell[][]
    Three columns: trade ID, product handle, signed weight
quote_ids is cell[][]+
    Row or column of original quote IDs
&optional
steps is cell[][]+
    Positive bump sizes in requested ID order
valuation is handle StorableScriptValuationSettings
    Valuation date and fixings
simulation is handle StorableMonteCarloSettings
    MRG32 Precise simulation settings
settings is cell[][]+
    Two columns of sampling counts and budget limits
&outputs
request is handle StorableMarketIvScriptPortfolioRefitRequest
    Owning portfolio refit request
-IF-------------------------------------------------------------------------*/
/*IF--------------------------------------------------------------------------
public MarketIvScriptPortfolioRefitRiskResult_New
    Evaluate portfolio PV on the base and independently refitted sides
&inputs
name is string
    Result name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "InvalidMarketIvLocalVolRequest: /name");
request is handle StorableMarketIvScriptPortfolioRefitRequest
    Owning portfolio refit request
&outputs
result is handle StorableMarketIvScriptPortfolioRefitRiskResult
    Owning portfolio risk result
-IF-------------------------------------------------------------------------*/
/*IF--------------------------------------------------------------------------
public MarketIvScriptPortfolioRefitRiskResult_Get_Rows
    Portfolio PVs, paired statistics, fit branches and failed trade IDs
&inputs
result is handle StorableMarketIvScriptPortfolioRefitRiskResult
    Portfolio quote-refit result
&outputs
rows is cell[][]
    One row per selected quote in snapshot order
-IF-------------------------------------------------------------------------*/
/*IF--------------------------------------------------------------------------
public MarketIvScriptPortfolioRefitRiskResult_Get_Execution
    Return planned and actual refit, path, trade and workspace work counts
&inputs
result is handle StorableMarketIvScriptPortfolioRefitRiskResult
    Portfolio quote-refit result
&outputs
table is cell[][]
    Execution fields and their values
-IF-------------------------------------------------------------------------*/
/*IF--------------------------------------------------------------------------
public MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks
    Base portfolio mean PV of each sampling block in path order
&inputs
result is handle StorableMarketIvScriptPortfolioRefitRiskResult
    Portfolio quote-refit result
&outputs
means is number[]
    One base portfolio PV mean per independent block
-IF-------------------------------------------------------------------------*/
// clang-format on

namespace Dal {
    namespace {
        [[noreturn]] void Invalid(const String_& field, const String_& expected, const String_& actual) {
            throw MarketIvLocalVolError_("InvalidMarketIvLocalVolRequest", "binding", field, expected, actual);
        }
        template <class T_> const T_& Required(const Handle_<T_>& h, const char* field) {
            if (!h)
                Invalid(field, "nonempty typed handle", "empty");
            return *h;
        }
        double Number(const Cell_& cell, const String_& field) {
            const auto* n = std::get_if<double>(&cell.val_);
            if (!n || !std::isfinite(*n))
                Invalid(field, "finite number excluding bool/text", "invalid cell");
            return *n;
        }
        String_ Text(const Cell_& cell, const String_& field) {
            if (!Cell::IsString(cell))
                Invalid(field, "nonempty text", "invalid cell");
            const auto text = std::get<String_>(cell.val_);
            if (text.empty() || text.find('\0') != String_::npos)
                Invalid(field, "nonempty text without NUL", "invalid text");
            return text;
        }
        size_t Count(const Cell_& cell, const String_& field) { return Excel::PayloadBudget(cell, "InvalidMarketIvLocalVolRequest: " + field, ""); }
        template <class S_, class T_, class F_>
        bool SetField(const Vector_<MarketIvSettings::Field_<S_, T_>>& fields,
                      const String_& key,
                      const Cell_& cell,
                      const String_& location,
                      F_ convert,
                      S_* settings) {
            for (const auto& field : fields)
                if (key == field.name_) {
                    if (!Cell::IsEmpty(cell))
                        settings->*field.member_ = convert(cell, location);
                    return true;
                }
            return false;
        }
        bool RequiredKey(const String_& key) {
            static const std::set<String_> keys{"index", "currency", "factor", "horizon"};
            return keys.find(key) != keys.end();
        }
        void ApplySetting(const String_& key, const Cell_& value, const String_& field, MarketIvLocalVolModelSettings_* settings) {
            if (SetField(MarketIvLocalVolFields::TextFields(), key, value, field, Text, settings) ||
                SetField(MarketIvLocalVolFields::RealFields(), key, value, field, Number, settings) ||
                SetField(MarketIvLocalVolFields::CountFields(), key, value, field, Count, settings))
                return;
            Invalid(field, "known settings key", "unknown key");
        }
        struct SettingsRows_ {
            MarketIvLocalVolModelSettings_ settings_;
            std::set<String_> seen_;
            bool trailing_ = false;
        };
        void ReadRow(const Matrix_<Cell_>& rows, int r, SettingsRows_* state) {
            const auto& keyCell = rows(r, 0);
            const auto& value = rows(r, 1);
            if (Cell::IsEmpty(keyCell) && Cell::IsEmpty(value)) {
                state->trailing_ = true;
                return;
            }
            const auto location = String_("/settings row=") + String_(std::to_string(r + 1));
            if (state->trailing_)
                Invalid(location, "empty rows only at end", "interior empty row");
            const auto key = Text(keyCell, location + " column=1");
            const auto field = String_("/settings/") + key + " row=" + String_(std::to_string(r + 1)) + " column=2";
            if (!state->seen_.insert(key).second)
                Invalid(field, "unique key", "duplicate");
            if (RequiredKey(key) && Cell::IsEmpty(value))
                Invalid(field, "required value", "empty");
            ApplySetting(key, value, field, &state->settings_);
        }
        MarketIvLocalVolModelSettings_ ReadSettings(const Matrix_<Cell_>& rows) {
            if (rows.Cols() != 2 || rows.Rows() == 0)
                Invalid("/settings", "nonempty two-column table", "empty or wrong columns");
            SettingsRows_ state;
            for (int r = 0; r < rows.Rows(); ++r) {
                ReadRow(rows, r, &state);
            }
            ValidateMarketIvLocalVolModelSettings(state.settings_);
            return state.settings_;
        }
        template <class T_> Cell_ ReportCell(const T_& x) { return Cell_(x); }
        template <class T_> Cell_ ReportCell(const std::optional<T_>& x) { return Excel::OptionalCell(x); }
        Cell_ ReportCell(size_t x) {
            if (x > 9007199254740991ULL)
                Invalid("/report", "integer at most 2^53-1", String_(std::to_string(x)));
            return Cell_(static_cast<double>(x));
        }
        Cell_ ReportCell(const std::optional<Date_>& x) { return x ? Cell_(double(Date::ToExcel(*x))) : Cell_(); }
        template <class T_> Matrix_<Cell_> Fields(const T_& x) {
            Vector_<std::pair<String_, Cell_>> fields;
            MarketIvLocalVolFields::Visit(x, [&](const char* key, const auto& value) { fields.emplace_back(key, ReportCell(value)); });
            return Excel::FieldCells(fields);
        }
        template <class T_> Matrix_<Cell_> Rows(const Vector_<T_>& values) {
            Vector_<String_> headers;
            MarketIvLocalVolFields::Visit(T_{}, [&](const char* key, const auto&) { headers.push_back(key); });
            if (values.size() >= 1048576 || headers.size() > 16384)
                Invalid("/report", "Excel spill dimensions", "too many rows/columns");
            Matrix_<Cell_> table(static_cast<int>(values.size()) + 1, static_cast<int>(headers.size()));
            for (int c = 0; c < table.Cols(); ++c)
                table(0, c) = headers[c];
            for (size_t r = 0; r < values.size(); ++r) {
                int c = 0;
                MarketIvLocalVolFields::Visit(values[r],
                                              [&](const char*, const auto& value) { table(static_cast<int>(r) + 1, c++) = ReportCell(value); });
            }
            return table;
        }

        bool SetRefitBudget(const String_& key, const Cell_& value, const String_& field, MarketIvScriptRefitBudget_* budget) {
            return SetField(MarketIvLocalVolFields::RefitBudgetFields(), key, value, field, Count, budget);
        }

        bool SetRefitBudget(const String_& key, const Cell_& value, const String_& field, MarketIvScriptPortfolioRefitBudget_* budget) {
            return SetField(MarketIvLocalVolFields::PortfolioRefitBudgetFields(), key, value, field, Count, budget) ||
                   SetRefitBudget(key, value, field, static_cast<MarketIvScriptRefitBudget_*>(budget));
        }

        template <class R_>
        void ConfigureRefit(R_* request,
                            const char* type,
                            const Matrix_<Cell_>& ids,
                            const Matrix_<Cell_>& steps,
                            const Handle_<StorableScriptValuationSettings_>& valuation,
                            const Handle_<StorableMonteCarloSettings_>& simulation,
                            const Matrix_<Cell_>& settings) {
            request->quoteIds_ = Excel::MarketIvQuoteIds(ids);
            request->steps_ = Excel::MarketIvQuoteSteps(steps);
            if (valuation)
                request->valuation_ = valuation->val_;
            if (simulation)
                request->simulation_ = simulation->val_;
            Excel::ReadRows(settings, type, "settings",
                            [&](const String_& key, const Cell_& value, const auto&, const String_& field) {
                                if (key == "blocks")
                                    request->blocks_ = Count(value, field);
                                else if (key == "paths_per_block")
                                    request->pathsPerBlock_ = Count(value, field);
                                else if (!SetRefitBudget(key, value, field, &request->budget_))
                                    Invalid(field, "known sampling or budget field", key);
                            });
        }

        Vector_<MarketIvScriptPortfolioRefitTrade_> PortfolioTrades(const Matrix_<Cell_>& table, size_t limit) {
            if (table.Rows() == 0 || table.Cols() != 3 || static_cast<size_t>(table.Rows()) > limit)
                Invalid("/trades", "nonempty three-column table within max_trades", "invalid dimensions");
            ENV_SEED_TYPE(ObjectAccess_);
            Vector_<MarketIvScriptPortfolioRefitTrade_> trades;
            trades.reserve(table.Rows());
            for (int row = 0; row < table.Rows(); ++row) {
                const String_ field = "/trades/" + String_(std::to_string(row + 1));
                const auto id = Text(table(row, 0), field + "/trade_id");
                const auto tag = Text(table(row, 1), field + "/product");
                const auto product = handle_cast<ScriptProductData_>(FetchRepository(_env, tag));
                if (!product)
                    Invalid(field + "/product", "ScriptProductData handle", tag);
                trades.push_back({id, product, Number(table(row, 2), field + "/weight")});
            }
            return trades;
        }

        template <class R_> void RefitBaseBlocks(const Handle_<R_>& result, Vector_<>* out) {
            const auto& means = Required(result, "/result").val_.baseBlockMeans_;
            REQUIRE(means.size() <= 1048576, "MarketIvBudgetExceeded: base blocks exceed worksheet rows");
            *out = means;
        }
    } // namespace

    void MarketIvScriptPortfolioRefitRequest_New(const String_& name,
                                                  const Handle_<StorableMarketIvCalibrationSnapshot_>& snapshot,
                                                  const Handle_<StorableMarketIvDupireRequest_>& grid,
                                                  const Handle_<StorableMarketIvLocalVolModelSettings_>& model,
                                                  const Matrix_<Cell_>& trades,
                                                  const Matrix_<Cell_>& ids,
                                                  const Matrix_<Cell_>& steps,
                                                  const Handle_<StorableScriptValuationSettings_>& valuation,
                                                  const Handle_<StorableMonteCarloSettings_>& simulation,
                                                  const Matrix_<Cell_>& settings,
                                                  Handle_<StorableMarketIvScriptPortfolioRefitRequest_>* out) {
        MarketIvScriptPortfolioRefitRequest_ request{
            Required(snapshot, "/snapshot").val_, Required(grid, "/grid").val_, Required(model, "/model").val_, {}};
        ConfigureRefit(&request, "MarketIvScriptPortfolioRefitRequest", ids, steps, valuation, simulation, settings);
        request.trades_ = PortfolioTrades(trades, request.budget_.maxTrades_);
        out->reset(new StorableMarketIvScriptPortfolioRefitRequest_(Text(Cell_(name), "/name"), std::move(request)));
    }
    void MarketIvScriptPortfolioRefitRiskResult_New(const String_& name,
                                                     const Handle_<StorableMarketIvScriptPortfolioRefitRequest_>& request,
                                                     Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_>* out) {
        const auto label = Text(Cell_(name), "/name");
        out->reset(new StorableMarketIvScriptPortfolioRefitRiskResult_(label, EvaluateMarketIvScriptPortfolioRefitRisk(Required(request, "/request").val_)));
    }
    void MarketIvScriptPortfolioRefitRiskResult_Get_Rows(const Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_>& result,
                                                          Matrix_<Cell_>* out) {
        *out = Rows(Required(result, "/result").val_.rows_);
    }
    void MarketIvScriptPortfolioRefitRiskResult_Get_Execution(const Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_>& result,
                                                               Matrix_<Cell_>* out) {
        *out = Fields(Required(result, "/result").val_.execution_);
    }
    void MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks(const Handle_<StorableMarketIvScriptPortfolioRefitRiskResult_>& result,
                                                                Vector_<>* out) {
        RefitBaseBlocks(result, out);
    }
    void MarketIvScriptRefitRequest_New(const String_& name,
                                        const Handle_<StorableMarketIvCalibrationSnapshot_>& snapshot,
                                        const Handle_<StorableMarketIvDupireRequest_>& grid,
                                        const Handle_<StorableMarketIvLocalVolModelSettings_>& model,
                                        const Handle_<ScriptProductData_>& product,
                                        const Matrix_<Cell_>& ids,
                                        const Matrix_<Cell_>& steps,
                                        const Handle_<StorableScriptValuationSettings_>& valuation,
                                        const Handle_<StorableMonteCarloSettings_>& simulation,
                                        const Matrix_<Cell_>& settings,
                                        Handle_<StorableMarketIvScriptRefitRequest_>* out) {
        Required(product, "/product");
        MarketIvScriptRefitRequest_ request{Required(snapshot, "/snapshot").val_, Required(grid, "/grid").val_, Required(model, "/model").val_,
                                            product};
        ConfigureRefit(&request, "MarketIvScriptRefitRequest", ids, steps, valuation, simulation, settings);
        out->reset(new StorableMarketIvScriptRefitRequest_(Text(Cell_(name), "/name"), std::move(request)));
    }
    void MarketIvScriptRefitRiskResult_New(const String_& name,
                                           const Handle_<StorableMarketIvScriptRefitRequest_>& request,
                                           Handle_<StorableMarketIvScriptRefitRiskResult_>* out) {
        const auto label = Text(Cell_(name), "/name");
        out->reset(new StorableMarketIvScriptRefitRiskResult_(label, EvaluateMarketIvScriptRefitRisk(Required(request, "/request").val_)));
    }
    void MarketIvScriptRefitRiskResult_Get_Rows(const Handle_<StorableMarketIvScriptRefitRiskResult_>& result, Matrix_<Cell_>* out) {
        *out = Rows(Required(result, "/result").val_.rows_);
    }
    void MarketIvScriptRefitRiskResult_Get_Execution(const Handle_<StorableMarketIvScriptRefitRiskResult_>& result, Matrix_<Cell_>* out) {
        *out = Fields(Required(result, "/result").val_.execution_);
    }
    void MarketIvScriptRefitRiskResult_Get_BaseBlocks(const Handle_<StorableMarketIvScriptRefitRiskResult_>& result, Vector_<>* out) {
        RefitBaseBlocks(result, out);
    }

    void MarketIvLocalVolModelSettings_New(const String_& name, const Matrix_<Cell_>& rows, Handle_<StorableMarketIvLocalVolModelSettings_>* out) {
        const auto label = Text(Cell_(name), "/name");
        auto settings = ReadSettings(rows);
        *out = Handle_<StorableMarketIvLocalVolModelSettings_>(new StorableMarketIvLocalVolModelSettings_(label, std::move(settings)));
    }
    void MarketIvLocalVolModelSettings_Get_Configuration(const Handle_<StorableMarketIvLocalVolModelSettings_>& settings, Matrix_<Cell_>* out) {
        *out = Fields(Required(settings, "/settings").val_);
    }
    void MarketIvLocalVolModelData_New(const String_& name,
                                       const Handle_<StorableMarketIvDupireResult_>& grid,
                                       const Handle_<StorableMarketIvLocalVolModelSettings_>& settings,
                                       Handle_<MarketIvLocalVolModelData_>* out) {
        *out = NewMarketIvLocalVolModelData(name, Required(grid, "/grid").val_, Required(settings, "/settings").val_);
    }
    void MarketIvLocalVolModelData_Get_Configuration(const Handle_<MarketIvLocalVolModelData_>& model, Matrix_<Cell_>* out) {
        *out = Fields(Required(model, "/model").Configuration());
    }
    void MarketIvLocalVolModelData_Get_Summary(const Handle_<MarketIvLocalVolModelData_>& model, Matrix_<Cell_>* out) {
        *out = Fields(Required(model, "/model").Summary());
    }
    void MarketIvLocalVolModelData_Get_Carry(const Handle_<MarketIvLocalVolModelData_>& model, Matrix_<Cell_>* out) {
        *out = Rows(Required(model, "/model").CarryTerms());
    }
    void MarketIvLocalVolModelData_Get_Capabilities(const Handle_<MarketIvLocalVolModelData_>& model, Matrix_<Cell_>* out) {
        *out = Fields(Required(model, "/model").Capabilities());
    }
    void MarketIvLocalVolModelData_Get_Warnings(const Handle_<MarketIvLocalVolModelData_>& model, Matrix_<Cell_>* out) {
        *out = Rows(Required(model, "/model").Warnings());
    }
    void MarketIvLocalVolModelData_Get_ConstructionExecution(const Handle_<MarketIvLocalVolModelData_>& model, Matrix_<Cell_>* out) {
        *out = Fields(Required(model, "/model").ConstructionExecution());
    }
    void MarketIvLocalVolModelData_Get_Execution(const Handle_<ScriptProductData_>& product,
                                                 const Handle_<MarketIvLocalVolModelData_>& model,
                                                 const Handle_<StorableScriptValuationSettings_>& valuation,
                                                 const Handle_<StorableMonteCarloSettings_>& simulation,
                                                 Matrix_<Cell_>* out) {
        *out = Fields(InspectMarketIvLocalVolExecution(Required(product, "/product"), Required(model, "/model"),
                                                       valuation ? valuation->val_ : ScriptValuationSettings_{},
                                                       simulation ? simulation->val_ : MonteCarloSettings_{}));
    }
#ifdef _WIN32
    template <class R_>
    OPER_* WriteRefitRows(const OPER_* result,
                          const OPER_* destination,
                          void (*get)(const Handle_<R_>&, Matrix_<Cell_>*),
                          const char* function) {
        ENV_SEED_TYPE(ObjectAccess_);
        try {
            const auto handle = Excel::ToHandle<R_>(_env, result);
            Matrix_<Cell_> rows;
            get(handle, &rows);
            Excel::WriteRange(destination, rows);
            Excel::Retval_ out;
            out.Load(rows.Rows());
            return out.ToXloper();
        } catch (const std::exception& error) {
            return Excel::Error(error.what(), function);
        } catch (...) {
            return Excel::Error("Unknown error", function);
        }
    }
    extern "C" __declspec(dllexport) OPER_* xl_MarketIvScriptRefitRiskResult_Write_Rows(const OPER_* result, const OPER_* destination) {
        return WriteRefitRows(result, destination, &MarketIvScriptRefitRiskResult_Get_Rows, "MARKETIVSCRIPTREFITRISKRESULT.WRITE.ROWS");
    }
    extern "C" __declspec(dllexport) OPER_* xl_MarketIvScriptPortfolioRefitRiskResult_Write_Rows(const OPER_* result, const OPER_* destination) {
        return WriteRefitRows(result, destination, &MarketIvScriptPortfolioRefitRiskResult_Get_Rows,
                              "MARKETIVSCRIPTPORTFOLIOREFITRISKRESULT.WRITE.ROWS");
    }
    namespace {
        const auto registeredWriteRows = [] {
            Excel::RegisterCommand("xl_MarketIvScriptRefitRiskResult_Write_Rows", "MARKETIVSCRIPTREFITRISKRESULT.WRITE.ROWS",
                                   "Write result rows to a worksheet range with empty cells for missing values", "QQU", "result,destination",
                                   {"Script quote-refit result", "Destination range including the header"});
            Excel::RegisterCommand("xl_MarketIvScriptPortfolioRefitRiskResult_Write_Rows", "MARKETIVSCRIPTPORTFOLIOREFITRISKRESULT.WRITE.ROWS",
                                   "Write result rows to a worksheet range with empty cells for missing values", "QQU", "result,destination",
                                   {"Portfolio quote-refit result", "Destination range including the header"});
            return true;
        }();
    } // namespace
    namespace Excel {
        void ValidateMarketIvLocalVolSettingsInput(const OPER_* input) {
            try {
                ValidateMarketIvRange(input, "settings", true);
            } catch (const Exception_& error) {
                throw MarketIvLocalVolError_("InvalidMarketIvLocalVolRequest", "binding", "/settings", "typed two-column settings range",
                                             error.what());
            }
        }
    } // namespace Excel
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_Get_Capabilities_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_Get_Carry_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_Get_Configuration_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_Get_ConstructionExecution_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_Get_Execution_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_Get_Summary_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_Get_Warnings_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelData_New_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelSettings_Get_Configuration_public.inc>
#include <dal-excel/auto/MG_MarketIvLocalVolModelSettings_New_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptPortfolioRefitRequest_New_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptPortfolioRefitRiskResult_Get_BaseBlocks_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptPortfolioRefitRiskResult_Get_Execution_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptPortfolioRefitRiskResult_Get_Rows_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptPortfolioRefitRiskResult_New_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptRefitRequest_New_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptRefitRiskResult_Get_BaseBlocks_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptRefitRiskResult_Get_Execution_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptRefitRiskResult_Get_Rows_public.inc>
#include <dal-excel/auto/MG_MarketIvScriptRefitRiskResult_New_public.inc>
#endif
} // namespace Dal
