#include <cmath>
#include <set>

#include <dal-public/src/portfolioscenarios.hpp>
#include <dal-public/src/scenariodetail.hpp>
#include <dal/concurrency/threadpool.hpp>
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

        struct CachedSwapRisk_ {
            bool ok_ = false;
            Vector_<> gradient_;
            String_ error_;
        };

        struct CachedBaseSwap_ {
            bool ok_ = false;
            double pv_ = 0.0;
            Vector_<String_> dependencies_;
            std::map<String_, CachedSwapRisk_> risks_;
            String_ error_;
        };

        struct CachedBaseOption_ {
            bool ok_ = false;
            double price_ = 0.0;
            double delta_ = 0.0;
            double spot_ = 0.0;
            String_ error_;
        };

        struct BasePortfolioCache_ {
            Vector_<CachedBaseSwap_> swaps_;
            Vector_<CachedBaseOption_> options_;
        };

        void CacheSwapCurveRisks(const RateTradeDefinition_& trade,
                                 const RatePricingMarket_& market,
                                 const std::set<String_>& shiftedCurves,
                                 CachedBaseSwap_* entry) {
            for (const auto& key : entry->dependencies_) {
                if (!shiftedCurves.count(key))
                    continue;
                auto& riskEntry = entry->risks_[key];
                try {
                    const auto risk = RateTradeNodeSensitivities(trade, market, key);
                    REQUIRE(risk.eligible_, risk.reason_);
                    riskEntry.ok_ = true;
                    riskEntry.gradient_ = risk.gradient_;
                } catch (const Exception_& error) {
                    riskEntry.error_ = error.what();
                }
            }
        }

        CachedBaseSwap_ CacheBaseSwap(const RateTradeDefinition_& trade,
                                      const RatePricingMarket_& market,
                                      const std::set<String_>& shiftedCurves,
                                      bool firstOrder) {
            CachedBaseSwap_ entry;
            try {
                REQUIRE(std::holds_alternative<IrsTradeTerms_>(trade.terms_), "Portfolio scenarios require IRS terms");
                const auto base = PriceRateTrade(trade, market);
                REQUIRE(base.succeeded_, base.error_);
                entry.ok_ = true;
                entry.pv_ = base.pv_;
                entry.dependencies_ = base.dependencyComponentKeys_;
                if (firstOrder)
                    CacheSwapCurveRisks(trade, market, shiftedCurves, &entry);
            } catch (const Exception_& error) {
                entry.error_ = error.what();
            }
            return entry;
        }

        CachedBaseOption_ CacheBaseOption(const ScenarioOption_& option, const Date_& evalDate, bool firstOrder) {
            CachedBaseOption_ entry;
            try {
                PricingRequest_ request;
                request.evaluationDate_ = evalDate;
                request.contract_ = option.contract_;
                request.method_ = "Analytic";
                request.model_ = option.model_;
                request.riskOrder_ = firstOrder ? 1 : 0;
                const auto base = ValueByPricingMethod(request);
                entry.ok_ = true;
                entry.price_ = base.price_;
                if (firstOrder) {
                    entry.delta_ = base.risks_.at("Delta");
                    entry.spot_ = BlackScholes(option).spot_;
                }
            } catch (const Exception_& error) {
                entry.error_ = error.what();
            }
            return entry;
        }

        BasePortfolioCache_ BuildBaseCache(const ScenarioPortfolio_& portfolio, const std::set<String_>& shiftedCurves, bool firstOrder) {
            BasePortfolioCache_ cache;
            cache.swaps_.Resize(portfolio.swaps_.size());
            for (size_t i = 0; i < portfolio.swaps_.size(); ++i)
                cache.swaps_[i] = CacheBaseSwap(portfolio.swaps_[i], portfolio.market_, shiftedCurves, firstOrder);
            cache.options_.Resize(portfolio.options_.size());
            const Date_ evalDate = portfolio.market_.valuationTime_.Date();
            for (size_t i = 0; i < portfolio.options_.size(); ++i)
                cache.options_[i] = CacheBaseOption(portfolio.options_[i], evalDate, firstOrder);
            return cache;
        }

        void PriceSwapCached(const RateTradeDefinition_& trade,
                             const CachedBaseSwap_& base,
                             const RatePricingMarket_& market,
                             const std::set<String_>& changedCurves,
                             const CurveMoves_& moves,
                             bool firstOrder,
                             ScenarioTradeResult_* row) {
            REQUIRE(base.ok_, base.error_);
            row->base_ = base.pv_;
            if (firstOrder) {
                double change = 0.0;
                for (const auto& key : base.dependencies_) {
                    const auto move = moves.find(key);
                    if (move == moves.end())
                        continue;
                    const auto& risk = base.risks_.at(key);
                    REQUIRE(risk.ok_, risk.error_);
                    REQUIRE(move->second.size() == risk.gradient_.size(), "Log discount risk axis mismatch");
                    for (size_t k = 0; k < risk.gradient_.size(); ++k)
                        change += risk.gradient_[k] * move->second[k];
                }
                row->change_ = change;
                row->value_ = base.pv_ + change;
                return;
            }
            const bool dependsOnChanged = std::any_of(base.dependencies_.begin(), base.dependencies_.end(),
                                                      [&](const String_& key) { return changedCurves.count(key) > 0; });
            if (!dependsOnChanged) {
                row->value_ = base.pv_;
                row->change_ = 0.0;
                return;
            }
            const auto shifted = PriceRateTrade(trade, market);
            REQUIRE(shifted.succeeded_, shifted.error_);
            row->value_ = shifted.pv_;
            row->change_ = shifted.pv_ - base.pv_;
        }

        void PriceOptionCached(const ScenarioOption_& option,
                               const ScenarioOption_& shifted,
                               const CachedBaseOption_& base,
                               const Date_& evalDate,
                               bool firstOrder,
                               ScenarioTradeResult_* row) {
            REQUIRE(base.ok_, base.error_);
            row->base_ = base.price_;
            if (firstOrder) {
                const double dSpot = option.model_ == shifted.model_ ? 0.0 : (BlackScholes(shifted).spot_ - base.spot_);
                row->change_ = base.delta_ * dSpot;
                row->value_ = base.price_ + *row->change_;
                return;
            }
            if (option.model_ == shifted.model_) {
                row->value_ = base.price_;
                row->change_ = 0.0;
                return;
            }
            PricingRequest_ request;
            request.evaluationDate_ = evalDate;
            request.contract_ = option.contract_;
            request.method_ = "Analytic";
            request.model_ = shifted.model_;
            request.riskOrder_ = 0;
            row->value_ = ValueByPricingMethod(request).price_;
            row->change_ = *row->value_ - base.price_;
        }

        void PrepareSingleScenarioState(const ScenarioPortfolio_& portfolio,
                                        const Vector_<ScenarioShift_>& shifts,
                                        bool firstOrder,
                                        ScenarioReport_* report,
                                        ScenarioPortfolio_* state,
                                        std::set<String_>* changed) {
            report->base_ = portfolio;
            report->firstOrder_ = firstOrder;
            *state = portfolio;
            for (const auto& shift : shifts) {
                report->steps_.push_back(std::visit([&](const auto& change) { return Apply(change, state); }, shift));
                if (const auto* curveShift = std::get_if<LogDiscountShift_>(&shift))
                    changed->insert(curveShift->componentKey_);
            }
        }

        void PrepareScenarioStates(const ScenarioPortfolio_& portfolio,
                                   const Vector_<Vector_<ScenarioShift_>>& scenarios,
                                   bool firstOrder,
                                   Vector_<ScenarioReport_>* reports,
                                   Vector_<ScenarioPortfolio_>* states,
                                   Vector_<std::set<String_>>* changedCurves,
                                   std::set<String_>* allShiftedCurves) {
            const size_t n = scenarios.size();
            ThreadPool_::GetInstance()->ParallelFor(n, [&](size_t begin, size_t end) {
                for (size_t s = begin; s < end; ++s)
                    PrepareSingleScenarioState(portfolio, scenarios[s], firstOrder, &(*reports)[s], &(*states)[s], &(*changedCurves)[s]);
            });
            for (const auto& changed : *changedCurves)
                allShiftedCurves->insert(changed.begin(), changed.end());
        }

        struct SimdOptionPrices_ {
            std::vector<double> values_;
            std::vector<std::uint8_t> valid_;
            size_t nOpts_ = 0;
        };

        SimdOptionPrices_ EvaluateChunkOptionsSimd(const ScenarioPortfolio_& portfolio,
                                                   const BasePortfolioCache_& baseCache,
                                                   const Vector_<ScenarioPortfolio_>& states,
                                                   size_t begin,
                                                   size_t end,
                                                   const Date_& evalDate) {
            const size_t nOpts = portfolio.options_.size();
            const size_t span = end - begin;
            SimdOptionPrices_ out{std::vector<double>(span * nOpts, 0.0), std::vector<std::uint8_t>(span * nOpts, 0), nOpts};
            std::vector<ScenarioDetail::BlackScenarioItem_> batch;
            std::vector<size_t> slots;
            batch.reserve(span * nOpts);
            slots.reserve(span * nOpts);
            for (size_t s = begin; s < end; ++s) {
                for (size_t i = 0; i < nOpts; ++i) {
                    const auto& baseOpt = baseCache.options_[i];
                    const auto& shifted = states[s].options_[i];
                    if (!baseOpt.ok_ || portfolio.options_[i].model_ == shifted.model_)
                        continue;
                    ScenarioDetail::BlackScenarioItem_ item;
                    if (ScenarioDetail::TryPrepareEuropeanBlack(portfolio.options_[i], shifted.model_, evalDate, &item)) {
                        batch.push_back(item);
                        slots.push_back((s - begin) * nOpts + i);
                    }
                }
            }
            std::vector<double> prices;
            ScenarioDetail::EvalBlackBatchSimd(batch, &prices);
            for (size_t k = 0; k < slots.size(); ++k) {
                out.values_[slots[k]] = prices[k];
                out.valid_[slots[k]] = 1;
            }
            return out;
        }

        void PriceOptionCachedOrSimd(const ScenarioOption_& option,
                                     const ScenarioOption_& shifted,
                                     const CachedBaseOption_& base,
                                     const Date_& evalDate,
                                     bool firstOrder,
                                     const std::optional<double>& simdPrice,
                                     ScenarioTradeResult_* row) {
            if (simdPrice) {
                row->base_ = base.price_;
                row->value_ = *simdPrice;
                row->change_ = *simdPrice - base.price_;
                return;
            }
            PriceOptionCached(option, shifted, base, evalDate, firstOrder, row);
        }

        void EvaluateScenarioFromCache(const ScenarioPortfolio_& portfolio,
                                       const BasePortfolioCache_& baseCache,
                                       const ScenarioPortfolio_& state,
                                       const std::set<String_>& changedCurves,
                                       const Date_& evalDate,
                                       bool firstOrder,
                                       const SimdOptionPrices_* simd,
                                       size_t localRow,
                                       ScenarioReport_* report) {
            const auto moves = firstOrder ? CurveMoves(*report, state.market_) : CurveMoves_();
            for (size_t i = 0; i < portfolio.swaps_.size(); ++i) {
                const auto& trade = portfolio.swaps_[i];
                AddTrade(trade.instrumentId_, trade.currencyOrPair_,
                         [&](auto* row) { PriceSwapCached(trade, baseCache.swaps_[i], state.market_, changedCurves, moves, firstOrder, row); },
                         report);
            }
            for (size_t i = 0; i < portfolio.options_.size(); ++i) {
                const auto& option = portfolio.options_[i];
                std::optional<double> simdPrice;
                if (simd && simd->valid_[localRow * simd->nOpts_ + i])
                    simdPrice = simd->values_[localRow * simd->nOpts_ + i];
                AddTrade(option.id_, option.currency_,
                         [&](auto* row) {
                             PriceOptionCachedOrSimd(option, state.options_[i], baseCache.options_[i], evalDate, firstOrder, simdPrice, row);
                         },
                         report);
            }
            ScenarioDetail::RemoveIncompleteTotals(report);
        }

        Vector_<ScenarioReport_> EvaluateBatch(const ScenarioPortfolio_& portfolio,
                                               const Vector_<Vector_<ScenarioShift_>>& scenarios,
                                               bool firstOrder) {
            ScenarioDetail::ValidatePortfolio(portfolio);
            if (scenarios.empty())
                return {};
            if (scenarios.size() == 1)
                return {Evaluate(portfolio, scenarios.front(), firstOrder)};
            const size_t n = scenarios.size();
            Vector_<ScenarioReport_> reports(n);
            Vector_<ScenarioPortfolio_> states(n);
            Vector_<std::set<String_>> changedCurves(n);
            std::set<String_> allShiftedCurves;
            PrepareScenarioStates(portfolio, scenarios, firstOrder, &reports, &states, &changedCurves, &allShiftedCurves);
            const auto baseCache = BuildBaseCache(portfolio, allShiftedCurves, firstOrder);
            const Date_ evalDate = portfolio.market_.valuationTime_.Date();
            ThreadPool_::GetInstance()->ParallelFor(n, [&](size_t begin, size_t end) {
                std::optional<SimdOptionPrices_> simd;
                if (!firstOrder && !portfolio.options_.empty())
                    simd = EvaluateChunkOptionsSimd(portfolio, baseCache, states, begin, end, evalDate);
                for (size_t s = begin; s < end; ++s)
                    EvaluateScenarioFromCache(portfolio, baseCache, states[s], changedCurves[s], evalDate, firstOrder, simd ? &*simd : nullptr,
                                              s - begin, &reports[s]);
            });
            return reports;
        }
    } // namespace

    ScenarioReport_ EstimatePortfolioChange(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts) {
        return Evaluate(portfolio, shifts, true);
    }

    ScenarioReport_ RevaluePortfolio(const ScenarioPortfolio_& portfolio, const Vector_<ScenarioShift_>& shifts) {
        return Evaluate(portfolio, shifts, false);
    }

    Vector_<ScenarioReport_> EstimatePortfolioChangeBatch(const ScenarioPortfolio_& portfolio,
                                                          const Vector_<Vector_<ScenarioShift_>>& scenarios) {
        return EvaluateBatch(portfolio, scenarios, true);
    }

    Vector_<ScenarioReport_> RevaluePortfolioBatch(const ScenarioPortfolio_& portfolio,
                                                   const Vector_<Vector_<ScenarioShift_>>& scenarios) {
        return EvaluateBatch(portfolio, scenarios, false);
    }
} // namespace Dal
