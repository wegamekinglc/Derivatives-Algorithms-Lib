#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include "../../dal-cpp/tests/curve/xccygaussianmomentfixture.hpp"
#include <dal-excel/src/__europeanpderisk.hpp>
#include <dal-excel/src/__script_test_api.hpp>
#include <dal-excel/src/__scriptcurvequoterisk.hpp>
#include <dal-excel/src/__xccymontecarlo.hpp>
#include <dal-excel/src/_excel.hpp>
#include <dal-excel/src/_xlcall.hpp>
#include <dal-public/src/global.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/tests/scriptquoteriskfixture.hpp>

#include "scriptbudgetjson.hpp"

// Parse DAL's VOID enum before Windows.h defines its VOID macro.
#include "support/excelmodule.hpp"

using namespace Dal;

namespace {
    struct RawText_ {
        std::wstring text_;
        OPER_ cell_{};
        explicit RawText_(const std::wstring& text) : text_(1, static_cast<wchar_t>(text.size())) {
            text_ += text;
            cell_.xltype = xltypeStr;
            cell_.val.str = text_.data();
        }
    };
    OPER_ Number(double value) {
        OPER_ result{};
        result.xltype = xltypeNum;
        result.val.num = value;
        return result;
    }
    OPER_ Blank() {
        OPER_ result{};
        result.xltype = xltypeNil;
        return result;
    }
    OPER_ Multi(OPER_* data, int rows, int columns) {
        OPER_ result{};
        result.xltype = xltypeMulti;
        result.val.array.lparray = data;
        result.val.array.rows = rows;
        result.val.array.columns = columns;
        return result;
    }
    template <class... A_> OPER_* Call(const char* name, A_... args) {
        const auto address = GetProcAddress(Dal::Excel::ModuleForTest(), name);
        REQUIRE(address, "missing generated export " + String_(name));
        return reinterpret_cast<OPER_* (*)(A_...)>(address)(args...);
    }
    struct Output_ {
        OPER_* value_;
        explicit Output_(OPER_* value) : value_(value) {}
        ~Output_() {
            const auto free = reinterpret_cast<void (*)(OPER_*)>(GetProcAddress(Dal::Excel::ModuleForTest(), "xlAutoFree12"));
            free(value_);
        }
        const OPER_* Scalar() const {
            REQUIRE((value_->xltype & xltypeMulti) && value_->val.array.rows == 1 && value_->val.array.columns == 1, "expected scalar result");
            return value_->val.array.lparray;
        }
        std::string Text() const {
            const auto* scalar = Scalar();
            REQUIRE(scalar->xltype == xltypeStr, "expected text result");
            const auto* text = scalar->val.str;
            std::string result;
            for (int i = 0; i < text[0]; ++i)
                result += static_cast<char>(text[i + 1]);
            return result;
        }
    };

    void CheckError(const Output_& output, std::initializer_list<const char*> fields) {
        const auto text = output.Text();
        ASSERT_EQ(text.substr(0, 7), "#Error:");
        for (const auto* field : fields)
            ASSERT_NE(text.find(field), std::string::npos) << text;
    }

    template <class T_> RawText_ RawHandle(const Handle_<T_>& object) {
        const auto tag = Excel::ScriptTestStoreRepository(Handle_<Storable_>(object));
        return RawText_(std::wstring(tag.begin(), tag.end()));
    }

    Handle_<StorableCalibrationOutcome_> ScriptQuoteRiskCalibration() {
        Excel::ScriptTestInitialize(1);
        const Handle_<StorableCurveInstrumentCalibrationSpec_> context(new StorableCurveInstrumentCalibrationSpec_(Test::ScriptQuoteRiskSpec()));
        Handle_<StorableCalibrationOutcome_> fit;
        Calibrate_CurveInstruments(context, {}, &fit);
        return fit;
    }

    struct RawScriptQuoteRiskAccuracy_ {
        RawText_ residual_{L"residual_absolute_limits"}, condition_{L"min_reciprocal_condition"}, response_{L"response_backward_error_limit"};
        OPER_ limitCells_[2]{Number(1e-12), Number(1e-12)}, limitRange_ = Multi(limitCells_, 2, 1);
        Output_ limits_{Call("xl_CalibrationNumbers_New", &limitRange_)};
        std::vector<OPER_> Fields() const {
            return {residual_.cell_, *limits_.Scalar(), condition_.cell_, Number(1e-10), response_.cell_, Number(1e-12)};
        }
    };

    void CheckRawBudgetDescription(const Output_& output) {
        ASSERT_TRUE(output.value_->xltype & xltypeMulti);
        ASSERT_EQ(output.value_->val.array.columns, 1);
        ASSERT_GT(output.value_->val.array.rows, 1);
        std::string text;
        for (int i = 0; i < output.value_->val.array.rows; ++i) {
            const auto& cell = output.value_->val.array.lparray[i];
            ASSERT_EQ(cell.xltype, xltypeStr);
            ASSERT_LE(cell.val.str[0], 30000);
            for (int j = 1; j <= cell.val.str[0]; ++j) {
                ASSERT_LT(static_cast<unsigned>(cell.val.str[j]), 128u);
                text.push_back(static_cast<char>(cell.val.str[j]));
            }
        }
        rapidjson::Document json;
        json.Parse(text.data(), text.size());
        ASSERT_FALSE(json.HasParseError());
        Dal::Script::TestSupport::AssertBudgetDescription(json);
    }

    struct RawBudgetTable_ {
        RawText_ name_{L"raw-budget"};
        std::vector<RawText_> text_;
        std::array<OPER_, 11> dates_{}, scripts_{};
        OPER_ dateRange_{}, scriptRange_{};

        explicit RawBudgetTable_(bool sameDate) {
            const auto events = Script::TestSupport::BudgetEvents();
            text_.reserve(events.size());
            for (size_t i = 0; i < events.size(); ++i) {
                text_.emplace_back(std::wstring(events[i].begin(), events[i].end()));
                scripts_[i] = text_.back().cell_;
                dates_[i] = Number(Date::ToExcel(Date_(2027, 1, sameDate ? 1 : static_cast<int>(i) + 1)));
            }
            dateRange_ = Multi(dates_.data(), 11, 1);
            scriptRange_ = Multi(scripts_.data(), 11, 1);
        }
    };

    void CheckText(const OPER_& cell, const wchar_t* expected) {
        ASSERT_EQ(cell.xltype, xltypeStr);
        ASSERT_EQ(std::wstring(cell.val.str + 1, cell.val.str[0]), expected);
    }

    template <class C_> void CheckMarketIvBadStorage(const char* field, C_ call) {
        for (const auto shape : {std::pair<int, int>{1, 1}, {1, 2}, {2, 1}, {0, 1}, {1, 0}, {-1, 1}, {1048577, 1}, {1, 16385}}) {
            SCOPED_TRACE(field);
            SCOPED_TRACE(shape.first);
            SCOPED_TRACE(shape.second);
            auto input = Multi(nullptr, shape.first, shape.second);
            Output_ rejected(call(&input));
            ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"InvalidMarketIvRequest", field, "array dimensions/storage"}));
        }
    }
} // namespace

TEST(ScriptExcelRawTest, TestEarlyExercisePdeSettingsEntireBlankRangesUseDefaults) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"early_exercise_blank"), empty(L"");
    auto nil = Blank();
    OPER_ missing{};
    missing.xltype = xltypeMissing;
    std::array<OPER_, 6> cells;
    for (const auto blank : {nil, empty.cell_, missing}) {
        SCOPED_TRACE("blank type=" + std::to_string(blank.xltype));
        cells.fill(blank);
        for (const auto shape : {std::pair<int, int>{2, 3}, {6, 1}}) {
            SCOPED_TRACE(std::to_string(shape.first) + "x" + std::to_string(shape.second));
            auto input = Multi(cells.data(), shape.first, shape.second);
            Output_ settings(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
            ASSERT_EQ(settings.Text().find("#Error:"), std::string::npos) << settings.Text();
            Output_ config(Call("xl_EarlyExercisePdeSettings_Get_Configuration", settings.Scalar()));
            ASSERT_EQ(config.value_->xltype & xltypeMulti, xltypeMulti);
            ASSERT_EQ(config.value_->val.array.rows, 15);
            ASSERT_EQ(config.value_->val.array.columns, 2);
            const auto* values = config.value_->val.array.lparray;
            ASSERT_NO_FATAL_FAILURE(CheckText(values[2], L"grid_points"));
            ASSERT_EQ(values[3].xltype, xltypeNum);
            ASSERT_DOUBLE_EQ(values[3].val.num, 401.0);
            ASSERT_NO_FATAL_FAILURE(CheckText(values[6], L"ordinary_steps"));
            ASSERT_EQ(values[7].xltype, xltypeNum);
            ASSERT_DOUBLE_EQ(values[7].val.num, 500.0);
            ASSERT_NO_FATAL_FAILURE(CheckText(values[8], L"theta"));
            ASSERT_EQ(values[9].xltype, xltypeNum);
            ASSERT_DOUBLE_EQ(values[9].val.num, 1.0);
        }
    }
}

