#include "__valuationworkflows.hpp"

#include <initializer_list>
#include <limits>

namespace Dal {
    namespace {
        using Handles_ = Vector_<Handle_<Storable_>>;

        template <class T_> Vector_<T_> Inputs(const Handles_& handles, const String_& field) {
            Vector_<T_> result;
            result.reserve(handles.size());
            for (const auto& handle : handles) {
                const auto input = handle_cast<Excel::StorableRiskValue_<T_>>(handle);
                REQUIRE(input, "Invalid " + field + " handle");
                result.push_back(input->val_);
            }
            return result;
        }

        Matrix_<Cell_> Table(size_t rows, std::initializer_list<const char*> headers) {
            REQUIRE(rows < static_cast<size_t>((std::numeric_limits<int>::max)()), "Too many report rows");
            Matrix_<Cell_> result(static_cast<int>(rows) + 1, static_cast<int>(headers.size()));
            int col = 0;
            for (const auto* header : headers)
                result(0, col++) = String_(header);
            return result;
        }

        Matrix_<Cell_> Steps(const Vector_<ScenarioStep_>& steps) {
            auto result = Table(steps.size(), {"Kind", "Target", "NodeDate", "Multiplier", "Amount", "Before", "After"});
            int row = 0;
            for (const auto& step : steps) {
                ++row;
                if (const auto* spot = std::get_if<SpotShift_>(&step.shift_)) {
                    result(row, 0) = String_("Spot");
                    result(row, 1) = spot->optionId_;
                    result(row, 3) = spot->multiplier_;
                    result(row, 4) = spot->amount_;
                } else {
                    const auto& curve = std::get<LogDiscountShift_>(step.shift_);
                    result(row, 0) = String_("LogDiscount");
                    result(row, 1) = curve.componentKey_;
                    result(row, 2) = curve.nodeDate_;
                    result(row, 4) = curve.amount_;
                }
                result(row, 5) = step.before_;
                result(row, 6) = step.after_;
            }
            return result;
        }

        Matrix_<Cell_> Trades(const Vector_<ScenarioTradeResult_>& trades) {
            auto result = Table(trades.size(), {"Id", "Currency", "Base", "Value", "Change", "Error"});
            int row = 0;
            for (const auto& trade : trades) {
                ++row;
                result(row, 0) = trade.id_;
                result(row, 1) = String_(trade.currency_.String());
                if (trade.base_)
                    result(row, 2) = *trade.base_;
                if (trade.value_)
                    result(row, 3) = *trade.value_;
                if (trade.change_)
                    result(row, 4) = *trade.change_;
                result(row, 5) = trade.error_;
            }
            return result;
        }

        Matrix_<Cell_> Totals(const std::map<String_, double>& changes) {
            auto result = Table(changes.size(), {"Currency", "Change"});
            int row = 0;
            for (const auto& [currency, change] : changes) {
                ++row;
                result(row, 0) = currency;
                result(row, 1) = change;
            }
            return result;
        }

        int RiskOrder(const Cell_& cell) {
            REQUIRE(Cell::IsDouble(cell), "Risk order must be 0, 1 or 2");
            const double value = Cell::ToDouble(cell);
            REQUIRE(value == 0.0 || value == 1.0 || value == 2.0, "Risk order must be 0, 1 or 2");
            return static_cast<int>(value);
        }
    } // namespace

    void EquityVanilla_New(const String_& optionType, double strike, const Vector_<Date_>& exerciseDates, Handle_<StorableEquityVanilla_>* contract) {
        contract->reset(new StorableEquityVanilla_("", {OptionType_(optionType), strike, exerciseDates}));
    }

    void PricingRequest_New(const Handle_<Storable_>& contract,
                            const Handle_<ModelData_>& model,
                            const Date_& evaluationDate,
                            const Cell_& riskOrder,
                            const Cell_& paths,
                            const Handle_<StorableEarlyExercisePdeSettings_>& pde,
                            Handle_<StorablePricingRequest_>* request) {
        REQUIRE(model, "Expected a pricing model");
        PricingRequest_ input;
        if (const auto equity = handle_cast<StorableEquityVanilla_>(contract))
            input.contract_ = equity->val_;
        else if (const auto product = handle_cast<ScriptProductData_>(contract))
            input.contract_ = product;
        else
            THROW("Expected an equity contract or script product");
        input.model_ = model;
        input.evaluationDate_ = evaluationDate;
        if (!Cell::IsEmpty(riskOrder))
            input.riskOrder_ = RiskOrder(riskOrder);
        if (!Cell::IsEmpty(paths)) {
            REQUIRE(Cell::IsDouble(paths), "Expected a numeric Monte Carlo path count");
            input.paths_ = Excel::CheckedMonteCarloPathCount(Cell::ToDouble(paths), "PricingRequest_New");
        }
        if (pde)
            input.pde_ = pde->val_;
        request->reset(new StorablePricingRequest_("", std::move(input)));
    }

    void InspectPricingMethods(const Handle_<StorablePricingRequest_>& request, Matrix_<Cell_>* methods) {
        REQUIRE(request, "Expected a pricing request");
        const auto rows = InspectPricingMethods(request->val_);
        *methods = Table(rows.size(), {"Method", "Engine", "MaxRiskOrder", "Reason"});
        int row = 0;
        for (const auto& method : rows) {
            ++row;
            (*methods)(row, 0) = method.method_;
            (*methods)(row, 1) = method.engine_;
            (*methods)(row, 2) = method.maxRiskOrder_;
            (*methods)(row, 3) = method.reason_;
        }
    }

