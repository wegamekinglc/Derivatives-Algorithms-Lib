#include <algorithm>
#include <cmath>
#include <set>
#include <typeinfo>

#include <dal-public/src/marketivlocalvol.hpp>
#include <dal-public/src/quotescenarios.hpp>
#include <dal-public/src/scenariodetail.hpp>
#include <dal-public/src/value.hpp>
#include <dal/curve/ycinstrument.hpp>

namespace Dal {
    namespace {
        using ScenarioDetail::AddTrade;
        using ScenarioDetail::BlackScholes;

        void ValidateCurve(const ScenarioCurve_& curve, const RatePricingMarket_& market) {
            REQUIRE(curve.spec_.today_ == market.valuationTime_.Date(), "Curve calibration date must match portfolio valuation");
            REQUIRE(!market.curveComponents_.count(curve.componentKey_), "A calibrated curve cannot also be supplied as a fixed component");
            REQUIRE(curve.quoteIds_.size() == curve.spec_.instruments_.size(), "Expected one ID per rate instrument");
            std::set<String_> ids;
            for (size_t i = 0; i < curve.quoteIds_.size(); ++i) {
                REQUIRE(curve.spec_.instruments_[i], "Missing rate instrument");
                REQUIRE(!curve.quoteIds_[i].empty() && ids.insert(curve.quoteIds_[i]).second, "Empty or duplicate rate quote ID");
            }
        }

        void ValidateSurface(const ScenarioSurface_& surface, const Date_& today) {
            REQUIRE(surface.fit_.market_.EvaluationDate() == today, "Surface evaluation date must match portfolio valuation");
            REQUIRE(Ccy_(surface.settings_.currency_).String(), "Expected a surface currency");
            std::set<String_> ids;
            for (const auto& quote : surface.fit_.quotes_) {
                REQUIRE(!quote.id_.empty() && ids.insert(quote.id_).second, "Empty or duplicate surface quote ID");
                REQUIRE(quote.bid_.has_value() == quote.ask_.has_value(), "Supply bid and ask together");
            }
        }

        void Validate(const QuoteScenarioPortfolio_& book) {
            REQUIRE(book.paths_ > 0, "Expected a positive scenario path count");
            auto trades = ScenarioDetail::ValidatePortfolio(book.positions_);
            std::set<String_> curves, surfaces;
            for (const auto& curve : book.curves_) {
                REQUIRE(!curve.componentKey_.empty() && curves.insert(curve.componentKey_).second, "Empty or duplicate rate curve key");
                ValidateCurve(curve, book.positions_.market_);
            }
            for (const auto& surface : book.surfaces_) {
                REQUIRE(!surface.id_.empty() && surfaces.insert(surface.id_).second, "Empty or duplicate surface ID");
                ValidateSurface(surface, book.positions_.market_.valuationTime_.Date());
            }
            for (const auto& script : book.scripts_) {
                REQUIRE(!script.id_.empty() && trades.insert(script.id_).second, "Empty or duplicate scenario trade ID");
                REQUIRE(script.product_ && surfaces.count(script.surfaceId_), "Expected a script product and known surface for " + script.id_);
            }
        }

        double Shifted(double value, double amount) {
            const double next = value + amount;
            REQUIRE(std::isfinite(next) && (amount == 0.0 || next != value), "Unrepresentable quote change");
            return next;
        }

        template <class T_> Handle_<YCInstrument_> RequoteSwap(const T_& instrument, double rate) {
            const auto [start, end] = instrument.TimeSpan();
            return Handle_<YCInstrument_>(new T_(instrument.TradeDate(), start, end, rate, instrument.FixedLegConvention(),
                                               instrument.FloatConvention(), instrument.FloatLegConvention()));
        }

        Handle_<YCInstrument_> Requote(const YCInstrument_& instrument, double rate) {
            const auto [start, end] = instrument.TimeSpan();
            if (typeid(instrument) == typeid(Deposit_))
                return Handle_<YCInstrument_>(new Deposit_(instrument.TradeDate(), start, end, rate,
                                                        static_cast<const Deposit_&>(instrument).FloatConvention()));
            if (typeid(instrument) == typeid(FRA_)) {
                const auto& convention = static_cast<const FRA_&>(instrument).FloatConvention();
                return Handle_<YCInstrument_>(new FRA_(instrument.TradeDate(), start, end, rate, convention));
            }
            if (typeid(instrument) == typeid(OISSwap_))
                return RequoteSwap(static_cast<const OISSwap_&>(instrument), rate);
            if (typeid(instrument) == typeid(Swap_))
                return RequoteSwap(static_cast<const Swap_&>(instrument), rate);
            THROW("Rate shocks require a deposit, FRA, IRS or OIS quote");
        }

