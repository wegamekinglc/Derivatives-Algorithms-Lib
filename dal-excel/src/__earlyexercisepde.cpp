#include "__earlyexercisepde.hpp"

#include <array>
#include <set>

#include "__earlyexercisepdeinput.hpp"
#include "__platform.hpp"
#include "__riskrequestinput.hpp"
#include "__riskrequestrows.hpp"

// clang-format off
/*IF--------------------------------------------------------------------------
public EarlyExercisePdeSettings_New
    Create immutable early exercise settings with native budgets
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "EarlyExercisePdeSettings_New; name");
+const Excel::ScriptSettingsInput_ normalized(xl_settings); xl_settings = normalized.Get();
+argName = "settings"; Excel::ValidateEarlyExercisePdeSettingsInput(xl_settings, "EarlyExercisePdeSettings_New");
&optional
settings is cell[][]+
    Two key/value columns; blank uses defaults
&outputs
settingsHandle is handle StorableEarlyExercisePdeSettings
    Owning settings
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeSettings_Get_Configuration
    Copy all early exercise settings
&inputs
settings is handle StorableEarlyExercisePdeSettings
    Settings handle
&outputs
configuration is cell[][]
    Header and canonical key/value rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeRequest_New
    Create an owning BS early exercise request
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "EarlyExercisePdeRequest_New; name");
+const Excel::ScriptSettingsInput_ normalized_contract(xl_contract); xl_contract = normalized_contract.Get();
+argName = "contract"; Excel::ValidateEarlyExercisePdeRange(xl_contract, "contract");
+const Excel::ScriptSettingsInput_ normalized_market(xl_market); xl_market = normalized_market.Get();
+argName = "market"; Excel::ValidateEarlyExercisePdeRange(xl_market, "market");
+const Excel::ScriptSettingsInput_ normalized_carry(xl_carry); xl_carry = normalized_carry.Get();
+argName = "carry"; Excel::ValidateEarlyExercisePdeRange(xl_carry, "carry");
+const Excel::ScriptSettingsInput_ normalized_exercise_dates(xl_exercise_dates); xl_exercise_dates = normalized_exercise_dates.Get();
+argName = "exercise_dates"; Excel::ValidateEarlyExercisePdeRange(xl_exercise_dates, "exercise_dates");
+xl_settings = Excel::ScriptScalarInput(xl_settings);
contract is cell[][]+
    EvaluationDate and MaturityDate integer Excel serials; Strike; OptionType; ExerciseStyle using snake_case keys
market is cell[][]+
    Spot and decimal Volatility using snake_case keys
carry is cell[][]+
    EndDate integer Excel serial / Rate / DividendYield; no header
&optional
exercise_dates is cell[][]+
    Single row or column of integer Excel date serials; required Bermudan; empty American
settings is handle StorableEarlyExercisePdeSettings
    Optional settings handle
&outputs
request is handle StorableEarlyExercisePdeRequest
    Copied contract and market
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeRequest_Get_Settings
    Copy request settings
&inputs
request is handle StorableEarlyExercisePdeRequest
    Request handle
&outputs
settings is handle StorableEarlyExercisePdeSettings
    Detached settings
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_New
    Price an early exercise option without recording AAD
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "EarlyExercisePdeResult_New; name");
request is handle StorableEarlyExercisePdeRequest
    Request handle
&outputs
result is handle StorableEarlyExercisePdeResult
    Owning result; inspect status before reading price
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_Request
    Copy the resolved request
&inputs
result is handle StorableEarlyExercisePdeResult
    Result handle
&outputs
request is handle StorableEarlyExercisePdeRequest
    Detached resolved request
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_Price
    Read price per unit underlying; fails if status is not SUCCESS
&inputs
result is handle StorableEarlyExercisePdeResult
    Result handle
&outputs
price is number
    Price in underlying quote units; numerical failure raises Error text
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeRequest_Get_Contract
    Copy early exercise Contract diagnostics
&inputs
request is handle StorableEarlyExercisePdeRequest
    Owning request handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeRequest_Get_Market
    Copy early exercise Market diagnostics
&inputs
request is handle StorableEarlyExercisePdeRequest
    Owning request handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeRequest_Get_Carry
    Copy early exercise Carry diagnostics
&inputs
request is handle StorableEarlyExercisePdeRequest
    Owning request handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeRequest_Get_ExerciseDates
    Copy early exercise ExerciseDates diagnostics
&inputs
request is handle StorableEarlyExercisePdeRequest
    Owning request handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_Summary
    Copy early exercise Summary diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_Grid
    Copy early exercise Grid diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_TimeGrid
    Copy early exercise TimeGrid diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_Steps
    Copy early exercise Steps diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_ExerciseLevels
    Copy early exercise ExerciseLevels diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_ExerciseRegions
    Copy early exercise ExerciseRegions diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_Execution
    Copy early exercise Execution diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public EarlyExercisePdeResult_Get_Failure
    Copy early exercise Failure diagnostics
&inputs
result is handle StorableEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header plus detached rows; unavailable values are blank; zero-based indices
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeRequest_New
    Create an owning market local volatility early exercise request
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeRequest_New; name");
+const Excel::ScriptSettingsInput_ normalized_contract(xl_contract); xl_contract = normalized_contract.Get();
+argName = "contract"; Excel::ValidateEarlyExercisePdeRange(xl_contract, "contract");
+const Excel::ScriptSettingsInput_ normalized_exercise_dates(xl_exercise_dates); xl_exercise_dates = normalized_exercise_dates.Get();
+argName = "exercise_dates"; Excel::ValidateEarlyExercisePdeRange(xl_exercise_dates, "exercise_dates");
+xl_settings = Excel::ScriptScalarInput(xl_settings);
+xl_max_coefficient_evaluations = Excel::ScriptScalarInput(xl_max_coefficient_evaluations);
contract is cell[][]+
    Evaluation and maturity dates, strike, option type and exercise style
grid is handle StorableMarketIvDupireResult
    Certified Dupire market grid
&optional
exercise_dates is cell[][]+
    Integer Excel date serials; required for Bermudan; blank for American
settings is handle StorableEarlyExercisePdeSettings
    Optional settings handle
max_coefficient_evaluations is cell
    Maximum interior-node operator evaluations; blank uses default
&outputs
request is handle StorableMarketIvEarlyExercisePdeRequest
    Copied contract and immutable market grid
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_New
    Price an early exercise option using market local volatility
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeResult_New; name");
request is handle StorableMarketIvEarlyExercisePdeRequest
    Owning request handle
&outputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning pricing result
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_Price
    Read price if the rollback succeeded
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
price is number
    Price per unit underlying
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_Summary
    Create a detached price, status, source-domain and extrapolation summary
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_Grid
    Copy spot and value rows
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_TimeGrid
    Copy rollback times, scheduled events and carry knots
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_Steps
    Copy numerical residual and iteration diagnostics
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_ExerciseLevels
    Copy exercise diagnostic layers
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_ExerciseRegions
    Copy exercise contact regions
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_Execution
    Copy step, solve, coefficient and memory usage
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeResult_Get_Failure
    Copy numerical failure details
&inputs
result is handle StorableMarketIvEarlyExercisePdeResult
    Owning result handle
&outputs
table is cell[][]
    Header and detached diagnostic rows
-IF-------------------------------------------------------------------------*/