    void ValueByPricingMethod(const Handle_<StorablePricingRequest_>& request, const String_& method, Matrix_<Cell_>* values) {
        REQUIRE(request, "Expected a pricing request");
        auto input = request->val_;
        input.method_ = method;
        const auto result = ValueByPricingMethod(input);
        *values = Table(result.risks_.size() + 1, {"Method", "Engine", "RiskOrder", "Metric", "Value"});
        int row = 0;
        const auto append = [&](const String_& metric, double value) {
            ++row;
            (*values)(row, 0) = result.method_;
            (*values)(row, 1) = result.engine_;
            (*values)(row, 2) = result.riskOrder_;
            (*values)(row, 3) = metric;
            (*values)(row, 4) = value;
        };
        append("PV", result.price_);
        for (const auto& [key, value] : result.risks_)
            append(key, value);
    }

    void ScenarioOption_New(const String_& optionId,
                            const String_& currency,
                            const Handle_<StorableEquityVanilla_>& contract,
                            const Handle_<ModelData_>& model,
                            Handle_<StorableScenarioOption_>* option) {
        REQUIRE(contract && model, "Expected an equity contract and model");
        option->reset(new StorableScenarioOption_("", {optionId, Ccy_(currency), contract->val_, model}));
    }

    void ScenarioPortfolio_New(const Handle_<StorableRatePricingMarket_>& market,
                               const Handles_& trades,
                               Handle_<StorableScenarioPortfolio_>* portfolio) {
        REQUIRE(market, "Expected a rate pricing market");
        ScenarioPortfolio_ result;
        result.market_ = market->val_;
        for (const auto& trade : trades) {
            if (const auto rate = handle_cast<StorableRateTradeDefinition_>(trade))
                result.swaps_.push_back(rate->val_);
            else if (const auto option = handle_cast<StorableScenarioOption_>(trade))
                result.options_.push_back(option->val_);
            else
                THROW("Expected an IRS trade or a scenario option");
        }
        portfolio->reset(new StorableScenarioPortfolio_("", std::move(result)));
    }

    void SpotShift_New(const String_& optionId, double multiplier, double amount, Handle_<StorableScenarioShift_>* shift) {
        shift->reset(new StorableScenarioShift_("", SpotShift_{optionId, multiplier, amount}));
    }

    void LogDiscountShift_New(const String_& componentKey, const Date_& nodeDate, double amount, Handle_<StorableScenarioShift_>* shift) {
        shift->reset(new StorableScenarioShift_("", LogDiscountShift_{componentKey, nodeDate, amount}));
    }

    void EstimatePortfolioChange(const Handle_<StorableScenarioPortfolio_>& portfolio,
                                 const Handles_& shifts,
                                 Handle_<StorableScenarioReport_>* report) {
        REQUIRE(portfolio, "Expected a scenario portfolio");
        report->reset(new StorableScenarioReport_("", EstimatePortfolioChange(portfolio->val_, Inputs<ScenarioShift_>(shifts, "scenario shift"))));
    }

    void RevaluePortfolio(const Handle_<StorableScenarioPortfolio_>& portfolio, const Handles_& shifts, Handle_<StorableScenarioReport_>* report) {
        REQUIRE(portfolio, "Expected a scenario portfolio");
        report->reset(new StorableScenarioReport_("", RevaluePortfolio(portfolio->val_, Inputs<ScenarioShift_>(shifts, "scenario shift"))));
    }

    void ScenarioReport_Get(const Handle_<StorableScenarioReport_>& report, const String_& table, Matrix_<Cell_>* values) {
        REQUIRE(report, "Expected a scenario report");
        const auto& result = report->val_;
        if (table == "Steps")
            *values = Steps(result.steps_);
        else if (table == "Trades")
            *values = Trades(result.trades_);
        else if (table == "Totals")
            *values = Totals(result.changesByCurrency_);
        else if (table == "Settings") {
            *values = Table(1, {"FirstOrder", "Recalibrated", "Retrained"});
            (*values)(1, 0) = result.firstOrder_;
            (*values)(1, 1) = result.recalibrated_;
            (*values)(1, 2) = result.retrained_;
        } else
            THROW("Expected Steps, Trades, Totals or Settings");
    }

    void GsrTermProjection_New(const String_& family,
                               const String_& tenor,
                               const Handle_<StorableDiscountCurve_>& curve,
                               const String_& baseFamily,
                               const String_& baseTenor,
                               Handle_<StorableGsrTermProjection_>* projection) {
        REQUIRE(curve && curve->val_, "Expected a term projection curve");
        projection->reset(new StorableGsrTermProjection_("", {family, tenor, curve->val_, baseFamily, baseTenor}));
    }

    void SnapshotGSRTermCurves(const String_& name,
                               const String_& collateralType,
                               const String_& agreement,
                               const Handle_<StorableDiscountCurve_>& discount,
                               const Handles_& projections,
                               const Vector_<Date_>& nodes,
                               Handle_<GSRCurveData_>* snapshot) {
        REQUIRE(discount, "Expected a discount curve");
        const auto inputs = Inputs<GsrTermProjection_>(projections, "term projection");
        *snapshot = SnapshotGSRTermCurves(name, collateralType, agreement, discount->val_, inputs, nodes);
    }
} // namespace Dal