TEST(ScriptExcelRawTest, TestEarlyExercisePdeSettingsRejectPartiallyBlankAndInvalidRanges) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"early_exercise_invalid"), key(L"grid_points"), duplicate(L"GRID_POINTS"), unknown(L"typo"), text(L"9");
    auto nil = Blank();
    OPER_ boolean{}, error{};
    boolean.xltype = xltypeBool;
    boolean.val.xbool = 0;
    error.xltype = xltypeErr;
    error.val.err = xlerrValue;
    std::array<OPER_, 6> cells;
    for (const auto shape : {std::pair<int, int>{2, 3}, {6, 1}}) {
        auto input = Multi(cells.data(), shape.first, shape.second);
        for (const auto nonblank : {Number(0.0), boolean, key.cell_, error}) {
            for (size_t index = 0; index < cells.size(); ++index) {
                SCOPED_TRACE(std::to_string(shape.first) + "x" + std::to_string(shape.second) + " cell=" + std::to_string(index));
                cells.fill(nil);
                cells[index] = nonblank;
                Output_ rejected(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
                ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"EarlyExercisePdeSettings_New", "settings", "expected 2 columns"}));
            }
        }
    }
    OPER_ rows[]{key.cell_, Number(9.0), nil, nil};
    auto input = Multi(rows, 2, 2);
    {
        Output_ rejected(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
        ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"settings row=2", "key"}));
    }
    rows[2] = duplicate.cell_;
    rows[3] = Number(9.0);
    {
        Output_ rejected(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
        ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"duplicate key"}));
    }
    input.val.array.rows = 1;
    rows[0] = unknown.cell_;
    {
        Output_ rejected(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
        ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"unknown settings key"}));
    }
    rows[0] = nil;
    {
        Output_ rejected(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
        ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"settings row=1", "key"}));
    }
    rows[0] = key.cell_;
    for (const auto invalid : {nil, boolean, text.cell_, error}) {
        rows[1] = invalid;
        Output_ rejected(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
        ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"settings row=1 column=2"}));
    }
    RawText_ nul(std::wstring(L"grid\0_points", 12));
    rows[0] = nul.cell_;
    rows[1] = Number(9.0);
    Output_ rejected(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
    ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"settings row=1 column=1", "NUL"}));
}

TEST(ScriptExcelRawTest, TestEarlyExercisePdeSettingsKeepIntegerAndOptionalUpperSemantics) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"early_exercise_explicit"), key(L"grid_points"), upper(L"upper");
    OPER_ integer{};
    integer.xltype = xltypeInt;
    integer.val.w = 9;
    OPER_ rows[]{key.cell_, integer, upper.cell_, Blank()};
    auto input = Multi(rows, 2, 2);
    Output_ settings(Call("xl_EarlyExercisePdeSettings_New", &name.cell_, &input));
    ASSERT_EQ(settings.Text().find("#Error:"), std::string::npos) << settings.Text();
    Output_ config(Call("xl_EarlyExercisePdeSettings_Get_Configuration", settings.Scalar()));
    ASSERT_EQ(config.value_->xltype & xltypeMulti, xltypeMulti);
    ASSERT_EQ(config.value_->val.array.rows, 15);
    ASSERT_EQ(config.value_->val.array.columns, 2);
    const auto* values = config.value_->val.array.lparray;
    ASSERT_EQ(values[3].xltype, xltypeNum);
    ASSERT_DOUBLE_EQ(values[3].val.num, 9.0);
    ASSERT_TRUE(values[5].xltype == xltypeNil || (values[5].xltype == xltypeStr && values[5].val.str[0] == 0));
}

TEST(ScriptExcelRawTest, TestEuropeanPdeAllGeneratedExportsAndOwningSpills) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"pde_raw"), gridKey(L"grid_points"), stepKey(L"ordinary_steps");
    OPER_ gridCount{};
    gridCount.xltype = xltypeInt;
    gridCount.val.w = 9;
    OPER_ cells[]{gridKey.cell_, gridCount, stepKey.cell_, Number(8.0)};
    auto rows = Multi(cells, 2, 2), rate = Number(0.05), volatility = Number(0.20), strike = Number(110.0);
    Output_ settings(Call("xl_EuropeanPdeRiskSettings_New", &name.cell_, &rows));
    ASSERT_EQ(settings.Text().find("#Error:"), std::string::npos) << settings.Text();
    Output_ config(Call("xl_EuropeanPdeRiskSettings_Get_Configuration", settings.Scalar()));
    ASSERT_EQ(config.value_->val.array.rows, 10);
    ASSERT_DOUBLE_EQ(config.value_->val.array.lparray[1].val.num, 9.0);
    Output_ request(Call("xl_EuropeanPdeRiskRequest_New", &name.cell_, &rate, &volatility, &strike, settings.Scalar()));
    ASSERT_EQ(request.Text().find("#Error:"), std::string::npos) << request.Text();
    Output_ requestSettings(Call("xl_EuropeanPdeRiskRequest_Get_Settings", request.Scalar()));
    ASSERT_EQ(requestSettings.Text().find("#Error:"), std::string::npos) << requestSettings.Text();
    Output_ point(Call("xl_EuropeanPdeRiskRequest_Get_Point", request.Scalar()));
    ASSERT_EQ(point.value_->val.array.rows, 3);
    ASSERT_DOUBLE_EQ(point.value_->val.array.lparray[1].val.num, 0.05);
    ASSERT_DOUBLE_EQ(point.value_->val.array.lparray[3].val.num, 0.20);
    ASSERT_DOUBLE_EQ(point.value_->val.array.lparray[5].val.num, 110.0);
    Output_ result(Call("xl_EuropeanPdeRiskResult_New", &name.cell_, request.Scalar()));
    ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    Output_ retained(Call("xl_EuropeanPdeRiskResult_Get_Request", result.Scalar()));
    ASSERT_EQ(retained.Text().find("#Error:"), std::string::npos) << retained.Text();
    Output_ resolvedSettings(Call("xl_EuropeanPdeRiskRequest_Get_Settings", retained.Scalar()));
    Output_ resolved(Call("xl_EuropeanPdeRiskSettings_Get_Configuration", resolvedSettings.Scalar()));
    ASSERT_DOUBLE_EQ(resolved.value_->val.array.lparray[7].val.num, 2.0);
    Output_ prices(Call("xl_EuropeanPdeRiskResult_Get_Prices", result.Scalar()));
    ASSERT_EQ(prices.value_->val.array.rows, 3);
    ASSERT_EQ(prices.value_->val.array.columns, 2);
    ASSERT_NEAR(prices.value_->val.array.lparray[3].val.num, 4.153690693968586, 1e-10);
    ASSERT_NEAR(prices.value_->val.array.lparray[5].val.num, 10.770781220697858, 1e-10);
    Output_ risks(Call("xl_EuropeanPdeRiskResult_Get_Jacobian", result.Scalar()));
    ASSERT_EQ(risks.value_->val.array.rows, 7);
    ASSERT_EQ(risks.value_->val.array.columns, 4);
    const double expected[] = {40.40684028445804, 27.8766807705311, -0.0907395605282994, -64.1496803210784, 27.87666960963085, 0.8605082862555484};
    for (int index = 0; index < 6; ++index)
        ASSERT_NEAR(risks.value_->val.array.lparray[4 * (index + 1) + 3].val.num, expected[index], 1e-9);
    Output_ grid(Call("xl_EuropeanPdeRiskResult_Get_Grid", result.Scalar()));
    ASSERT_EQ(grid.value_->val.array.rows, 10);
    ASSERT_DOUBLE_EQ(grid.value_->val.array.lparray[6].val.num, 2.0);
    ASSERT_DOUBLE_EQ(grid.value_->val.array.lparray[7].val.num, 100.0);
    for (const auto* exportName : {"xl_EuropeanPdeRiskResult_Get_ForwardErrors", "xl_EuropeanPdeRiskResult_Get_TransposeErrors"}) {
        Output_ diagnostics(Call(exportName, result.Scalar()));
        ASSERT_EQ(diagnostics.value_->val.array.rows, 11);
        const int columns = diagnostics.value_->val.array.columns;
        ASSERT_EQ(columns, std::string(exportName).find("Forward") != std::string::npos ? 3 : 5);
        for (int step = 0; step < 10; ++step) {
            ASSERT_DOUBLE_EQ(diagnostics.value_->val.array.lparray[columns * (step + 1)].val.num, step + 1);
            for (int column = 1; column < columns; ++column) {
                const auto& cell = diagnostics.value_->val.array.lparray[columns * (step + 1) + column];
                ASSERT_EQ(cell.xltype, xltypeNum);
                ASSERT_GE(cell.val.num, 0.0);
                ASSERT_LE(cell.val.num, 1e-12);
            }
        }
    }
    Output_ execution(Call("xl_EuropeanPdeRiskResult_Get_Execution", result.Scalar()));
    ASSERT_EQ(execution.value_->val.array.rows, 6);
    ASSERT_DOUBLE_EQ(execution.value_->val.array.lparray[3].val.num, 10.0);
    ASSERT_DOUBLE_EQ(execution.value_->val.array.lparray[5].val.num, 688.0);
    prices.value_->val.array.lparray[3].val.num = -99.0;
    Output_ fresh(Call("xl_EuropeanPdeRiskResult_Get_Prices", result.Scalar()));
    ASSERT_NEAR(fresh.value_->val.array.lparray[3].val.num, 4.153690693968586, 1e-10);
}

TEST(ScriptExcelRawTest, TestEuropeanPdeRawScalarAdmissionAndIntegerNormalization) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"pde_types"), text(L"0.05");
    auto blank = Blank(), rate = Number(0.05), volatility = Number(0.20), strike = Number(110.0);
    OPER_ boolean{}, error{}, integer{};
    boolean.xltype = xltypeBool;
    boolean.val.xbool = 1;
    error.xltype = xltypeErr;
    error.val.err = 15;
    integer.xltype = xltypeInt;
    integer.val.w = 110;
    auto integerRange = Multi(&integer, 1, 1);
    for (const OPER_* input : {&integer, &integerRange}) {
        Output_ request(Call("xl_EuropeanPdeRiskRequest_New", &name.cell_, &rate, &volatility, input, &blank));
        ASSERT_EQ(request.Text().find("#Error:"), std::string::npos) << request.Text();
        Output_ point(Call("xl_EuropeanPdeRiskRequest_Get_Point", request.Scalar()));
        ASSERT_DOUBLE_EQ(point.value_->val.array.lparray[5].val.num, 110.0);
    }
    const char* fields[] = {"rate", "volatility", "strike"};
    for (int coordinate = 0; coordinate < 3; ++coordinate)
        for (const auto& invalid : {blank, boolean, error, text.cell_, Number(std::numeric_limits<double>::infinity())}) {
            const OPER_* parameters[] = {&rate, &volatility, &strike};
            parameters[coordinate] = &invalid;
            Output_ rejected(Call("xl_EuropeanPdeRiskRequest_New", &name.cell_, parameters[0], parameters[1], parameters[2], &blank));
            CheckError(rejected, {"EuropeanPdeRiskRequest_New", fields[coordinate]});
        }
    Output_ defaults(Call("xl_EuropeanPdeRiskSettings_New", &name.cell_, &blank));
    Output_ wrong(Call("xl_EuropeanPdeRiskResult_Get_Prices", defaults.Scalar()));
    CheckError(wrong, {"result"});
    Output_ missing(Call("xl_EuropeanPdeRiskResult_Get_Prices", &blank));
    CheckError(missing, {"result"});
}