// clang-format on

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeQuoteRiskRequest_New
    Create an owning market local volatility early exercise quote risk request
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeQuoteRiskRequest_New; name");
+const Excel::ScriptSettingsInput_ normalized_contract(xl_contract); xl_contract = normalized_contract.Get();
+argName = "contract"; Excel::ValidateEarlyExercisePdeRange(xl_contract, "contract");
+const Excel::ScriptSettingsInput_ normalized_dates(xl_dates); xl_dates = normalized_dates.Get();
+argName = "dates"; Excel::ValidateEarlyExercisePdeRange(xl_dates, "dates");
+const Excel::ScriptSettingsInput_ normalized_quote_steps(xl_quote_steps); xl_quote_steps = normalized_quote_steps.Get();
+argName = "quote_steps"; Excel::ValidateEarlyExercisePdeRange(xl_quote_steps, "quote_steps");
+const Excel::ScriptSettingsInput_ normalized_budget(xl_budget); xl_budget = normalized_budget.Get();
+argName = "budget"; Excel::ValidateEarlyExercisePdeRange(xl_budget, "budget");
+xl_settings = Excel::ScriptScalarInput(xl_settings);
contract is cell[][]+
    Evaluation and maturity dates, strike, option type and exercise style
snapshot is handle StorableMarketIvCalibrationSnapshot
    Certified market IV snapshot
grid is handle StorableMarketIvDupireRequest
    Dupire grid axes and settings
quote_steps is cell[][]+
    Quote ID and bump in decimal IV or premium, without a header
budget is cell[][]+
    Five required positive work limits as key and value rows
&optional
dates is cell[][]+
    Integer Excel exercise dates
settings is handle StorableEarlyExercisePdeSettings
    Optional PDE settings
&outputs
request is handle StorableMarketIvEarlyExercisePdeQuoteRiskRequest
    Owning quote risk request
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeQuoteRiskResult_New
    Refit and reprice both sides of two bumps on a shared time grid
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeQuoteRiskResult_New; name");
request is handle StorableMarketIvEarlyExercisePdeQuoteRiskRequest
    Owning quote risk request
&outputs
result is handle StorableMarketIvEarlyExercisePdeQuoteRiskResult
    Owning quote risk result
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary
    Read overall status and base diagnostics
&inputs
result is handle StorableMarketIvEarlyExercisePdeQuoteRiskResult
    Owning quote risk result
&outputs
table is cell[][]
    Summary key and value rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution
    Read planned and actual quote risk work
&inputs
result is handle StorableMarketIvEarlyExercisePdeQuoteRiskResult
    Owning quote risk result
&outputs
table is cell[][]
    Work key and value rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeQuoteRiskResult_Get_TimeGrid
    Read the shared time grid and event markers
&inputs
result is handle StorableMarketIvEarlyExercisePdeQuoteRiskResult
    Owning quote risk result
&outputs
table is cell[][]
    Common time grid
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdeQuoteRiskResult_Get_Rows
    Read both bump sizes, prices, slopes and failure stages in quote order
&inputs
result is handle StorableMarketIvEarlyExercisePdeQuoteRiskResult
    Owning quote risk result
&outputs
table is cell[][]
    Header and one row per selected quote
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New
    Share quote refits across weighted early exercise contracts
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New; name");
+const Excel::ScriptSettingsInput_ normalized_trades(xl_trades); xl_trades = normalized_trades.Get();
+argName = "trades"; Excel::ValidateEarlyExercisePdeRange(xl_trades, "trades");
+const Excel::ScriptSettingsInput_ normalized_quote_steps(xl_quote_steps); xl_quote_steps = normalized_quote_steps.Get();
+argName = "quote_steps"; Excel::ValidateEarlyExercisePdeRange(xl_quote_steps, "quote_steps");
+const Excel::ScriptSettingsInput_ normalized_budget(xl_budget); xl_budget = normalized_budget.Get();
+argName = "budget"; Excel::ValidateEarlyExercisePdeRange(xl_budget, "budget");
+xl_settings = Excel::ScriptScalarInput(xl_settings);
trades is cell[][]+
    ID, weight, evaluation and maturity dates, strike, option type, style and exercise dates
snapshot is handle StorableMarketIvCalibrationSnapshot
    Certified market IV snapshot
grid is handle StorableMarketIvDupireRequest
    Dupire grid axes and settings
quote_steps is cell[][]+
    Quote ID and bump in decimal IV or premium, without a header
budget is cell[][]+
    Five required positive work limits as key and value rows
&optional
settings is handle StorableEarlyExercisePdeSettings
    Optional PDE settings
&outputs
request is handle StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest
    Owning quote risk request
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New
    Evaluate trade and weighted portfolio market IV quote risk
&inputs
name is string
    Object name
+argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New; name");
request is handle StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest
    Owning quote risk request
&outputs
result is handle StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult
    Owning quote risk result
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Execution
    Read planned and actual quote risk work
&inputs
result is handle StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult
    Owning quote risk result
&outputs
table is cell[][]
    Work key and value rows
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid
    Read the common time grid for one portfolio trade
&inputs
result is handle StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult
    Owning quote risk result
+argName = "trade_id"; Excel::ValidateRiskRequestText(xl_trade_id, "trade_id");
trade_id is string
    Portfolio trade ID
&outputs
table is cell[][]
    Common time grid
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Rows
    Read both bump sizes, prices, slopes and failure stages in quote order
&inputs
result is handle StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult
    Owning quote risk result
&outputs
table is cell[][]
    Trade rows and weighted portfolio rows with base and side diagnostics
-IF-------------------------------------------------------------------------*/
// clang-format on

