#include "bindings.h"

#include <cstdint>
#include <limits>
#include <vector>

#include <pybind11/stl.h>

#include <dal-public/src/gsrtermsnapshot.hpp>
#include <dal-public/src/portfolioscenarios.hpp>
#include <dal-public/src/quotescenarios.hpp>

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

    void AppendPortfolioTradeMeta(const ScenarioPortfolio_& portfolio, py::list* tradeIds, py::list* currencies) {
        for (const auto& swap : portfolio.swaps_) {
            tradeIds->append(swap.instrumentId_.c_str());
            currencies->append(swap.currencyOrPair_.String());
        }
        for (const auto& opt : portfolio.options_) {
            tradeIds->append(opt.id_.c_str());
            currencies->append(opt.currency_.String());
        }
    }

    py::list FillBatchMatrixRow(const ScenarioReport_& report,
                                size_t row,
                                size_t nTrades,
                                std::vector<double>* baseVals,
                                std::vector<double>* vals,
                                std::vector<double>* chgs) {
        py::list rowErrs;
        const size_t limit = std::min(report.trades_.size(), nTrades);
        for (size_t t = 0; t < limit; ++t) {
            const auto& tr = report.trades_[t];
            if (row == 0 && tr.base_)
                (*baseVals)[t] = *tr.base_;
            if (tr.value_)
                (*vals)[row * nTrades + t] = *tr.value_;
            if (tr.change_)
                (*chgs)[row * nTrades + t] = *tr.change_;
            rowErrs.append(tr.error_.c_str());
        }
        return rowErrs;
    }

    py::dict BatchMatrix(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioReport_>& reports, bool firstOrder) {
        const size_t nScenarios = reports.size();
        const size_t nTrades = portfolio.swaps_.size() + portfolio.options_.size();
        const double qnan = std::numeric_limits<double>::quiet_NaN();
        std::vector<double> baseVals(nTrades, qnan);
        std::vector<double> vals(nScenarios * nTrades, qnan);
        std::vector<double> chgs(nScenarios * nTrades, qnan);
        py::list tradeIds, currencies, errors, totalsByScenario;
        AppendPortfolioTradeMeta(portfolio, &tradeIds, &currencies);
        for (size_t s = 0; s < nScenarios; ++s) {
            errors.append(FillBatchMatrixRow(reports[s], s, nTrades, &baseVals, &vals, &chgs));
            totalsByScenario.append(Numbers(reports[s].changesByCurrency_));
        }
        const auto sRows = static_cast<py::ssize_t>(nScenarios);
        const auto sCols = static_cast<py::ssize_t>(nTrades);
        py::dict result;
        result["first_order"] = firstOrder;
        result["trade_ids"] = std::move(tradeIds);
        result["currencies"] = std::move(currencies);
        result["base"] = ScenarioBuffer_(std::move(baseVals), {sCols});
        result["values"] = ScenarioBuffer_(std::move(vals), {sRows, sCols});
        result["changes"] = ScenarioBuffer_(std::move(chgs), {sRows, sCols});
        result["errors"] = std::move(errors);
        result["changes_by_currency"] = std::move(totalsByScenario);
        return result;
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

        py::class_<ScenarioCurve_>(m, "ScenarioCurve_");
        py::class_<ScenarioSurface_>(m, "ScenarioSurface_");
        py::class_<ScenarioScript_>(m, "ScenarioScript_");
        py::class_<QuoteScenarioPortfolio_>(m, "QuoteScenarioPortfolio_");
        py::class_<RateQuoteShift_>(m, "RateQuoteShift_");
        py::class_<SurfaceQuoteShift_>(m, "SurfaceQuoteShift_");
        py::class_<VolatilityShift_>(m, "VolatilityShift_");
        m.def("ScenarioCurve_New",
              [](const std::string& componentKey, const CurveCalibrationSpec_& spec, const py::iterable& quoteIds) {
                  Vector_<String_> ids;
                  for (const auto& id : quoteIds)
                      ids.push_back(String_(py::cast<std::string>(id)));
                  return ScenarioCurve_{String_(componentKey), spec, std::move(ids)};
              },
              "component_key"_a, "spec"_a, "quote_ids"_a);
        m.def("ScenarioSurface_New",
              [](const std::string& id, const MarketIvFitRequest_& fit, const MarketIvDupireRequest_& grid,
                 const MarketIvLocalVolModelSettings_& settings) { return ScenarioSurface_{String_(id), fit, grid, settings}; },
              "id"_a, "fit"_a, "grid"_a, "settings"_a);
        m.def("ScenarioScript_New",
              [](const std::string& id, const std::string& surfaceId, const ProductPtr_& product) {
                  return ScenarioScript_{String_(id), String_(surfaceId), Handle_<Script::ScriptProductData_>(product)};
              },
              "id"_a, "surface_id"_a, py::arg("product").none(false));
        m.def("QuoteScenarioPortfolio_New",
              [](const ScenarioPortfolio_& positions, const py::iterable& curves, const py::iterable& surfaces, const py::iterable& scripts,
                 int paths) {
                  return QuoteScenarioPortfolio_{positions, Items<ScenarioCurve_>(curves), Items<ScenarioSurface_>(surfaces),
                                                 Items<ScenarioScript_>(scripts), paths};
              },
              "positions"_a, "curves"_a = py::list(), "surfaces"_a = py::list(), "scripts"_a = py::list(), "paths"_a = 65536);
        m.def("RateQuoteShift_New",
              [](const std::string& componentKey, const std::string& quoteId, double amount) {
                  return RateQuoteShift_{String_(componentKey), String_(quoteId), amount};
              },
              "component_key"_a, "quote_id"_a, "amount"_a);
        m.def("SurfaceQuoteShift_New",
              [](const std::string& surfaceId, const std::string& quoteId, double amount) {
                  return SurfaceQuoteShift_{String_(surfaceId), String_(quoteId), amount};
              },
              "surface_id"_a, "quote_id"_a, "amount"_a);
        m.def("VolatilityShift_New",
              [](const std::string& optionId, double amount) { return VolatilityShift_{String_(optionId), amount}; },
              "option_id"_a, "amount"_a);

        const auto quoteReport = [](QuoteScenarioReport_ report) {
            py::list steps, trades, refittedCurves, refittedSurfaces, retrainedTrades;
            for (const auto& step : report.steps_) {
                py::dict item("unit"_a = step.unit_.c_str(), "before"_a = step.before_, "after"_a = step.after_);
                if (const auto* rate = std::get_if<RateQuoteShift_>(&step.shift_)) {
                    item["kind"] = "RateQuote";
                    item["target"] = rate->componentKey_.c_str();
                    item["quote_id"] = rate->quoteId_.c_str();
                    item["amount"] = rate->amount_;
                } else if (const auto* surf = std::get_if<SurfaceQuoteShift_>(&step.shift_)) {
                    item["kind"] = "SurfaceQuote";
                    item["target"] = surf->surfaceId_.c_str();
                    item["quote_id"] = surf->quoteId_.c_str();
                    item["amount"] = surf->amount_;
                } else if (const auto* spot = std::get_if<SpotShift_>(&step.shift_)) {
                    item["kind"] = "Spot";
                    item["target"] = spot->optionId_.c_str();
                    item["multiplier"] = spot->multiplier_;
                    item["amount"] = spot->amount_;
                } else {
                    const auto& vol = std::get<VolatilityShift_>(step.shift_);
                    item["kind"] = "Volatility";
                    item["target"] = vol.optionId_.c_str();
                    item["amount"] = vol.amount_;
                }
                steps.append(std::move(item));
            }
            for (const auto& trade : report.trades_)
                trades.append(py::dict("id"_a = trade.id_.c_str(), "currency"_a = trade.currency_.String(), "base"_a = trade.base_,
                                       "value"_a = trade.value_, "change"_a = trade.change_, "error"_a = trade.error_.c_str()));
            for (const auto& c : report.refittedCurves_)
                refittedCurves.append(c.c_str());
            for (const auto& s : report.refittedSurfaces_)
                refittedSurfaces.append(s.c_str());
            for (const auto& t : report.retrainedTrades_)
                retrainedTrades.append(t.c_str());
            return py::dict("base"_a = std::move(report.base_), "recalibrated"_a = report.recalibrated_, "retrained"_a = report.retrained_,
                            "refitted_curves"_a = std::move(refittedCurves), "refitted_surfaces"_a = std::move(refittedSurfaces),
                            "retrained_trades"_a = std::move(retrainedTrades), "steps"_a = std::move(steps), "trades"_a = std::move(trades),
                            "changes_by_currency"_a = Numbers(report.changesByCurrency_));
        };
        const auto quoteBatches = [](const py::iterable& scenarios) {
            Vector_<Vector_<QuoteShift_>> result;
            for (const auto& scenario : scenarios)
                result.push_back(Items<QuoteShift_>(py::reinterpret_borrow<py::iterable>(scenario)));
            return result;
        };
        m.def("RevaluePortfolioWithRefit",
              [quoteReport](const QuoteScenarioPortfolio_& portfolio, const py::iterable& shifts) {
                  auto shiftItems = Items<QuoteShift_>(shifts);
                  auto report = [&]() {
                      py::gil_scoped_release release;
                      return RevaluePortfolioWithRefit(portfolio, shiftItems);
                  }();
                  return quoteReport(std::move(report));
              },
              "portfolio"_a, "shifts"_a);
        m.def("RevaluePortfolioWithRefitBatch",
              [quoteReport, quoteBatches](const QuoteScenarioPortfolio_& portfolio, const py::iterable& scenarios) {
                  auto batch = quoteBatches(scenarios);
                  auto reports = [&]() {
                      py::gil_scoped_release release;
                      return RevaluePortfolioWithRefitBatch(portfolio, batch);
                  }();
                  py::list out;
                  for (auto& report : reports)
                      out.append(quoteReport(std::move(report)));
                  return out;
              },
              "portfolio"_a, "scenarios"_a);
        m.def("RevaluePortfolioWithRefitBatchMatrix",
              [quoteBatches](const QuoteScenarioPortfolio_& portfolio, const py::iterable& scenarios) {
                  auto batch = quoteBatches(scenarios);
                  auto reports = [&]() {
                      py::gil_scoped_release release;
                      return RevaluePortfolioWithRefitBatch(portfolio, batch);
                  }();
                  const size_t nScenarios = reports.size();
                  const size_t nTrades = portfolio.positions_.swaps_.size() + portfolio.positions_.options_.size() + portfolio.scripts_.size();
                  const double qnan = std::numeric_limits<double>::quiet_NaN();
                  std::vector<double> baseVals(nTrades, qnan);
                  std::vector<double> vals(nScenarios * nTrades, qnan);
                  std::vector<double> chgs(nScenarios * nTrades, qnan);
                  py::list tradeIds, currencies, errors, totalsByScenario, recalibrated, retrained;
                  for (const auto& swap : portfolio.positions_.swaps_) {
                      tradeIds.append(swap.instrumentId_.c_str());
                      currencies.append(swap.currencyOrPair_.String());
                  }
                  for (const auto& opt : portfolio.positions_.options_) {
                      tradeIds.append(opt.id_.c_str());
                      currencies.append(opt.currency_.String());
                  }
                  for (const auto& script : portfolio.scripts_) {
                      tradeIds.append(script.id_.c_str());
                      currencies.append("");
                  }
                  for (size_t s = 0; s < nScenarios; ++s) {
                      const auto& r = reports[s];
                      py::list rowErrs;
                      for (size_t t = 0; t < r.trades_.size() && t < nTrades; ++t) {
                          const auto& tr = r.trades_[t];
                          if (s == 0 && tr.base_)
                              baseVals[t] = *tr.base_;
                          if (s == 0 && t >= portfolio.positions_.swaps_.size() + portfolio.positions_.options_.size())
                              currencies[t] = tr.currency_.String();
                          if (tr.value_)
                              vals[s * nTrades + t] = *tr.value_;
                          if (tr.change_)
                              chgs[s * nTrades + t] = *tr.change_;
                          rowErrs.append(tr.error_.c_str());
                      }
                      errors.append(std::move(rowErrs));
                      totalsByScenario.append(Numbers(r.changesByCurrency_));
                      recalibrated.append(r.recalibrated_);
                      retrained.append(r.retrained_);
                  }
                  const auto sRows = static_cast<py::ssize_t>(nScenarios);
                  const auto sCols = static_cast<py::ssize_t>(nTrades);
                  return py::dict("trade_ids"_a = std::move(tradeIds), "currencies"_a = std::move(currencies),
                                  "base"_a = ScenarioBuffer_(std::move(baseVals), {sCols}),
                                  "values"_a = ScenarioBuffer_(std::move(vals), {sRows, sCols}),
                                  "changes"_a = ScenarioBuffer_(std::move(chgs), {sRows, sCols}), "errors"_a = std::move(errors),
                                  "recalibrated"_a = std::move(recalibrated), "retrained"_a = std::move(retrained),
                                  "changes_by_currency"_a = std::move(totalsByScenario));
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