TEST(ScriptExcelRawTest, TestEuropeanPdeSettingsPhysicalErrorsNulAndBudgetFailure) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"pde_settings"), key(L"grid_points"), text(L"9"), gridKey(L"grid_points"), stepKey(L"ordinary_steps"),
        budgetKey(L"numeric_payload_budget_bytes");
    OPER_ cells[]{key.cell_, Number(9.0)};
    auto rows = Multi(cells, 1, 2);
    OPER_ boolean{}, error{};
    boolean.xltype = xltypeBool;
    boolean.val.xbool = 1;
    error.xltype = xltypeErr;
    error.val.err = 15;
    for (const auto& invalid : {Blank(), boolean, error, text.cell_, Number(0.5)}) {
        cells[1] = invalid;
        Output_ rejected(Call("xl_EuropeanPdeRiskSettings_New", &name.cell_, &rows));
        CheckError(rejected, {"EuropeanPdeRiskSettings_New", "row=1 column=2"});
    }
    RawText_ nul(std::wstring(L"grid\0_points", 12));
    cells[0] = nul.cell_;
    cells[1] = Number(9.0);
    Output_ embedded(Call("xl_EuropeanPdeRiskSettings_New", &name.cell_, &rows));
    CheckError(embedded, {"EuropeanPdeRiskSettings_New", "row=1 column=1", "NUL"});
    OPER_ budgetCells[]{gridKey.cell_, Number(9.0), stepKey.cell_, Number(8.0), budgetKey.cell_, Number(0.0)};
    auto budgetRows = Multi(budgetCells, 3, 2), rate = Number(0.05), volatility = Number(0.20), strike = Number(110.0);
    Output_ settings(Call("xl_EuropeanPdeRiskSettings_New", &name.cell_, &budgetRows));
    ASSERT_EQ(settings.Text().find("#Error:"), std::string::npos) << settings.Text();
    Output_ request(Call("xl_EuropeanPdeRiskRequest_New", &name.cell_, &rate, &volatility, &strike, settings.Scalar()));
    ASSERT_EQ(request.Text().find("#Error:"), std::string::npos) << request.Text();
    Output_ rejected(Call("xl_EuropeanPdeRiskResult_New", &name.cell_, request.Scalar()));
    CheckError(rejected, {"numeric_payload_budget_bytes"});
}

TEST(ScriptExcelRawTest, TestWeightedRequestGeneratedExportRejectsInvalidPhysicalInputs) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"weighted_raw"), key(L"weights"), valid(L"-1;0;2");
    OPER_ cells[]{key.cell_, valid.cell_};
    auto input = Multi(cells, 1, 2);
    {
        Output_ result(Call("xl_WeightedRiskRequest_New", &name.cell_, &input));
        ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    }
    for (unsigned long type : {xltypeBool, xltypeNum, xltypeErr}) {
        cells[1] = {};
        cells[1].xltype = type;
        if (type == xltypeBool)
            cells[1].val.xbool = 1;
        else if (type == xltypeNum)
            cells[1].val.num = 1.0;
        else
            cells[1].val.err = 15;
        Output_ result(Call("xl_WeightedRiskRequest_New", &name.cell_, &input));
        CheckError(result, {"WeightedRiskRequest_New", "settings row=1 column=2"});
    }
    RawText_ embedded(std::wstring(L"1\0;2", 4));
    cells[1] = embedded.cell_;
    {
        Output_ result(Call("xl_WeightedRiskRequest_New", &name.cell_, &input));
        CheckError(result, {"WeightedRiskRequest_New", "settings row=1 column=2", "NUL"});
    }
    OPER_ wideCells[]{key.cell_, valid.cell_, valid.cell_};
    auto wide = Multi(wideCells, 1, 3);
    {
        Output_ result(Call("xl_WeightedRiskRequest_New", &name.cell_, &wide));
        CheckError(result, {"WeightedRiskRequest_New", "settings"});
    }
}

TEST(ScriptExcelRawTest, TestWeightedValuationGeneratedExportRetainsIntegerPathCount) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"weighted_integer"), script(L"pay PAYS 5");
    auto date = Number(60000.0), spot = Number(100.0), zero = Number(0.0), blank = Blank();
    Output_ product(Call("xl_Product_New", &name.cell_, &date, &script.cell_));
    Output_ model(Call("xl_BSModelData_New", &name.cell_, &spot, &zero, &zero, &zero));
    OPER_ paths{};
    paths.xltype = xltypeInt;
    paths.val.w = 17;
    auto range = Multi(&paths, 1, 1);
    for (const OPER_* input : {&paths, &range}) {
        Output_ result(Call("xl_MonteCarlo_ValueWithWeightedRisk", product.Scalar(), model.Scalar(), input, &blank, &blank, &blank));
        ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
        Output_ value(Call("xl_WeightedRiskResult_Get_WeightedValue", result.Scalar()));
        ASSERT_EQ(value.Scalar()->xltype, xltypeNum);
        ASSERT_DOUBLE_EQ(value.Scalar()->val.num, 5.0);
        Output_ provenance(Call("xl_WeightedRiskResult_Get_Provenance", result.Scalar()));
        ASSERT_GE(provenance.value_->val.array.rows, 7);
        ASSERT_EQ(provenance.value_->val.array.columns, 2);
        const auto& retained = provenance.value_->val.array.lparray[13];
        ASSERT_EQ(retained.xltype, xltypeNum);
        ASSERT_DOUBLE_EQ(retained.val.num, 17.0);
    }
}

TEST(ScriptExcelRawTest, TestJacobianRequestGeneratedExportRejectsPhysicalCoercion) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"jacobian_raw"), key(L"max_block_width"), text(L"2");
    OPER_ cells[]{key.cell_, Number(2.0)};
    auto input = Multi(cells, 1, 2);
    {
        Output_ result(Call("xl_JacobianRiskRequest_New", &name.cell_, &input));
        ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    }
    for (const auto& invalid : {Number(0.0), Number(0.5), Number(-1.0), text.cell_}) {
        cells[1] = invalid;
        Output_ result(Call("xl_JacobianRiskRequest_New", &name.cell_, &input));
        CheckError(result, {"JacobianRiskRequest_New", "max_block_width"});
    }
    cells[1] = {};
    cells[1].xltype = xltypeBool;
    cells[1].val.xbool = 1;
    {
        Output_ result(Call("xl_JacobianRiskRequest_New", &name.cell_, &input));
        CheckError(result, {"JacobianRiskRequest_New", "max_block_width"});
    }
    RawText_ outputKey(L"outputs"), nul(std::wstring(L"pay\0off", 7));
    cells[0] = outputKey.cell_;
    cells[1] = nul.cell_;
    {
        Output_ result(Call("xl_JacobianRiskRequest_New", &name.cell_, &input));
        CheckError(result, {"JacobianRiskRequest_New", "NUL"});
    }
    input.val.array = {cells, 1, 3};
    {
        Output_ result(Call("xl_JacobianRiskRequest_New", &name.cell_, &input));
        CheckError(result, {"JacobianRiskRequest_New", "settings"});
    }
}

