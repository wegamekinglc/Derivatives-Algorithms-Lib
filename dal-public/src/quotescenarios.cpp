#include <algorithm>
#include <cmath>
#include <set>
#include <typeinfo>

#include <dal-public/src/marketivlocalvol.hpp>
#include <dal-public/src/quotescenarios.hpp>
#include <dal-public/src/scenariodetail.hpp>
#include <dal-public/src/value.hpp>
#include <dal/concurrency/threadpool.hpp>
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

        struct CachedValue_ {
            bool ok_ = false;
            double value_ = 0.0;
            String_ error_;
        };

        struct CachedTradeOutcome_ {
            bool ok_ = false;
            double base_ = 0.0;
            double value_ = 0.0;
            String_ error_;
        };

        struct BaseQuoteCache_ {
            RatePricingMarket_ market_;
            Vector_<CachedValue_> swaps_;
            Vector_<CachedValue_> options_;
            std::map<String_, std::pair<Ccy_, Handle_<ModelData_>>> surfaces_;
            Vector_<CachedValue_> scripts_;
        };

        Vector_<CachedValue_> CacheBaseSwaps(const Vector_<RateTradeDefinition_>& swaps, const RatePricingMarket_& market) {
            Vector_<CachedValue_> result(swaps.size());
            for (size_t i = 0; i < swaps.size(); ++i) {
                const auto& trade = swaps[i];
                auto& entry = result[i];
                try {
                    REQUIRE(std::holds_alternative<IrsTradeTerms_>(trade.terms_), "Portfolio scenarios require IRS terms");
                    const auto before = PriceRateTrade(trade, market);
                    REQUIRE(before.succeeded_, before.error_);
                    entry.ok_ = true;
                    entry.value_ = before.pv_;
                } catch (const Exception_& error) {
                    entry.error_ = error.what();
                }
            }
            return result;
        }

        Vector_<CachedValue_> CacheBaseOptions(const QuoteScenarioPortfolio_& book, const Date_& evalDate) {
            Vector_<CachedValue_> result(book.positions_.options_.size());
            for (size_t i = 0; i < book.positions_.options_.size(); ++i) {
                const auto& option = book.positions_.options_[i];
                auto& entry = result[i];
                try {
                    PricingRequest_ request;
                    request.evaluationDate_ = evalDate;
                    request.contract_ = option.contract_;
                    request.model_ = option.model_;
                    request.paths_ = book.paths_;
                    request.method_ = option.contract_.exerciseDates_.size() > 1 ? "MonteCarlo" : "Analytic";
                    entry.value_ = ValueByPricingMethod(request).price_;
                    entry.ok_ = true;
                } catch (const Exception_& error) {
                    entry.error_ = error.what();
                }
            }
            return result;
        }

        Vector_<CachedValue_> CacheBaseScripts(const QuoteScenarioPortfolio_& book,
                                               const std::map<String_, std::pair<Ccy_, Handle_<ModelData_>>>& surfaces,
                                               const Date_& evalDate) {
            ScriptValuationSettings_ valuation;
            valuation.evaluationDate_ = evalDate;
            valuation.fixings_ = book.positions_.market_.fixings_;
            Vector_<CachedValue_> result(book.scripts_.size());
            for (size_t i = 0; i < book.scripts_.size(); ++i) {
                const auto& trade = book.scripts_[i];
                auto& entry = result[i];
                try {
                    entry.value_ = ValueByMonteCarlo(trade.product_, surfaces.at(trade.surfaceId_).second, book.paths_, valuation).at("PV");
                    entry.ok_ = true;
                } catch (const Exception_& error) {
                    entry.error_ = error.what();
                }
            }
            return result;
        }

        BaseQuoteCache_ BuildBaseQuoteCache(const QuoteScenarioPortfolio_& book) {
            BaseQuoteCache_ cache;
            cache.market_ = book.positions_.market_;
            for (const auto& curve : book.curves_)
                cache.market_.curveComponents_[curve.componentKey_] = CalibrateSingleCurve(curve.spec_).curve_;
            const Date_ evalDate = book.positions_.market_.valuationTime_.Date();
            cache.swaps_ = CacheBaseSwaps(book.positions_.swaps_, cache.market_);
            cache.options_ = CacheBaseOptions(book, evalDate);
            for (const auto& surface : book.surfaces_)
                cache.surfaces_[surface.id_] = {Ccy_(surface.settings_.currency_), Fit(surface)};
            cache.scripts_ = CacheBaseScripts(book, cache.surfaces_, evalDate);
            return cache;
        }

        void PrepareQuoteScenarios(const QuoteScenarioPortfolio_& baseBook,
                                   const Vector_<Vector_<QuoteShift_>>& scenarios,
                                   Vector_<QuoteScenarioReport_>* reports,
                                   Vector_<QuoteScenarioPortfolio_>* shiftedBooks) {
            const size_t n = scenarios.size();
            ThreadPool_::GetInstance()->ParallelFor(n, [&](size_t begin, size_t end) {
                for (size_t s = begin; s < end; ++s) {
                    (*reports)[s].base_ = baseBook;
                    (*shiftedBooks)[s] = baseBook;
                    for (const auto& shift : scenarios[s])
                        (*reports)[s].steps_.push_back(std::visit([&](const auto& move) { return Apply(move, &(*shiftedBooks)[s]); }, shift));
                }
            });
        }

        RatePricingMarket_ RefitScenarioCurves(const QuoteScenarioPortfolio_& baseBook,
                                               const QuoteScenarioPortfolio_& shifted,
                                               const RatePricingMarket_& baseMarket,
                                               QuoteScenarioReport_* report) {
            auto market = baseMarket;
            for (size_t i = 0; i < baseBook.curves_.size(); ++i) {
                const auto& curve = baseBook.curves_[i];
                if (Changed(curve, shifted.curves_[i])) {
                    market.curveComponents_[curve.componentKey_] = CalibrateSingleCurve(shifted.curves_[i].spec_).curve_;
                    report->refittedCurves_.push_back(curve.componentKey_);
                }
            }
            return market;
        }

        Vector_<CachedTradeOutcome_> EvaluateScenarioSwaps(const QuoteScenarioPortfolio_& baseBook,
                                                           const BaseQuoteCache_& baseCache,
                                                           const RatePricingMarket_& market,
                                                           bool anyCurveRefitted) {
            Vector_<CachedTradeOutcome_> swaps(baseBook.positions_.swaps_.size());
            for (size_t i = 0; i < baseBook.positions_.swaps_.size(); ++i) {
                const auto& baseSwap = baseCache.swaps_[i];
                auto& out = swaps[i];
                if (!baseSwap.ok_) {
                    out.error_ = baseSwap.error_;
                    continue;
                }
                out.base_ = baseSwap.value_;
                if (!anyCurveRefitted) {
                    out.ok_ = true;
                    out.value_ = baseSwap.value_;
                    continue;
                }
                try {
                    const auto after = PriceRateTrade(baseBook.positions_.swaps_[i], market);
                    REQUIRE(after.succeeded_, after.error_);
                    out.ok_ = true;
                    out.value_ = after.pv_;
                } catch (const Exception_& error) {
                    out.error_ = error.what();
                }
            }
            return swaps;
        }

        CachedTradeOutcome_ EvaluateSingleAnalyticOption(const ScenarioOption_& baseOption,
                                                         const ScenarioOption_& shiftedOption,
                                                         const CachedValue_& baseOpt,
                                                         const Date_& evalDate,
                                                         int paths) {
            CachedTradeOutcome_ out;
            if (!baseOpt.ok_) {
                out.error_ = baseOpt.error_;
                return out;
            }
            out.base_ = baseOpt.value_;
            if (!Changed(baseOption, shiftedOption)) {
                out.ok_ = true;
                out.value_ = baseOpt.value_;
                return out;
            }
            try {
                PricingRequest_ request;
                request.evaluationDate_ = evalDate;
                request.contract_ = baseOption.contract_;
                request.model_ = shiftedOption.model_;
                request.paths_ = paths;
                request.method_ = "Analytic";
                out.value_ = ValueByPricingMethod(request).price_;
                out.ok_ = true;
            } catch (const Exception_& error) {
                out.error_ = error.what();
            }
            return out;
        }

        void CollectScenarioAnalyticOptions(const QuoteScenarioPortfolio_& baseBook,
                                            const QuoteScenarioPortfolio_& shiftedBook,
                                            const BaseQuoteCache_& baseCache,
                                            size_t scenarioIndex,
                                            const Date_& evalDate,
                                            std::vector<ScenarioDetail::BlackScenarioItem_>* batch,
                                            std::vector<std::pair<size_t, size_t>>* coords,
                                            Vector_<CachedTradeOutcome_>* opts) {
            const size_t nOpts = baseBook.positions_.options_.size();
            opts->Resize(nOpts);
            for (size_t i = 0; i < nOpts; ++i) {
                const auto& option = baseBook.positions_.options_[i];
                if (option.contract_.exerciseDates_.size() > 1)
                    continue;
                const auto& baseOpt = baseCache.options_[i];
                const auto& shiftedOpt = shiftedBook.positions_.options_[i];
                ScenarioDetail::BlackScenarioItem_ item;
                if (baseOpt.ok_ && Changed(option, shiftedOpt) &&
                    ScenarioDetail::TryPrepareEuropeanBlack(option, shiftedOpt.model_, evalDate, &item)) {
                    batch->push_back(item);
                    coords->emplace_back(scenarioIndex, i);
                } else {
                    (*opts)[i] = EvaluateSingleAnalyticOption(option, shiftedOpt, baseOpt, evalDate, baseBook.paths_);
                }
            }
        }

        void EvaluateChunkAnalyticOptionsSimd(const QuoteScenarioPortfolio_& baseBook,
                                              const Vector_<QuoteScenarioPortfolio_>& shiftedBooks,
                                              const BaseQuoteCache_& baseCache,
                                              size_t begin,
                                              size_t end,
                                              const Date_& evalDate,
                                              Vector_<Vector_<CachedTradeOutcome_>>* analyticOptionOutcomes) {
            const size_t nOpts = baseBook.positions_.options_.size();
            std::vector<ScenarioDetail::BlackScenarioItem_> batch;
            std::vector<std::pair<size_t, size_t>> coords;
            batch.reserve((end - begin) * nOpts);
            coords.reserve((end - begin) * nOpts);
            for (size_t s = begin; s < end; ++s)
                CollectScenarioAnalyticOptions(baseBook, shiftedBooks[s], baseCache, s, evalDate, &batch, &coords, &(*analyticOptionOutcomes)[s]);
            std::vector<double> prices;
            ScenarioDetail::EvalBlackBatchSimd(batch, &prices);
            for (size_t k = 0; k < coords.size(); ++k) {
                const auto [s, i] = coords[k];
                auto& out = (*analyticOptionOutcomes)[s][i];
                out.base_ = baseCache.options_[i].value_;
                out.value_ = prices[k];
                out.ok_ = true;
            }
        }

        std::map<String_, Handle_<ModelData_>> RefitScenarioSurfaces(const QuoteScenarioPortfolio_& baseBook,
                                                                     const QuoteScenarioPortfolio_& shifted,
                                                                     const BaseQuoteCache_& baseCache,
                                                                     QuoteScenarioReport_* report) {
            std::map<String_, Handle_<ModelData_>> surfaces;
            for (size_t i = 0; i < baseBook.surfaces_.size(); ++i) {
                const auto& surface = baseBook.surfaces_[i];
                if (Changed(surface, shifted.surfaces_[i])) {
                    surfaces[surface.id_] = Fit(shifted.surfaces_[i]);
                    report->refittedSurfaces_.push_back(surface.id_);
                } else {
                    surfaces[surface.id_] = baseCache.surfaces_.at(surface.id_).second;
                }
            }
            return surfaces;
        }

        void AssembleScenarioOptionTrade(const QuoteScenarioPortfolio_& baseBook,
                                         const ScenarioOption_& option,
                                         const ScenarioOption_& after,
                                         const CachedValue_& baseOpt,
                                         const CachedTradeOutcome_& analyticOutcome,
                                         const Date_& evalDate,
                                         QuoteScenarioReport_* report) {
            AddTrade(option.id_, option.currency_, [&](auto* row) {
                if (option.contract_.exerciseDates_.size() <= 1) {
                    REQUIRE(analyticOutcome.ok_, analyticOutcome.error_);
                    row->base_ = analyticOutcome.base_;
                    row->value_ = analyticOutcome.value_;
                    row->change_ = analyticOutcome.value_ - analyticOutcome.base_;
                    return;
                }
                REQUIRE(baseOpt.ok_, baseOpt.error_);
                row->base_ = baseOpt.value_;
                row->value_ = baseOpt.value_;
                if (Changed(option, after)) {
                    PricingRequest_ request;
                    request.evaluationDate_ = evalDate;
                    request.contract_ = option.contract_;
                    request.model_ = after.model_;
                    request.paths_ = baseBook.paths_;
                    request.method_ = "MonteCarlo";
                    const auto value = ValueByPricingMethod(request);
                    row->value_ = value.price_;
                    if (value.engine_ == "LSMC")
                        report->retrainedTrades_.push_back(option.id_);
                }
                row->change_ = *row->value_ - *row->base_;
            }, report);
        }

        void AssembleQuoteScenarioReport(const QuoteScenarioPortfolio_& baseBook,
                                         const QuoteScenarioPortfolio_& shifted,
                                         const BaseQuoteCache_& baseCache,
                                         const Vector_<CachedTradeOutcome_>& swaps,
                                         const Vector_<CachedTradeOutcome_>& analyticOpts,
                                         const std::map<String_, Handle_<ModelData_>>& shiftedSurfaces,
                                         const ScriptValuationSettings_& valuation,
                                         const Date_& evalDate,
                                         QuoteScenarioReport_* report) {
            for (size_t i = 0; i < baseBook.positions_.swaps_.size(); ++i) {
                const auto& trade = baseBook.positions_.swaps_[i];
                const auto& out = swaps[i];
                AddTrade(trade.instrumentId_, trade.currencyOrPair_, [&](auto* row) {
                    REQUIRE(out.ok_, out.error_);
                    row->base_ = out.base_;
                    row->value_ = out.value_;
                    row->change_ = out.value_ - out.base_;
                }, report);
            }
            for (size_t i = 0; i < baseBook.positions_.options_.size(); ++i)
                AssembleScenarioOptionTrade(baseBook, baseBook.positions_.options_[i], shifted.positions_.options_[i], baseCache.options_[i],
                                            analyticOpts[i], evalDate, report);
            for (size_t i = 0; i < baseBook.scripts_.size(); ++i) {
                const auto& trade = baseBook.scripts_[i];
                const auto& baseSurface = baseCache.surfaces_.at(trade.surfaceId_);
                const auto& shiftedModel = shiftedSurfaces.at(trade.surfaceId_);
                const auto& baseScript = baseCache.scripts_[i];
                AddTrade(trade.id_, baseSurface.first, [&](auto* row) {
                    REQUIRE(baseScript.ok_, baseScript.error_);
                    row->base_ = baseScript.value_;
                    row->value_ = baseSurface.second == shiftedModel
                                      ? baseScript.value_
                                      : ValueByMonteCarlo(trade.product_, shiftedModel, baseBook.paths_, valuation).at("PV");
                    row->change_ = *row->value_ - *row->base_;
                }, report);
            }
            ScenarioDetail::RemoveIncompleteTotals(report);
            report->recalibrated_ = !report->refittedCurves_.empty() || !report->refittedSurfaces_.empty();
            report->retrained_ = !report->retrainedTrades_.empty();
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

    Vector_<QuoteScenarioReport_> RevaluePortfolioWithRefitBatch(const QuoteScenarioPortfolio_& portfolio,
                                                                 const Vector_<Vector_<QuoteShift_>>& scenarios) {
        Validate(portfolio);
        if (scenarios.empty())
            return {};
        if (scenarios.size() == 1)
            return {RevaluePortfolioWithRefit(portfolio, scenarios.front())};

        QuoteScenarioPortfolio_ baseBook = portfolio;
        if (!baseBook.positions_.market_.fixings_)
            baseBook.positions_.market_.fixings_.reset(new MarketFixingSnapshot_());

        const size_t n = scenarios.size();
        Vector_<QuoteScenarioReport_> reports(n);
        Vector_<QuoteScenarioPortfolio_> shiftedBooks(n);
        PrepareQuoteScenarios(baseBook, scenarios, &reports, &shiftedBooks);

        const auto baseCache = BuildBaseQuoteCache(baseBook);
        const Date_ evalDate = baseBook.positions_.market_.valuationTime_.Date();

        Vector_<Vector_<CachedTradeOutcome_>> swapOutcomes(n);
        Vector_<Vector_<CachedTradeOutcome_>> analyticOptionOutcomes(n);
        Vector_<std::map<String_, Handle_<ModelData_>>> shiftedSurfaces(n);

        // Phase 1 (parallel across scenarios): rate curve refits, swap pricing, SIMD analytic options, and MarketIV surface fits.
        ThreadPool_::GetInstance()->ParallelFor(n, [&](size_t begin, size_t end) {
            EvaluateChunkAnalyticOptionsSimd(baseBook, shiftedBooks, baseCache, begin, end, evalDate, &analyticOptionOutcomes);
            for (size_t s = begin; s < end; ++s) {
                const auto market = RefitScenarioCurves(baseBook, shiftedBooks[s], baseCache.market_, &reports[s]);
                swapOutcomes[s] = EvaluateScenarioSwaps(baseBook, baseCache, market, !reports[s].refittedCurves_.empty());
                shiftedSurfaces[s] = RefitScenarioSurfaces(baseBook, shiftedBooks[s], baseCache, &reports[s]);
            }
        });

        // Phase 2: assemble trades in canonical order and run multi-threaded JIT Monte Carlo (Bermudan LSMC & scripts).
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = evalDate;
        valuation.fixings_ = baseBook.positions_.market_.fixings_;
        for (size_t s = 0; s < n; ++s)
            AssembleQuoteScenarioReport(baseBook, shiftedBooks[s], baseCache, swapOutcomes[s], analyticOptionOutcomes[s], shiftedSurfaces[s],
                                        valuation, evalDate, &reports[s]);
        return reports;
    }
} // namespace Dal