        QuoteScenarioStep_ Apply(const RateQuoteShift_& shift, QuoteScenarioPortfolio_* book) {
            for (auto& curve : book->curves_) {
                if (curve.componentKey_ != shift.componentKey_)
                    continue;
                const auto id = std::find(curve.quoteIds_.begin(), curve.quoteIds_.end(), shift.quoteId_);
                REQUIRE(id != curve.quoteIds_.end(), "Unknown rate quote " + shift.quoteId_);
                auto& instrument = curve.spec_.instruments_[id - curve.quoteIds_.begin()];
                const double before = instrument->MarketRate();
                instrument = Requote(*instrument, Shifted(before, shift.amount_));
                return {shift, "DECIMAL_RATE", before, instrument->MarketRate()};
            }
            THROW("Unknown calibration curve " + shift.componentKey_);
        }

        QuoteScenarioStep_ Apply(const SurfaceQuoteShift_& shift, QuoteScenarioPortfolio_* book) {
            for (auto& surface : book->surfaces_) {
                if (surface.id_ != shift.surfaceId_)
                    continue;
                for (auto& quote : surface.fit_.quotes_) {
                    if (quote.id_ != shift.quoteId_)
                        continue;
                    const double before = quote.mid_;
                    quote.mid_ = Shifted(before, shift.amount_);
                    if (quote.bid_) {
                        quote.bid_ = Shifted(*quote.bid_, shift.amount_);
                        quote.ask_ = Shifted(*quote.ask_, shift.amount_);
                    }
                    return {shift, quote.quoteType_.String(), before, quote.mid_};
                }
                THROW("Unknown surface quote " + shift.quoteId_);
            }
            THROW("Unknown surface " + shift.surfaceId_);
        }

        QuoteScenarioStep_ Apply(const SpotShift_& shift, QuoteScenarioPortfolio_* book) {
            const auto step = ScenarioDetail::ApplySpot(shift, &book->positions_);
            return {shift, "SPOT", step.before_, step.after_};
        }

        QuoteScenarioStep_ Apply(const VolatilityShift_& shift, QuoteScenarioPortfolio_* book) {
            auto& option = ScenarioDetail::Option(&book->positions_, shift.optionId_);
            const auto& model = BlackScholes(option);
            const double before = model.vol_;
            const double after = Shifted(before, shift.amount_);
            REQUIRE(after >= 0.0, "Invalid shifted volatility for " + option.id_);
            option.model_.reset(new BSModelData_(model.Name(), model.spot_, after, model.rate_, model.div_));
            return {shift, "DECIMAL_IV", before, after};
        }

        bool Changed(const ScenarioCurve_& base, const ScenarioCurve_& shifted) {
            for (size_t i = 0; i < base.quoteIds_.size(); ++i)
                if (base.spec_.instruments_[i]->MarketRate() != shifted.spec_.instruments_[i]->MarketRate())
                    return true;
            return false;
        }

        bool Changed(const ScenarioSurface_& base, const ScenarioSurface_& shifted) {
            for (size_t i = 0; i < base.fit_.quotes_.size(); ++i) {
                const auto& a = base.fit_.quotes_[i];
                const auto& b = shifted.fit_.quotes_[i];
                if (a.mid_ != b.mid_ || a.bid_ != b.bid_ || a.ask_ != b.ask_)
                    return true;
            }
            return false;
        }

        void PriceRates(const QuoteScenarioPortfolio_& shifted, QuoteScenarioReport_* report) {
            const auto& book = report->base_;
            auto base = book.positions_.market_;
            auto market = base;
            for (size_t i = 0; i < book.curves_.size(); ++i) {
                const auto& curve = book.curves_[i];
                const auto& key = curve.componentKey_;
                base.curveComponents_[key] = CalibrateSingleCurve(curve.spec_).curve_;
                if (Changed(curve, shifted.curves_[i])) {
                    market.curveComponents_[key] = CalibrateSingleCurve(shifted.curves_[i].spec_).curve_;
                    report->refittedCurves_.push_back(key);
                } else
                    market.curveComponents_[key] = base.curveComponents_.at(key);
            }
            for (const auto& trade : book.positions_.swaps_) {
                AddTrade(trade.instrumentId_, trade.currencyOrPair_, [&](auto* row) {
                    REQUIRE(std::holds_alternative<IrsTradeTerms_>(trade.terms_), "Portfolio scenarios require IRS terms");
                    const auto before = PriceRateTrade(trade, base);
                    REQUIRE(before.succeeded_, before.error_);
                    row->base_ = before.pv_;
                    const auto after = report->refittedCurves_.empty() ? before : PriceRateTrade(trade, market);
                    REQUIRE(after.succeeded_, after.error_);
                    row->value_ = after.pv_;
                    row->change_ = after.pv_ - before.pv_;
                }, report);
            }
        }