TEST(ScriptExcelRawTest, TestJacobianGeneratedValuationMatrixIntegerPathsAndEmptyColumns) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"jacobian_integer"), x(L"X"), y(L"Y"), xValue(L"2"), yValue(L"3"), script(L"a = X * Y b = X + Y pay PAYS 5");
    OPER_ dates[]{x.cell_, y.cell_, Number(60000.0)};
    OPER_ events[]{xValue.cell_, yValue.cell_, script.cell_};
    auto dateRange = Multi(dates, 3, 1), eventRange = Multi(events, 3, 1), spot = Number(100.0), zero = Number(0.0), blank = Blank();
    Output_ product(Call("xl_Product_New", &name.cell_, &dateRange, &eventRange));
    Output_ model(Call("xl_BSModelData_New", &name.cell_, &spot, &zero, &zero, &zero));
    RawText_ outputs(L"outputs"), outputIds(L"output:0;output:1;payoff"), inputs(L"inputs"), inputIds(L"constant:0;constant:1"),
        width(L"max_block_width");
    OPER_ cells[]{outputs.cell_, outputIds.cell_, inputs.cell_, inputIds.cell_, width.cell_, Number(2.0)};
    auto settings = Multi(cells, 3, 2);
    Output_ request(Call("xl_JacobianRiskRequest_New", &name.cell_, &settings));
    OPER_ paths{};
    paths.xltype = xltypeInt;
    paths.val.w = 17;
    auto pathRange = Multi(&paths, 1, 1);
    for (const OPER_* input : {&paths, &pathRange}) {
        Output_ result(Call("xl_MonteCarlo_ValueWithJacobianRisk", product.Scalar(), model.Scalar(), input, request.Scalar(), &blank, &blank));
        ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
        Output_ jacobian(Call("xl_JacobianRiskResult_Get_Jacobian", result.Scalar(), &blank));
        ASSERT_EQ(jacobian.value_->val.array.rows, 3);
        ASSERT_EQ(jacobian.value_->val.array.columns, 2);
        ASSERT_DOUBLE_EQ(jacobian.value_->val.array.lparray[0].val.num, 3.0);
        ASSERT_DOUBLE_EQ(jacobian.value_->val.array.lparray[1].val.num, 2.0);
        ASSERT_DOUBLE_EQ(jacobian.value_->val.array.lparray[4].val.num, 0.0);
        Output_ values(Call("xl_JacobianRiskResult_Get_Values", result.Scalar()));
        ASSERT_EQ(values.value_->val.array.rows, 4);
        ASSERT_EQ(values.value_->val.array.columns, 4);
        ASSERT_DOUBLE_EQ(values.value_->val.array.lparray[7].val.num, 6.0);
        Output_ execution(Call("xl_JacobianRiskResult_Get_Execution", result.Scalar()));
        ASSERT_DOUBLE_EQ(execution.value_->val.array.lparray[5].val.num, 34.0);
        auto badFlag = Number(1.0);
        Output_ rejected(Call("xl_JacobianRiskResult_Get_Jacobian", result.Scalar(), &badFlag));
        CheckError(rejected, {"JacobianRiskResult_Get_Jacobian", "reported"});
    }
    OPER_ emptyCells[]{inputs.cell_, blank};
    auto emptySettings = Multi(emptyCells, 1, 2);
    Output_ emptyRequest(Call("xl_JacobianRiskRequest_New", &name.cell_, &emptySettings));
    Output_ result(Call("xl_MonteCarlo_ValueWithJacobianRisk", product.Scalar(), model.Scalar(), &paths, emptyRequest.Scalar(), &blank, &blank));
    ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    Output_ jacobian(Call("xl_JacobianRiskResult_Get_Jacobian", result.Scalar(), &blank));
    ASSERT_EQ(jacobian.Scalar()->xltype, xltypeStr);
    ASSERT_EQ(jacobian.Scalar()->val.str[0], 0);
    Output_ shape(Call("xl_JacobianRiskResult_Get_Shape", result.Scalar()));
    ASSERT_EQ(shape.value_->val.array.columns, 2);
    ASSERT_DOUBLE_EQ(shape.value_->val.array.lparray[0].val.num, 1.0);
    ASSERT_DOUBLE_EQ(shape.value_->val.array.lparray[1].val.num, 0.0);
}

TEST(ScriptExcelRawTest, TestPhysicalRangeErrorsAndIntegerBooleans) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"raw"), key(L"enable_aad"), empty(L"");
    auto nil = Blank();
    OPER_ cells[] = {nil, nil, key.cell_, Number(1)};
    auto input = Multi(cells, 2, 2);
    {
        Output_ result(Call("xl_MonteCarloSettings_New", &name.cell_, &input));
        ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    }
    cells[3].xltype = xltypeInt;
    cells[3].val.w = 1;
    {
        Output_ result(Call("xl_MonteCarloSettings_New", &name.cell_, &input));
        ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    }
    for (unsigned long type : {xltypeErr, xltypeRef, xltypeMulti}) {
        cells[3] = {};
        cells[3].xltype = type;
        Output_ result(Call("xl_MonteCarloSettings_New", &name.cell_, &input));
        CheckError(result, {"InvalidSetting", "MonteCarloSettings_New", "settings row=2 column=2", "Excel type="});
    }
    OPER_ blanks[] = {nil, nil, nil, nil, nil, nil};
    auto wide = Multi(blanks, 2, 3);
    Output_ badWidth(Call("xl_MonteCarloSettings_New", &name.cell_, &wide));
    CheckError(badWidth, {"row=1 column=3", "rows=2", "cols=3", "2 columns"});
}

TEST(ScriptExcelRawTest, TestPortfolioFactoryPreservesPhysicalCellsAndOriginalOwnerTags) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"portfolio_raw"), script(L"pay PAYS SPOT()"), a(L"A"), b(L"B");
    auto date = Number(60000), spot = Number(1), zero = Number(0), paths = Number(17), nil = Blank();
    Output_ product(Call("xl_Product_New", &name.cell_, &date, &script.cell_));
    Output_ model(Call("xl_BSModelData_New", &name.cell_, &spot, &zero, &zero, &zero));
    OPER_ cells[]{a.cell_, *product.Scalar(), *model.Scalar(), b.cell_, *product.Scalar(), *model.Scalar()};
    auto table = Multi(cells, 2, 3);
    Output_ portfolio(Call("xl_ScriptPortfolio_New", &name.cell_, &table));
    ASSERT_EQ(portfolio.Text().find("#Error:"), std::string::npos) << portfolio.Text();
    Output_ result(Call("xl_PortfolioMonteCarlo_ValueWithJacobianRisk", portfolio.Scalar(), &paths, &nil, &nil, &nil));
    ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    Output_ trades(Call("xl_PortfolioRiskResult_Get_Trades", result.Scalar()));
    ASSERT_EQ(trades.value_->val.array.rows, 3);
    ASSERT_EQ(trades.value_->val.array.columns, 4);
    ASSERT_DOUBLE_EQ(trades.value_->val.array.lparray[6].val.num, 0.0);
    ASSERT_DOUBLE_EQ(trades.value_->val.array.lparray[10].val.num, 0.0);
    auto narrow = Multi(cells, 2, 2);
    Output_ widthError(Call("xl_ScriptPortfolio_New", &name.cell_, &narrow));
    CheckError(widthError, {"trades", "three-column"});
    const auto original = cells[0];
    for (const int type : {xltypeBool, xltypeNum, xltypeErr, xltypeNil}) {
        cells[0] = {};
        cells[0].xltype = type;
        Output_ error(Call("xl_ScriptPortfolio_New", &name.cell_, &table));
        CheckError(error, {"trades row=1 column=1", "without coercion"});
    }
    RawText_ nul(std::wstring(L"A\0B", 3));
    cells[0] = nul.cell_;
    Output_ nulError(Call("xl_ScriptPortfolio_New", &name.cell_, &table));
    CheckError(nulError, {"column=1", "NUL"});
    cells[0] = original;
    cells[1] = *model.Scalar();
    Output_ wrongType(Call("xl_ScriptPortfolio_New", &name.cell_, &table));
    CheckError(wrongType, {"trade=A", "column=2", "typed repository handle"});
}

TEST(ScriptExcelRawTest, TestPortfolioValueExportsKeepStrictPathsRequestsAndZeroColumnShapes) {
    Excel::ScriptTestInitialize(1);
    RawText_ nameA(L"portfolio_raw_A"), nameB(L"portfolio_raw_B"), x(L"X"), five(L"5"), seven(L"7"), eventA(L"pay PAYS 2 * SPOT() + X"),
        eventB(L"pay PAYS 3 * SPOT() + X"), a(L"A"), b(L"B");
    OPER_ dates[]{x.cell_, Number(60000)}, eventsA[]{five.cell_, eventA.cell_}, eventsB[]{seven.cell_, eventB.cell_};
    auto dateRange = Multi(dates, 2, 1), rangeA = Multi(eventsA, 2, 1), rangeB = Multi(eventsB, 2, 1);
    auto spot = Number(1), zero = Number(0), paths = Number(17), nil = Blank();
    Output_ productA(Call("xl_Product_New", &nameA.cell_, &dateRange, &rangeA));
    Output_ productB(Call("xl_Product_New", &nameB.cell_, &dateRange, &rangeB));
    Output_ model(Call("xl_BSModelData_New", &nameA.cell_, &spot, &zero, &zero, &zero));
    OPER_ tradeCells[]{a.cell_, *productA.Scalar(), *model.Scalar(), b.cell_, *productB.Scalar(), *model.Scalar()};
    auto table = Multi(tradeCells, 2, 3);
    Output_ portfolio(Call("xl_ScriptPortfolio_New", &nameA.cell_, &table));
    RawText_ inputs(L"inputs"), ids(L"model:0:parameter:0;trade:0:constant:0;trade:1:constant:0"), width(L"max_block_width");
    OPER_ requestCells[]{inputs.cell_, ids.cell_, width.cell_, Number(2)};
    auto requestRange = Multi(requestCells, 2, 2);
    Output_ request(Call("xl_PortfolioJacobianRiskRequest_New", &nameA.cell_, &requestRange));
    ASSERT_EQ(request.Text().find("#Error:"), std::string::npos) << request.Text();
    Output_ result(Call("xl_PortfolioMonteCarlo_ValueWithJacobianRisk", portfolio.Scalar(), &paths, request.Scalar(), &nil, &nil));
    ASSERT_EQ(result.Text().find("#Error:"), std::string::npos) << result.Text();
    Output_ raw(Call("xl_PortfolioRiskResult_Get_Jacobian", result.Scalar(), &nil));
    ASSERT_EQ(raw.value_->val.array.rows, 2);
    ASSERT_EQ(raw.value_->val.array.columns, 3);
    ASSERT_DOUBLE_EQ(raw.value_->val.array.lparray[0].val.num, 2.0);
    ASSERT_DOUBLE_EQ(raw.value_->val.array.lparray[1].val.num, 1.0);
    ASSERT_DOUBLE_EQ(raw.value_->val.array.lparray[2].val.num, 0.0);
    ASSERT_DOUBLE_EQ(raw.value_->val.array.lparray[3].val.num, 3.0);
    RawText_ weights(L"weights"), signedWeights(L"2;-1");
    OPER_ weightedCells[]{inputs.cell_, ids.cell_, weights.cell_, signedWeights.cell_};
    auto weightedRange = Multi(weightedCells, 2, 2);
    Output_ weightedRequest(Call("xl_PortfolioWeightedRiskRequest_New", &nameB.cell_, &weightedRange));
    ASSERT_EQ(weightedRequest.Text().find("#Error:"), std::string::npos) << weightedRequest.Text();
    Output_ weighted(Call("xl_PortfolioMonteCarlo_ValueWithWeightedRisk", portfolio.Scalar(), &paths, weightedRequest.Scalar(), &nil, &nil));
    ASSERT_EQ(weighted.Text().find("#Error:"), std::string::npos) << weighted.Text();
    Output_ objective(Call("xl_PortfolioRiskResult_Get_Objective", weighted.Scalar()));
    ASSERT_DOUBLE_EQ(objective.Scalar()->val.num, 4.0);
    Output_ gradient(Call("xl_PortfolioRiskResult_Get_Jacobian", weighted.Scalar(), &nil));
    ASSERT_EQ(gradient.value_->val.array.rows, 1);
    ASSERT_EQ(gradient.value_->val.array.columns, 3);
    ASSERT_DOUBLE_EQ(gradient.value_->val.array.lparray[0].val.num, 1.0);
    ASSERT_DOUBLE_EQ(gradient.value_->val.array.lparray[1].val.num, 2.0);
    ASSERT_DOUBLE_EQ(gradient.value_->val.array.lparray[2].val.num, -1.0);
    OPER_ boolean{};
    boolean.xltype = xltypeBool;
    boolean.val.xbool = true;
    requestCells[3] = boolean;
    Output_ widthType(Call("xl_PortfolioJacobianRiskRequest_New", &nameA.cell_, &requestRange));
    CheckError(widthType, {"max_block_width", "size_t integer"});
    requestCells[3] = Number(2);
    for (const OPER_* invalid : {&boolean, &zero, &ids.cell_}) {
        Output_ error(Call("xl_PortfolioMonteCarlo_ValueWithJacobianRisk", portfolio.Scalar(), invalid, request.Scalar(), &nil, &nil));
        CheckError(error, {"InvalidPathCount", "n_paths"});
    }
    Output_ reportType(Call("xl_PortfolioRiskResult_Get_Jacobian", result.Scalar(), &spot));
    CheckError(reportType, {"reported", "boolean"});
    Output_ tradeType(Call("xl_PortfolioRiskResult_Get_Product", result.Scalar(), &boolean));
    CheckError(tradeType, {"trade", "excluding bool"});
    auto fractional = Number(0.5);
    Output_ tradeFraction(Call("xl_PortfolioRiskResult_Get_Product", result.Scalar(), &fractional));
    CheckError(tradeFraction, {"trade", "exactly representable"});
    requestCells[1] = nil;
    Output_ emptyRequest(Call("xl_PortfolioJacobianRiskRequest_New", &nameB.cell_, &requestRange));
    Output_ emptyResult(Call("xl_PortfolioMonteCarlo_ValueWithJacobianRisk", portfolio.Scalar(), &paths, emptyRequest.Scalar(), &nil, &nil));
    ASSERT_EQ(emptyResult.Text().find("#Error:"), std::string::npos) << emptyResult.Text();
    Output_ shape(Call("xl_PortfolioRiskResult_Get_Shape", emptyResult.Scalar()));
    ASSERT_DOUBLE_EQ(shape.value_->val.array.lparray[0].val.num, 2.0);
    ASSERT_DOUBLE_EQ(shape.value_->val.array.lparray[1].val.num, 0.0);
    Output_ emptyRaw(Call("xl_PortfolioRiskResult_Get_Jacobian", emptyResult.Scalar(), &nil));
    ASSERT_EQ(emptyRaw.Scalar()->xltype, xltypeStr);
    ASSERT_EQ(emptyRaw.Scalar()->val.str[0], 0);
}