namespace Dal {
    namespace {
        template <class T_> const T_& Checked(const Handle_<Excel::StorableRiskValue_<T_>>& value) {
            REQUIRE(value, "InvalidEarlyExercisePdeRequest; handle must be nonnull");
            return value->val_;
        }
        void Name(const String_& name) { REQUIRE(name.find('\0') == String_::npos, "InvalidEarlyExercisePdeRequest; name; embedded NUL"); }
        double Number(const Cell_& cell, const String_& context) {
            const auto* value = std::get_if<double>(&cell.val_);
            REQUIRE(value && std::isfinite(*value),
                    "InvalidEarlyExercisePdeRequest; " + context + "; expected finite number excluding bool, dates and text");
            return *value;
        }
        Date_ DateCell(const Cell_& cell, const String_& context) {
            const double value = Number(cell, context);
            REQUIRE(std::trunc(value) == value && value >= Date::ToExcel(Date::Minimum()) && value <= Date::ToExcel(Date::Maximum()),
                    "InvalidEarlyExercisePdeRequest; " + context + "; expected valid integer Excel date serial");
            return Date::FromExcel(static_cast<int>(value));
        }
        bool EmptyRange(const Matrix_<Cell_>& rows) {
            return std::all_of(rows.begin(), rows.end(), [](const auto& cell) { return Cell::IsEmpty(cell); });
        }
        template <class F_> std::set<String_> Rows(const Matrix_<Cell_>& rows, const char* field, bool optional, F_ consumeRow) {
            std::set<String_> seen;
            if (EmptyRange(rows)) {
                REQUIRE(optional, String_("InvalidEarlyExercisePdeRequest; ") + field + "; required table is empty");
                return seen;
            }
            REQUIRE(rows.Cols() == 2, String_("InvalidEarlyExercisePdeRequest; ") + field + "; expected two columns");
            for (int row = 0; row < rows.Rows(); ++row) {
                const auto context = Excel::ScriptSettingLocation("EarlyExercisePde", field, row + 1, 2);
                const auto key = Excel::TextValue(rows(row, 0), context + "; key; ");
                REQUIRE(seen.insert(key).second, context + "; duplicate key " + key);
                consumeRow(key, rows(row, 1), context + "; " + key);
            }
            return seen;
        }
        template <class T_> struct SettingField_ {
            const char* key_;
            T_ EarlyExercisePdeSettings_::* member_;
        };
        const std::array<SettingField_<double>, 5> REAL_FIELDS = {
            {{"theta", &EarlyExercisePdeSettings_::theta_},
             {"penalty_factor", &EarlyExercisePdeSettings_::penaltyFactor_},
             {"absolute_tolerance", &EarlyExercisePdeSettings_::absoluteTolerance_},
             {"relative_tolerance", &EarlyExercisePdeSettings_::relativeTolerance_},
             {"linear_backward_error_limit", &EarlyExercisePdeSettings_::linearBackwardErrorLimit_}}};
        const std::array<SettingField_<int>, 5> INT_FIELDS = {{{"grid_points", &EarlyExercisePdeSettings_::gridPoints_},
                                                               {"ordinary_steps", &EarlyExercisePdeSettings_::ordinarySteps_},
                                                               {"rannacher_intervals", &EarlyExercisePdeSettings_::rannacherIntervals_},
                                                               {"max_iterations_per_step", &EarlyExercisePdeSettings_::maxIterationsPerStep_},
                                                               {"max_actual_steps", &EarlyExercisePdeSettings_::maxActualSteps_}}};
        const std::array<SettingField_<size_t>, 3> SIZE_FIELDS = {
            {{"max_work_units", &EarlyExercisePdeSettings_::maxWorkUnits_},
             {"numeric_payload_budget_bytes", &EarlyExercisePdeSettings_::numericPayloadBudgetBytes_},
             {"workspace_budget_bytes", &EarlyExercisePdeSettings_::workspaceBudgetBytes_}}};
        template <class T_>
        bool SetField(const String_& key, const Cell_& cell, const String_& context, const T_& fields, EarlyExercisePdeSettings_* settings) {
            for (const auto& field : fields) {
                if (key != field.key_)
                    continue;
                using Value_ = std::decay_t<decltype(settings->*(field.member_))>;
                if constexpr (std::is_same_v<Value_, double>)
                    settings->*(field.member_) = Number(cell, context);
                else {
                    const size_t value = Excel::PayloadBudget(cell, context, key.c_str());
                    REQUIRE(value <= static_cast<size_t>((std::numeric_limits<Value_>::max)()), context + "; integer out of range");
                    settings->*(field.member_) = static_cast<Value_>(value);
                }
                return true;
            }
            return false;
        }
        Cell_ ValueCell(double x) { return Cell_(x); }
        Cell_ ValueCell(int x) { return Cell_(double(x)); }
        Cell_ ValueCell(size_t x) {
            REQUIRE(x <= size_t(9007199254740991ULL), "EarlyExercisePde getter; integer cannot be represented exactly by Excel");
            return Cell_(double(x));
        }
        Cell_ ValueCell(bool x) { return Cell_(x); }
        Cell_ ValueCell(Date_ x) { return Cell_(double(Date::ToExcel(x))); }
        Cell_ ValueCell(const char* x) { return Cell_(x); }
        Cell_ ValueCell(const String_& x) { return Cell_(x); }
        template <class T_> Cell_ ValueCell(const std::optional<T_>& x) { return x ? ValueCell(*x) : Cell_(); }
        Matrix_<Cell_> Table(size_t rows, std::initializer_list<const char*> headers) {
            REQUIRE(rows < 1048576 && headers.size() <= 16384, "EarlyExercisePde getter; table plus header exceeds worksheet limits");
            Matrix_<Cell_> result(static_cast<int>(rows) + 1, static_cast<int>(headers.size()));
            int col = 0;
            for (const auto* name : headers)
                result(0, col++) = name;
            return result;
        }
        Matrix_<Cell_> Fields(const Vector_<std::pair<String_, Cell_>>& fields) {
            auto result = Table(fields.size(), {"Key", "Value"});
            for (size_t i = 0; i < fields.size(); ++i) {
                result(static_cast<int>(i) + 1, 0) = fields[i].first;
                result(static_cast<int>(i) + 1, 1) = fields[i].second;
            }
            return result;
        }
        void Required(const std::set<String_>& seen, std::initializer_list<const char*> keys, const char* field) {
            for (const auto* key : keys)
                REQUIRE(seen.count(key), String_("InvalidEarlyExercisePdeRequest; ") + field + "." + key + "; missing required key");
        }
        void ReadContractField(EarlyExercisePdeContract_* c, const String_& key, const Cell_& cell, const String_& context) {
            if (key == "evaluation_date")
                c->evaluationDate_ = DateCell(cell, context);
            else if (key == "maturity_date")
                c->maturityDate_ = DateCell(cell, context);
            else if (key == "strike")
                c->strike_ = Number(cell, context);
            else if (key == "option_type") {
                const auto text = Excel::TextValue(cell, context);
                REQUIRE(text == "CALL" || text == "PUT", context + "; expected CALL or PUT");
                c->optionType_ = OptionType_(text);
            } else if (key == "exercise_style") {
                const auto text = Excel::TextValue(cell, context);
                REQUIRE(text == "BERMUDAN" || text == "AMERICAN", context + "; expected BERMUDAN or AMERICAN");
                c->exerciseStyle_ = EarlyExerciseStyle_(text);
            } else
                THROW(context + "; unknown contract key");
        }
        void ReadMarketField(EarlyExercisePdeMarket_* market, const String_& key, const Cell_& cell, const String_& context) {
            if (key == "spot")
                market->spot_ = Number(cell, context);
            else if (key == "volatility")
                market->volatility_ = Number(cell, context);
            else
                THROW(context + "; unknown market key");
        }
        Vector_<EarlyExercisePdeCarrySegment_> ReadCarry(const Matrix_<Cell_>& carry) {
            Vector_<EarlyExercisePdeCarrySegment_> result;
            REQUIRE(carry.Cols() == 3 && carry.Rows() > 0, "InvalidEarlyExercisePdeRequest; carry; expected nonempty three-column rectangle");
            result.reserve(carry.Rows());
            for (int row = 0; row < carry.Rows(); ++row) {
                const auto context = Excel::ScriptSettingLocation("EarlyExercisePdeRequest_New", "carry", row + 1, 1);
                result.push_back({DateCell(carry(row, 0), context), Number(carry(row, 1), context + "; column=2 rate"),
                                  Number(carry(row, 2), context + "; column=3 dividend_yield")});
            }
            return result;
        }
        Vector_<Date_> ReadExerciseDates(const Matrix_<Cell_>& dates) {
            Vector_<Date_> result;
            if (!EmptyRange(dates)) {
                REQUIRE(dates.Rows() == 1 || dates.Cols() == 1, "InvalidEarlyExercisePdeRequest; exercise_dates; expected single row or column");
                const int count = std::max(dates.Rows(), dates.Cols());
                result.reserve(count);
                for (int i = 0; i < count; ++i)
                    result.push_back(
                        DateCell(dates(dates.Rows() == 1 ? 0 : i, dates.Rows() == 1 ? i : 0), "exercise_dates[" + String_(std::to_string(i)) + "]"));
            }
            return result;
        }
        EarlyExercisePdeContract_ ReadContract(const Matrix_<Cell_>& contract, const Matrix_<Cell_>& dates) {
            EarlyExercisePdeContract_ result;
            const auto seen = Rows(contract, "contract", false, [&](const String_& key, const Cell_& cell, const String_& context) {
                ReadContractField(&result, key, cell, context);
            });
            Required(seen, {"evaluation_date", "maturity_date", "strike", "option_type", "exercise_style"}, "contract");
            result.exerciseDates_ = ReadExerciseDates(dates);
            return result;
        }
    } // namespace