        bool Changed(const ScenarioOption_& base, const ScenarioOption_& shifted) {
            if (base.model_ == shifted.model_)
                return false;
            const auto& a = BlackScholes(base);
            const auto& b = BlackScholes(shifted);
            return a.spot_ != b.spot_ || a.vol_ != b.vol_;
        }

        void PriceOptions(const QuoteScenarioPortfolio_& shifted, QuoteScenarioReport_* report) {
            const auto& book = report->base_;
            for (size_t i = 0; i < book.positions_.options_.size(); ++i) {
                const auto& option = book.positions_.options_[i];
                const auto& after = shifted.positions_.options_[i];
                AddTrade(option.id_, option.currency_, [&](auto* row) {
                    PricingRequest_ request;
                    request.evaluationDate_ = book.positions_.market_.valuationTime_.Date();
                    request.contract_ = option.contract_;
                    request.model_ = option.model_;
                    request.paths_ = book.paths_;
                    request.method_ = option.contract_.exerciseDates_.size() > 1 ? "MonteCarlo" : "Analytic";
                    row->base_ = ValueByPricingMethod(request).price_;
                    row->value_ = row->base_;
                    if (Changed(option, after)) {
                        request.model_ = after.model_;
                        const auto value = ValueByPricingMethod(request);
                        row->value_ = value.price_;
                        if (value.engine_ == "LSMC")
                            report->retrainedTrades_.push_back(option.id_);
                    }
                    row->change_ = *row->value_ - *row->base_;
                }, report);
            }
        }

        Handle_<ModelData_> Fit(const ScenarioSurface_& surface) {
            const auto grid = CalibrateMarketIvDupire(FitMarketIvSurface(surface.fit_).Snapshot(), surface.grid_);
            return Handle_<ModelData_>(NewMarketIvLocalVolModelData(surface.id_, grid, surface.settings_));
        }

        struct SurfaceModels_ {
            Ccy_ currency_;
            Handle_<ModelData_> base_, shifted_;
        };

        void PriceSurfaces(const QuoteScenarioPortfolio_& shifted, QuoteScenarioReport_* report) {
            const auto& book = report->base_;
            std::map<String_, SurfaceModels_> models;
            for (size_t i = 0; i < book.surfaces_.size(); ++i) {
                const auto& surface = book.surfaces_[i];
                auto& pair = models[surface.id_];
                pair.currency_ = Ccy_(surface.settings_.currency_);
                pair.base_ = Fit(surface);
                if (Changed(surface, shifted.surfaces_[i])) {
                    pair.shifted_ = Fit(shifted.surfaces_[i]);
                    report->refittedSurfaces_.push_back(surface.id_);
                } else
                    pair.shifted_ = pair.base_;
            }
            ScriptValuationSettings_ valuation;
            valuation.evaluationDate_ = book.positions_.market_.valuationTime_.Date();
            valuation.fixings_ = book.positions_.market_.fixings_;
            for (const auto& trade : book.scripts_) {
                const auto& pair = models.at(trade.surfaceId_);
                AddTrade(trade.id_, pair.currency_, [&](auto* row) {
                    row->base_ = ValueByMonteCarlo(trade.product_, pair.base_, book.paths_, valuation).at("PV");
                    row->value_ = pair.base_ == pair.shifted_ ? *row->base_
                                                             : ValueByMonteCarlo(trade.product_, pair.shifted_, book.paths_, valuation).at("PV");
                    row->change_ = *row->value_ - *row->base_;
                }, report);
            }
        }
    } // namespace

    QuoteScenarioReport_ RevaluePortfolioWithRefit(const QuoteScenarioPortfolio_& portfolio, const Vector_<QuoteShift_>& shifts) {
        Validate(portfolio);
        QuoteScenarioReport_ report;
        report.base_ = portfolio;
        auto& fixings = report.base_.positions_.market_.fixings_;
        if (!fixings)
            fixings.reset(new MarketFixingSnapshot_());
        auto shifted = report.base_;
        for (const auto& shift : shifts)
            report.steps_.push_back(std::visit([&](const auto& move) { return Apply(move, &shifted); }, shift));
        PriceRates(shifted, &report);
        PriceOptions(shifted, &report);
        PriceSurfaces(shifted, &report);
        ScenarioDetail::RemoveIncompleteTotals(&report);
        report.recalibrated_ = !report.refittedCurves_.empty() || !report.refittedSurfaces_.empty();
        report.retrained_ = !report.retrainedTrades_.empty();
        return report;
    }
} // namespace Dal
