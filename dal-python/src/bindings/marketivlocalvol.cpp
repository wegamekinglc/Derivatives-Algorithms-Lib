#include "bindings.h"

#include <cmath>
#include <pybind11/stl.h>

#include <dal-public/src/marketivlocalvol.hpp>

#include "giltestbarrier.hpp"
#include "riskrequest.hpp"

using namespace Dal;
using namespace Dal::Python;

namespace {
    constexpr const char* INVALID = "InvalidMarketIvLocalVolRequest";
    PyObject* errorType = nullptr;
    thread_local bool barrierArmed = false;
    GilTestBarrier_ barrier;

    void Translate(std::exception_ptr exception) {
        try {
            if (exception)
                std::rethrow_exception(exception);
        } catch (const MarketIvLocalVolError_& error) {
            const auto type = py::reinterpret_borrow<py::object>(errorType);
            const auto instance = type(error.what());
            instance.attr("code") = Text(error.code_);
            instance.attr("stage") = Text(error.stage_);
            instance.attr("field") = Text(error.field_);
            instance.attr("expected") = Text(error.expected_);
            instance.attr("actual") = Text(error.actual_);
            PyErr_SetObject(errorType, instance.ptr());
        }
    }
    String_ TextInput(const py::handle& value, const char* field) {
        if (IsEnum(value) || (!py::isinstance<py::str>(value) && !py::isinstance<String_>(value)))
            throw py::type_error(InputContext(value, field, "nonempty str or DAL String_ without NUL", INVALID));
        const auto text = py::isinstance<String_>(value) ? py::cast<String_>(value) : String_(py::cast<std::string>(value));
        if (text.empty() || text.find('\0') != String_::npos)
            throw py::value_error(std::string(INVALID) + ": " + field + "; expected nonempty text without NUL");
        return text;
    }
    double Real(const py::handle& value, const char* field) {
        const auto context = InputContext(value, field, "finite int/float excluding bool and enums", INVALID);
        if (PyBool_Check(value.ptr()) || IsEnum(value) || (!PyLong_Check(value.ptr()) && !PyFloat_Check(value.ptr())))
            throw py::type_error(context);
        const double x = PyFloat_AsDouble(value.ptr());
        if (PyErr_Occurred()) {
            PyErr_Clear();
            throw py::value_error(context);
        }
        if (!std::isfinite(x))
            throw py::value_error(context);
        return x;
    }
    size_t Count(const py::handle& value, const char* field) {
        const auto context = InputContext(value, field, "non-bool int in size_t range", INVALID);
        if (PyBool_Check(value.ptr()) || IsEnum(value) || !PyLong_Check(value.ptr()))
            throw py::type_error(context);
        const size_t x = PyLong_AsSize_t(value.ptr());
        if (PyErr_Occurred()) {
            PyErr_Clear();
            throw py::value_error(context);
        }
        return x;
    }
    template <class T_, class F_>
    bool SetField(const Vector_<MarketIvSettings::Field_<MarketIvLocalVolModelSettings_, T_>>& fields,
                  const std::string& key,
                  const py::handle& value,
                  F_ convert,
                  MarketIvLocalVolModelSettings_* settings) {
        for (const auto& field : fields)
            if (key == field.name_) {
                settings->*field.member_ = convert(value, field.name_);
                return true;
            }
        return false;
    }
    MarketIvLocalVolModelSettings_
    NewSettings(const py::object& index, const py::object& currency, const py::object& factor, const py::object& horizon, const py::kwargs& kwargs) {
        MarketIvLocalVolModelSettings_ settings;
        settings.index_ = TextInput(index, "index");
        settings.currency_ = TextInput(currency, "currency");
        settings.factor_ = TextInput(factor, "factor");
        settings.horizon_ = Real(horizon, "horizon");
        for (const auto& entry : kwargs) {
            const auto key = py::cast<std::string>(entry.first);
            if (key == "horizon" || (!SetField(MarketIvLocalVolFields::RealFields(), key, entry.second, Real, &settings) &&
                                     !SetField(MarketIvLocalVolFields::CountFields(), key, entry.second, Count, &settings)))
                throw py::value_error(std::string(INVALID) + ": /settings/" + key + "; expected known optional key");
        }
        try {
            ValidateMarketIvLocalVolModelSettings(settings);
        } catch (const MarketIvLocalVolError_& error) {
            throw py::value_error(error.what());
        }
        return settings;
    }
    template <class T_> py::object Output(const T_& x) { return py::cast(x); }
    py::object Output(const String_& x) { return py::str(Text(x)); }
    template <class T_> py::dict Report(const T_& value) {
        py::dict result;
        MarketIvLocalVolFields::Visit(value, [&](const char* key, const auto& x) { result[key] = Output(x); });
        return result;
    }
    template <class T_> py::list Rows(const Vector_<T_>& values) {
        py::list result;
        for (const auto& value : values)
            result.append(Report(value));
        return result;
    }
    template <class T_> T_ Input(const py::handle& value, const char* field) {
        return RequiredRiskInput<T_>(value, field, "matching DAL value type", INVALID);
    }
    Vector_<String_> QuoteIds(const py::handle& value) {
        Vector_<String_> ids;
        for (const auto& item : RequestSequence(value, {"quote_ids", INVALID}))
            ids.push_back(TextInput(item, "quote_ids"));
        return ids;
    }
    Vector_<> RefitSteps(const py::handle& value) { return RequestNumbers(value, {"steps", INVALID}, "steps").value_or(Vector_<>{}); }
    template <class R_, class B_>
    R_ ConfigureRefit(R_ request,
                      const py::object& ids,
                      const py::object& steps,
                      const py::object& blocks,
                      const py::object& paths,
                      const py::object& valuation,
                      const py::object& simulation,
                      const py::object& budget) {
        request.quoteIds_ = QuoteIds(ids);
        request.steps_ = RefitSteps(steps);
        request.blocks_ = Count(blocks, "blocks");
        request.pathsPerBlock_ = Count(paths, "paths_per_block");
        request.valuation_ = SettingsInput<ScriptValuationSettings_>(valuation, "valuation", "ScriptValuationSettings_");
        if (!simulation.is_none())
            request.simulation_ = Input<MonteCarloSettings_>(simulation, "simulation");
        if (!budget.is_none())
            request.budget_ = Input<B_>(budget, "budget");
        return request;
    }
    MarketIvScriptRefitRequest_ RefitRequest(const MarketIvCalibrationSnapshot_& snapshot,
                                             const MarketIvDupireRequest_& grid,
                                             const MarketIvLocalVolModelSettings_& model,
                                             const std::shared_ptr<ScriptProductData_>& product,
                                             const py::object& ids,
                                             const py::object& steps,
                                             const py::object& blocks,
                                             const py::object& paths,
                                             const py::object& valuation,
                                             const py::object& simulation,
                                             const py::object& budget) {
        return ConfigureRefit<MarketIvScriptRefitRequest_, MarketIvScriptRefitBudget_>(
            {snapshot, grid, model, Handle_<ScriptProductData_>(product)}, ids, steps, blocks, paths, valuation, simulation, budget);
    }