    void EarlyExercisePdeSettings_New(const String_& name, const Matrix_<Cell_>& rows, Handle_<StorableEarlyExercisePdeSettings_>* output) {
        Name(name);
        EarlyExercisePdeSettings_ value;
        Rows(rows, "settings", true, [&](const String_& key, const Cell_& cell, const String_& context) {
            if (key == "upper") {
                value.upper_ = Cell::IsEmpty(cell) ? std::nullopt : std::optional<double>(Number(cell, context));
                return;
            }
            REQUIRE(SetField(key, cell, context, REAL_FIELDS, &value) || SetField(key, cell, context, INT_FIELDS, &value) ||
                        SetField(key, cell, context, SIZE_FIELDS, &value),
                    context + "; unknown settings key");
        });
        ValidateEarlyExercisePdeSettings(value);
        output->reset(new StorableEarlyExercisePdeSettings_(name, std::move(value)));
    }
    void EarlyExercisePdeSettings_Get_Configuration(const Handle_<StorableEarlyExercisePdeSettings_>& settings, Matrix_<Cell_>* output) {
        const auto& value = Checked(settings);
        *output = Fields({{"grid_points", ValueCell(value.gridPoints_)},
                          {"upper", ValueCell(value.upper_)},
                          {"ordinary_steps", ValueCell(value.ordinarySteps_)},
                          {"theta", ValueCell(value.theta_)},
                          {"rannacher_intervals", ValueCell(value.rannacherIntervals_)},
                          {"penalty_factor", ValueCell(value.penaltyFactor_)},
                          {"absolute_tolerance", ValueCell(value.absoluteTolerance_)},
                          {"relative_tolerance", ValueCell(value.relativeTolerance_)},
                          {"linear_backward_error_limit", ValueCell(value.linearBackwardErrorLimit_)},
                          {"max_iterations_per_step", ValueCell(value.maxIterationsPerStep_)},
                          {"max_actual_steps", ValueCell(value.maxActualSteps_)},
                          {"max_work_units", ValueCell(value.maxWorkUnits_)},
                          {"numeric_payload_budget_bytes", ValueCell(value.numericPayloadBudgetBytes_)},
                          {"workspace_budget_bytes", ValueCell(value.workspaceBudgetBytes_)}});
    }
    void EarlyExercisePdeRequest_New(const String_& name,
                                     const Matrix_<Cell_>& contract,
                                     const Matrix_<Cell_>& market,
                                     const Matrix_<Cell_>& carry,
                                     const Matrix_<Cell_>& dates,
                                     const Handle_<StorableEarlyExercisePdeSettings_>& settings,
                                     Handle_<StorableEarlyExercisePdeRequest_>* output) {
        Name(name);
        EarlyExercisePdeRequest_ value;
        value.settings_ = settings ? settings->val_ : EarlyExercisePdeSettings_();
        value.contract_ = ReadContract(contract, dates);
        const auto seenMarket = Rows(market, "market", false, [&](const String_& key, const Cell_& cell, const String_& context) {
            ReadMarketField(&value.market_, key, cell, context);
        });
        Required(seenMarket, {"spot", "volatility"}, "market");
        value.market_.carry_ = ReadCarry(carry);
        ValidateEarlyExercisePdeRequest(value);
        output->reset(new StorableEarlyExercisePdeRequest_(name, std::move(value)));
    }
    void EarlyExercisePdeRequest_Get_Settings(const Handle_<StorableEarlyExercisePdeRequest_>& request,
                                              Handle_<StorableEarlyExercisePdeSettings_>* output) {
        output->reset(new StorableEarlyExercisePdeSettings_("", Checked(request).settings_));
    }
    void EarlyExercisePdeRequest_Get_Contract(const Handle_<StorableEarlyExercisePdeRequest_>& request, Matrix_<Cell_>* output) {
        const auto& c = Checked(request).contract_;
        *output = Fields({{"evaluation_date", ValueCell(c.evaluationDate_)},
                          {"maturity_date", ValueCell(c.maturityDate_)},
                          {"strike", ValueCell(c.strike_)},
                          {"option_type", ValueCell(c.optionType_.String())},
                          {"exercise_style", ValueCell(c.exerciseStyle_.String())}});
    }
    void EarlyExercisePdeRequest_Get_Market(const Handle_<StorableEarlyExercisePdeRequest_>& request, Matrix_<Cell_>* output) {
        const auto& m = Checked(request).market_;
        *output = Fields({{"spot", ValueCell(m.spot_)}, {"volatility", ValueCell(m.volatility_)}});
    }
    void EarlyExercisePdeRequest_Get_Carry(const Handle_<StorableEarlyExercisePdeRequest_>& request, Matrix_<Cell_>* output) {
        const auto& carry = Checked(request).market_.carry_;
        auto result = Table(carry.size(), {"EndDate", "Rate", "DividendYield"});
        for (size_t i = 0; i < carry.size(); ++i) {
            result(static_cast<int>(i) + 1, 0) = ValueCell(carry[i].endDate_);
            result(static_cast<int>(i) + 1, 1) = carry[i].rate_;
            result(static_cast<int>(i) + 1, 2) = carry[i].dividendYield_;
        }
        *output = std::move(result);
    }
    void EarlyExercisePdeRequest_Get_ExerciseDates(const Handle_<StorableEarlyExercisePdeRequest_>& request, Matrix_<Cell_>* output) {
        const auto& dates = Checked(request).contract_.exerciseDates_;
        auto result = Table(dates.size(), {"ExerciseDate"});
        for (size_t i = 0; i < dates.size(); ++i)
            result(static_cast<int>(i) + 1, 0) = ValueCell(dates[i]);
        *output = std::move(result);
    }
    void EarlyExercisePdeResult_New(const String_& name,
                                    const Handle_<StorableEarlyExercisePdeRequest_>& request,
                                    Handle_<StorableEarlyExercisePdeResult_>* output) {
        Name(name);
        output->reset(new StorableEarlyExercisePdeResult_(name, EvaluateEarlyExercisePde(Checked(request))));
    }
    void EarlyExercisePdeResult_Get_Request(const Handle_<StorableEarlyExercisePdeResult_>& result,
                                            Handle_<StorableEarlyExercisePdeRequest_>* output) {
        output->reset(new StorableEarlyExercisePdeRequest_("", Checked(result).Request()));
    }
    void EarlyExercisePdeResult_Get_Price(const Handle_<StorableEarlyExercisePdeResult_>& result, double* output) {
        *output = Checked(result).Price();
    }
    namespace {
        template <class R_> Vector_<std::pair<String_, Cell_>> SummaryFields(const R_& r, const EarlyExercisePdeSettings_& settings) {
            const auto& e = r.Execution();
            return {{"Status", ValueCell(r.Status().String())},
                    {"IsSuccess", ValueCell(r.IsSuccess())},
                    {"Method", ValueCell(r.Method())},
                    {"Price", r.IsSuccess() ? ValueCell(r.Price()) : Cell_()},
                    {"PriceUnit", ValueCell("price per unit underlying")},
                    {"AbsoluteTolerance", ValueCell(settings.absoluteTolerance_)},
                    {"RelativeTolerance", ValueCell(settings.relativeTolerance_)},
                    {"MaxLinearBackwardError", ValueCell(e.maxLinearBackwardError_)},
                    {"MaxComplementarityResidual", ValueCell(e.maxComplementarityResidual_)}};
        }
        template <class R_> void RenderGrid(const R_& r, Matrix_<Cell_>* output) {
            auto cells = Table(r.Grid().size(), {"NodeIndex", "Spot", "Value"});
            for (size_t i = 0; i < r.Grid().size(); ++i) {
                cells(static_cast<int>(i) + 1, 0) = ValueCell(i);
                cells(static_cast<int>(i) + 1, 1) = r.Grid()[i];
                if (r.IsSuccess())
                    cells(static_cast<int>(i) + 1, 2) = r.Values()[i];
            }
            *output = std::move(cells);
        }
        void RenderTimeGrid(const Vector_<EarlyExercisePdeTimeNode_>& rows, Matrix_<Cell_>* output) {
            auto cells = Table(rows.size(), {"TimeIndex", "TimeYears", "CalendarDate", "IsExerciseDate", "IsCarryKnot", "IsMaturity"});
            for (size_t i = 0; i < rows.size(); ++i) {
                cells(static_cast<int>(i) + 1, 0) = ValueCell(i);
                cells(static_cast<int>(i) + 1, 1) = ValueCell(rows[i].timeYears_);
                cells(static_cast<int>(i) + 1, 2) = ValueCell(rows[i].calendarDate_);
                cells(static_cast<int>(i) + 1, 3) = ValueCell(rows[i].isExerciseDate_);
                cells(static_cast<int>(i) + 1, 4) = ValueCell(rows[i].isCarryKnot_);
                cells(static_cast<int>(i) + 1, 5) = ValueCell(rows[i].isMaturity_);
            }
            *output = std::move(cells);
        }
        void RenderSteps(const Vector_<EarlyExercisePdeStepDiagnostic_>& rows, Matrix_<Cell_>* output) {
            auto cells = Table(rows.size(), {"rollback_step", "source_time_index", "time_index", "solve_count", "dt", "theta", "iteration_change",
                                             "damped", "projection", "completed", "linear_backward_error", "projection_change", "projection_residual",
                                             "obstacle_violation", "dual_violation", "complementarity_residual", "normalized_obstacle_violation",
                                             "normalized_dual_violation", "normalized_complementarity_residual"});
            for (size_t i = 0; i < rows.size(); ++i) {
                cells(static_cast<int>(i) + 1, 0) = ValueCell(rows[i].rollbackStep_);
                cells(static_cast<int>(i) + 1, 1) = ValueCell(rows[i].sourceTimeIndex_);
                cells(static_cast<int>(i) + 1, 2) = ValueCell(rows[i].timeIndex_);
                cells(static_cast<int>(i) + 1, 3) = ValueCell(rows[i].solveCount_);
                cells(static_cast<int>(i) + 1, 4) = ValueCell(rows[i].dt_);
                cells(static_cast<int>(i) + 1, 5) = ValueCell(rows[i].theta_);
                cells(static_cast<int>(i) + 1, 6) = ValueCell(rows[i].iterationChange_);
                cells(static_cast<int>(i) + 1, 7) = ValueCell(rows[i].damped_);
                cells(static_cast<int>(i) + 1, 8) = ValueCell(rows[i].projection_);
                cells(static_cast<int>(i) + 1, 9) = ValueCell(rows[i].completed_);
                cells(static_cast<int>(i) + 1, 10) = ValueCell(rows[i].linearBackwardError_);
                cells(static_cast<int>(i) + 1, 11) = ValueCell(rows[i].projectionChange_);
                cells(static_cast<int>(i) + 1, 12) = ValueCell(rows[i].projectionResidual_);
                cells(static_cast<int>(i) + 1, 13) = ValueCell(rows[i].obstacleViolation_);
                cells(static_cast<int>(i) + 1, 14) = ValueCell(rows[i].dualViolation_);
                cells(static_cast<int>(i) + 1, 15) = ValueCell(rows[i].complementarityResidual_);
                cells(static_cast<int>(i) + 1, 16) = ValueCell(rows[i].normalizedObstacleViolation_);
                cells(static_cast<int>(i) + 1, 17) = ValueCell(rows[i].normalizedDualViolation_);
                cells(static_cast<int>(i) + 1, 18) = ValueCell(rows[i].normalizedComplementarityResidual_);
            }
            *output = std::move(cells);
        }
        void RenderExerciseLevels(const Vector_<EarlyExercisePdeExerciseLevel_>& rows, Matrix_<Cell_>* output) {
            auto cells = Table(rows.size(), {"time_index", "calendar_date", "region_offset", "region_count", "epsilon", "kind"});
            for (size_t i = 0; i < rows.size(); ++i) {
                cells(static_cast<int>(i) + 1, 0) = ValueCell(rows[i].timeIndex_);
                cells(static_cast<int>(i) + 1, 1) = ValueCell(rows[i].calendarDate_);
                cells(static_cast<int>(i) + 1, 2) = ValueCell(rows[i].regionOffset_);
                cells(static_cast<int>(i) + 1, 3) = ValueCell(rows[i].regionCount_);
                cells(static_cast<int>(i) + 1, 4) = ValueCell(rows[i].epsilon_);
                cells(static_cast<int>(i) + 1, 5) = ValueCell(rows[i].kind_.String());
            }
            *output = std::move(cells);
        }
        void RenderExerciseRegions(const Vector_<EarlyExercisePdeExerciseRegion_>& rows, Matrix_<Cell_>* output) {
            auto cells = Table(rows.size(), {"time_index", "region_index", "first_node", "last_node", "left_clipped", "right_clipped"});
            for (size_t i = 0; i < rows.size(); ++i) {
                cells(static_cast<int>(i) + 1, 0) = ValueCell(rows[i].timeIndex_);
                cells(static_cast<int>(i) + 1, 1) = ValueCell(rows[i].regionIndex_);
                cells(static_cast<int>(i) + 1, 2) = ValueCell(rows[i].firstNode_);
                cells(static_cast<int>(i) + 1, 3) = ValueCell(rows[i].lastNode_);
                cells(static_cast<int>(i) + 1, 4) = ValueCell(rows[i].leftClipped_);
                cells(static_cast<int>(i) + 1, 5) = ValueCell(rows[i].rightClipped_);
            }
            *output = std::move(cells);
        }
        Vector_<std::pair<String_, Cell_>> ExecutionFields(const EarlyExercisePdeExecution_& e) {
            return {{"planned_steps", ValueCell(e.plannedSteps_)},
                    {"actual_steps", ValueCell(e.actualSteps_)},
                    {"completed_steps", ValueCell(e.completedSteps_)},
                    {"base_steps", ValueCell(e.baseSteps_)},
                    {"damping_added_steps", ValueCell(e.dampingAddedSteps_)},
                    {"stability_added_steps", ValueCell(e.stabilityAddedSteps_)},
                    {"effective_rannacher_intervals", ValueCell(e.effectiveRannacherIntervals_)},
                    {"max_iterations", ValueCell(e.maxIterations_)},
                    {"upwind_rows", ValueCell(e.upwindRows_)},
                    {"total_solves", ValueCell(e.totalSolves_)},
                    {"work_units", ValueCell(e.workUnits_)},
                    {"planned_region_capacity", ValueCell(e.plannedRegionCapacity_)},
                    {"region_capacity", ValueCell(e.regionCapacity_)},
                    {"planned_numeric_payload_bytes", ValueCell(e.plannedNumericPayloadBytes_)},
                    {"planned_workspace_bytes", ValueCell(e.plannedWorkspaceBytes_)},
                    {"numeric_payload_bytes", ValueCell(e.numericPayloadBytes_)},
                    {"peak_workspace_bytes", ValueCell(e.peakWorkspaceBytes_)},
                    {"epsilon", ValueCell(e.epsilon_)},
                    {"max_linear_backward_error", ValueCell(e.maxLinearBackwardError_)},
                    {"max_obstacle_violation", ValueCell(e.maxObstacleViolation_)},
                    {"max_dual_violation", ValueCell(e.maxDualViolation_)},
                    {"max_complementarity_residual", ValueCell(e.maxComplementarityResidual_)}};
        }
        void RenderFailure(const std::optional<EarlyExercisePdeFailure_>& failure, Matrix_<Cell_>* output) {
            if (!failure) {
                *output = Table(0, {"Key", "Value"});
                return;
            }
            const auto& f = *failure;
            *output = Fields({{"status", ValueCell(f.status_.String())},
                              {"reason", ValueCell(f.reason_)},
                              {"time_index", ValueCell(f.timeIndex_)},
                              {"iteration", ValueCell(f.iteration_)},
                              {"calendar_date", ValueCell(f.calendarDate_)},
                              {"node", ValueCell(f.node_)},
                              {"residual", ValueCell(f.residual_)},
                              {"threshold", ValueCell(f.threshold_)},
                              {"work_units", ValueCell(f.workUnits_)}});
        }
    } // namespace
    void EarlyExercisePdeResult_Get_Summary(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        const auto& value = Checked(result);
        *output = Fields(SummaryFields(value, value.Request().settings_));
    }
    void EarlyExercisePdeResult_Get_Grid(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderGrid(Checked(result), output);
    }
    void EarlyExercisePdeResult_Get_TimeGrid(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderTimeGrid(Checked(result).TimeGrid(), output);
    }
    void EarlyExercisePdeResult_Get_Steps(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderSteps(Checked(result).StepDiagnostics(), output);
    }
    void EarlyExercisePdeResult_Get_ExerciseLevels(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderExerciseLevels(Checked(result).ExerciseLevels(), output);
    }
    void EarlyExercisePdeResult_Get_ExerciseRegions(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderExerciseRegions(Checked(result).ExerciseRegions(), output);
    }
    void EarlyExercisePdeResult_Get_Execution(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        *output = Fields(ExecutionFields(Checked(result).Execution()));
    }
    void EarlyExercisePdeResult_Get_Failure(const Handle_<StorableEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderFailure(Checked(result).Failure(), output);
    }

