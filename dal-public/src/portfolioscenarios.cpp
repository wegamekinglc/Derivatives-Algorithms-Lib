#include <cmath>
#include <set>

#include <dal-public/src/portfolioscenarios.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/model/blackscholes.hpp>

namespace Dal {
    namespace {
        const BSModelData_& BlackScholes(const ScenarioOption_& option) {
            const auto* model = dynamic_cast<const BSModelData_*>(option.model_.get());
            REQUIRE(model, "Spot scenarios require a Black-Scholes model for " + option.id_);
            return *model;
        }

        const DiscountLogDF_& Curve(const RatePricingMarket_& market, const String_& key) {
            const auto found = market.curveComponents_.find(key);
            REQUIRE(found != market.curveComponents_.end(), "Unknown scenario curve " + key);
            const auto* curve = dynamic_cast<const DiscountLogDF_*>(found->second.get());
            REQUIRE(curve && !curve->Base(), "Node scenarios require a standalone log discount curve for " + key);
            return *curve;
        }

        ScenarioStep_ Apply(const SpotShift_& shift, ScenarioPortfolio_* state) {
            for (auto& option : state->options_) {
                if (option.id_ != shift.optionId_)
                    continue;
                const auto& model = BlackScholes(option);
                const double before = model.spot_;
                const double after = before * shift.multiplier_ + shift.amount_;
                REQUIRE(std::isfinite(after) && after > 0.0, "Invalid shifted spot for " + option.id_);
                option.model_ = Handle_<ModelData_>(new BSModelData_(model.Name(), after, model.vol_, model.rate_, model.div_));
                return {shift, before, after};
            }
            THROW("Unknown scenario equity option " + shift.optionId_);
        }

        ScenarioStep_ Apply(const LogDiscountShift_& shift, ScenarioPortfolio_* state) {
            const auto& curve = Curve(state->market_, shift.componentKey_);
            const auto& dates = curve.NodeDates();
            const auto node = std::find(dates.begin() + 1, dates.end(), shift.nodeDate_);
            REQUIRE(node != dates.end(), "Expected a non-anchor curve node for " + shift.componentKey_);
            auto values = curve.NodeLogDF();
            auto& value = values[node - dates.begin()];
            const double before = value;
            value += shift.amount_;
            REQUIRE(std::isfinite(value), "Nonfinite log discount for " + shift.componentKey_);
            auto shifted = NewDiscountLogDF(curve.Name(), curve.ccy_.String(), dates, values, curve.DayCount(), curve.Scheme());
            state->market_.curveComponents_[shift.componentKey_] = Handle_<DiscountCurve_>(std::move(shifted));
            return {shift, before, value};
        }

        using CurveMoves_ = std::map<String_, Vector_<>>;

        CurveMoves_ CurveMoves(const ScenarioReport_& report, const RatePricingMarket_& market) {
            std::set<String_> curves;
            for (const auto& step : report.steps_)
                if (const auto* shift = std::get_if<LogDiscountShift_>(&step.shift_))
                    curves.insert(shift->componentKey_);
            CurveMoves_ moves;
            for (const auto& key : curves) {
                const auto before = Curve(report.base_.market_, key).NodeLogDF();
                const auto after = Curve(market, key).NodeLogDF();
                auto& move = moves[key];
                for (size_t i = 1; i < before.size(); ++i)
                    move.push_back(after[i] - before[i]);
            }
            return moves;
        }

        double LinearChange(const RateTradeDefinition_& trade,
                            const RatePricingTradeResult_& base,
                            const RatePricingMarket_& market,
                            const CurveMoves_& moves) {
            double change = 0.0;
            for (const auto& key : base.dependencyComponentKeys_) {
                const auto move = moves.find(key);
                if (move == moves.end())
                    continue;
                const auto risk = RateTradeNodeSensitivities(trade, market, key);
                REQUIRE(risk.eligible_, risk.reason_);
                REQUIRE(move->second.size() == risk.gradient_.size(), "Log discount risk axis mismatch");
                for (size_t i = 0; i < risk.gradient_.size(); ++i)
                    change += risk.gradient_[i] * move->second[i];
            }
            return change;
        }

