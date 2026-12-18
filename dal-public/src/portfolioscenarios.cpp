#include <cmath>
#include <set>

#include <dal-public/src/portfolioscenarios.hpp>
#include <dal-public/src/scenariodetail.hpp>
#include <dal/curve/yclogdf.hpp>

namespace Dal {
    namespace {
        using ScenarioDetail::AddTrade;
        using ScenarioDetail::BlackScholes;

        const DiscountLogDF_& Curve(const RatePricingMarket_& market, const String_& key) {
            const auto found = market.curveComponents_.find(key);
            REQUIRE(found != market.curveComponents_.end(), "Unknown scenario curve " + key);
            const auto* curve = dynamic_cast<const DiscountLogDF_*>(found->second.get());
            REQUIRE(curve && !curve->Base(), "Node scenarios require a standalone log discount curve for " + key);
            return *curve;
        }

        ScenarioStep_ Apply(const SpotShift_& shift, ScenarioPortfolio_* state) { return ScenarioDetail::ApplySpot(shift, state); }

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

        ScenarioReport_ Evaluate(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts, bool firstOrder) {
            ScenarioDetail::ValidatePortfolio(portfolio);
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
            ScenarioDetail::RemoveIncompleteTotals(&report);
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