    Vector_<MarketIvScriptPortfolioRefitTrade_> PortfolioTrades(const py::handle& value) {
        Vector_<MarketIvScriptPortfolioRefitTrade_> result;
        const auto rows = RequestSequence(value, {"trades", INVALID}, "list or tuple of trade rows");
        result.reserve(rows.size());
        for (const auto& item : rows) {
            const auto row = RequestSequence(item, {"trades[]", INVALID}, "three items: trade ID, product, weight");
            if (row.size() != 3)
                throw py::value_error("InvalidMarketIvPortfolioRefit: expected trade ID, product and weight");
            auto id = TextInput(row[0], "trades[].id");
            if (!py::isinstance<ScriptProductData_>(row[1]))
                throw py::type_error(InputContext(row[1], "trades[].product", "ScriptProductData_", INVALID));
            auto product = py::cast<std::shared_ptr<ScriptProductData_>>(row[1]);
            result.push_back({std::move(id), Handle_<ScriptProductData_>(std::move(product)), Real(row[2], "trades[].weight")});
        }
        return result;
    }

    MarketIvScriptPortfolioRefitRequest_ PortfolioRefitRequest(const MarketIvCalibrationSnapshot_& snapshot,
                                                               const MarketIvDupireRequest_& grid,
                                                               const MarketIvLocalVolModelSettings_& model,
                                                               const py::object& trades,
                                                               const py::object& ids,
                                                               const py::object& steps,
                                                               const py::object& blocks,
                                                               const py::object& paths,
                                                               const py::object& valuation,
                                                               const py::object& simulation,
                                                               const py::object& budget) {
        return ConfigureRefit<MarketIvScriptPortfolioRefitRequest_, MarketIvScriptPortfolioRefitBudget_>(
            {snapshot, grid, model, PortfolioTrades(trades)}, ids, steps, blocks, paths, valuation, simulation, budget);
    }
    void RegisterRefit(py::module_& m) {
        using Budget_ = MarketIvScriptRefitBudget_;
        using Request_ = MarketIvScriptRefitRequest_;
        using Result_ = MarketIvScriptRefitRiskResult_;
        auto budget = WithCopies(py::class_<Budget_>(m, "MarketIvScriptRefitBudget_"));
        budget.def(py::init<>());
        for (const auto& field : MarketIvLocalVolFields::RefitBudgetFields())
            budget.def_property(
                field.name_, [field](const Budget_& b) { return b.*field.member_; },
                [field](Budget_& b, const py::object& value) { b.*field.member_ = Count(value, field.name_); });
        WithCopies(py::class_<Request_>(m, "MarketIvScriptRefitRequest_"))
            .def(py::init(&RefitRequest), py::arg("snapshot"), py::arg("grid"), py::arg("model"), py::arg("product").none(false),
                 py::arg("quote_ids"), py::kw_only(), py::arg("steps") = py::none(), py::arg("blocks") = 16, py::arg("paths_per_block") = 1024,
                 py::arg("valuation") = py::none(), py::arg("simulation") = py::none(), py::arg("budget") = py::none())
            .def_property(
                "quote_ids", [](const Request_& r) { return RiskTextVector(r.quoteIds_); },
                [](Request_& r, const py::object& ids) { r.quoteIds_ = QuoteIds(ids); })
            .def_property(
                "steps", [](const Request_& r) { return CopyRiskVector(r.steps_); },
                [](Request_& r, const py::object& steps) { r.steps_ = RefitSteps(steps); })
            .def_readwrite("valuation", &Request_::valuation_)
            .def_readwrite("simulation", &Request_::simulation_)
            .def_readwrite("budget", &Request_::budget_);
        py::class_<Result_>(m, "MarketIvScriptRefitRiskResult_")
            .def_property_readonly("base_block_means", [](const Result_& r) { return CopyRiskVector(r.baseBlockMeans_); })
            .def_property_readonly("rows", [](const Result_& r) { return Rows(r.rows_); })
            .def_property_readonly("execution", [](const Result_& r) { return Report(r.execution_); });
        m.def(
            "MarketIvScriptRefitRiskResult_New",
            [](Request_ request) {
                request.valuation_ = ResolveValuationSettings(request.valuation_);
                py::gil_scoped_release release;
                barrier.Wait(&barrierArmed, "MarketIvScriptRefit: GIL test barrier timed out");
                return EvaluateMarketIvScriptRefitRisk(request);
            },
            py::arg("request"));
    }
    void RegisterPortfolioRefit(py::module_& m) {
        using Budget_ = MarketIvScriptPortfolioRefitBudget_;
        using Request_ = MarketIvScriptPortfolioRefitRequest_;
        using Result_ = MarketIvScriptPortfolioRefitRiskResult_;
        auto budget = WithCopies(py::class_<Budget_, MarketIvScriptRefitBudget_>(m, "MarketIvScriptPortfolioRefitBudget_"));
        budget.def(py::init<>());
        for (const auto& field : MarketIvLocalVolFields::PortfolioRefitBudgetFields())
            budget.def_property(
                field.name_, [field](const Budget_& value) { return value.*field.member_; },
                [field](Budget_& value, const py::object& input) { value.*field.member_ = Count(input, field.name_); });
        WithCopies(py::class_<Request_>(m, "MarketIvScriptPortfolioRefitRequest_"))
            .def(py::init(&PortfolioRefitRequest), py::arg("snapshot"), py::arg("grid"), py::arg("model"), py::arg("trades"),
                 py::arg("quote_ids"), py::kw_only(), py::arg("steps") = py::none(), py::arg("blocks") = 16, py::arg("paths_per_block") = 1024,
                 py::arg("valuation") = py::none(), py::arg("simulation") = py::none(), py::arg("budget") = py::none());
        py::class_<Result_>(m, "MarketIvScriptPortfolioRefitRiskResult_")
            .def_readonly("base_pv", &Result_::basePv_)
            .def_property_readonly("pv_currency", [](const Result_& r) { return Text(r.currency_); })
            .def_property_readonly("base_block_means", [](const Result_& r) { return CopyRiskVector(r.baseBlockMeans_); })
            .def_property_readonly("simulation_times", [](const Result_& r) { return CopyRiskVector(r.simulationTimes_); })
            .def_property_readonly("rows", [](const Result_& r) { return Rows(r.rows_); })
            .def_property_readonly("execution", [](const Result_& r) { return Report(r.execution_); });
        m.def(
            "MarketIvScriptPortfolioRefitRiskResult_New",
            [](Request_ request) {
                request.valuation_ = ResolveValuationSettings(request.valuation_);
                py::gil_scoped_release release;
                barrier.Wait(&barrierArmed, "MarketIvScriptPortfolioRefit: GIL test barrier timed out");
                return EvaluateMarketIvScriptPortfolioRefitRisk(request);
            },
            py::arg("request"));
    }
    void RegisterSettings(py::module_& m) {
        auto type = WithCopies(py::class_<MarketIvLocalVolModelSettings_>(m, "MarketIvLocalVolModelSettings_"));
        type.def(py::init(&NewSettings), py::arg("index"), py::arg("currency"), py::arg("factor"), py::arg("horizon"));
        for (const auto& field : MarketIvLocalVolFields::TextFields())
            type.def_property_readonly(field.name_, [member = field.member_](const MarketIvLocalVolModelSettings_& x) { return Text(x.*member); });
        for (const auto& field : MarketIvLocalVolFields::RealFields())
            type.def_property_readonly(field.name_, [member = field.member_](const MarketIvLocalVolModelSettings_& x) { return x.*member; });
        for (const auto& field : MarketIvLocalVolFields::CountFields())
            type.def_property_readonly(field.name_, [member = field.member_](const MarketIvLocalVolModelSettings_& x) { return x.*member; });
        type.def("__reduce_ex__", [](const MarketIvLocalVolModelSettings_&, int) -> py::object {
            throw MarketIvLocalVolError_("PickleUnsupported", "binding", "/settings", "in-process value", "pickle");
        });
    }
    void RegisterModel(py::module_& m) {
        using Model_ = MarketIvLocalVolModelData_;
        py::class_<Model_, ModelData_, Storable_, std::shared_ptr<Model_>>(m, "MarketIvLocalVolModelData_")
            .def_property_readonly("source_identity", [](const Model_& x) { return Text(x.SourceIdentity()); })
            .def_property_readonly("model_identity", [](const Model_& x) { return Text(x.ModelIdentity()); })
            .def_property_readonly("configuration", &Model_::Configuration)
            .def_property_readonly("summary", [](const Model_& x) { return Report(x.Summary()); })
            .def_property_readonly("carry_terms", [](const Model_& x) { return Rows(x.CarryTerms()); })
            .def_property_readonly("capabilities", [](const Model_& x) { return Report(x.Capabilities()); })
            .def_property_readonly("warnings", [](const Model_& x) { return Rows(x.Warnings()); })
            .def_property_readonly("construction_execution", [](const Model_& x) { return Report(x.ConstructionExecution()); })
            .def("__copy__", [](const std::shared_ptr<Model_>& x) { return x; })
            .def("__deepcopy__", [](const std::shared_ptr<Model_>& x, const py::dict&) { return x; })
            .def("__reduce_ex__", [](const Model_&, int) -> py::object {
                throw MarketIvLocalVolError_("PickleUnsupported", "binding", "/model", "in-process handle", "pickle");
            });
        m.def(
            "MarketIvLocalVolModelData_New",
            [](const py::object& name, const py::object& grid, const py::object& settings) {
                const auto label = TextInput(name, "name");
                const auto source = Input<MarketIvDupireResult_>(grid, "grid_result");
                const auto config = Input<MarketIvLocalVolModelSettings_>(settings, "settings");
                py::gil_scoped_release release;
                barrier.Wait(&barrierArmed, "MarketIvLocalVol: GIL test barrier timed out");
                return std::const_pointer_cast<Model_>(NewMarketIvLocalVolModelData(label, source, config));
            },
            py::arg("name"), py::arg("grid_result"), py::arg("settings"));
        m.def(
            "MarketIvLocalVolModelData_Get_Execution",
            [](const std::shared_ptr<ScriptProductData_>& product, const std::shared_ptr<Model_>& model, const py::object& valuation,
               const py::object& simulation) {
                if (!product || !model)
                    throw py::type_error("InvalidMarketIvLocalVolRequest: product/model; expected nonempty typed handles");
                const auto nativeProduct = product;
                const auto nativeModel = model;
                const auto v = SettingsInput<ScriptValuationSettings_>(valuation, "valuation", "ScriptValuationSettings_");
                const auto s = SettingsInput<MonteCarloSettings_>(simulation, "simulation", "MonteCarloSettings_");
                MarketIvLocalVolExecution_ execution;
                {
                    py::gil_scoped_release release;
                    execution = InspectMarketIvLocalVolExecution(*nativeProduct, *nativeModel, v, s);
                }
                return Report(execution);
            },
            py::arg("product"), py::arg("model"), py::kw_only(), py::arg("valuation") = py::none(), py::arg("simulation") = py::none());
    }
} // namespace

void init_bindings_marketivlocalvol(py::module_& m) {
    py::exception<MarketIvLocalVolError_> error(m, "MarketIvLocalVolError", PyExc_RuntimeError);
    errorType = error.ptr();
    py::register_exception_translator(Translate);
    RegisterSettings(m);
    RegisterModel(m);
    RegisterRefit(m);
    RegisterPortfolioRefit(m);
    m.def("_MarketIvLocalVolGilBarrier_ArmForTesting", [] { barrier.Arm(&barrierArmed); });
    m.def("_MarketIvLocalVolGilBarrier_AwaitEntryForTesting", [] {
        py::gil_scoped_release release;
        return barrier.AwaitEntry();
    });
    m.def("_MarketIvLocalVolGilBarrier_ReleaseForTesting", [] { return barrier.Release(); });
}