    void MarketIvEarlyExercisePdeRequest_New(const String_& name,
                                             const Matrix_<Cell_>& contract,
                                             const Handle_<StorableMarketIvDupireResult_>& grid,
                                             const Matrix_<Cell_>& dates,
                                             const Handle_<StorableEarlyExercisePdeSettings_>& settings,
                                             const Cell_& maxCoefficientEvaluations,
                                             Handle_<StorableMarketIvEarlyExercisePdeRequest_>* output) {
        Name(name);
        MarketIvEarlyExercisePdeRequest_ value{ReadContract(contract, dates), Checked(grid), settings ? settings->val_ : EarlyExercisePdeSettings_()};
        if (!Cell::IsEmpty(maxCoefficientEvaluations))
            value.maxCoefficientEvaluations_ =
                Excel::PayloadBudget(maxCoefficientEvaluations, "MarketIvEarlyExercisePdeRequest_New", "max_coefficient_evaluations");
        ValidateMarketIvEarlyExercisePdeRequest(value);
        output->reset(new StorableMarketIvEarlyExercisePdeRequest_(name, std::move(value)));
    }
    void MarketIvEarlyExercisePdeResult_New(const String_& name,
                                            const Handle_<StorableMarketIvEarlyExercisePdeRequest_>& request,
                                            Handle_<StorableMarketIvEarlyExercisePdeResult_>* output) {
        Name(name);
        output->reset(new StorableMarketIvEarlyExercisePdeResult_(name, EvaluateMarketIvEarlyExercisePde(Checked(request))));
    }
    void MarketIvEarlyExercisePdeResult_Get_Price(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, double* output) {
        *output = Checked(result).Price();
    }
    void MarketIvEarlyExercisePdeResult_Get_Summary(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        const auto& r = Checked(result);
        auto fields = SummaryFields(r, r.Settings());
        fields.Append(Vector_<std::pair<String_, Cell_>>{{"ExtendsVolToTimeZero", ValueCell(r.ExtendsVolToTimeZero())},
                                                         {"ExtendsVolBelowGrid", ValueCell(r.ExtendsVolBelowGrid())},
                                                         {"ExtendsVolAboveGrid", ValueCell(r.ExtendsVolAboveGrid())},
                                                         {"SpotGridUpper", ValueCell(r.Grid().back())},
                                                         {"SourceTimeEnd", ValueCell(r.Source().Request().times_.back())}});
        *output = Fields(fields);
    }
    void MarketIvEarlyExercisePdeResult_Get_Grid(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderGrid(Checked(result), output);
    }
    void MarketIvEarlyExercisePdeResult_Get_TimeGrid(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderTimeGrid(Checked(result).TimeGrid(), output);
    }
    void MarketIvEarlyExercisePdeResult_Get_Steps(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderSteps(Checked(result).StepDiagnostics(), output);
    }
    void MarketIvEarlyExercisePdeResult_Get_ExerciseLevels(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderExerciseLevels(Checked(result).ExerciseLevels(), output);
    }
    void MarketIvEarlyExercisePdeResult_Get_ExerciseRegions(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderExerciseRegions(Checked(result).ExerciseRegions(), output);
    }
    void MarketIvEarlyExercisePdeResult_Get_Execution(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        const auto& r = Checked(result);
        auto fields = ExecutionFields(r.Execution());
        fields.push_back({"planned_coefficient_evaluations", ValueCell(r.PlannedCoefficientEvaluations())});
        fields.push_back({"coefficient_evaluations", ValueCell(r.CoefficientEvaluations())});
        *output = Fields(fields);
    }
    void MarketIvEarlyExercisePdeResult_Get_Failure(const Handle_<StorableMarketIvEarlyExercisePdeResult_>& result, Matrix_<Cell_>* output) {
        RenderFailure(Checked(result).Failure(), output);
    }
    namespace {
        using RiskFields_ = Vector_<std::pair<String_, Cell_>>;
        const std::array<std::pair<const char*, size_t MarketIvEarlyExercisePdeQuoteRiskBudget_::*>, 5> QUOTE_RISK_LIMITS{
            {{"max_refits", &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxRefits_},
             {"max_rollbacks", &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxRollbacks_},
             {"max_model_row_evaluations", &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxModelRowEvaluations_},
             {"max_grid_work_units", &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxGridWorkUnits_},
             {"max_peak_numeric_bytes", &MarketIvEarlyExercisePdeQuoteRiskBudget_::maxPeakNumericBytes_}}};