TEST(ScriptExcelRawTest, TestNullableInputsAndExplicitEmptySnapshot) {
    Excel::ScriptTestInitialize(1);
    const auto previous = Excel::ScriptTestSetDate(Date_(2026, 9, 12));
    RawText_ name(L"raw"), script(L"pay PAYS SPOT()"), empty(L"");
    auto date = Number(46287), spot = Number(100), zero = Number(0), paths = Number(1), nil = Blank();
    auto blankRange = Multi(&nil, 1, 1);
    Output_ product(Call("xl_Product_New", &name.cell_, &date, &script.cell_));
    Output_ model(Call("xl_BSModelData_New", &name.cell_, &spot, &zero, &zero, &zero));
    for (const auto* blank : {&nil, &blankRange, &empty.cell_}) {
        Output_ result(Call("xl_MonteCarlo_ValueWithSettings", product.Scalar(), model.Scalar(), &paths, blank, blank));
        ASSERT_EQ(result.value_->val.array.rows, 1);
        ASSERT_EQ(result.value_->val.array.columns, 2);
        const auto& pv = result.value_->val.array.lparray[1];
        ASSERT_EQ(pv.xltype, xltypeNum);
        ASSERT_DOUBLE_EQ(pv.val.num, 100.);
        Output_ valuation(Call("xl_ScriptValuationSettings_New", &name.cell_, blank, blank));
        ASSERT_EQ(valuation.Text().find("#Error:"), std::string::npos) << valuation.Text();
    }
    Output_ snapshot(Call("xl_MarketFixingSnapshot_New", &nil, &nil, &nil));
    ASSERT_FALSE(snapshot.Text().empty());
    ASSERT_EQ(snapshot.Text().find("#Error:"), std::string::npos);
    Output_ valuation(Call("xl_ScriptValuationSettings_New", &name.cell_, &nil, snapshot.Scalar()));
    RawText_ historical(L"pay PAYS FIX(EQ[AAPL], 2026-09-11)");
    Output_ historyProduct(Call("xl_Product_New", &name.cell_, &date, &historical.cell_));
    Output_ missing(Call("xl_MonteCarlo_ValueWithSettings", historyProduct.Scalar(), model.Scalar(), &paths, valuation.Scalar(), &nil));
    CheckError(missing, {"MissingFixing", "ExplicitSnapshot", "2026-09-11 00:00:00"});
    Output_ wrongClass(Call("xl_MonteCarlo_ValueWithSettings", product.Scalar(), model.Scalar(), &paths, model.Scalar(), &nil));
    CheckError(wrongClass, {"valuation"});
    Output_ zeroHandle(Call("xl_MonteCarlo_ValueWithSettings", product.Scalar(), model.Scalar(), &paths, &zero, &nil));
    CheckError(zeroHandle, {"valuation"});
    Excel::ScriptTestSetDate(previous);
}
TEST(ScriptExcelRawTest, TestMarketIvSettingsActualOperBlankAndStrictInputs) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"market_iv_raw"), empty(L""), key(L"max_iterations_per_start"), unknown(L"typo"), numericText(L"4");
    auto blank = Blank();
    auto malformed = Multi(nullptr, -1, 2);
    Output_ badArray(Call("xl_MarketIvFitSettings_New", &name.cell_, &malformed));
    ASSERT_NO_FATAL_FAILURE(CheckError(badArray, {"settings", "array dimensions"}));
    OPER_ missing{};
    missing.xltype = xltypeMissing;
    OPER_ boolean{};
    boolean.xltype = xltypeBool;
    boolean.val.xbool = 1;
    OPER_ error{};
    error.xltype = xltypeErr;
    error.val.err = xlerrValue;
    for (const auto* factory :
         {"xl_MarketIvFitSettings_New", "xl_MarketIvEvaluationSettings_New", "xl_MarketIvDupireSettings_New", "xl_MarketIvRefitRiskSettings_New"}) {
        for (const auto shape : {std::pair<int, int>{2, 3}, {6, 1}}) {
            for (const auto value : {blank, empty.cell_, missing}) {
                std::array<OPER_, 6> cells;
                cells.fill(value);
                auto range = Multi(cells.data(), shape.first, shape.second);
                Output_ settings(Call(factory, &name.cell_, &range));
                ASSERT_EQ(settings.Text().find("#Error:"), std::string::npos) << settings.Text();
                for (const auto invalid : {Number(0.), key.cell_, boolean, error}) {
                    cells[5] = invalid;
                    Output_ rejected(Call(factory, &name.cell_, &range));
                    ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"settings", "two columns"}));
                }
            }
        }
    }
    OPER_ integer{};
    integer.xltype = xltypeInt;
    integer.val.w = 4;
    OPER_ cells[]{key.cell_, integer};
    auto range = Multi(cells, 1, 2);
    Output_ valid(Call("xl_MarketIvFitSettings_New", &name.cell_, &range));
    ASSERT_EQ(valid.Text().find("#Error:"), std::string::npos);
    for (const auto invalid : {blank, boolean, numericText.cell_, error}) {
        cells[1] = invalid;
        Output_ rejected(Call("xl_MarketIvFitSettings_New", &name.cell_, &range));
        ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"settings"}));
    }
    cells[0] = unknown.cell_;
    cells[1] = integer;
    Output_ rejected(Call("xl_MarketIvFitSettings_New", &name.cell_, &range));
    ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"unknown settings key"}));
}

TEST(ScriptExcelRawTest, TestMarketIvFitActualXllOwningAndTypedRejection) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"market_iv_fit"), id(L"atm"), call(L"CALL"), iv(L"DECIMAL_IV");
    auto date = Number(Date::ToExcel(Date_(2026, 10, 19))), expiry = Number(Date::ToExcel(Date_(2027, 10, 19)));
    auto spot = Number(100.), zero = Number(0.), blank = Blank();
    Output_ market(Call("xl_MarketIvFlatMarket_New", &name.cell_, &date, &spot, &zero, &zero, &expiry));
    ASSERT_EQ(market.Text().find("#Error:"), std::string::npos) << market.Text();
    OPER_ quoteCells[]{id.cell_, expiry, spot, call.cell_, iv.cell_, Number(.2), blank, blank, blank};
    auto quotes = Multi(quoteCells, 1, 9);
    Output_ request(Call("xl_MarketIvFitRequest_New", &name.cell_, market.Scalar(), &quotes, &blank));
    ASSERT_EQ(request.Text().find("#Error:"), std::string::npos) << request.Text();
    Output_ fit(Call("xl_MarketIvFitResult_New", &name.cell_, request.Scalar()));
    Output_ snapshot(Call("xl_MarketIvFitResult_Get_Snapshot", fit.Scalar()));
    ASSERT_EQ(snapshot.Text().find("#Error:"), std::string::npos) << snapshot.Text();
    auto time = Number(.5);
    Output_ query(Call("xl_MarketIvQuery_New", &name.cell_, &spot, &time));
    Output_ point(Call("xl_MarketIvPointResult_New", &name.cell_, snapshot.Scalar(), query.Scalar(), &blank));
    Output_ values(Call("xl_MarketIvPointResult_Get_Values", point.Scalar()));
    ASSERT_EQ(values.value_->val.array.rows, 19);
    ASSERT_NEAR(values.value_->val.array.lparray[14 * 2 + 1].val.num, .2, 1e-10);
    OPER_ boolean{};
    boolean.xltype = xltypeBool;
    boolean.val.xbool = 1;
    Output_ badQuery(Call("xl_MarketIvQuery_New", &name.cell_, &boolean, &time));
    ASSERT_NO_FATAL_FAILURE(CheckError(badQuery, {"strike", "excluding bool"}));
    RawText_ nul(std::wstring(L"a\0b", 3));
    quoteCells[0] = nul.cell_;
    Output_ badId(Call("xl_MarketIvFitRequest_New", &name.cell_, market.Scalar(), &quotes, &blank));
    ASSERT_NO_FATAL_FAILURE(CheckError(badId, {"quotes", "NUL"}));
}

