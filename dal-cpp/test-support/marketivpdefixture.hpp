#pragma once

#include <cmath>

#include <dal/model/surface/marketivsurface.hpp>

namespace Dal::MarketIvPdeFixture {
    inline MarketIvDupireResult_ Grid(Date_ today, Date_ maturity, bool smile) {
        const auto expiries = smile ? Vector_<Date_>{today.AddDays((maturity - today) / 2), maturity} : Vector_<Date_>{maturity};
        MarketIvFitRequest_ request{NewFlatMarketIvMarket(today, 100., 0.05, 0.01, expiries), {}, {}};
        for (const auto& term : request.market_.Terms()) {
            const double time = (term.expiry_ - today) / 365., theta = 0.04 * time;
            for (const double k : {-0.36, -0.24, -0.12, 0., 0.12, 0.24, 0.36}) {
                const double rho = -0.4, phi = smile ? 0.35 / std::sqrt(theta * (1.0 + theta)) : 0.0;
                const double w = 0.5 * theta * (1.0 + rho * phi * k + std::sqrt(std::pow(phi * k + rho, 2) + 1.0 - rho * rho));
                MarketIvQuote_ quote;
                quote.id_ = String_(std::to_string(request.quotes_.size()));
                quote.expiry_ = term.expiry_;
                quote.strike_ = term.forward_ * std::exp(k);
                quote.optionType_ = OptionType_("CALL");
                quote.quoteType_ = MarketIvQuoteType_("DECIMAL_IV");
                quote.mid_ = std::sqrt(w / time);
                request.quotes_.push_back(quote);
            }
        }
        const auto fit = FitMarketIvSurface(request);
        REQUIRE(fit.IsSuccess(), fit.Failure());
        const double horizon = (maturity - today) / 365.;
        const double halfDate = ((maturity - today) / 2) / 365.0;
        const auto times = smile ? Vector_<>{0.23 * horizon, 0.47 * horizon, halfDate, 0.76 * horizon, horizon} : Vector_<>{horizon};
        return CalibrateMarketIvDupire(fit.Snapshot(), {{60., 80., 100., 120., 150.}, times, {}});
    }
} // namespace Dal::MarketIvPdeFixture