        MarketIvEarlyExercisePdeQuoteRiskBudget_ ReadQuoteRiskBudget(const Matrix_<Cell_>& budget) {
            MarketIvEarlyExercisePdeQuoteRiskBudget_ result;
            const auto seen = Rows(budget, "budget", false, [&](const String_& key, const Cell_& cell, const String_& context) {
                const auto field =
                    std::find_if(QUOTE_RISK_LIMITS.begin(), QUOTE_RISK_LIMITS.end(), [&](const auto& limit) { return key == limit.first; });
                REQUIRE(field != QUOTE_RISK_LIMITS.end(), context + "; unknown budget key");
                const size_t value = Excel::PayloadBudget(cell, context, field->first);
                REQUIRE(value > 0, context + "; expected positive integer");
                result.*(field->second) = value;
            });
            for (const auto& field : QUOTE_RISK_LIMITS)
                Required(seen, {field.first}, "budget");
            return result;
        }
        void AddRiskSideFields(const String_& prefix, const MarketIvEarlyExercisePdeQuoteRiskSide_& side, RiskFields_* fields) {
            fields->Append(RiskFields_{{prefix + "fit_status", ValueCell(side.fitStatus_)},
                                       {prefix + "selected_start", ValueCell(side.selectedStart_)},
                                       {prefix + "regime_changed", ValueCell(side.regimeChanged_)},
                                       {prefix + "pde_status", ValueCell(side.pdeStatus_)},
                                       {prefix + "failure_stage", ValueCell(side.failureStage_)},
                                       {prefix + "failure", ValueCell(side.failure_)}});
        }
        void AddRiskStepFields(const String_& prefix, const MarketIvEarlyExercisePdeQuoteRiskStep_& step, RiskFields_* fields) {
            fields->Append(RiskFields_{{prefix + "step", ValueCell(step.step_)},
                                       {prefix + "plus_pv", ValueCell(step.plus_.pv_)},
                                       {prefix + "minus_pv", ValueCell(step.minus_.pv_)},
                                       {prefix + "slope", ValueCell(step.slope_)},
                                       {prefix + "status", ValueCell(step.status_)},
                                       {prefix + "slope_failure", ValueCell(step.slopeFailure_)}});
            AddRiskSideFields(prefix + "plus_", step.plus_, fields);
            AddRiskSideFields(prefix + "minus_", step.minus_, fields);
        }
        RiskFields_ QuoteRiskRow(const MarketIvEarlyExercisePdeQuoteRiskBucket_& bucket, const std::optional<double>& base) {
            RiskFields_ fields{{"quote_index", ValueCell(bucket.quoteIndex_)},
                               {"id", ValueCell(bucket.id_)},
                               {"input_unit", ValueCell(bucket.inputUnit_)},
                               {"base_pv", ValueCell(base)}};
            AddRiskStepFields("full_step_", bucket.fullStep_, &fields);
            AddRiskStepFields("half_step_", bucket.halfStep_, &fields);
            return fields;
        }
        template <class R_>
        void AppendPortfolioRiskRows(const R_& risk, const MarketIvEarlyExercisePdeTradeQuoteRisk_* trade, int* nextRow, Matrix_<Cell_>* output) {
            auto& rows = *output;
            RiskFields_ diagnostics;
            AddRiskSideFields("base_", risk.base_, &diagnostics);
            const int start = rows.Cols() - static_cast<int>(diagnostics.size());
            for (size_t i = 0; i < std::max<size_t>(1, risk.buckets_.size()); ++i) {
                const int row = (*nextRow)++;
                rows(row, 0) = trade ? "TRADE" : "PORTFOLIO";
                if (trade) {
                    rows(row, 1) = trade->id_;
                    rows(row, 2) = trade->weight_;
                }
                rows(row, 3) = risk.status_;
                if (!risk.buckets_.empty()) {
                    const auto cells = QuoteRiskRow(risk.buckets_[i], risk.base_.pv_);
                    for (size_t j = 0; j < cells.size(); ++j)
                        rows(row, 4 + static_cast<int>(j)) = cells[j].second;
                }
                for (int j = start; j < rows.Cols(); ++j)
                    rows(row, j) = diagnostics[j - start].second;
            }
        }
        void AddRiskWorkFields(const String_& prefix, const MarketIvEarlyExercisePdeQuoteRiskWork_& work, RiskFields_* fields) {
            fields->Append(RiskFields_{{prefix + "refits", ValueCell(work.refits_)},
                                       {prefix + "rollbacks", ValueCell(work.rollbacks_)},
                                       {prefix + "model_row_evaluations", ValueCell(work.modelRowEvaluations_)},
                                       {prefix + "dupire_nodes", ValueCell(work.dupireNodes_)},
                                       {prefix + "coefficient_evaluations", ValueCell(work.coefficientEvaluations_)},
                                       {prefix + "solve_work_units", ValueCell(work.solveWorkUnits_)},
                                       {prefix + "grid_work_units", ValueCell(work.gridWorkUnits_)},
                                       {prefix + "peak_numeric_bytes", ValueCell(work.peakNumericBytes_)}});
        }
        template <class R_> void ReadQuoteSteps(const Matrix_<Cell_>& quoteSteps, R_* request) {
            REQUIRE(quoteSteps.Cols() == 2 && quoteSteps.Rows() > 0,
                    "InvalidMarketIvEarlyExercisePdeQuoteRiskRequest; quote_steps; expected ID and step columns");
            for (int i = 0; i < quoteSteps.Rows(); ++i) {
                const auto context = Excel::ScriptSettingLocation("MarketIvEarlyExercisePdeQuoteRisk", "quote_steps", i + 1, 2);
                request->quoteIds_.push_back(Excel::TextValue(quoteSteps(i, 0), context + "; quote ID"));
                request->steps_.push_back(Number(quoteSteps(i, 1), context + "; step"));
            }
        }
        void RenderRiskExecution(const MarketIvEarlyExercisePdeQuoteRiskExecution_& e, Matrix_<Cell_>* output) {
            RiskFields_ fields{{"step_upper_bound", ValueCell(e.stepUpperBound_)}, {"common_steps", ValueCell(e.commonSteps_)}};
            AddRiskWorkFields("upper_bound_", e.upperBound_, &fields);
            AddRiskWorkFields("actual_", e.actual_, &fields);
            *output = Fields(fields);
        }
        Vector_<MarketIvEarlyExercisePdeTrade_> ReadPortfolioTrades(const Matrix_<Cell_>& rows) {
            REQUIRE(rows.Rows() > 0 && rows.Cols() >= 7,
                    "InvalidMarketIvEarlyExercisePdeQuoteRiskRequest; expected seven trade columns and optional dates");
            constexpr std::array<const char*, 5> fields{"evaluation_date", "maturity_date", "strike", "option_type", "exercise_style"};
            Vector_<MarketIvEarlyExercisePdeTrade_> trades;
            trades.reserve(rows.Rows());
            for (int i = 0; i < rows.Rows(); ++i) {
                const auto context = [&](int col) {
                    return Excel::ScriptSettingLocation("MarketIvEarlyExercisePdePortfolioQuoteRisk", "trades", i + 1, col + 1);
                };
                EarlyExercisePdeContract_ contract;
                for (int j = 0; j < static_cast<int>(fields.size()); ++j)
                    ReadContractField(&contract, fields[j], rows(i, j + 2), context(j + 2));
                int end = rows.Cols();
                while (end > 7 && Cell::IsEmpty(rows(i, end - 1)))
                    --end;
                for (int j = 7; j < end; ++j)
                    contract.exerciseDates_.push_back(DateCell(rows(i, j), context(j)));
                trades.push_back({Excel::TextValue(rows(i, 0), context(0)), std::move(contract), Number(rows(i, 1), context(1))});
            }
            return trades;
        }
    } // namespace

