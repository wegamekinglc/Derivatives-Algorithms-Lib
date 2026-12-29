#include "bindings.h"

#include <cstdint>
#include <limits>
#include <vector>

#include <pybind11/stl.h>

#include <dal-public/src/gsrtermsnapshot.hpp>
#include <dal-public/src/portfolioscenarios.hpp>

using namespace Dal;
using namespace pybind11::literals;

namespace {
    using ProductPtr_ = std::shared_ptr<Script::ScriptProductData_>;

    struct ScenarioBuffer_ {
        std::vector<double> data_;
        std::vector<py::ssize_t> shape_;

        ScenarioBuffer_(std::vector<double> data, std::vector<py::ssize_t> shape) : data_(std::move(data)), shape_(std::move(shape)) {}

        py::buffer_info BufferInfo() {
            std::vector<py::ssize_t> strides(shape_.size(), static_cast<py::ssize_t>(sizeof(double)));
            for (size_t i = shape_.size(); i-- > 1;)
                strides[i - 1] = strides[i] * shape_[i];
            return py::buffer_info(data_.data(), sizeof(double), py::format_descriptor<double>::format(),
                                   static_cast<py::ssize_t>(shape_.size()), shape_, strides);
        }

        py::tuple Shape() const {
            py::tuple t(shape_.size());
            for (size_t i = 0; i < shape_.size(); ++i)
                t[i] = shape_[i];
            return t;
        }

        py::list ToList() const {
            py::list out;
            if (shape_.size() == 1) {
                for (double v : data_)
                    out.append(v);
                return out;
            }
            const size_t rows = static_cast<size_t>(shape_[0]);
            const size_t cols = static_cast<size_t>(shape_[1]);
            for (size_t r = 0; r < rows; ++r) {
                py::list row;
                for (size_t c = 0; c < cols; ++c)
                    row.append(data_[r * cols + c]);
                out.append(std::move(row));
            }
            return out;
        }

        std::uintptr_t DataPtr() const { return reinterpret_cast<std::uintptr_t>(data_.data()); }
    };

    template <class T_> Vector_<T_> Items(const py::iterable& items) {
        Vector_<T_> result;
        for (const auto& item : items)
            result.push_back(py::cast<T_>(item));
        return result;
    }

    py::dict Numbers(const std::map<String_, double>& values) {
        py::dict result;
        for (const auto& [key, value] : values)
            result[py::str(key.c_str(), key.size())] = value;
        return result;
    }

    PricingRequest_ Request(const std::variant<EquityVanilla_, ProductPtr_>& contract,
                            const std::shared_ptr<ModelData_>& model,
                            const Date_& date,
                            int riskOrder,
                            int paths,
                            const std::optional<EarlyExercisePdeSettings_>& pde) {
        REQUIRE(riskOrder >= 0 && riskOrder <= 2, "Risk order must be 0, 1 or 2");
        REQUIRE(paths > 0, "Expected a positive Monte Carlo path count");
        PricingRequest_ request;
        if (const auto* equity = std::get_if<EquityVanilla_>(&contract))
            request.contract_ = *equity;
        else
            request.contract_ = Handle_<Script::ScriptProductData_>(std::get<ProductPtr_>(contract));
        request.model_ = Handle_<ModelData_>(model);
        request.evaluationDate_ = date;
        request.riskOrder_ = riskOrder;
        request.paths_ = paths;
        if (pde)
            request.pde_ = *pde;
        return request;
    }

    py::list Inspect(const PricingRequest_& request) {
        py::list methods;
        for (const auto& method : InspectPricingMethods(request))
            methods.append(py::dict("method"_a = method.method_.c_str(), "engine"_a = method.engine_.c_str(),
                                    "max_risk_order"_a = method.maxRiskOrder_, "reason"_a = method.reason_.c_str()));
        return methods;
    }

