#pragma once

#include <cmath>
#include <set>

#include <dal-public/src/portfolioscenarios.hpp>
#include <dal/model/blackscholes.hpp>

namespace Dal::ScenarioDetail {
    inline const BSModelData_& BlackScholes(const ScenarioOption_& option) {
        const auto* model = dynamic_cast<const BSModelData_*>(option.model_.get());
        REQUIRE(model, "Spot scenarios require a Black-Scholes model for " + option.id_);
        return *model;
    }

    inline ScenarioOption_& Option(ScenarioPortfolio_* state, const String_& id) {
        for (auto& option : state->options_)
            if (option.id_ == id)
                return option;
        THROW("Unknown scenario equity option " + id);
    }

    inline ScenarioStep_ ApplySpot(const SpotShift_& shift, ScenarioPortfolio_* state) {
        auto& option = Option(state, shift.optionId_);
        const auto& model = BlackScholes(option);
        const double before = model.spot_;
        const double after = before * shift.multiplier_ + shift.amount_;
        REQUIRE(std::isfinite(after) && after > 0.0, "Invalid shifted spot for " + option.id_);
        option.model_.reset(new BSModelData_(model.Name(), after, model.vol_, model.rate_, model.div_));
        return {shift, before, after};
    }

    template <class Price_, class Report_> void AddTrade(const String_& id, const Ccy_& currency, const Price_& price, Report_* report) {
        ScenarioTradeResult_ row{id, currency, {}, {}, {}, {}};
        try {
            price(&row);
            REQUIRE(std::isfinite(*row.change_) && std::isfinite(*row.value_), "Nonfinite scenario result");
            auto& total = report->changesByCurrency_[currency.String()];
            const double next = total + *row.change_;
            REQUIRE(std::isfinite(next), String_("Nonfinite scenario total for ") + currency.String());
            total = next;
        } catch (const Exception_& error) {
            row.value_.reset();
            row.change_.reset();
            row.error_ = error.what();
        }
        report->trades_.push_back(std::move(row));
    }

    inline std::set<String_> ValidatePortfolio(const ScenarioPortfolio_& portfolio) {
        REQUIRE(portfolio.market_.valuationTime_.IsValid(), "Invalid scenario valuation time");
        std::set<String_> ids;
        for (const auto& trade : portfolio.swaps_)
            REQUIRE(!trade.instrumentId_.empty() && ids.insert(trade.instrumentId_).second, "Empty or duplicate scenario trade ID");
        for (const auto& option : portfolio.options_) {
            REQUIRE(!option.id_.empty() && ids.insert(option.id_).second, "Empty or duplicate scenario option ID");
            REQUIRE(option.currency_.String(), "Expected a scenario option currency");
        }
        return ids;
    }

    template <class Report_> void RemoveIncompleteTotals(Report_* report) {
        for (const auto& row : report->trades_)
            if (!row.change_)
                report->changesByCurrency_.erase(row.currency_.String());
    }
} // namespace Dal::ScenarioDetail