TEST(ScriptExcelRawTest, TestMarketIvGeneratedScalarInputsRejectBadStorage) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"market_iv_scalar_storage");
    auto date = Number(Date::ToExcel(Date_(2026, 10, 19))), expiry = Number(Date::ToExcel(Date_(2027, 10, 19)));
    auto spot = Number(100.), zero = Number(0.), time = Number(.5);
    OPER_ termCells[]{expiry, spot, Number(1.)};
    auto terms = Multi(termCells, 1, 3);
    CheckMarketIvBadStorage("strike", [&](const OPER_* bad) { return Call("xl_MarketIvQuery_New", &name.cell_, bad, &time); });
    CheckMarketIvBadStorage("time", [&](const OPER_* bad) { return Call("xl_MarketIvQuery_New", &name.cell_, &spot, bad); });
    CheckMarketIvBadStorage("evaluation_date", [&](const OPER_* bad) {
        return Call("xl_MarketIvMarket_New", &name.cell_, bad, &spot, &terms);
    });
    CheckMarketIvBadStorage("spot", [&](const OPER_* bad) { return Call("xl_MarketIvMarket_New", &name.cell_, &date, bad, &terms); });
    CheckMarketIvBadStorage("evaluation_date", [&](const OPER_* bad) {
        return Call("xl_MarketIvFlatMarket_New", &name.cell_, bad, &spot, &zero, &zero, &expiry);
    });
    CheckMarketIvBadStorage("spot", [&](const OPER_* bad) {
        return Call("xl_MarketIvFlatMarket_New", &name.cell_, &date, bad, &zero, &zero, &expiry);
    });
    CheckMarketIvBadStorage("rate", [&](const OPER_* bad) {
        return Call("xl_MarketIvFlatMarket_New", &name.cell_, &date, &spot, bad, &zero, &expiry);
    });
    CheckMarketIvBadStorage("dividend_yield", [&](const OPER_* bad) {
        return Call("xl_MarketIvFlatMarket_New", &name.cell_, &date, &spot, &zero, bad, &expiry);
    });
}

TEST(ScriptExcelRawTest, TestMarketIvGeneratedRangeInputsRejectBadStorage) {
    Excel::ScriptTestInitialize(1);
    RawText_ name(L"market_iv_range_storage"), id(L"atm"), quantity(L"CALL_PRICE");
    auto date = Number(Date::ToExcel(Date_(2026, 10, 19))), expiry = Number(Date::ToExcel(Date_(2027, 10, 19)));
    auto spot = Number(100.), zero = Number(0.), time = Number(.5), blank = Blank();
    Output_ market(Call("xl_MarketIvFlatMarket_New", &name.cell_, &date, &spot, &zero, &zero, &expiry));
    ASSERT_EQ(market.Text().find("#Error:"), std::string::npos) << market.Text();
    OPER_ outputCells[]{spot, time, quantity.cell_};
    auto outputs = Multi(outputCells, 1, 3);
    CheckMarketIvBadStorage("terms", [&](const OPER_* bad) { return Call("xl_MarketIvMarket_New", &name.cell_, &date, &spot, bad); });
    CheckMarketIvBadStorage("expiries", [&](const OPER_* bad) {
        return Call("xl_MarketIvFlatMarket_New", &name.cell_, &date, &spot, &zero, &zero, bad);
    });
    CheckMarketIvBadStorage("quotes", [&](const OPER_* bad) { return Call("xl_MarketIvFitRequest_New", &name.cell_, market.Scalar(), bad, &blank); });
    CheckMarketIvBadStorage("spots", [&](const OPER_* bad) { return Call("xl_MarketIvDupireRequest_New", &name.cell_, bad, &time, &blank); });
    CheckMarketIvBadStorage("times", [&](const OPER_* bad) { return Call("xl_MarketIvDupireRequest_New", &name.cell_, &spot, bad, &blank); });
    CheckMarketIvBadStorage("quote_ids", [&](const OPER_* bad) {
        return Call("xl_MarketIvRefitRiskRequest_New", &name.cell_, bad, &outputs, &blank, &blank);
    });
    CheckMarketIvBadStorage("outputs", [&](const OPER_* bad) {
        return Call("xl_MarketIvRefitRiskRequest_New", &name.cell_, &id.cell_, bad, &blank, &blank);
    });
    CheckMarketIvBadStorage("steps", [&](const OPER_* bad) {
        return Call("xl_MarketIvRefitRiskRequest_New", &name.cell_, &id.cell_, &outputs, &blank, bad);
    });
}

TEST(ScriptExcelRawTest, TestDescribeParserBudgetIsIndependentPerDate) {
    Excel::ScriptTestInitialize(1);
    RawBudgetTable_ table(false);
    Output_ product(Call("xl_Product_New", &table.name_.cell_, &table.dateRange_, &table.scriptRange_));
    ASSERT_NE(product.Text().find("#Error:"), 0);
    Output_ description(Call("xl_Product_Describe", product.Scalar()));
    CheckRawBudgetDescription(description);
}

TEST(ScriptExcelRawTest, TestDescribeParserBudgetCombinesSameDateRows) {
    Excel::ScriptTestInitialize(1);
    RawBudgetTable_ table(true);
    Output_ product(Call("xl_Product_New", &table.name_.cell_, &table.dateRange_, &table.scriptRange_));
    ASSERT_NE(product.Text().find("#Error:"), 0);
    Output_ description(Call("xl_Product_Describe", product.Scalar()));
    const auto text = description.Text();
    ASSERT_EQ(text.substr(0, 7), "#Error:");
    for (const auto& field : Script::TestSupport::MergedBudgetErrorFields())
        ASSERT_NE(text.find(field.c_str()), std::string::npos) << text;
}

TEST(ScriptExcelRawTest, TestScriptQuoteRiskRequestReadsFieldsAfterBlankRows) {
    Excel::ScriptTestInitialize(1);
    RawText_ measure(L"measure_id"), price(L"Price"), unknown(L"Unknown");
    for (const auto gap : {false, true}) {
        for (const auto duplicate : {false, true}) {
            std::vector<OPER_> cells{measure.cell_, price.cell_};
            if (gap)
                cells.insert(cells.end(), {Blank(), Blank()});
            cells.insert(cells.end(), {duplicate ? measure.cell_ : unknown.cell_, price.cell_});
            auto settings = Multi(cells.data(), static_cast<int>(cells.size() / 2), 2);
            Output_ rejected(Call("xl_ScriptCurveQuoteRiskRequest_New", &settings));
            const auto row = "settings row=" + std::to_string(settings.val.array.rows);
            ASSERT_NO_FATAL_FAILURE(CheckError(
                rejected, {"ScriptCurveQuoteRiskRequest_New", row.c_str(), duplicate ? "duplicate key measure_id" : "Unknown; unknown field"}));
        }
    }
}

TEST(ScriptExcelRawTest, TestScriptQuoteRiskLivePayoffAfterBlankRows) {
    const auto fit = ScriptQuoteRiskCalibration();
    const auto& spec = *fit->curveFit_->resolvedSpec_;
    const Handle_<StorableScriptCurveQuoteRiskSnapshot_> snapshot(
        new StorableScriptCurveQuoteRiskSnapshot_(NewScriptCurveQuoteRiskSnapshot(*fit->curveFit_, {{1e-12, 1e-12}, 1e-10, 1e-12})));
    ASSERT_TRUE(snapshot->val_.MappingAvailable());
    const auto context = RawHandle(Handle_<Storable_>(new StorableCurveInstrumentCalibrationSpec_(spec)));
    const auto instrument = RawHandle(spec.observations_[0]->Instrument()), saved = RawHandle(snapshot);
    RawText_ measure(L"measure_id"), price(L"Price"), liveKey(L"live_quote_payoff");
    for (const auto gap : {false, true}) {
        for (const auto live : {false, true}) {
            OPER_ flag{};
            flag.xltype = xltypeBool;
            flag.val.xbool = live;
            std::vector<OPER_> cells{measure.cell_, price.cell_};
            if (gap)
                cells.insert(cells.end(), {Blank(), Blank()});
            cells.insert(cells.end(), {liveKey.cell_, flag});
            auto settings = Multi(cells.data(), static_cast<int>(cells.size() / 2), 2);
            Output_ request(Call("xl_ScriptCurveQuoteRiskRequest_New", &settings));
            ASSERT_NE(request.Text().substr(0, 7), "#Error:") << request.Text();
            Output_ result(Call("xl_CalibrationInstrument_ValueWithQuoteRisk", &instrument.cell_, &saved.cell_, &context.cell_, request.Scalar()));
            Output_ status(Call("xl_ScriptCurveQuoteRiskResult_Get_Status", result.Scalar()));
            ASSERT_EQ(status.Text(), live ? "Unavailable" : "Available");
            Output_ pv(Call("xl_ScriptCurveQuoteRiskResult_Get_PV", result.Scalar()));
            if (live) {
                ASSERT_NO_FATAL_FAILURE(CheckError(pv, {"unavailable"}));
                Output_ diagnostics(Call("xl_ScriptCurveQuoteRiskResult_Get_Diagnostics", result.Scalar()));
                ASSERT_GT(diagnostics.value_->val.array.rows, 1);
                CheckText(diagnostics.value_->val.array.lparray[diagnostics.value_->val.array.columns], L"ScriptCurveQuoteRiskLiveQuoteUnsupported");
            } else {
                ASSERT_EQ(pv.Scalar()->xltype, xltypeNum);
                ASSERT_NEAR(pv.Scalar()->val.num, -.9791429146240347, 1e-10);
            }
        }
    }
}