    py::dict Price(PricingRequest_ request, const std::string& method) {
        request.method_ = String_(method);
        const auto result = [&]() {
            py::gil_scoped_release release;
            return ValueByPricingMethod(request);
        }();
        return py::dict("method"_a = result.method_.c_str(), "engine"_a = result.engine_.c_str(), "risk_order"_a = result.riskOrder_,
                        "price"_a = result.price_, "risks"_a = Numbers(result.risks_));
    }

    ScenarioPortfolio_ Portfolio(const RatePricingMarket_& market, const py::iterable& trades) {
        ScenarioPortfolio_ result;
        result.market_ = market;
        for (const auto& trade : trades) {
            if (py::isinstance<RateTradeDefinition_>(trade))
                result.swaps_.push_back(trade.cast<RateTradeDefinition_>());
            else if (py::isinstance<ScenarioOption_>(trade))
                result.options_.push_back(trade.cast<ScenarioOption_>());
            else
                throw py::type_error("Expected an IRS trade or a scenario option");
        }
        return result;
    }

    py::dict Step(const ScenarioStep_& step) {
        py::dict result("before"_a = step.before_, "after"_a = step.after_);
        if (const auto* spot = std::get_if<SpotShift_>(&step.shift_)) {
            result["kind"] = "Spot";
            result["target"] = spot->optionId_.c_str();
            result["multiplier"] = spot->multiplier_;
            result["amount"] = spot->amount_;
        } else {
            const auto& curve = std::get<LogDiscountShift_>(step.shift_);
            result["kind"] = "LogDiscount";
            result["target"] = curve.componentKey_.c_str();
            result["node_date"] = curve.nodeDate_;
            result["amount"] = curve.amount_;
        }
        return result;
    }

    py::dict Report(ScenarioReport_ report) {
        py::list steps, trades;
        for (const auto& step : report.steps_)
            steps.append(Step(step));
        for (const auto& trade : report.trades_)
            trades.append(py::dict("id"_a = trade.id_.c_str(), "currency"_a = trade.currency_.String(), "base"_a = trade.base_,
                                   "value"_a = trade.value_, "change"_a = trade.change_, "error"_a = trade.error_.c_str()));
        return py::dict("base"_a = std::move(report.base_), "first_order"_a = report.firstOrder_, "recalibrated"_a = report.recalibrated_,
                        "retrained"_a = report.retrained_, "steps"_a = steps, "trades"_a = trades,
                        "changes_by_currency"_a = Numbers(report.changesByCurrency_));
    }

    Vector_<Vector_<ScenarioShift_>> ScenarioBatches(const py::iterable& scenarios) {
        Vector_<Vector_<ScenarioShift_>> result;
        for (const auto& scenario : scenarios)
            result.push_back(Items<ScenarioShift_>(py::reinterpret_borrow<py::iterable>(scenario)));
        return result;
    }

    py::list ReportList(Vector_<ScenarioReport_> reports) {
        py::list out;
        for (auto& report : reports)
            out.append(Report(std::move(report)));
        return out;
    }

