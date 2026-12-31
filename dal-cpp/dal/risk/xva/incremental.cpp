#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>

#include <dal/risk/xva/incremental.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        struct PairedRunningStats_ {
            size_t count_ = 0;
            double mean_ = 0.0;
            double m2_ = 0.0;

            void Add(double x) {
                ++count_;
                const double delta = x - mean_;
                mean_ += delta / static_cast<double>(count_);
                const double delta2 = x - mean_;
                m2_ += delta * delta2;
            }

            [[nodiscard]] double StdError() const {
                if (count_ <= 1)
                    return 0.0;
                const double variance = m2_ / static_cast<double>(count_ - 1);
                return std::sqrt(std::max(0.0, variance) / static_cast<double>(count_));
            }
        };

        PortfolioXvaResult_ EmptyBaseResult(const ScenarioIdentity_& identity, const XvaEvaluationConfig_& config) {
            const size_t nObs = config.clockGrid_.observationDates_.size();
            PortfolioXvaResult_ res;
            res.identity_ = identity;
            res.signConvention_ = config.signConvention_;
            res.observationDates_ = config.clockGrid_.observationDates_;
            res.defaultGrid_ = config.clockGrid_.defaultGrid_;
            res.portfolioEe_.Resize(nObs);
            res.portfolioEne_.Resize(nObs);
            res.portfolioDiscountedEe_.Resize(nObs);
            res.portfolioDiscountedEne_.Resize(nObs);
            res.portfolioPfe_.Resize(nObs);
            std::fill(res.portfolioEe_.begin(), res.portfolioEe_.end(), 0.0);
            std::fill(res.portfolioEne_.begin(), res.portfolioEne_.end(), 0.0);
            std::fill(res.portfolioDiscountedEe_.begin(), res.portfolioDiscountedEe_.end(), 0.0);
            std::fill(res.portfolioDiscountedEne_.begin(), res.portfolioDiscountedEne_.end(), 0.0);
            std::fill(res.portfolioPfe_.begin(), res.portfolioPfe_.end(), 0.0);
            return res;
        }

        Vector_<String_> ExtractTradeIds(const Vector_<XvaTrade_>& trades) {
            Vector_<String_> ids;
            ids.reserve(trades.size());
            for (const auto& t : trades)
                ids.push_back(t.tradeId_);
            return ids;
        }

        Vector_<std::optional<Date_>> InferGroupingMaturities(const Vector_<XvaTrade_>& trades, const Vector_<NettingSetGrouping_>& groupings) {
            Vector_<std::optional<Date_>> mats(groupings.size());
            for (size_t g = 0; g < groupings.size(); ++g) {
                const Date_ mat = InferNettingSetFinalMaturity(trades, groupings[g].tradeIndices_);
                if (mat.IsValid())
                    mats[g] = mat;
            }
            return mats;
        }

        Vector_<std::optional<size_t>> MapCombinedToBaseNettingSets(const Vector_<NettingSetGrouping_>& combined,
                                                                    const Vector_<NettingSetGrouping_>& base) {
            std::map<String_, size_t> baseLookup;
            for (size_t g = 0; g < base.size(); ++g)
                baseLookup.emplace(base[g].nettingSetId_, g);
            Vector_<std::optional<size_t>> mapping(combined.size());
            for (size_t g = 0; g < combined.size(); ++g) {
                const auto it = baseLookup.find(combined[g].nettingSetId_);
                if (it != baseLookup.end())
                    mapping[g] = it->second;
            }
            return mapping;
        }

        std::optional<LinearRevaluator_> BuildIncrementalMarginRevaluator(const GsrPathEngine_& engine,
                                                                          const Vector_<XvaTrade_>& allTrades,
                                                                          const XvaEvaluationConfig_& config,
                                                                          const StreamingXvaAggregator_& combinedAgg) {
            std::optional<PaymentBoundary_> distinct;
            for (size_t g = 0; g < combinedAgg.NumNettingSets(); ++g) {
                const auto* csa = combinedAgg.CsaForNettingSet(g);
                if (!csa || csa->marginCallBoundary_ == config.paymentBoundary_)
                    continue;
                REQUIRE(!distinct.has_value() || *distinct == csa->marginCallBoundary_,
                        "InvalidXvaConfig: mixed PrePayment and PostPayment CSA marginCallBoundary values are unsupported in one run");
                distinct = csa->marginCallBoundary_;
            }
            if (!distinct.has_value())
                return std::nullopt;
            return LinearRevaluator_(engine, allTrades, config.clockGrid_.observationDates_, *distinct);
        }

        void SimulateIncrementalFx(const GsrPathEngine_& engine,
                                   const GsrPathChunk_& chunk,
                                   const Vector_<Date_>& obsDates,
                                   const StreamingXvaAggregator_& combinedAgg,
                                   const Vector_<std::optional<size_t>>& combinedToBaseNs,
                                   Vector_<Vector_<>>* combinedFxBuffers,
                                   Vector_<const Vector_<>*>* combinedFxPtrs,
                                   Vector_<const Vector_<>*>* baseFxPtrs) {
            std::fill(baseFxPtrs->begin(), baseFxPtrs->end(), nullptr);
            for (size_t g = 0; g < combinedAgg.NumNettingSets(); ++g) {
                const auto* csa = combinedAgg.CsaForNettingSet(g);
                if (csa != nullptr && csa->fxSpec_.has_value()) {
                    SimulateCollateralFxChunk(engine, chunk, obsDates, *csa->fxSpec_, &(*combinedFxBuffers)[g]);
                    (*combinedFxPtrs)[g] = &(*combinedFxBuffers)[g];
                    if (combinedToBaseNs[g].has_value())
                        (*baseFxPtrs)[*combinedToBaseNs[g]] = &(*combinedFxBuffers)[g];
                } else {
                    (*combinedFxPtrs)[g] = nullptr;
                }
            }
        }

        void RecordPairedChunkStats(size_t count,
                                    const Vector_<std::optional<size_t>>& combinedToBaseNs,
                                    const Vector_<double>& combPortCva,
                                    const Vector_<double>& combPortDva,
                                    const Vector_<double>& basePortCva,
                                    const Vector_<double>& basePortDva,
                                    const Vector_<Vector_<double>>& combNsCva,
                                    const Vector_<Vector_<double>>& combNsDva,
                                    const Vector_<Vector_<double>>& baseNsCva,
                                    const Vector_<Vector_<double>>& baseNsDva,
                                    PairedRunningStats_* pairedPortCva,
                                    PairedRunningStats_* pairedPortDva,
                                    Vector_<PairedRunningStats_>* pairedNsCva,
                                    Vector_<PairedRunningStats_>* pairedNsDva) {
            for (size_t p = 0; p < count; ++p) {
                pairedPortCva->Add(combPortCva[p] - basePortCva[p]);
                pairedPortDva->Add(combPortDva[p] - basePortDva[p]);
                for (size_t g = 0; g < combinedToBaseNs.size(); ++g) {
                    const double bCva = combinedToBaseNs[g].has_value() ? baseNsCva[*combinedToBaseNs[g]][p] : 0.0;
                    const double bDva = combinedToBaseNs[g].has_value() ? baseNsDva[*combinedToBaseNs[g]][p] : 0.0;
                    (*pairedNsCva)[g].Add(combNsCva[g][p] - bCva);
                    (*pairedNsDva)[g].Add(combNsDva[g][p] - bDva);
                }
            }
        }

        IncrementalNettingSetResult_ BuildIncrementalNettingSetResult(const NettingSetResult_& cNs,
                                                                      const NettingSetResult_* bNs,
                                                                      const XvaEvaluationConfig_& config,
                                                                      const PairedRunningStats_& cvaStats,
                                                                      const PairedRunningStats_& dvaStats) {
            const size_t numObs = cNs.ee_.size();
            IncrementalNettingSetResult_ ins;
            ins.nettingSetId_ = cNs.nettingSetId_;
            ins.combinedCva_ = cNs.cva_;
            ins.combinedDva_ = cNs.dva_;
            ins.baseCva_ = bNs != nullptr ? bNs->cva_ : 0.0;
            ins.baseDva_ = bNs != nullptr ? bNs->dva_ : 0.0;
            ins.incrementalEe_.Resize(numObs);
            ins.incrementalPfe_.Resize(numObs);
            for (size_t o = 0; o < numObs; ++o) {
                ins.incrementalEe_[o] = cNs.ee_[o] - (bNs != nullptr ? bNs->ee_[o] : 0.0);
                ins.incrementalPfe_[o] = cNs.pfe_[o] - (bNs != nullptr ? bNs->pfe_[o] : 0.0);
            }
            ins.incrementalCva_ = ins.combinedCva_ - ins.baseCva_;
            ins.incrementalDva_ = ins.combinedDva_ - ins.baseDva_;
            if (config.counterpartyCredit_.has_value())
                ins.incrementalCvaStdError_ = cvaStats.StdError();
            if (config.ownCredit_.has_value())
                ins.incrementalDvaStdError_ = dvaStats.StdError();
            return ins;
        }

        IncrementalXvaResult_ FinalizeIncrementalResult(const ScenarioIdentity_& identity,
                                                        const XvaEvaluationConfig_& config,
                                                        const Vector_<String_>& allTradeIds,
                                                        const Vector_<String_>& baseTradeIds,
                                                        const Vector_<std::optional<size_t>>& combinedToBaseNs,
                                                        const PairedRunningStats_& pairedPortCvaStats,
                                                        const PairedRunningStats_& pairedPortDvaStats,
                                                        const Vector_<PairedRunningStats_>& pairedNsCvaStats,
                                                        const Vector_<PairedRunningStats_>& pairedNsDvaStats,
                                                        StreamingXvaAggregator_* combinedAgg,
                                                        std::optional<StreamingXvaAggregator_>* baseAgg) {
            IncrementalXvaResult_ out;
            out.combined_ = combinedAgg->Finalize(identity, allTradeIds);
            out.base_ = baseAgg->has_value() ? (*baseAgg)->Finalize(identity, baseTradeIds) : EmptyBaseResult(identity, config);
            out.incrementalCva_ = out.combined_.totalCva_ - out.base_.totalCva_;
            out.incrementalDva_ = out.combined_.totalDva_ - out.base_.totalDva_;
            if (config.counterpartyCredit_.has_value())
                out.incrementalCvaStdError_ = pairedPortCvaStats.StdError();
            if (config.ownCredit_.has_value())
                out.incrementalDvaStdError_ = pairedPortDvaStats.StdError();

            const size_t numObs = config.clockGrid_.observationDates_.size();
            out.incrementalEe_.Resize(numObs);
            out.incrementalPfe_.Resize(numObs);
            for (size_t o = 0; o < numObs; ++o) {
                out.incrementalEe_[o] = out.combined_.portfolioEe_[o] - out.base_.portfolioEe_[o];
                out.incrementalPfe_[o] = out.combined_.portfolioPfe_[o] - out.base_.portfolioPfe_[o];
            }
            out.nettingSets_.Resize(combinedToBaseNs.size());
            for (size_t g = 0; g < combinedToBaseNs.size(); ++g) {
                const NettingSetResult_* bNs = combinedToBaseNs[g].has_value() ? &out.base_.nettingSets_[*combinedToBaseNs[g]] : nullptr;
                out.nettingSets_[g] = BuildIncrementalNettingSetResult(out.combined_.nettingSets_[g], bNs, config, pairedNsCvaStats[g],
                                                                       pairedNsDvaStats[g]);
            }
            return out;
        }

        void FillObsDiscountBuffer(const GsrPathChunk_& chunk,
                                   const LinearRevaluator_& revaluator,
                                   size_t count,
                                   size_t numObs,
                                   Vector_<>* obsDiscounts) {
            obsDiscounts->Resize(count * numObs);
            for (size_t p = 0; p < count; ++p)
                for (size_t o = 0; o < numObs; ++o)
                    (*obsDiscounts)[p * numObs + o] = chunk.DiscountFactor(p, revaluator.ObservationSimDateIndex(o));
        }

        IncrementalXvaResult_ RunIncrementalEngine(const GsrPathEngine_& engine,
                                                   const Vector_<XvaTrade_>& baseTrades,
                                                   const Vector_<XvaTrade_>& allTrades,
                                                   const XvaEvaluationConfig_& config) {
            REQUIRE(engine.EvaluationDate() == config.clockGrid_.valuationDate_,
                    "InvalidXvaConfig: model evaluation date does not match clockGrid valuation date");
            const size_t nBase = baseTrades.size();
            const size_t nAll = allTrades.size();
            const size_t numObs = config.clockGrid_.observationDates_.size();

            auto combinedGroupings = BuildNettingSetGroupings(allTrades);
            const auto combinedMaturities = InferGroupingMaturities(allTrades, combinedGroupings);
            Vector_<NettingSetGrouping_> baseGroupings = nBase > 0 ? BuildNettingSetGroupings(baseTrades) : Vector_<NettingSetGrouping_>{};
            const auto baseMaturities = InferGroupingMaturities(baseTrades, baseGroupings);
            const auto combinedToBaseNs = MapCombinedToBaseNettingSets(combinedGroupings, baseGroupings);

            const LinearRevaluator_ revaluator(engine, allTrades, config.clockGrid_.observationDates_, config.paymentBoundary_);
            StreamingXvaAggregator_ combinedAgg(config, std::move(combinedGroupings), config.simulation_.nPaths_, nAll, combinedMaturities);
            std::optional<StreamingXvaAggregator_> baseAgg;
            if (nBase > 0)
                baseAgg.emplace(config, std::move(baseGroupings), config.simulation_.nPaths_, nBase, baseMaturities);
            const auto marginRevaluator = BuildIncrementalMarginRevaluator(engine, allTrades, config, combinedAgg);

            const size_t numCombNs = combinedAgg.NumNettingSets();
            const size_t numBaseNs = baseAgg.has_value() ? baseAgg->NumNettingSets() : 0;
            GsrPathChunk_ chunk;
            Vector_<> mtmBuffer, marginMtmBuffer, obsDiscounts;
            Vector_<Vector_<>> combinedFxBuffers(numCombNs);
            Vector_<const Vector_<>*> combinedFxPtrs(numCombNs, nullptr), baseFxPtrs(numBaseNs, nullptr);
            Vector_<double> basePortCva, basePortDva, combPortCva, combPortDva;
            Vector_<Vector_<double>> baseNsCva, baseNsDva, combNsCva, combNsDva;
            PairedRunningStats_ pairedPortCvaStats, pairedPortDvaStats;
            Vector_<PairedRunningStats_> pairedNsCvaStats(numCombNs), pairedNsDvaStats(numCombNs);

            for (size_t offset = 0; offset < config.simulation_.nPaths_; offset += config.simulation_.chunkSize_) {
                const size_t count = std::min(config.simulation_.chunkSize_, config.simulation_.nPaths_ - offset);
                engine.GenerateChunk(offset, count, &chunk);
                revaluator.EvaluateChunk(chunk, &mtmBuffer);
                const Vector_<>* marginBufPtr = &mtmBuffer;
                if (marginRevaluator.has_value()) {
                    marginRevaluator->EvaluateChunk(chunk, &marginMtmBuffer);
                    marginBufPtr = &marginMtmBuffer;
                }
                FillObsDiscountBuffer(chunk, revaluator, count, numObs, &obsDiscounts);

                SimulateIncrementalFx(engine, chunk, config.clockGrid_.observationDates_, combinedAgg, combinedToBaseNs, &combinedFxBuffers,
                                      &combinedFxPtrs, &baseFxPtrs);
                combinedAgg.ConsumeChunk(count, nAll, mtmBuffer, *marginBufPtr, obsDiscounts, combinedFxPtrs, &combPortCva, &combPortDva, &combNsCva,
                                         &combNsDva);
                if (baseAgg.has_value()) {
                    baseAgg->ConsumeChunk(count, nAll, mtmBuffer, *marginBufPtr, obsDiscounts, baseFxPtrs, &basePortCva, &basePortDva, &baseNsCva,
                                          &baseNsDva);
                } else {
                    basePortCva.Resize(count);
                    basePortDva.Resize(count);
                    basePortCva.Fill(0.0);
                    basePortDva.Fill(0.0);
                }
                RecordPairedChunkStats(count, combinedToBaseNs, combPortCva, combPortDva, basePortCva, basePortDva, combNsCva, combNsDva, baseNsCva,
                                       baseNsDva, &pairedPortCvaStats, &pairedPortDvaStats, &pairedNsCvaStats, &pairedNsDvaStats);
            }
            return FinalizeIncrementalResult(engine.Identity(), config, ExtractTradeIds(allTrades), ExtractTradeIds(baseTrades), combinedToBaseNs,
                                             pairedPortCvaStats, pairedPortDvaStats, pairedNsCvaStats, pairedNsDvaStats, &combinedAgg, &baseAgg);
        }

        Vector_<XvaTrade_> ConcatenateTrades(const Vector_<XvaTrade_>& baseTrades, const Vector_<XvaTrade_>& incrementalTrades) {
            REQUIRE(!incrementalTrades.empty(), "InvalidIncrementalXva: incrementalTrades must be non-empty");
            Vector_<XvaTrade_> all;
            all.reserve(baseTrades.size() + incrementalTrades.size());
            std::set<String_> seen;
            for (const auto& t : baseTrades) {
                REQUIRE(seen.insert(t.tradeId_).second, "InvalidIncrementalXva: duplicate tradeId '" + t.tradeId_ + "'");
                all.push_back(t);
            }
            for (const auto& t : incrementalTrades) {
                REQUIRE(seen.insert(t.tradeId_).second, "InvalidIncrementalXva: duplicate tradeId '" + t.tradeId_ + "'");
                all.push_back(t);
            }
            return all;
        }
    } // namespace

    IncrementalXvaResult_ EvaluateIncrementalGsrPortfolioXva(const GSRModelData_& model,
                                                             const Vector_<XvaTrade_>& baseTrades,
                                                             const Vector_<XvaTrade_>& incrementalTrades,
                                                             const XvaEvaluationConfig_& config) {
        config.Validate();
        const auto allTrades = ConcatenateTrades(baseTrades, incrementalTrades);
        const auto requiredDates = CollectRequiredSimulationDates(allTrades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_);
        const GsrPathEngine_ engine(model, requiredDates, config.simulation_, config.paymentBoundary_);
        return RunIncrementalEngine(engine, baseTrades, allTrades, config);
    }

    IncrementalXvaResult_ EvaluateIncrementalGsrPortfolioXva(const MultiFactorGSRModelData_& model,
                                                             const Vector_<XvaTrade_>& baseTrades,
                                                             const Vector_<XvaTrade_>& incrementalTrades,
                                                             const XvaEvaluationConfig_& config) {
        config.Validate();
        const auto allTrades = ConcatenateTrades(baseTrades, incrementalTrades);
        const auto requiredDates = CollectRequiredSimulationDates(allTrades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_);
        const GsrPathEngine_ engine(model, requiredDates, config.simulation_, config.paymentBoundary_);
        return RunIncrementalEngine(engine, baseTrades, allTrades, config);
    }
} // namespace Dal::Xva