TEST(ScriptExcelRawTest, TestScriptQuoteRiskAccuracyReadsFieldsAfterBlankRows) {
    Excel::ScriptTestInitialize(1);
    RawScriptQuoteRiskAccuracy_ accuracy;
    RawText_ unknown(L"Unknown");
    for (const auto gap : {false, true}) {
        for (const auto duplicate : {false, true}) {
            auto cells = accuracy.Fields();
            if (gap)
                cells.insert(cells.end(), {Blank(), Blank()});
            cells.insert(cells.end(), {duplicate ? accuracy.condition_.cell_ : unknown.cell_, Number(1e-10)});
            auto settings = Multi(cells.data(), static_cast<int>(cells.size() / 2), 2);
            Output_ rejected(Call("xl_ScriptCurveQuoteRiskAccuracy_New", &settings));
            const auto row = "settings row=" + std::to_string(settings.val.array.rows);
            ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"ScriptCurveQuoteRiskAccuracy_New", row.c_str(),
                                                          duplicate ? "duplicate key min_reciprocal_condition" : "Unknown; unknown field"}));
        }
    }
}

TEST(ScriptExcelRawTest, TestScriptQuoteRiskExplicitPivotAfterBlankRows) {
    const auto fit = RawHandle(ScriptQuoteRiskCalibration());
    RawScriptQuoteRiskAccuracy_ accuracy;
    RawText_ pivot(L"relative_pivot_tolerance");
    for (const auto gap : {false, true}) {
        for (const auto strict : {false, true}) {
            auto cells = accuracy.Fields();
            if (gap)
                cells.insert(cells.end(), {Blank(), Blank()});
            if (strict)
                cells.insert(cells.end(), {pivot.cell_, Number(.99)});
            auto settings = Multi(cells.data(), static_cast<int>(cells.size() / 2), 2);
            Output_ configured(Call("xl_ScriptCurveQuoteRiskAccuracy_New", &settings));
            ASSERT_NE(configured.Text().substr(0, 7), "#Error:") << configured.Text();
            Output_ snapshot(Call("xl_ScriptCurveQuoteRiskSnapshot_New", &fit.cell_, configured.Scalar()));
            Output_ status(Call("xl_ScriptCurveQuoteRiskSnapshot_Get_Status", snapshot.Scalar()));
            ASSERT_EQ(status.Text(), strict ? "Unavailable" : "Available");
            if (strict) {
                Output_ diagnostics(Call("xl_ScriptCurveQuoteRiskSnapshot_Get_Diagnostics", snapshot.Scalar()));
                ASSERT_GT(diagnostics.value_->val.array.rows, 1);
                CheckText(diagnostics.value_->val.array.lparray[diagnostics.value_->val.array.columns], L"ScriptCurveQuoteRiskJacobianRejected");
            }
        }
    }
}
#endif

#ifdef _WIN32
TEST(ExcelXccyMonteCarloNativeTest, TestGeneratedRequestBlankPhaseAndStrictOptions) {
    Excel::ScriptTestInitialize(1);
    const Handle_<StorableCalibrationMonteCarloSampling_> sampling(
        new StorableCalibrationMonteCarloSampling_({"PseudoRandom", 8, 4, 1024, "dal.mrg32-normal-paths/1"}));
    const auto id = Excel::ScriptTestStoreRepository(handle_cast<Storable_>(sampling));
    RawText_ measure(L"Price"), phase(L"Validation"), sample(std::wstring(id.begin(), id.end()));
    auto blank = Blank();
    Output_ missing(Call("xl_XccyMonteCarloRequest_New", &measure.cell_, &blank, &sample.cell_, &blank));
    ASSERT_NO_FATAL_FAILURE(CheckError(missing, {"InvalidCalibrationPlan", "/phase"}));
    Output_ valid(Call("xl_XccyMonteCarloRequest_New", &measure.cell_, &phase.cell_, &sample.cell_, &blank));
    ASSERT_NE(valid.Text().substr(0, 7), "#Error:");
    RawText_ key(L"phase");
    OPER_ cells[]{key.cell_, phase.cell_};
    auto options = Multi(cells, 1, 2);
    Output_ duplicate(Call("xl_XccyMonteCarloRequest_New", &measure.cell_, &phase.cell_, &sample.cell_, &options));
    ASSERT_NO_FATAL_FAILURE(CheckError(duplicate, {"XccyMonteCarloRequest_New", "settings row=1 column=1", "field=phase"}));
}

TEST(ExcelXccyMonteCarloNativeTest, TestGeneratedDynamicsPreservesNumericBooleanCellLocation) {
    Excel::ScriptTestInitialize(1);
    RawText_ domestic(L"domestic_a"), foreign(L"foreign_a");
    OPER_ settingsCells[]{domestic.cell_, Number(.03), foreign.cell_, Number(.07)};
    auto settings = Multi(settingsCells, 2, 2);
    RawText_ end(L"end_date"), sd(L"sigma_domestic"), sf(L"sigma_foreign"), sx(L"sigma_fx");
    OPER_ bad{};
    bad.xltype = xltypeBool;
    bad.val.xbool = 1;
    OPER_ bucketCells[]{end.cell_, sd.cell_, sf.cell_, sx.cell_, Number(Date::ToExcel(Date_(2029, 10, 20))), Number(.01), bad, Number(.12)};
    auto buckets = Multi(bucketCells, 2, 4);
    RawText_ factor(L"factor"), usd(L"rate:USD"), eur(L"rate:EUR"), fx(L"fx:EUR/USD");
    OPER_ correlationCells[]{factor.cell_, usd.cell_,  eur.cell_,  fx.cell_,     usd.cell_, Number(1.),  Number(.3),   Number(-.2),
                             eur.cell_,    Number(.3), Number(1.), Number(-.25), fx.cell_,  Number(-.2), Number(-.25), Number(1.)};
    auto correlation = Multi(correlationCells, 4, 4);
    Output_ rejected(Call("xl_XccyGaussianDynamicsSpec_New", &settings, &buckets, &correlation));
    ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"XccyGaussianDynamicsSpec_New", "buckets row=2 column=3", "excluding bool"}));
}

namespace {
    std::wstring XccyRawHandle(Storable_* value) {
        const auto id = Excel::ScriptTestStoreRepository(Handle_<Storable_>(value));
        return std::wstring(id.begin(), id.end());
    }
    struct XccyRawTables_ {
        const XccyGaussianModelSpec_ model_ = TestXccyMoments::ModelSpec();
        RawText_ domestic_{XccyRawHandle(new StorableCurveBlock_(model_.market_.domesticBlock_))},
            foreign_{XccyRawHandle(new StorableCurveBlock_(model_.market_.foreignBlock_))},
            basis_{XccyRawHandle(new StorableDiscountCurve_(model_.market_.basis_))},
            pair_{XccyRawHandle(new StorableCurrencyPair_(*model_.market_.pair_))},
            sampling_{XccyRawHandle(new StorableCalibrationMonteCarloSampling_({"PseudoRandom", 8, 4, 1024, "dal.mrg32-normal-paths/1"}))};
        RawText_ measure_{L"Price"}, phase_{L"Validation"}, method_{L"derivative_method"}, none_{L"None"}, valuation_{L"valuation_time"},
            pairKey_{L"pair"}, collateral_{L"collateral_currency"}, usd_{L"USD"}, spot_{L"fx_spot"}, routeKey_{L"discount_route"}, route_{L"USD.OIS"},
            domesticA_{L"domestic_a"}, foreignA_{L"foreign_a"}, end_{L"end_date"}, sd_{L"sigma_domestic"}, sf_{L"sigma_foreign"}, sx_{L"sigma_fx"},
            factor_{L"factor"}, rateUsd_{L"rate:USD"}, rateEur_{L"rate:EUR"}, fx_{L"fx:EUR/USD"}, scale_{L"error_scale"}, value_{L"value"},
            numerical_{L"numerical_error"};
        OPER_ bucketCells_[8]{end_.cell_,  sd_.cell_,    sf_.cell_,  sx_.cell_, Number(Date::ToExcel(model_.dynamics_.bucketEndDates_[0])),
                              Number(.01), Number(.009), Number(.12)};
        OPER_ correlationCells_[16]{factor_.cell_, rateUsd_.cell_, rateEur_.cell_, fx_.cell_,  rateUsd_.cell_, Number(1),
                                    Number(.3),    Number(-.2),    rateEur_.cell_, Number(.3), Number(1),      Number(-.25),
                                    fx_.cell_,     Number(-.2),    Number(-.25),   Number(1)};
        OPER_ buckets_ = Multi(bucketCells_, 2, 4), correlation_ = Multi(correlationCells_, 4, 4);
        struct Case_ {
            const char* function_;
            std::vector<OPER_> cells_;
            std::function<OPER_*(const OPER_*)> call_;
        };
        std::vector<Case_> Cases() {
            return {{"XccyGaussianMarketSpec_New",
                     {valuation_.cell_, Number(Date::ToExcel(model_.market_.valuationTime_.Date())), pairKey_.cell_, pair_.cell_, collateral_.cell_,
                      usd_.cell_, spot_.cell_, Number(1.1), routeKey_.cell_, route_.cell_},
                     [this](const OPER_* settings) {
                         return Call("xl_XccyGaussianMarketSpec_New", settings, &domestic_.cell_, &foreign_.cell_, &basis_.cell_);
                     }},
                    {"XccyGaussianDynamicsSpec_New",
                     {domesticA_.cell_, Number(.03), foreignA_.cell_, Number(.07)},
                     [this](const OPER_* settings) { return Call("xl_XccyGaussianDynamicsSpec_New", settings, &buckets_, &correlation_); }},
                    {"XccyMonteCarloRequest_New",
                     {method_.cell_, none_.cell_},
                     [this](const OPER_* settings) {
                         return Call("xl_XccyMonteCarloRequest_New", &measure_.cell_, &phase_.cell_, &sampling_.cell_, settings);
                     }},
                    {"XccyMonteCarloReference_New",
                     {value_.cell_, Number(.1), numerical_.cell_, Number(0)},
                     [](const OPER_* settings) { return Call("xl_XccyMonteCarloReference_New", settings); }},
                    {"XccyMonteCarloPrecision_New", {scale_.cell_, Number(.01)}, [](const OPER_* settings) {
                         return Call("xl_XccyMonteCarloPrecision_New", settings);
                     }}};
        }
    };
} // namespace