    py::dict BatchMatrix(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioReport_>& reports, bool firstOrder) {
        const size_t nScenarios = reports.size();
        const size_t nTrades = portfolio.swaps_.size() + portfolio.options_.size();
        const double qnan = std::numeric_limits<double>::quiet_NaN();
        std::vector<double> baseVals(nTrades, qnan);
        std::vector<double> vals(nScenarios * nTrades, qnan);
        std::vector<double> chgs(nScenarios * nTrades, qnan);
        py::list tradeIds, currencies, errors, totalsByScenario;
        for (const auto& swap : portfolio.swaps_) {
            tradeIds.append(swap.instrumentId_.c_str());
            currencies.append(swap.currencyOrPair_.String());
        }
        for (const auto& opt : portfolio.options_) {
            tradeIds.append(opt.id_.c_str());
            currencies.append(opt.currency_.String());
        }
        for (size_t s = 0; s < nScenarios; ++s) {
            const auto& r = reports[s];
            py::list rowErrs;
            for (size_t t = 0; t < r.trades_.size() && t < nTrades; ++t) {
                const auto& tr = r.trades_[t];
                if (s == 0 && tr.base_)
                    baseVals[t] = *tr.base_;
                if (tr.value_)
                    vals[s * nTrades + t] = *tr.value_;
                if (tr.change_)
                    chgs[s * nTrades + t] = *tr.change_;
                rowErrs.append(tr.error_.c_str());
            }
            errors.append(std::move(rowErrs));
            totalsByScenario.append(Numbers(r.changesByCurrency_));
        }
        const auto sRows = static_cast<py::ssize_t>(nScenarios);
        const auto sCols = static_cast<py::ssize_t>(nTrades);
        return py::dict("first_order"_a = firstOrder, "trade_ids"_a = std::move(tradeIds), "currencies"_a = std::move(currencies),
                        "base"_a = ScenarioBuffer_(std::move(baseVals), {sCols}),
                        "values"_a = ScenarioBuffer_(std::move(vals), {sRows, sCols}),
                        "changes"_a = ScenarioBuffer_(std::move(chgs), {sRows, sCols}), "errors"_a = std::move(errors),
                        "changes_by_currency"_a = std::move(totalsByScenario));
    }

    void BindScenarios(py::module_& m) {
        py::class_<ScenarioBuffer_>(m, "ScenarioBuffer_", py::buffer_protocol())
            .def_buffer(&ScenarioBuffer_::BufferInfo)
            .def_property_readonly("shape", &ScenarioBuffer_::Shape)
            .def_property_readonly("data_ptr", &ScenarioBuffer_::DataPtr)
            .def("tolist", &ScenarioBuffer_::ToList);
        py::class_<ScenarioOption_>(m, "ScenarioOption_");
        py::class_<ScenarioPortfolio_>(m, "ScenarioPortfolio_");
        py::class_<SpotShift_>(m, "SpotShift_");
        py::class_<LogDiscountShift_>(m, "LogDiscountShift_");
        m.def("ScenarioOption_New",
              [](const std::string& id, const std::string& currency, const EquityVanilla_& contract, const std::shared_ptr<ModelData_>& model) {
                  return ScenarioOption_{String_(id), Ccy_(String_(currency)), contract, Handle_<ModelData_>(model)};
              },
              "id"_a, "currency"_a, "contract"_a, py::arg("model").none(false));
        m.def("ScenarioPortfolio_New", &Portfolio, "market"_a, "trades"_a);
        m.def("SpotShift_New", [](const std::string& id, double multiplier, double amount) { return SpotShift_{String_(id), multiplier, amount}; },
              "option_id"_a, "multiplier"_a, "amount"_a);
        m.def("LogDiscountShift_New",
              [](const std::string& key, const Date_& date, double amount) { return LogDiscountShift_{String_(key), date, amount}; },
              "component_key"_a, "node_date"_a, "amount"_a);
        m.def("EstimatePortfolioChange",
              [](const ScenarioPortfolio_& portfolio, const py::iterable& shifts) {
                  auto shiftItems = Items<ScenarioShift_>(shifts);
                  auto report = [&]() {
                      py::gil_scoped_release release;
                      return EstimatePortfolioChange(portfolio, shiftItems);
                  }();
                  return Report(std::move(report));
              },
              "portfolio"_a, "shifts"_a);
        m.def("RevaluePortfolio",
              [](const ScenarioPortfolio_& portfolio, const py::iterable& shifts) {
                  auto shiftItems = Items<ScenarioShift_>(shifts);
                  auto report = [&]() {
                      py::gil_scoped_release release;
                      return RevaluePortfolio(portfolio, shiftItems);
                  }();
                  return Report(std::move(report));
              },
              "portfolio"_a, "shifts"_a);
        m.def("EstimatePortfolioChangeBatch",
              [](const ScenarioPortfolio_& portfolio, const py::iterable& scenarios) {
                  auto batch = ScenarioBatches(scenarios);
                  auto reports = [&]() {
                      py::gil_scoped_release release;
                      return EstimatePortfolioChangeBatch(portfolio, batch);
                  }();
                  return ReportList(std::move(reports));
              },
              "portfolio"_a, "scenarios"_a);
        m.def("RevaluePortfolioBatch",
              [](const ScenarioPortfolio_& portfolio, const py::iterable& scenarios) {
                  auto batch = ScenarioBatches(scenarios);
                  auto reports = [&]() {
                      py::gil_scoped_release release;
                      return RevaluePortfolioBatch(portfolio, batch);
                  }();
                  return ReportList(std::move(reports));
              },
              "portfolio"_a, "scenarios"_a);
        m.def("EstimatePortfolioChangeBatchMatrix",
              [](const ScenarioPortfolio_& portfolio, const py::iterable& scenarios) {
                  auto batch = ScenarioBatches(scenarios);
                  auto reports = [&]() {
                      py::gil_scoped_release release;
                      return EstimatePortfolioChangeBatch(portfolio, batch);
                  }();
                  return BatchMatrix(portfolio, reports, true);
              },
              "portfolio"_a, "scenarios"_a);
        m.def("RevaluePortfolioBatchMatrix",
              [](const ScenarioPortfolio_& portfolio, const py::iterable& scenarios) {
                  auto batch = ScenarioBatches(scenarios);
                  auto reports = [&]() {
                      py::gil_scoped_release release;
                      return RevaluePortfolioBatch(portfolio, batch);
                  }();
                  return BatchMatrix(portfolio, reports, false);
              },
              "portfolio"_a, "scenarios"_a);
    }