        void PriceSwap(const RateTradeDefinition_& trade,
                       const ScenarioReport_& report,
                       const RatePricingMarket_& market,
                       const CurveMoves_& moves,
                       ScenarioTradeResult_* row) {
            REQUIRE(std::holds_alternative<IrsTradeTerms_>(trade.terms_), "Portfolio scenarios require IRS terms");
            const auto base = PriceRateTrade(trade, report.base_.market_);
            REQUIRE(base.succeeded_, base.error_);
            row->base_ = base.pv_;
            if (report.firstOrder_) {
                row->change_ = LinearChange(trade, base, report.base_.market_, moves);
                row->value_ = base.pv_ + *row->change_;
            } else {
                const auto shifted = PriceRateTrade(trade, market);
                REQUIRE(shifted.succeeded_, shifted.error_);
                row->value_ = shifted.pv_;
                row->change_ = shifted.pv_ - base.pv_;
            }
        }

        void PriceOption(const ScenarioOption_& option, const ScenarioOption_& shifted, const ScenarioReport_& report, ScenarioTradeResult_* row) {
            PricingRequest_ request;
            request.evaluationDate_ = report.base_.market_.valuationTime_.Date();
            request.contract_ = option.contract_;
            request.method_ = "Analytic";
            request.model_ = option.model_;
            request.riskOrder_ = report.firstOrder_ ? 1 : 0;
            const auto base = ValueByPricingMethod(request);
            row->base_ = base.price_;
            if (report.firstOrder_) {
                row->change_ = base.risks_.at("Delta") * (BlackScholes(shifted).spot_ - BlackScholes(option).spot_);
                row->value_ = base.price_ + *row->change_;
            } else {
                request.model_ = shifted.model_;
                row->value_ = ValueByPricingMethod(request).price_;
                row->change_ = *row->value_ - base.price_;
            }
        }

        template <class Price_>
        void AddTrade(const String_& id, const Ccy_& currency, const Price_& price, ScenarioReport_* report) {
            ScenarioTradeResult_ row{id, currency, {}, {}, {}, {}};
            try {
                price(&row);
                REQUIRE(std::isfinite(*row.change_) && std::isfinite(*row.value_), "Nonfinite scenario result");
                report->changesByCurrency_[currency.String()] += *row.change_;
            } catch (const Exception_& error) {
                row.value_.reset();
                row.change_.reset();
                row.error_ = error.what();
            }
            report->trades_.push_back(std::move(row));
        }

        void ValidatePortfolio(const ScenarioPortfolio_& portfolio) {
            REQUIRE(portfolio.market_.valuationTime_.IsValid(), "Invalid scenario valuation time");
            std::set<String_> ids;
            for (const auto& trade : portfolio.swaps_)
                REQUIRE(!trade.instrumentId_.empty() && ids.insert(trade.instrumentId_).second, "Empty or duplicate scenario trade ID");
            for (const auto& option : portfolio.options_) {
                REQUIRE(!option.id_.empty() && ids.insert(option.id_).second, "Empty or duplicate scenario option ID");
                REQUIRE(option.currency_.String(), "Expected a scenario option currency");
            }
        }

        ScenarioReport_ Evaluate(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts, bool firstOrder) {
            ValidatePortfolio(portfolio);
            ScenarioReport_ report;
            report.base_ = portfolio;
            report.firstOrder_ = firstOrder;
            auto state = portfolio;
            for (const auto& shift : shifts)
                report.steps_.push_back(std::visit([&](const auto& change) { return Apply(change, &state); }, shift));
            const auto moves = firstOrder ? CurveMoves(report, state.market_) : CurveMoves_();
            for (const auto& trade : portfolio.swaps_)
                AddTrade(trade.instrumentId_, trade.currencyOrPair_,
                         [&](auto* row) { PriceSwap(trade, report, state.market_, moves, row); }, &report);
            for (size_t i = 0; i < portfolio.options_.size(); ++i) {
                const auto& option = portfolio.options_[i];
                AddTrade(option.id_, option.currency_, [&](auto* row) { PriceOption(option, state.options_[i], report, row); }, &report);
            }
            for (const auto& row : report.trades_)
                if (!row.change_)
                    report.changesByCurrency_.erase(row.currency_.String());
            return report;
        }
    } // namespace

    ScenarioReport_ EstimatePortfolioChange(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts) {
        return Evaluate(portfolio, shifts, true);
    }

    ScenarioReport_ RevaluePortfolio(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts) {
        return Evaluate(portfolio, shifts, false);
    }
} // namespace Dal