    void MarketIvEarlyExercisePdeQuoteRiskRequest_New(const String_& name,
                                                      const Matrix_<Cell_>& contract,
                                                      const Handle_<StorableMarketIvCalibrationSnapshot_>& snapshot,
                                                      const Handle_<StorableMarketIvDupireRequest_>& grid,
                                                      const Matrix_<Cell_>& quoteSteps,
                                                      const Matrix_<Cell_>& budget,
                                                      const Matrix_<Cell_>& dates,
                                                      const Handle_<StorableEarlyExercisePdeSettings_>& settings,
                                                      Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskRequest_>* output) {
        Name(name);
        MarketIvEarlyExercisePdeQuoteRiskRequest_ request{ReadContract(contract, dates),
                                                          Checked(snapshot),
                                                          Checked(grid),
                                                          {},
                                                          {},
                                                          ReadQuoteRiskBudget(budget),
                                                          settings ? settings->val_ : EarlyExercisePdeSettings_()};
        ReadQuoteSteps(quoteSteps, &request);
        ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(request);
        output->reset(new StorableMarketIvEarlyExercisePdeQuoteRiskRequest_(name, std::move(request)));
    }
    void MarketIvEarlyExercisePdeQuoteRiskResult_New(const String_& name,
                                                     const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskRequest_>& request,
                                                     Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>* output) {
        Name(name);
        output->reset(new StorableMarketIvEarlyExercisePdeQuoteRiskResult_(name, EvaluateMarketIvEarlyExercisePdeQuoteRisk(Checked(request))));
    }
    void MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>& result,
                                                             Matrix_<Cell_>* output) {
        const auto& r = Checked(result);
        RiskFields_ fields{{"status", ValueCell(r.status_)}, {"base_pv", ValueCell(r.base_.pv_)}};
        AddRiskSideFields("base_", r.base_, &fields);
        *output = Fields(fields);
    }
    void MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>& result,
                                                               Matrix_<Cell_>* output) {
        RenderRiskExecution(Checked(result).execution_, output);
    }
    void MarketIvEarlyExercisePdeQuoteRiskResult_Get_TimeGrid(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>& result,
                                                              Matrix_<Cell_>* output) {
        RenderTimeGrid(Checked(result).commonTimeGrid_, output);
    }
    void MarketIvEarlyExercisePdeQuoteRiskResult_Get_Rows(const Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskResult_>& result,
                                                          Matrix_<Cell_>* output) {
        const auto& r = Checked(result);
        const auto headers = QuoteRiskRow({}, {});
        output->Resize(static_cast<int>(r.buckets_.size()) + 1, static_cast<int>(headers.size()));
        for (int c = 0; c < output->Cols(); ++c)
            (*output)(0, c) = ValueCell(headers[c].first);
        for (int i = 1; i < output->Rows(); ++i) {
            const auto cells = QuoteRiskRow(r.buckets_[i - 1], r.base_.pv_);
            for (int c = 0; c < output->Cols(); ++c)
                (*output)(i, c) = cells[c].second;
        }
    }

    void MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New(const String_& name,
                                                               const Matrix_<Cell_>& trades,
                                                               const Handle_<StorableMarketIvCalibrationSnapshot_>& snapshot,
                                                               const Handle_<StorableMarketIvDupireRequest_>& grid,
                                                               const Matrix_<Cell_>& quoteSteps,
                                                               const Matrix_<Cell_>& budget,
                                                               const Handle_<StorableEarlyExercisePdeSettings_>& settings,
                                                               Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_>* output) {
        Name(name);
        MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ request{ReadPortfolioTrades(trades),
                                                                   Checked(snapshot),
                                                                   Checked(grid),
                                                                   {},
                                                                   {},
                                                                   ReadQuoteRiskBudget(budget),
                                                                   settings ? settings->val_ : EarlyExercisePdeSettings_()};
        ReadQuoteSteps(quoteSteps, &request);
        ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(request);
        output->reset(new StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_(name, std::move(request)));
    }
    void MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New(const String_& name,
                                                              const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_>& request,
                                                              Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>* output) {
        Name(name);
        output->reset(new StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_(
            name, EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(Checked(request))));
    }
    void
    MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Execution(const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>& result,
                                                                   Matrix_<Cell_>* output) {
        RenderRiskExecution(Checked(result).execution_, output);
    }
    void MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid(
        const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>& result, const String_& tradeId, Matrix_<Cell_>* output) {
        const auto& trades = Checked(result).trades_;
        const auto it = std::find_if(trades.begin(), trades.end(), [&](const auto& trade) { return trade.id_ == tradeId; });
        REQUIRE(it != trades.end(), "Unknown portfolio trade ID " + tradeId);
        RenderTimeGrid(it->risk_.commonTimeGrid_, output);
    }
    void MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Rows(const Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskResult_>& result,
                                                                   Matrix_<Cell_>* output) {
        const auto& r = Checked(result);
        size_t count = std::max<size_t>(1, r.buckets_.size());
        for (const auto& trade : r.trades_)
            count += std::max<size_t>(1, trade.risk_.buckets_.size());
        REQUIRE(count < 1048576, "Portfolio quote risk rows exceed worksheet limits");
        RiskFields_ headers{{"scope", {}}, {"trade_id", {}}, {"weight", {}}, {"status", {}}};
        headers.Append(QuoteRiskRow({}, {}));
        AddRiskSideFields("base_", {}, &headers);
        Matrix_<Cell_> rows(static_cast<int>(count) + 1, static_cast<int>(headers.size()));
        for (int c = 0; c < rows.Cols(); ++c)
            rows(0, c) = headers[c].first;
        int nextRow = 1;
        for (const auto& trade : r.trades_)
            AppendPortfolioRiskRows(trade.risk_, &trade, &nextRow, &rows);
        AppendPortfolioRiskRows(r, nullptr, &nextRow, &rows);
        *output = std::move(rows);
    }

    // clang-format off
#ifdef _WIN32
#include <dal-excel/auto/MG_EarlyExercisePdeSettings_New_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeSettings_Get_Configuration_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeRequest_New_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeRequest_Get_Settings_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_New_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_Request_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_Price_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeRequest_Get_Contract_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeRequest_Get_Market_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeRequest_Get_Carry_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeRequest_Get_ExerciseDates_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_Summary_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_Grid_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_TimeGrid_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_Steps_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_ExerciseLevels_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_ExerciseRegions_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_Execution_public.inc>
#include <dal-excel/auto/MG_EarlyExercisePdeResult_Get_Failure_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeRequest_New_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_New_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_Price_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_Summary_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_Grid_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_TimeGrid_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_Steps_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_ExerciseLevels_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_ExerciseRegions_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_Execution_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeResult_Get_Failure_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeQuoteRiskRequest_New_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeQuoteRiskResult_New_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Summary_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Execution_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeQuoteRiskResult_Get_TimeGrid_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdeQuoteRiskResult_Get_Rows_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Rows_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_Execution_public.inc>
#include <dal-excel/auto/MG_MarketIvEarlyExercisePdePortfolioQuoteRiskResult_Get_TimeGrid_public.inc>
#endif
    // clang-format on
} // namespace Dal
