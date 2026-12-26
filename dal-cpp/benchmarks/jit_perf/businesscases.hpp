#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

#include <dal/model/gsrmultidata.hpp>
#include <dal/script/calibrationmc.hpp>
#include <dal/script/portfoliobatch.hpp>
#include <dal/script/simulation.hpp>

#include "jitcases.hpp"

namespace Dal::BusinessCases {
    inline constexpr std::array<std::string_view, 6> NAMES{"forward_call",   "lsmc_hard",          "amc",
                                                           "calibration_mc", "portfolio_weighted", "portfolio_jacobian"};
    inline bool Contains(std::string_view name) { return std::find(NAMES.begin(), NAMES.end(), name) != NAMES.end(); }

    using Runner_ = std::function<Script::SimResults_()>;

    inline Runner_ Forward(const String_& engine, size_t paths, bool exercise) {
        const auto name = exercise ? "bermput" : "call";
        auto settings = JitCases::Settings(engine, name);
        settings.enableAad_ = false;
        const Handle_<Script::ScriptProductData_> product(new Script::ScriptProductData_(JitCases::Product(name)));
        return [=, model = JitCases::Model(name)] { return Script::MCSimulation<double>(*product, model, paths, JitCases::Valuation(), settings); };
    }

    inline Runner_ Amc(const String_& engine, size_t paths) {
        const Date_ today(2026, 10, 1), first(2027, 10, 1), second(2028, 4, 1), end(2028, 10, 1);
        const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, end}, {0., -0.06}, {}, {}));
        const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.02}, {today}, {1.}));
        const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, vol));
        const String_ coupon("Swap PAYS 0.5 * FIX(IR[USD,LIBOR_6M_LCH,2028-04-01]) ON 2028-10-01");
        const Handle_<Script::ScriptProductData_> product(
            new Script::ScriptProductData_("amc",
                                           {Cell_("K"), Cell_("STREAM Swap"), Cell_(first), Cell_(first), Cell_(second), Cell_(second), Cell_(end),
                                            Cell_("STREAM Tail"), Cell_(second), Cell_(second), Cell_(end)},
                                           {"0.03", "USD", "EXERCISE INTO Swap", "Swap PAYS 0.5 * FIX(IR[USD,LIBOR_6M_LCH,2027-10-01]) ON 2028-04-01",
                                            "Swap PAYS -0.5 * K", coupon, "Swap PAYS -0.5 * K", "USD", "EXERCISE INTO Tail",
                                            "Tail PAYS 0.5 * FIX(IR[USD,LIBOR_6M_LCH,2028-04-01]) ON 2028-10-01", "Tail PAYS -0.5 * K"}));
        Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = today;
        auto settings = JitCases::Settings(engine);
        settings.smooth_ = 1e-3;
        return [=] { return Script::MCSimulation<AAD::Number_>(*product, model, paths, valuation, settings); };
    }

    inline Handle_<CalibrationInstrument_> BondOption() {
        const auto price = CalibrationValueUnit_::Parse("Price:USD");
        ScriptInstrumentDefinitionSpec_ spec;
        spec.header_.payCurrency_ = spec.header_.resultCurrency_ = spec.header_.collateralCurrency_ = Ccy_("USD");
        spec.header_.discountRoute_ = "USD.OIS";
        spec.source_.rows_ = {{ScriptSourceRowKind_::Value_::Definition, "N", "100"},
                              {ScriptSourceRowKind_::Value_::Definition, "K", "0.97"},
                              {ScriptSourceRowKind_::Value_::Event, "2027-10-21", "pay PAYS N*MAX(FIX(IR[USD,DF,2028-10-21])-K,0)"}};
        spec.parameters_ = {{"N", ScriptParameterType_::Value_::Real, price, ScriptParameterRole_::Value_::Notional, true, 0., {}, false, true},
                            {"K",
                             ScriptParameterType_::Value_::Real,
                             CalibrationValueUnit_::Parse("BondPrice"),
                             ScriptParameterRole_::Value_::Strike,
                             true,
                             0.,
                             {},
                             false,
                             true}};
        spec.measures_ = {{"Price", CalibrationMeasureKind_::Value_::Price, "PAY", {}, price}};
        return NewScriptCalibrationInstrument({"bond_option", NewScriptInstrumentDefinition(spec)});
    }

    inline Runner_ Calibration(size_t paths) {
        REQUIRE(paths >= 8 && paths % 8 == 0, "CalibrationMC requires eight equal batches");
        const Date_ date(2026, 10, 21);
        CalibrationPreparationContext_ context;
        context.currency_ = Ccy_("USD");
        context.discountRoute_ = "USD.OIS";
        context.valuation_.evaluationDate_ = date;
        context.valuation_.fixings_.reset(new MarketFixingSnapshot_());
        context.curve_.reset(new GSRCurveData_("curve", date, "USD", {date, Date_(2027, 10, 21), Date_(2028, 10, 21)}, {0., -0.04, -0.08}, {}, {}));
        const Handle_<MultiFactorGSRVolData_> vol(
            new MultiFactorGSRVolData_("vol", {"level"}, {date}, Matrix_<>(1, 1, 0.02), {date}, Matrix_<>(1, 1, 1.), Matrix_<>(1, 1, 1.)));
        context.model_.reset(new MultiFactorGSRModelData_("model", context.curve_, vol));
        CalibrationMcSettings_ settings;
        settings.allowMonteCarloCalibration_ = settings.aad_ = settings.compiled_ = true;
        settings.fitBatches_ = settings.validationBatches_ = 8;
        settings.fitPathsPerBatch_ = static_cast<int>(paths / 8);
        settings.validationPathsPerBatch_ = 2 * settings.fitPathsPerBatch_;
        settings.maxPathsPerView_ = 3 * paths;
        settings.parameterLabels_ = {"g:level:2026-10-21", "logdf:OIS:2027-10-21"};
        const auto instrument = BondOption();
        return [=, plan = std::optional<PreparedCalibrationMc_>()]() mutable {
            if (!plan)
                plan = PrepareCalibrationMc(instrument, "Price", context, settings);
            const auto value = plan->Evaluate(instrument, context, false);
            Script::SimResults_ result(value.parameterLabels_);
            result.aggregated_ = value.mean_ * paths;
            result.risks_ = value.gradient_;
            result.aad_ = value.aad_;
            return result;
        };
    }

    inline Runner_ Portfolio(const String_& engine, size_t paths, bool jacobian) {
        const auto model = JitCases::Model("call");
        Vector_<Script::PortfolioTrade_> trades;
        for (const auto* name : {"call", "digital"}) {
            const auto product = JitCases::Product(name);
            trades.push_back(
                {name, Handle_<Script::ScriptProductData_>(new Script::ScriptProductData_(name, product.Dates(), product.EventTexts())), model});
        }
        const Handle_<Script::ScriptPortfolioData_> data(new Script::ScriptPortfolioData_("portfolio", trades));
        const auto portfolio = std::make_shared<Script::Detail::PreparedPortfolio_>(
            Script::Detail::PrepareScriptPortfolio(data, static_cast<int>(paths), JitCases::Valuation(), JitCases::Settings(engine)));
        Vector_<Script::Detail::PortfolioBatchOutput_> outputs;
        for (size_t i = 0; i < trades.size(); ++i) {
            const auto& trade = portfolio->Trades()[i];
            auto coord = Script::ScriptRiskOutputAxis(trade.Product())[trade.PayOffIdx()];
            coord.id_ = "trade:" + String_(std::to_string(i)) + ":" + coord.id_;
            outputs.push_back({i, std::move(coord), i ? -0.5 : 1.});
        }
        return [=] {
            const Script::PathBatch_ batch{0, paths};
            Script::SimResults_ result({});
            const auto append = [&](double value) {
                result.names_.push_back(String_(std::to_string(result.risks_.size())));
                result.risks_.push_back(value / paths);
            };
            if (jacobian) {
                const auto value = Script::Detail::EvaluatePortfolioJacobianBatch(*portfolio, 0, batch, outputs, outputs.size());
                result.aggregated_ = value.componentSums_[0];
                result.aad_ = value.aad_;
                const auto rows = [&](const Matrix_<>& matrix) {
                    for (int i = 0; i < matrix.Rows(); ++i)
                        for (int j = 0; j < matrix.Cols(); ++j)
                            append(matrix(i, j));
                };
                for (double component : value.componentSums_)
                    append(component);
                rows(value.modelGradientSums_);
                for (const auto& matrix : value.constantGradientSums_)
                    rows(matrix);
            } else {
                const auto value = Script::Detail::EvaluatePortfolioWeightedBatch(*portfolio, 0, batch, outputs);
                result.aggregated_ = value.weightedSum_;
                result.aad_ = value.aad_;
                for (double component : value.componentSums_)
                    append(component);
                for (double gradient : value.modelGradientSums_)
                    append(gradient);
                for (const auto& row : value.constantGradientSums_)
                    for (double gradient : row)
                        append(gradient);
            }
            return result;
        };
    }

    inline Runner_ Make(std::string_view name, const String_& engine, size_t paths) {
        if (name == "forward_call" || name == "lsmc_hard")
            return Forward(engine, paths, name == "lsmc_hard");
        if (name == "amc")
            return Amc(engine, paths);
        if (name == "calibration_mc")
            return Calibration(paths);
        return Portfolio(engine, paths, name == "portfolio_jacobian");
    }
} // namespace Dal::BusinessCases