TEST(ExcelXccyMonteCarloNativeTest, TestGeneratedSettingsKeepRowsAfterBlank) {
    InitGlobalData(1);
    Excel::ScriptTestInitialize(1);
    XccyRawTables_ tables;
    RawText_ unknown(L"unknown_after_blank");
    for (auto test : tables.Cases()) {
        SCOPED_TRACE(test.function_);
        auto settings = Multi(test.cells_.data(), static_cast<int>(test.cells_.size() / 2), 2);
        Output_ valid(test.call_(&settings));
        ASSERT_NE(valid.Text().substr(0, 7), "#Error:") << valid.Text();
        const auto firstKey = test.cells_[0];
        test.cells_.insert(test.cells_.end(), {Blank(), Blank(), unknown.cell_, Number(99)});
        settings = Multi(test.cells_.data(), static_cast<int>(test.cells_.size() / 2), 2);
        const auto row = "settings row=" + std::to_string(settings.val.array.rows) + " column=1";
        Output_ invalid(test.call_(&settings));
        ASSERT_NO_FATAL_FAILURE(CheckError(invalid, {test.function_, row.c_str(), "unknown_after_blank"}));
        std::wstring key(firstKey.val.str + 1, firstKey.val.str[0]);
        std::transform(key.begin(), key.end(), key.begin(),
                       [](wchar_t c) { return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c; });
        RawText_ duplicate(key);
        test.cells_[test.cells_.size() - 2] = duplicate.cell_;
        Output_ repeated(test.call_(&settings));
        ASSERT_NO_FATAL_FAILURE(CheckError(repeated, {test.function_, row.c_str(), "duplicate normalized field"}));
        test.cells_.resize(test.cells_.size() - 2);
        settings = Multi(test.cells_.data(), static_cast<int>(test.cells_.size() / 2), 2);
        Output_ trailingBlank(test.call_(&settings));
        ASSERT_NE(trailingBlank.Text().substr(0, 7), "#Error:") << trailingBlank.Text();
        test.cells_.insert(test.cells_.begin(), {Blank(), Blank()});
        settings = Multi(test.cells_.data(), static_cast<int>(test.cells_.size() / 2), 2);
        Output_ leadingBlank(test.call_(&settings));
        ASSERT_NE(leadingBlank.Text().substr(0, 7), "#Error:") << leadingBlank.Text();
    }
}

TEST(ExcelXccyMonteCarloNativeTest, TestGeneratedSettingsRejectRawErrorBeforeConversion) {
    InitGlobalData(1);
    Excel::ScriptTestInitialize(1);
    XccyRawTables_ tables;
    OPER_ error{};
    error.xltype = xltypeErr;
    error.val.err = xlerrValue;
    RawText_ key(L"error_after_blank");
    for (auto test : tables.Cases()) {
        SCOPED_TRACE(test.function_);
        test.cells_.insert(test.cells_.end(), {Blank(), Blank(), key.cell_, error});
        auto settings = Multi(test.cells_.data(), static_cast<int>(test.cells_.size() / 2), 2);
        const auto row = "settings row=" + std::to_string(settings.val.array.rows) + " column=2";
        Output_ invalid(test.call_(&settings));
        ASSERT_NO_FATAL_FAILURE(CheckError(invalid, {test.function_, row.c_str(), "field=error_after_blank", "Excel type="}));
        test.cells_[test.cells_.size() - 2] = error;
        const auto keyRow = "settings row=" + std::to_string(settings.val.array.rows) + " column=1";
        Output_ invalidKey(test.call_(&settings));
        ASSERT_NO_FATAL_FAILURE(CheckError(invalidKey, {test.function_, keyRow.c_str(), "Excel type="}));
    }
}

TEST(ExcelXccyMonteCarloNativeTest, TestGeneratedDynamicsReadsCompleteTablesAndRawErrors) {
    InitGlobalData(1);
    Excel::ScriptTestInitialize(1);
    XccyRawTables_ tables;
    auto settingsCase = tables.Cases()[1];
    auto settings = Multi(settingsCase.cells_.data(), 2, 2);
    OPER_ error{};
    error.xltype = xltypeErr;
    error.val.err = xlerrValue;
    for (const auto column : {1, 2, 3}) {
        const auto saved = tables.bucketCells_[4 + column];
        tables.bucketCells_[4 + column] = error;
        const auto position = "buckets row=2 column=" + std::to_string(column + 1);
        Output_ invalid(settingsCase.call_(&settings));
        ASSERT_NO_FATAL_FAILURE(CheckError(invalid, {"XccyGaussianDynamicsSpec_New", position.c_str(), "field=sigma_", "Excel type="}));
        tables.bucketCells_[4 + column] = saved;
    }
    tables.correlationCells_[10] = error;
    Output_ correlationError(settingsCase.call_(&settings));
    ASSERT_NO_FATAL_FAILURE(CheckError(correlationError, {"XccyGaussianDynamicsSpec_New", "correlation row=3 column=3", "field=rate:EUR"}));
    tables.correlationCells_[10] = Number(1);
    auto bucketCells = std::vector<OPER_>(std::begin(tables.bucketCells_), std::end(tables.bucketCells_));
    bucketCells.insert(bucketCells.end(), 4, Blank());
    bucketCells.insert(bucketCells.end(), {Number(60000), Number(.02), Number(.015), Number(.1)});
    tables.buckets_ = Multi(bucketCells.data(), 4, 4);
    Output_ blankBucket(settingsCase.call_(&settings));
    ASSERT_NO_FATAL_FAILURE(CheckError(blankBucket, {"XccyGaussianDynamicsSpec_New", "buckets row=3 column=1", "field=end_date"}));
    tables.buckets_ = Multi(tables.bucketCells_, 2, 4);
    auto correlationCells = std::vector<OPER_>(std::begin(tables.correlationCells_), std::end(tables.correlationCells_));
    correlationCells.insert(correlationCells.end(), 4, Blank());
    correlationCells.insert(correlationCells.end(), 4, Number(99));
    tables.correlation_ = Multi(correlationCells.data(), 6, 4);
    Output_ oversized(settingsCase.call_(&settings));
    ASSERT_NO_FATAL_FAILURE(CheckError(oversized, {"XccyGaussianDynamicsSpec_New", "correlation", "expected named 3x3"}));
}

TEST(ExcelXccyMonteCarloNativeTest, TestGeneratedPrecisionKeepsNumericTypesAndOriginalRows) {
    InitGlobalData(1);
    Excel::ScriptTestInitialize(1);
    RawText_ scale(L"error_scale"), sigma(L"sigma");
    OPER_ integer{};
    integer.xltype = xltypeInt;
    integer.val.w = 4;
    OPER_ cells[]{scale.cell_, Number(.01), Blank(), Blank(), sigma.cell_, integer};
    auto settings = Multi(cells, 3, 2);
    Output_ valid(Call("xl_XccyMonteCarloPrecision_New", &settings));
    ASSERT_NE(valid.Text().substr(0, 7), "#Error:") << valid.Text();
    OPER_ boolean{};
    boolean.xltype = xltypeBool;
    boolean.val.xbool = 1;
    RawText_ text(L"4");
    for (const auto invalid : {boolean, text.cell_, Number(std::numeric_limits<double>::infinity())}) {
        cells[5] = invalid;
        Output_ rejected(Call("xl_XccyMonteCarloPrecision_New", &settings));
        ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {"XccyMonteCarloPrecision_New", "settings row=3 column=2", "field=sigma", "finite number"}));
    }
}

TEST(ExcelXccyMonteCarloNativeTest, TestGeneratedTableStorageAndOptionalBlankControls) {
    InitGlobalData(1);
    Excel::ScriptTestInitialize(1);
    XccyRawTables_ tables;
    for (const auto& test : tables.Cases()) {
        SCOPED_TRACE(test.function_);
        for (const auto rows : {-1, 0, 1, 1048577}) {
            auto settings = Multi(nullptr, rows, 2);
            Output_ rejected(test.call_(&settings));
            ASSERT_NO_FATAL_FAILURE(CheckError(rejected, {test.function_, "settings row=1 column=1", "dimensions/storage"}));
        }
    }
    const auto request = tables.Cases()[2];
    RawText_ empty(L"");
    auto blank = Blank(), missing = Blank();
    missing.xltype = xltypeMissing;
    auto scalarBlank = Multi(&blank, 1, 1);
    for (const auto* input : {&blank, &missing, &empty.cell_, &scalarBlank}) {
        Output_ valid(request.call_(input));
        ASSERT_NE(valid.Text().substr(0, 7), "#Error:") << valid.Text();
    }
}
#endif
