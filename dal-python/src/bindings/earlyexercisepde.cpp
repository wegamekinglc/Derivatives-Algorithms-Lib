#include "bindings.h"

#include <cmath>
#include <limits>
#include <pybind11/stl.h>

#include <dal-public/src/earlyexercisepde.hpp>
#include <dal-public/src/marketivearlyexercisepde.hpp>

#include "riskrequest.hpp"

using namespace Dal;
using namespace Dal::Python;

namespace {
    constexpr const char* IDENTIFIER = "InvalidEarlyExercisePdeRequest";
    constexpr const char* QUOTE_RISK_IDENTIFIER = "InvalidMarketIvEarlyExercisePdeQuoteRiskRequest";

    double Real(const py::handle& value, const char* field) {
        const auto context = InputContext(value, field, "finite int or float excluding bool and enums", IDENTIFIER);
        if (PyBool_Check(value.ptr()) || IsEnum(value) || (!PyLong_Check(value.ptr()) && !PyFloat_Check(value.ptr())))
            throw py::type_error(context);
        const double result = PyFloat_AsDouble(value.ptr());
        if (PyErr_Occurred()) {
            PyErr_Clear();
            throw py::value_error(context);
        }
        REQUIRE(std::isfinite(result), String_(context));
        return result;
    }
    int Integer(const py::handle& value, const char* field) {
        return static_cast<int>(IntegerInput(value, InputContext(value, field, "representable int excluding bool and enums", IDENTIFIER),
                                             std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), "; exceeds int range"));
    }
    Date_ DateInput(const py::handle& value, const char* field) { return RequiredRiskInput<Date_>(value, field, "dal.Date_", IDENTIFIER); }
    template <class E_> E_ EnumInput(const py::handle& value, const char* field, const char* first, const char* second) {
        if (py::isinstance<typename E_::Value_>(value))
            return E_(py::cast<typename E_::Value_>(value));
        const auto text = SettingStringInput(value, field, IDENTIFIER);
        REQUIRE(text == first || text == second, String_("InvalidEarlyExercisePdeRequest; ") + field + "; expected canonical enum string");
        return E_(text);
    }
    template <class T_, class V_> void ReadOnly(py::class_<T_>* type, const char* name, V_ T_::* member) {
        type->def_property_readonly(name, [member](const T_& value) { return value.*member; });
    }
    EarlyExercisePdeSettings_ NewSettings(const py::object& gridPoints,
                                          const py::object& upper,
                                          const py::object& ordinarySteps,
                                          const py::object& theta,
                                          const py::object& rannacherIntervals,
                                          const py::object& penaltyFactor,
                                          const py::object& absoluteTolerance,
                                          const py::object& relativeTolerance,
                                          const py::object& linearBackwardErrorLimit,
                                          const py::object& maxIterationsPerStep,
                                          const py::object& maxActualSteps,
                                          const py::object& maxWorkUnits,
                                          const py::object& numericPayloadBudgetBytes,
                                          const py::object& workspaceBudgetBytes) {
        EarlyExercisePdeSettings_ s;
        s.gridPoints_ = Integer(gridPoints, "grid_points");
        s.upper_ = upper.is_none() ? std::nullopt : std::optional<double>(Real(upper, "upper"));
        s.ordinarySteps_ = Integer(ordinarySteps, "ordinary_steps");
        s.theta_ = Real(theta, "theta");
        s.rannacherIntervals_ = Integer(rannacherIntervals, "rannacher_intervals");
        s.penaltyFactor_ = Real(penaltyFactor, "penalty_factor");
        s.absoluteTolerance_ = Real(absoluteTolerance, "absolute_tolerance");
        s.relativeTolerance_ = Real(relativeTolerance, "relative_tolerance");
        s.linearBackwardErrorLimit_ = Real(linearBackwardErrorLimit, "linear_backward_error_limit");
        s.maxIterationsPerStep_ = Integer(maxIterationsPerStep, "max_iterations_per_step");
        s.maxActualSteps_ = Integer(maxActualSteps, "max_actual_steps");
        s.maxWorkUnits_ = RequestUnsigned(maxWorkUnits, {"max_work_units", IDENTIFIER});
        s.numericPayloadBudgetBytes_ = RequestUnsigned(numericPayloadBudgetBytes, {"numeric_payload_budget_bytes", IDENTIFIER});
        s.workspaceBudgetBytes_ = RequestUnsigned(workspaceBudgetBytes, {"workspace_budget_bytes", IDENTIFIER});
        ValidateEarlyExercisePdeSettings(s);
        return s;
    }
    template <class T_> py::class_<T_> BindPriceResult(py::module_& m, const char* name) {
        auto result = WithCopies(py::class_<T_>(m, name));
        result.def_property_readonly("status", [](const T_& x) { return std::string(x.Status().String()); })
            .def_property_readonly("is_success", &T_::IsSuccess)
            .def_property_readonly("price", &T_::Price)
            .def_property_readonly("method", [](const T_& x) { return Text(x.Method()); })
            .def_property_readonly("request", [](const T_& x) { return x.Request(); })
            .def_property_readonly("grid", [](const T_& x) { return CopyRiskVector(x.Grid()); })
            .def_property_readonly("values", [](const T_& x) { return CopyRiskVector(x.Values()); })
            .def_property_readonly("time_grid", [](const T_& x) { return CopyRiskVector(x.TimeGrid()); })
            .def_property_readonly("step_diagnostics", [](const T_& x) { return CopyRiskVector(x.StepDiagnostics()); })
            .def_property_readonly("exercise_levels", [](const T_& x) { return CopyRiskVector(x.ExerciseLevels()); })
            .def_property_readonly("exercise_regions", [](const T_& x) { return CopyRiskVector(x.ExerciseRegions()); })
            .def_property_readonly("execution", [](const T_& x) { return x.Execution(); })
            .def_property_readonly("failure", [](const T_& x) { return x.Failure(); });
        return result;
    }
    void BindMarketIvEarlyExercisePde(py::module_& m) {
        using Request_ = MarketIvEarlyExercisePdeRequest_;
        using Result_ = MarketIvEarlyExercisePdeResult_;
        constexpr size_t maxCoefficients = 100000000;
        auto request = WithCopies(py::class_<Request_>(m, "MarketIvEarlyExercisePdeRequest_"));
        request.def(py::init([](const EarlyExercisePdeContract_& contract, const MarketIvDupireResult_& grid, const py::object& settings,
                                const py::object& budget) {
                        Request_ value{contract, grid, SettingsInput<EarlyExercisePdeSettings_>(settings, "settings", "EarlyExercisePdeSettings_"),
                                       RequestUnsigned(budget, {"max_coefficient_evaluations", IDENTIFIER})};
                        {
                            py::gil_scoped_release release;
                            ValidateMarketIvEarlyExercisePdeRequest(value);
                        }
                        return value;
                    }),
                    py::arg("contract"), py::arg("grid"), py::kw_only(), py::arg("settings") = py::none(),
                    py::arg("max_coefficient_evaluations") = py::int_(maxCoefficients));
        ReadOnly(&request, "contract", &Request_::contract_);
        ReadOnly(&request, "grid", &Request_::grid_);
        ReadOnly(&request, "settings", &Request_::settings_);
        ReadOnly(&request, "max_coefficient_evaluations", &Request_::maxCoefficientEvaluations_);
        BindPriceResult<Result_>(m, "MarketIvEarlyExercisePdeResult_")
            .def_property_readonly("source", [](const Result_& x) { return x.Source(); })
            .def_property_readonly("planned_coefficient_evaluations", &Result_::PlannedCoefficientEvaluations)
            .def_property_readonly("coefficient_evaluations", &Result_::CoefficientEvaluations)
            .def_property_readonly("extends_vol_to_time_zero", &Result_::ExtendsVolToTimeZero)
            .def_property_readonly("extends_vol_below_grid", &Result_::ExtendsVolBelowGrid)
            .def_property_readonly("extends_vol_above_grid", &Result_::ExtendsVolAboveGrid);
        m.def(
            "MarketIvEarlyExercisePdeResult_New",
            [](const Request_& value) {
                const auto request = value;
                py::gil_scoped_release release;
                return EvaluateMarketIvEarlyExercisePde(request);
            },
            py::arg("request"));
    }

    template <class T_> void ReadRiskText(py::class_<T_>* type, const char* name, std::optional<String_> T_::* member) {
        type->def_property_readonly(name, [member](const T_& value) -> std::optional<std::string> {
            const auto& text = value.*member;
            return text ? std::optional<std::string>(Text(*text)) : std::nullopt;
        });
    }
    template <class Request_, class C_>
    Request_ QuoteRiskRequest(C_ contracts,
                              const MarketIvCalibrationSnapshot_& snapshot,
                              const MarketIvDupireRequest_& grid,
                              const py::object& ids,
                              const py::object& steps,
                              const MarketIvEarlyExercisePdeQuoteRiskBudget_& budget,
                              const py::object& settings) {
        Request_ value{std::move(contracts),
                       snapshot,
                       grid,
                       RequestIds(ids, {"quote_ids", QUOTE_RISK_IDENTIFIER}).value_or(Vector_<String_>()),
                       RequestNumbers(steps, {"steps", QUOTE_RISK_IDENTIFIER}, "steps").value_or(Vector_<>()),
                       budget,
                       SettingsInput<EarlyExercisePdeSettings_>(settings, "settings", "EarlyExercisePdeSettings_")};
        py::gil_scoped_release release;
        if constexpr (std::is_same_v<Request_, MarketIvEarlyExercisePdeQuoteRiskRequest_>)
            ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(value);
        else
            ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(value);
        return value;
    }
    template <class Request_> void BindQuoteRiskInputs(py::class_<Request_>* request) {
        ReadOnly(request, "snapshot", &Request_::snapshot_);
        ReadOnly(request, "grid", &Request_::grid_);
        ReadOnly(request, "budget", &Request_::budget_);
        ReadOnly(request, "settings", &Request_::settings_);
        request->def_property_readonly("quote_ids", [](const Request_& r) { return RiskTextVector(r.quoteIds_); })
            .def_property_readonly("steps", [](const Request_& r) { return CopyRiskVector(r.steps_); });
    }
    template <class Result_> void BindQuoteRiskOutputs(py::class_<Result_>* result) {
        ReadOnly(result, "base", &Result_::base_);
        ReadOnly(result, "execution", &Result_::execution_);
        result->def_property_readonly("status", [](const Result_& x) { return Text(x.status_); })
            .def_property_readonly("buckets", [](const Result_& x) { return CopyRiskVector(x.buckets_); });
    }

    void BindMarketIvEarlyExercisePdeQuoteRisk(py::module_& m) {
        using Budget_ = MarketIvEarlyExercisePdeQuoteRiskBudget_;
        using Request_ = MarketIvEarlyExercisePdeQuoteRiskRequest_;
        using Side_ = MarketIvEarlyExercisePdeQuoteRiskSide_;
        using Step_ = MarketIvEarlyExercisePdeQuoteRiskStep_;
        using Bucket_ = MarketIvEarlyExercisePdeQuoteRiskBucket_;
        using Work_ = MarketIvEarlyExercisePdeQuoteRiskWork_;
        using Execution_ = MarketIvEarlyExercisePdeQuoteRiskExecution_;
        using Result_ = MarketIvEarlyExercisePdeQuoteRiskResult_;
        auto budget = WithCopies(py::class_<Budget_>(m, "MarketIvEarlyExercisePdeQuoteRiskBudget_"));
        budget.def(py::init([](const py::object& refits, const py::object& rollbacks, const py::object& rows, const py::object& grid,
                               const py::object& bytes) {
                       const auto count = [&](const py::object& value, const char* name) {
                           const auto number = RequestUnsigned(value, {name, QUOTE_RISK_IDENTIFIER}, "positive size_t integer excluding bool");
                           REQUIRE(number > 0, InputContext(value, name, "positive size_t integer", QUOTE_RISK_IDENTIFIER));
                           return number;
                       };
                       return Budget_{count(refits, "max_refits"), count(rollbacks, "max_rollbacks"), count(rows, "max_model_row_evaluations"),
                                      count(grid, "max_grid_work_units"), count(bytes, "max_peak_numeric_bytes")};
                   }),
                   py::kw_only(), py::arg("max_refits"), py::arg("max_rollbacks"), py::arg("max_model_row_evaluations"),
                   py::arg("max_grid_work_units"), py::arg("max_peak_numeric_bytes"));
        ReadOnly(&budget, "max_refits", &Budget_::maxRefits_);
        ReadOnly(&budget, "max_rollbacks", &Budget_::maxRollbacks_);
        ReadOnly(&budget, "max_model_row_evaluations", &Budget_::maxModelRowEvaluations_);
        ReadOnly(&budget, "max_grid_work_units", &Budget_::maxGridWorkUnits_);
        ReadOnly(&budget, "max_peak_numeric_bytes", &Budget_::maxPeakNumericBytes_);

        auto request = WithCopies(py::class_<Request_>(m, "MarketIvEarlyExercisePdeQuoteRiskRequest_"));
        request.def(
            py::init([](const EarlyExercisePdeContract_& contract, const MarketIvCalibrationSnapshot_& snapshot, const MarketIvDupireRequest_& grid,
                        const py::object& ids, const py::object& steps, const Budget_& budget,
                        const py::object& settings) { return QuoteRiskRequest<Request_>(contract, snapshot, grid, ids, steps, budget, settings); }),
            py::arg("contract"), py::arg("snapshot"), py::arg("grid"), py::arg("quote_ids"), py::arg("steps"), py::kw_only(), py::arg("budget"),
            py::arg("settings") = py::none());
        ReadOnly(&request, "contract", &Request_::contract_);
        BindQuoteRiskInputs(&request);

        auto side = WithCopies(py::class_<Side_>(m, "MarketIvEarlyExercisePdeQuoteRiskSide_"));
        ReadOnly(&side, "pv", &Side_::pv_);
        ReadOnly(&side, "selected_start", &Side_::selectedStart_);
        ReadOnly(&side, "regime_changed", &Side_::regimeChanged_);
        ReadRiskText(&side, "fit_status", &Side_::fitStatus_);
        ReadRiskText(&side, "pde_status", &Side_::pdeStatus_);
        ReadRiskText(&side, "failure_stage", &Side_::failureStage_);
        ReadRiskText(&side, "failure", &Side_::failure_);
        auto step = WithCopies(py::class_<Step_>(m, "MarketIvEarlyExercisePdeQuoteRiskStep_"));
        ReadOnly(&step, "step", &Step_::step_);
        ReadOnly(&step, "plus", &Step_::plus_);
        ReadOnly(&step, "minus", &Step_::minus_);
        ReadOnly(&step, "slope", &Step_::slope_);
        ReadRiskText(&step, "slope_failure", &Step_::slopeFailure_);
        step.def_property_readonly("status", [](const Step_& x) { return Text(x.status_); });
        auto bucket = WithCopies(py::class_<Bucket_>(m, "MarketIvEarlyExercisePdeQuoteRiskBucket_"));
        ReadOnly(&bucket, "quote_index", &Bucket_::quoteIndex_);
        ReadOnly(&bucket, "full_step", &Bucket_::fullStep_);
        ReadOnly(&bucket, "half_step", &Bucket_::halfStep_);
        bucket.def_property_readonly("id", [](const Bucket_& x) { return Text(x.id_); }).def_property_readonly("input_unit", [](const Bucket_& x) {
            return Text(x.inputUnit_);
        });
        auto work = WithCopies(py::class_<Work_>(m, "MarketIvEarlyExercisePdeQuoteRiskWork_"));
        ReadOnly(&work, "refits", &Work_::refits_);
        ReadOnly(&work, "rollbacks", &Work_::rollbacks_);
        ReadOnly(&work, "model_row_evaluations", &Work_::modelRowEvaluations_);
        ReadOnly(&work, "dupire_nodes", &Work_::dupireNodes_);
        ReadOnly(&work, "coefficient_evaluations", &Work_::coefficientEvaluations_);
        ReadOnly(&work, "solve_work_units", &Work_::solveWorkUnits_);
        ReadOnly(&work, "grid_work_units", &Work_::gridWorkUnits_);
        ReadOnly(&work, "peak_numeric_bytes", &Work_::peakNumericBytes_);
        auto execution = WithCopies(py::class_<Execution_>(m, "MarketIvEarlyExercisePdeQuoteRiskExecution_"));
        ReadOnly(&execution, "step_upper_bound", &Execution_::stepUpperBound_);
        ReadOnly(&execution, "common_steps", &Execution_::commonSteps_);
        ReadOnly(&execution, "upper_bound", &Execution_::upperBound_);
        ReadOnly(&execution, "actual", &Execution_::actual_);
        auto result = WithCopies(py::class_<Result_>(m, "MarketIvEarlyExercisePdeQuoteRiskResult_"));
        BindQuoteRiskOutputs(&result);
        result.def_property_readonly("common_time_grid", [](const Result_& x) { return CopyRiskVector(x.commonTimeGrid_); });
        m.def(
            "MarketIvEarlyExercisePdeQuoteRiskResult_New",
            [](const Request_& value) {
                const auto request = value;
                py::gil_scoped_release release;
                return EvaluateMarketIvEarlyExercisePdeQuoteRisk(request);
            },
            py::arg("request"));
    }
    void BindPortfolioQuoteRisk(py::module_& m) {
        using Trade_ = MarketIvEarlyExercisePdeTrade_;
        using Request_ = MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_;
        using TradeRisk_ = MarketIvEarlyExercisePdeTradeQuoteRisk_;
        using Result_ = MarketIvEarlyExercisePdePortfolioQuoteRiskResult_;
        auto trade = WithCopies(py::class_<Trade_>(m, "MarketIvEarlyExercisePdeTrade_"));
        trade.def(py::init([](const py::object& id, const EarlyExercisePdeContract_& contract, const py::object& weight) {
                      return Trade_{SettingStringInput(id, "trades.id", QUOTE_RISK_IDENTIFIER), contract, Real(weight, "trades.weight")};
                  }),
                  py::arg("id"), py::arg("contract"), py::arg("weight"));
        trade.def_property_readonly("id", [](const Trade_& x) { return Text(x.id_); });
        ReadOnly(&trade, "contract", &Trade_::contract_);
        ReadOnly(&trade, "weight", &Trade_::weight_);

        auto request = WithCopies(py::class_<Request_>(m, "MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_"));
        request.def(py::init([](const py::object& trades, const MarketIvCalibrationSnapshot_& snapshot, const MarketIvDupireRequest_& grid,
                                const py::object& ids, const py::object& steps, const MarketIvEarlyExercisePdeQuoteRiskBudget_& budget,
                                const py::object& settings) {
                        Vector_<Trade_> contracts;
                        for (const auto& item : RequestSequence(trades, {"trades", QUOTE_RISK_IDENTIFIER}, "list or tuple"))
                            contracts.push_back(RequiredRiskInput<Trade_>(item, "trades", "MarketIvEarlyExercisePdeTrade_", QUOTE_RISK_IDENTIFIER));
                        return QuoteRiskRequest<Request_>(std::move(contracts), snapshot, grid, ids, steps, budget, settings);
                    }),
                    py::arg("trades"), py::arg("snapshot"), py::arg("grid"), py::arg("quote_ids"), py::arg("steps"), py::kw_only(), py::arg("budget"),
                    py::arg("settings") = py::none());
        request.def_property_readonly("trades", [](const Request_& x) { return CopyRiskVector(x.trades_); });
        BindQuoteRiskInputs(&request);

        auto entry = WithCopies(py::class_<TradeRisk_>(m, "MarketIvEarlyExercisePdeTradeQuoteRisk_"));
        entry.def_property_readonly("id", [](const TradeRisk_& x) { return Text(x.id_); });
        ReadOnly(&entry, "weight", &TradeRisk_::weight_);
        ReadOnly(&entry, "risk", &TradeRisk_::risk_);
        auto result = WithCopies(py::class_<Result_>(m, "MarketIvEarlyExercisePdePortfolioQuoteRiskResult_"));
        BindQuoteRiskOutputs(&result);
        result.def_property_readonly("trades", [](const Result_& x) { return CopyRiskVector(x.trades_); });
        m.def(
            "MarketIvEarlyExercisePdePortfolioQuoteRiskResult_New",
            [](Request_ request) {
                py::gil_scoped_release release;
                return EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(request);
            },
            py::arg("request"));
    }
} // namespace