    void BindTermCurves(py::module_& m) {
        py::class_<GsrTermProjection_>(m, "GsrTermProjection_");
        m.def("GsrTermProjection_New",
              [](const std::string& family, const std::string& tenor, const std::shared_ptr<DiscountCurve_>& curve,
                 const std::string& baseFamily, const std::string& baseTenor) {
                  return GsrTermProjection_{String_(family), String_(tenor), Handle_<DiscountCurve_>(curve), String_(baseFamily), String_(baseTenor)};
              },
              "family"_a, "tenor"_a, py::arg("curve").none(false), "base_family"_a = "", "base_tenor"_a = "");
        m.def("SnapshotGSRTermCurves",
              [](const std::string& name, const std::string& collateral, const std::string& agreement,
                 const std::shared_ptr<DiscountCurve_>& discount, const py::iterable& projections, const py::iterable& nodes) {
                  const auto curve = SnapshotGSRTermCurves(String_(name), String_(collateral), String_(agreement), Handle_<DiscountCurve_>(discount),
                                                           Items<GsrTermProjection_>(projections), Items<Date_>(nodes));
                  return std::const_pointer_cast<GSRCurveData_>(curve);
              },
              "name"_a, "collateral_type"_a, "agreement"_a, py::arg("discount").none(false), "projections"_a, "nodes"_a);
    }
} // namespace

void init_bindings_valuationworkflows(py::module_& m) {
    py::class_<EquityVanilla_>(m, "EquityVanilla_");
    py::class_<PricingRequest_>(m, "PricingRequest_");
    m.def("EquityVanilla_New",
          [](const std::string& type, double strike, const py::iterable& dates) {
              return EquityVanilla_{OptionType_(String_(type)), strike, Items<Date_>(dates)};
          },
          "option_type"_a, "strike"_a, "exercise_dates"_a);
    m.def("PricingRequest_New", &Request, py::arg("contract").none(false), py::arg("model").none(false), "evaluation_date"_a,
          "risk_order"_a = 0, "paths"_a = 65536, "pde"_a = py::none());
    m.def("InspectPricingMethods", &Inspect, "request"_a);
    m.def("ValueByPricingMethod", &Price, "request"_a, "method"_a = "");
    BindScenarios(m);
    BindTermCurves(m);
}