void init_bindings_earlyexercisepde(py::module_& m) {
    py::enum_<EarlyExerciseStyle_::Value_>(m, "EarlyExerciseStyle_")
        .value("BERMUDAN", EarlyExerciseStyle_::Value_::BERMUDAN)
        .value("AMERICAN", EarlyExerciseStyle_::Value_::AMERICAN);
    py::enum_<OptionType_::Value_>(m, "OptionType_").value("CALL", OptionType_::Value_::CALL).value("PUT", OptionType_::Value_::PUT);
    auto settings = WithCopies(py::class_<EarlyExercisePdeSettings_>(m, "EarlyExercisePdeSettings_"));
    settings.def(py::init(&NewSettings), py::kw_only(), py::arg("grid_points") = 401, py::arg("upper") = py::none(), py::arg("ordinary_steps") = 500,
                 py::arg("theta") = 1, py::arg("rannacher_intervals") = 2, py::arg("penalty_factor") = 100000000,
                 py::arg("absolute_tolerance") = 1e-8, py::arg("relative_tolerance") = 1e-10, py::arg("linear_backward_error_limit") = 1e-12,
                 py::arg("max_iterations_per_step") = 100, py::arg("max_actual_steps") = 100000,
                 py::arg("max_work_units") = py::int_(size_t(100000000)), py::arg("numeric_payload_budget_bytes") = py::int_(size_t(67108864)),
                 py::arg("workspace_budget_bytes") = py::int_(size_t(268435456)));
    ReadOnly(&settings, "grid_points", &EarlyExercisePdeSettings_::gridPoints_);
    ReadOnly(&settings, "upper", &EarlyExercisePdeSettings_::upper_);
    ReadOnly(&settings, "ordinary_steps", &EarlyExercisePdeSettings_::ordinarySteps_);
    ReadOnly(&settings, "theta", &EarlyExercisePdeSettings_::theta_);
    ReadOnly(&settings, "rannacher_intervals", &EarlyExercisePdeSettings_::rannacherIntervals_);
    ReadOnly(&settings, "penalty_factor", &EarlyExercisePdeSettings_::penaltyFactor_);
    ReadOnly(&settings, "absolute_tolerance", &EarlyExercisePdeSettings_::absoluteTolerance_);
    ReadOnly(&settings, "relative_tolerance", &EarlyExercisePdeSettings_::relativeTolerance_);
    ReadOnly(&settings, "linear_backward_error_limit", &EarlyExercisePdeSettings_::linearBackwardErrorLimit_);
    ReadOnly(&settings, "max_iterations_per_step", &EarlyExercisePdeSettings_::maxIterationsPerStep_);
    ReadOnly(&settings, "max_actual_steps", &EarlyExercisePdeSettings_::maxActualSteps_);
    ReadOnly(&settings, "max_work_units", &EarlyExercisePdeSettings_::maxWorkUnits_);
    ReadOnly(&settings, "numeric_payload_budget_bytes", &EarlyExercisePdeSettings_::numericPayloadBudgetBytes_);
    ReadOnly(&settings, "workspace_budget_bytes", &EarlyExercisePdeSettings_::workspaceBudgetBytes_);
    auto segment = WithCopies(py::class_<EarlyExercisePdeCarrySegment_>(m, "EarlyExercisePdeCarrySegment_"));
    segment.def(py::init([](const py::object& date, const py::object& rate, const py::object& yield) {
                    return EarlyExercisePdeCarrySegment_{DateInput(date, "carry.end_date"), Real(rate, "carry.rate"),
                                                         Real(yield, "carry.dividend_yield")};
                }),
                py::arg("end_date"), py::arg("rate"), py::arg("dividend_yield"));
    ReadOnly(&segment, "end_date", &EarlyExercisePdeCarrySegment_::endDate_);
    ReadOnly(&segment, "rate", &EarlyExercisePdeCarrySegment_::rate_);
    ReadOnly(&segment, "dividend_yield", &EarlyExercisePdeCarrySegment_::dividendYield_);
    auto market = WithCopies(py::class_<EarlyExercisePdeMarket_>(m, "EarlyExercisePdeMarket_"));
    market.def(py::init([](const py::object& spot, const py::object& vol, const py::object& segments) {
                   EarlyExercisePdeMarket_ result;
                   result.spot_ = Real(spot, "market.spot");
                   result.volatility_ = Real(vol, "market.volatility");
                   for (const auto& value : RequestSequence(segments, {"market.carry", IDENTIFIER}))
                       result.carry_.push_back(
                           RequiredRiskInput<EarlyExercisePdeCarrySegment_>(value, "market.carry", "EarlyExercisePdeCarrySegment_", IDENTIFIER));
                   return result;
               }),
               py::arg("spot"), py::arg("volatility"), py::arg("carry"));
    ReadOnly(&market, "spot", &EarlyExercisePdeMarket_::spot_);
    ReadOnly(&market, "volatility", &EarlyExercisePdeMarket_::volatility_);
    market.def_property_readonly("carry", [](const EarlyExercisePdeMarket_& x) { return CopyRiskVector(x.carry_); });
    auto contract = WithCopies(py::class_<EarlyExercisePdeContract_>(m, "EarlyExercisePdeContract_"));
    contract.def(py::init([](const py::object& today, const py::object& maturity, const py::object& strike, const py::object& option,
                             const py::object& style, const py::object& dates) {
                     EarlyExercisePdeContract_ result;
                     result.evaluationDate_ = DateInput(today, "contract.evaluation_date");
                     result.maturityDate_ = DateInput(maturity, "contract.maturity_date");
                     result.strike_ = Real(strike, "contract.strike");
                     result.optionType_ = EnumInput<OptionType_>(option, "contract.option_type", "CALL", "PUT");
                     result.exerciseStyle_ = EnumInput<EarlyExerciseStyle_>(style, "contract.exercise_style", "BERMUDAN", "AMERICAN");
                     for (const auto& value : RequestSequence(dates, {"contract.exercise_dates", IDENTIFIER}))
                         result.exerciseDates_.push_back(DateInput(value, "contract.exercise_dates"));
                     return result;
                 }),
                 py::arg("evaluation_date"), py::arg("maturity_date"), py::arg("strike"), py::arg("option_type"), py::arg("exercise_style"),
                 py::kw_only(), py::arg("exercise_dates") = py::tuple());
    ReadOnly(&contract, "evaluation_date", &EarlyExercisePdeContract_::evaluationDate_);
    ReadOnly(&contract, "maturity_date", &EarlyExercisePdeContract_::maturityDate_);
    ReadOnly(&contract, "strike", &EarlyExercisePdeContract_::strike_);
    contract.def_property_readonly("option_type", [](const EarlyExercisePdeContract_& x) { return std::string(x.optionType_.String()); });
    contract.def_property_readonly("exercise_style", [](const EarlyExercisePdeContract_& x) { return std::string(x.exerciseStyle_.String()); });
    contract.def_property_readonly("exercise_dates", [](const EarlyExercisePdeContract_& x) { return CopyRiskVector(x.exerciseDates_); });
    auto request = WithCopies(py::class_<EarlyExercisePdeRequest_>(m, "EarlyExercisePdeRequest_"));
    request.def(py::init([](const EarlyExercisePdeContract_& contract, const EarlyExercisePdeMarket_& market, const py::object& settings) {
                    EarlyExercisePdeRequest_ result{contract, market,
                                                    SettingsInput<EarlyExercisePdeSettings_>(settings, "settings", "EarlyExercisePdeSettings_")};
                    ValidateEarlyExercisePdeRequest(result);
                    return result;
                }),
                py::arg("contract"), py::arg("market"), py::kw_only(), py::arg("settings") = py::none());
    ReadOnly(&request, "contract", &EarlyExercisePdeRequest_::contract_);
    ReadOnly(&request, "market", &EarlyExercisePdeRequest_::market_);
    ReadOnly(&request, "settings", &EarlyExercisePdeRequest_::settings_);
    auto timenode = WithCopies(py::class_<EarlyExercisePdeTimeNode_>(m, "EarlyExercisePdeTimeNode_"));
    ReadOnly(&timenode, "time_years", &EarlyExercisePdeTimeNode_::timeYears_);
    ReadOnly(&timenode, "calendar_date", &EarlyExercisePdeTimeNode_::calendarDate_);
    ReadOnly(&timenode, "is_exercise_date", &EarlyExercisePdeTimeNode_::isExerciseDate_);
    ReadOnly(&timenode, "is_carry_knot", &EarlyExercisePdeTimeNode_::isCarryKnot_);
    ReadOnly(&timenode, "is_maturity", &EarlyExercisePdeTimeNode_::isMaturity_);
    auto stepdiagnostic = WithCopies(py::class_<EarlyExercisePdeStepDiagnostic_>(m, "EarlyExercisePdeStepDiagnostic_"));
    ReadOnly(&stepdiagnostic, "rollback_step", &EarlyExercisePdeStepDiagnostic_::rollbackStep_);
    ReadOnly(&stepdiagnostic, "source_time_index", &EarlyExercisePdeStepDiagnostic_::sourceTimeIndex_);
    ReadOnly(&stepdiagnostic, "time_index", &EarlyExercisePdeStepDiagnostic_::timeIndex_);
    ReadOnly(&stepdiagnostic, "solve_count", &EarlyExercisePdeStepDiagnostic_::solveCount_);
    ReadOnly(&stepdiagnostic, "dt", &EarlyExercisePdeStepDiagnostic_::dt_);
    ReadOnly(&stepdiagnostic, "theta", &EarlyExercisePdeStepDiagnostic_::theta_);
    ReadOnly(&stepdiagnostic, "iteration_change", &EarlyExercisePdeStepDiagnostic_::iterationChange_);
    ReadOnly(&stepdiagnostic, "damped", &EarlyExercisePdeStepDiagnostic_::damped_);
    ReadOnly(&stepdiagnostic, "projection", &EarlyExercisePdeStepDiagnostic_::projection_);
    ReadOnly(&stepdiagnostic, "completed", &EarlyExercisePdeStepDiagnostic_::completed_);
    ReadOnly(&stepdiagnostic, "linear_backward_error", &EarlyExercisePdeStepDiagnostic_::linearBackwardError_);
    ReadOnly(&stepdiagnostic, "projection_change", &EarlyExercisePdeStepDiagnostic_::projectionChange_);
    ReadOnly(&stepdiagnostic, "projection_residual", &EarlyExercisePdeStepDiagnostic_::projectionResidual_);
    ReadOnly(&stepdiagnostic, "obstacle_violation", &EarlyExercisePdeStepDiagnostic_::obstacleViolation_);
    ReadOnly(&stepdiagnostic, "dual_violation", &EarlyExercisePdeStepDiagnostic_::dualViolation_);
    ReadOnly(&stepdiagnostic, "complementarity_residual", &EarlyExercisePdeStepDiagnostic_::complementarityResidual_);
    ReadOnly(&stepdiagnostic, "normalized_obstacle_violation", &EarlyExercisePdeStepDiagnostic_::normalizedObstacleViolation_);
    ReadOnly(&stepdiagnostic, "normalized_dual_violation", &EarlyExercisePdeStepDiagnostic_::normalizedDualViolation_);
    ReadOnly(&stepdiagnostic, "normalized_complementarity_residual", &EarlyExercisePdeStepDiagnostic_::normalizedComplementarityResidual_);
    auto exerciselevel = WithCopies(py::class_<EarlyExercisePdeExerciseLevel_>(m, "EarlyExercisePdeExerciseLevel_"));
    ReadOnly(&exerciselevel, "time_index", &EarlyExercisePdeExerciseLevel_::timeIndex_);
    ReadOnly(&exerciselevel, "calendar_date", &EarlyExercisePdeExerciseLevel_::calendarDate_);
    ReadOnly(&exerciselevel, "region_offset", &EarlyExercisePdeExerciseLevel_::regionOffset_);
    ReadOnly(&exerciselevel, "region_count", &EarlyExercisePdeExerciseLevel_::regionCount_);
    ReadOnly(&exerciselevel, "epsilon", &EarlyExercisePdeExerciseLevel_::epsilon_);
    exerciselevel.def_property_readonly("kind", [](const EarlyExercisePdeExerciseLevel_& x) { return std::string(x.kind_.String()); });
    auto exerciseregion = WithCopies(py::class_<EarlyExercisePdeExerciseRegion_>(m, "EarlyExercisePdeExerciseRegion_"));
    ReadOnly(&exerciseregion, "time_index", &EarlyExercisePdeExerciseRegion_::timeIndex_);
    ReadOnly(&exerciseregion, "region_index", &EarlyExercisePdeExerciseRegion_::regionIndex_);
    ReadOnly(&exerciseregion, "first_node", &EarlyExercisePdeExerciseRegion_::firstNode_);
    ReadOnly(&exerciseregion, "last_node", &EarlyExercisePdeExerciseRegion_::lastNode_);
    ReadOnly(&exerciseregion, "left_clipped", &EarlyExercisePdeExerciseRegion_::leftClipped_);
    ReadOnly(&exerciseregion, "right_clipped", &EarlyExercisePdeExerciseRegion_::rightClipped_);
    auto execution = WithCopies(py::class_<EarlyExercisePdeExecution_>(m, "EarlyExercisePdeExecution_"));
    ReadOnly(&execution, "planned_steps", &EarlyExercisePdeExecution_::plannedSteps_);
    ReadOnly(&execution, "actual_steps", &EarlyExercisePdeExecution_::actualSteps_);
    ReadOnly(&execution, "completed_steps", &EarlyExercisePdeExecution_::completedSteps_);
    ReadOnly(&execution, "base_steps", &EarlyExercisePdeExecution_::baseSteps_);
    ReadOnly(&execution, "damping_added_steps", &EarlyExercisePdeExecution_::dampingAddedSteps_);
    ReadOnly(&execution, "stability_added_steps", &EarlyExercisePdeExecution_::stabilityAddedSteps_);
    ReadOnly(&execution, "effective_rannacher_intervals", &EarlyExercisePdeExecution_::effectiveRannacherIntervals_);
    ReadOnly(&execution, "max_iterations", &EarlyExercisePdeExecution_::maxIterations_);
    ReadOnly(&execution, "upwind_rows", &EarlyExercisePdeExecution_::upwindRows_);
    ReadOnly(&execution, "total_solves", &EarlyExercisePdeExecution_::totalSolves_);
    ReadOnly(&execution, "work_units", &EarlyExercisePdeExecution_::workUnits_);
    ReadOnly(&execution, "planned_region_capacity", &EarlyExercisePdeExecution_::plannedRegionCapacity_);
    ReadOnly(&execution, "region_capacity", &EarlyExercisePdeExecution_::regionCapacity_);
    ReadOnly(&execution, "planned_numeric_payload_bytes", &EarlyExercisePdeExecution_::plannedNumericPayloadBytes_);
    ReadOnly(&execution, "planned_workspace_bytes", &EarlyExercisePdeExecution_::plannedWorkspaceBytes_);
    ReadOnly(&execution, "numeric_payload_bytes", &EarlyExercisePdeExecution_::numericPayloadBytes_);
    ReadOnly(&execution, "peak_workspace_bytes", &EarlyExercisePdeExecution_::peakWorkspaceBytes_);
    ReadOnly(&execution, "epsilon", &EarlyExercisePdeExecution_::epsilon_);
    ReadOnly(&execution, "max_linear_backward_error", &EarlyExercisePdeExecution_::maxLinearBackwardError_);
    ReadOnly(&execution, "max_obstacle_violation", &EarlyExercisePdeExecution_::maxObstacleViolation_);
    ReadOnly(&execution, "max_dual_violation", &EarlyExercisePdeExecution_::maxDualViolation_);
    ReadOnly(&execution, "max_complementarity_residual", &EarlyExercisePdeExecution_::maxComplementarityResidual_);
    auto failure = WithCopies(py::class_<EarlyExercisePdeFailure_>(m, "EarlyExercisePdeFailure_"));
    ReadOnly(&failure, "time_index", &EarlyExercisePdeFailure_::timeIndex_);
    ReadOnly(&failure, "iteration", &EarlyExercisePdeFailure_::iteration_);
    ReadOnly(&failure, "calendar_date", &EarlyExercisePdeFailure_::calendarDate_);
    ReadOnly(&failure, "node", &EarlyExercisePdeFailure_::node_);
    ReadOnly(&failure, "residual", &EarlyExercisePdeFailure_::residual_);
    ReadOnly(&failure, "threshold", &EarlyExercisePdeFailure_::threshold_);
    ReadOnly(&failure, "work_units", &EarlyExercisePdeFailure_::workUnits_);
    failure.def_property_readonly("status", [](const EarlyExercisePdeFailure_& x) { return std::string(x.status_.String()); });
    failure.def_property_readonly("reason", [](const EarlyExercisePdeFailure_& x) { return Text(x.reason_); });
    BindPriceResult<EarlyExercisePdeResult_>(m, "EarlyExercisePdeResult_");
    m.def(
        "EarlyExercisePdeResult_New",
        [](const EarlyExercisePdeRequest_& value) {
            const auto request = value;
            py::gil_scoped_release release;
            return EvaluateEarlyExercisePde(request);
        },
        py::arg("request"));
    BindMarketIvEarlyExercisePde(m);
    BindMarketIvEarlyExercisePdeQuoteRisk(m);
    BindPortfolioQuoteRisk(m);
}
