#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/risk/xva/simdaccel.hpp>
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

            void MergeFrom(const PairedRunningStats_& other) {
                if (other.count_ == 0)
                    return;
                if (count_ == 0) {
                    *this = other;
                    return;
                }
                const size_t total = count_ + other.count_;
                const double delta = other.mean_ - mean_;
                const double nA = static_cast<double>(count_);
                const double nB = static_cast<double>(other.count_);
                const double nT = static_cast<double>(total);
                mean_ += delta * (nB / nT);
                m2_ += other.m2_ + delta * delta * (nA * nB / nT);
                count_ = total;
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
            res.portfolioEe_ = Vector_<>(nObs, 0.0);
            res.portfolioEne_ = Vector_<>(nObs, 0.0);
            res.portfolioDiscountedEe_ = Vector_<>(nObs, 0.0);
            res.portfolioDiscountedEne_ = Vector_<>(nObs, 0.0);
            res.portfolioPfe_ = Vector_<>(nObs, 0.0);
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

        std::optional<PaymentBoundary_> ResolveIncrementalMarginBoundary(const XvaEvaluationConfig_& config,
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
            return distinct;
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

        struct IncrementalPairedStats_ {
            PairedRunningStats_ portCva_;
            PairedRunningStats_ portDva_;
            Vector_<PairedRunningStats_> nsCva_;
            Vector_<PairedRunningStats_> nsDva_;

            explicit IncrementalPairedStats_(size_t numCombNs = 0) : nsCva_(numCombNs), nsDva_(numCombNs) {}

            void MergeFrom(const IncrementalPairedStats_& other) {
                portCva_.MergeFrom(other.portCva_);
                portDva_.MergeFrom(other.portDva_);
                for (size_t g = 0; g < nsCva_.size(); ++g) {
                    nsCva_[g].MergeFrom(other.nsCva_[g]);
                    nsDva_[g].MergeFrom(other.nsDva_[g]);
                }
            }
        };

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
                                    IncrementalPairedStats_* stats) {
            for (size_t p = 0; p < count; ++p) {
                stats->portCva_.Add(combPortCva[p] - basePortCva[p]);
                stats->portDva_.Add(combPortDva[p] - basePortDva[p]);
                for (size_t g = 0; g < combinedToBaseNs.size(); ++g) {
                    const double bCva = combinedToBaseNs[g].has_value() ? baseNsCva[*combinedToBaseNs[g]][p] : 0.0;
                    const double bDva = combinedToBaseNs[g].has_value() ? baseNsDva[*combinedToBaseNs[g]][p] : 0.0;
                    stats->nsCva_[g].Add(combNsCva[g][p] - bCva);
                    stats->nsDva_[g].Add(combNsDva[g][p] - bDva);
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
                                                        const IncrementalPairedStats_& pairedStats,
                                                        StreamingXvaAggregator_* combinedAgg,
                                                        std::optional<StreamingXvaAggregator_>* baseAgg) {
            IncrementalXvaResult_ out;
            out.combined_ = combinedAgg->Finalize(identity, allTradeIds);
            out.base_ = baseAgg->has_value() ? (*baseAgg)->Finalize(identity, baseTradeIds) : EmptyBaseResult(identity, config);
            out.incrementalCva_ = out.combined_.totalCva_ - out.base_.totalCva_;
            out.incrementalDva_ = out.combined_.totalDva_ - out.base_.totalDva_;
            if (config.counterpartyCredit_.has_value())
                out.incrementalCvaStdError_ = pairedStats.portCva_.StdError();
            if (config.ownCredit_.has_value())
                out.incrementalDvaStdError_ = pairedStats.portDva_.StdError();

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
                out.nettingSets_[g] =
                    BuildIncrementalNettingSetResult(out.combined_.nettingSets_[g], bNs, config, pairedStats.nsCva_[g], pairedStats.nsDva_[g]);
            }
            return out;
        }

        void FillObsDiscountBuffer(const GsrPathChunk_& chunk,
                                   const LinearRevaluator_& revaluator,
                                   size_t count,
                                   size_t numObs,
                                   Vector_<>* obsLogN,
                                   Vector_<>* obsDiscounts) {
            const size_t total = count * numObs;
            obsLogN->Resize(total);
            obsDiscounts->Resize(total);
            for (size_t p = 0; p < count; ++p) {
                double* row = obsLogN->data() + p * numObs;
                for (size_t o = 0; o < numObs; ++o)
                    row[o] = chunk.LogNumeraire(p, revaluator.ObservationSimDateIndex(o));
            }
            BatchNegExp(obsLogN->data(), obsDiscounts->data(), total);
        }

        struct IncrementalRunner_ {
            const GsrPathEngine_& engine_;
            const LinearRevaluator_& revaluator_;
            const std::optional<LinearRevaluator_>& separateMarginReval_;
            bool useDualBoundary_ = false;
            const XvaEvaluationConfig_& config_;
            const Vector_<std::optional<size_t>>& combinedToBaseNs_;
            size_t nAll_ = 0;
            size_t numObs_ = 0;
            size_t numCombNs_ = 0;
            size_t numBaseNs_ = 0;

            void EvaluateOneChunk(size_t offset,
                                  size_t count,
                                  StreamingXvaAggregator_* combTarget,
                                  StreamingXvaAggregator_* baseTarget,
                                  IncrementalPairedStats_* pairedStats) const {
                GsrPathChunk_ chunk;
                Vector_<> mtmBuf, marginBuf, obsLogN, obsDisc;
                Vector_<Vector_<>> combinedFxBuffers(numCombNs_);
                Vector_<const Vector_<>*> combinedFxPtrs(numCombNs_, nullptr), baseFxPtrs(numBaseNs_, nullptr);
                Vector_<double> basePortCva, basePortDva, combPortCva, combPortDva;
                Vector_<Vector_<double>> baseNsCva, baseNsDva, combNsCva, combNsDva;

                engine_.GenerateChunk(offset, count, &chunk);
                const Vector_<>* marginBufPtr = &mtmBuf;
                if (useDualBoundary_) {
                    revaluator_.EvaluateChunkDualBoundary(chunk, &mtmBuf, &marginBuf);
                    marginBufPtr = &marginBuf;
                } else {
                    revaluator_.EvaluateChunk(chunk, &mtmBuf);
                    if (separateMarginReval_.has_value()) {
                        separateMarginReval_->EvaluateChunk(chunk, &marginBuf);
                        marginBufPtr = &marginBuf;
                    }
                }
                FillObsDiscountBuffer(chunk, revaluator_, count, numObs_, &obsLogN, &obsDisc);
                SimulateIncrementalFx(engine_, chunk, config_.clockGrid_.observationDates_, *combTarget, combinedToBaseNs_, &combinedFxBuffers,
                                      &combinedFxPtrs, &baseFxPtrs);
                combTarget->ConsumeChunk(count, nAll_, mtmBuf, *marginBufPtr, obsDisc, combinedFxPtrs, &combPortCva, &combPortDva, &combNsCva,
                                         &combNsDva);
                if (baseTarget != nullptr) {
                    baseTarget->ConsumeChunk(count, nAll_, mtmBuf, *marginBufPtr, obsDisc, baseFxPtrs, &basePortCva, &basePortDva, &baseNsCva,
                                             &baseNsDva);
                } else {
                    basePortCva = Vector_<double>(count, 0.0);
                    basePortDva = Vector_<double>(count, 0.0);
                }
                RecordPairedChunkStats(count, combinedToBaseNs_, combPortCva, combPortDva, basePortCva, basePortDva, combNsCva, combNsDva, baseNsCva,
                                       baseNsDva, pairedStats);
            }
        };

        size_t ComputeIncrementalWorkChunk(size_t totalPaths, size_t chunkSize) {
            if (!ShouldUseXvaParallel(totalPaths / 256))
                return chunkSize;
            const size_t targetChunks = std::max<size_t>(1, 4 * ThreadPool_::GetInstance()->NumThreads());
            const size_t scaled = std::max<size_t>(256, ((totalPaths + targetChunks - 1) / targetChunks + 63) & ~size_t(63));
            return std::min(chunkSize, scaled);
        }

        void ExecuteIncrementalParallel(const IncrementalRunner_& runner,
                                        const XvaEvaluationConfig_& config,
                                        const Vector_<NettingSetGrouping_>& combGroupings,
                                        const Vector_<NettingSetGrouping_>& baseGroupings,
                                        const Vector_<std::optional<Date_>>& combMat,
                                        const Vector_<std::optional<Date_>>& baseMat,
                                        size_t nAll,
                                        size_t nBase,
                                        size_t totalPaths,
                                        size_t workChunk,
                                        size_t nChunks,
                                        StreamingXvaAggregator_* combinedAgg,
                                        std::optional<StreamingXvaAggregator_>* baseAgg,
                                        IncrementalPairedStats_* pairedStats) {
            std::vector<std::unique_ptr<StreamingXvaAggregator_>> combParts(nChunks), baseParts(nChunks);
            std::vector<IncrementalPairedStats_> statParts(nChunks, IncrementalPairedStats_(combinedAgg->NumNettingSets()));
            ThreadPool_::GetInstance()->ParallelFor(
                nChunks,
                [&](size_t begin, size_t end) {
                    for (size_t c = begin; c < end; ++c) {
                        const size_t offset = c * workChunk;
                        const size_t count = std::min(workChunk, totalPaths - offset);
                        combParts[c] = std::make_unique<StreamingXvaAggregator_>(config, combGroupings, count, nAll, combMat, totalPaths);
                        if (nBase > 0)
                            baseParts[c] = std::make_unique<StreamingXvaAggregator_>(config, baseGroupings, count, nBase, baseMat, totalPaths);
                        runner.EvaluateOneChunk(offset, count, combParts[c].get(), baseParts[c].get(), &statParts[c]);
                    }
                },
                1U);
            for (size_t c = 0; c < nChunks; ++c) {
                combinedAgg->MergeFrom(*combParts[c], c * workChunk);
                if (baseAgg->has_value())
                    (*baseAgg)->MergeFrom(*baseParts[c], c * workChunk);
                pairedStats->MergeFrom(statParts[c]);
            }
        }

        void RunIncrementalSerial(const IncrementalRunner_& runner,
                                  size_t totalPaths,
                                  size_t workChunk,
                                  StreamingXvaAggregator_* combinedAgg,
                                  std::optional<StreamingXvaAggregator_>* baseAgg,
                                  IncrementalPairedStats_* pairedStats) {
            StreamingXvaAggregator_* basePtr = baseAgg->has_value() ? &(**baseAgg) : nullptr;
            for (size_t offset = 0; offset < totalPaths; offset += workChunk)
                runner.EvaluateOneChunk(offset, std::min(workChunk, totalPaths - offset), combinedAgg, basePtr, pairedStats);
        }

        std::optional<LinearRevaluator_> BuildOptionalSeparateMarginReval(const GsrPathEngine_& engine,
                                                                          const Vector_<XvaTrade_>& allTrades,
                                                                          const XvaEvaluationConfig_& config,
                                                                          const std::optional<PaymentBoundary_>& distinctBoundary,
                                                                          bool useDualBoundary) {
            std::optional<LinearRevaluator_> out;
            if (distinctBoundary.has_value() && !useDualBoundary)
                out.emplace(engine, allTrades, config.clockGrid_.observationDates_, *distinctBoundary);
            return out;
        }

        IncrementalXvaResult_ RunIncrementalEngine(const GsrPathEngine_& engine,
                                                   const Vector_<XvaTrade_>& baseTrades,
                                                   const Vector_<XvaTrade_>& allTrades,
                                                   const XvaEvaluationConfig_& config) {
            REQUIRE(engine.EvaluationDate() == config.clockGrid_.valuationDate_,
                    "InvalidXvaConfig: model evaluation date does not match clockGrid valuation date");
            const size_t nBase = baseTrades.size();
            const size_t nAll = allTrades.size();
            const auto combinedGroupings = BuildNettingSetGroupings(allTrades);
            const auto combinedMaturities = InferGroupingMaturities(allTrades, combinedGroupings);
            const Vector_<NettingSetGrouping_> baseGroupings = nBase > 0 ? BuildNettingSetGroupings(baseTrades) : Vector_<NettingSetGrouping_>{};
            const auto baseMaturities = InferGroupingMaturities(baseTrades, baseGroupings);
            const auto combinedToBaseNs = MapCombinedToBaseNettingSets(combinedGroupings, baseGroupings);

            const LinearRevaluator_ revaluator(engine, allTrades, config.clockGrid_.observationDates_, config.paymentBoundary_);
            StreamingXvaAggregator_ combinedAgg(config, combinedGroupings, config.simulation_.nPaths_, nAll, combinedMaturities);
            std::optional<StreamingXvaAggregator_> baseAgg;
            if (nBase > 0)
                baseAgg.emplace(config, baseGroupings, config.simulation_.nPaths_, nBase, baseMaturities);
            const auto distinctBoundary = ResolveIncrementalMarginBoundary(config, combinedAgg);
            const bool useDualBoundary = distinctBoundary.has_value() && config.paymentBoundary_ == PaymentBoundary_::Value_::PrePayment &&
                                         *distinctBoundary == PaymentBoundary_::Value_::PostPayment;
            const auto separateMarginReval = BuildOptionalSeparateMarginReval(engine, allTrades, config, distinctBoundary, useDualBoundary);

            const size_t totalPaths = config.simulation_.nPaths_;
            const size_t workChunk = ComputeIncrementalWorkChunk(totalPaths, config.simulation_.chunkSize_);
            const size_t nChunks = (totalPaths + workChunk - 1) / workChunk;
            const size_t nBaseNs = baseAgg.has_value() ? baseAgg->NumNettingSets() : 0;
            const IncrementalRunner_ runner{engine, revaluator, separateMarginReval, useDualBoundary, config, combinedToBaseNs, nAll,
                                            config.clockGrid_.observationDates_.size(), combinedAgg.NumNettingSets(), nBaseNs};
            IncrementalPairedStats_ pairedStats(combinedAgg.NumNettingSets());

            if (ShouldUseXvaParallel(nChunks))
                ExecuteIncrementalParallel(runner, config, combinedGroupings, baseGroupings, combinedMaturities, baseMaturities, nAll, nBase,
                                           totalPaths, workChunk, nChunks, &combinedAgg, &baseAgg, &pairedStats);
            else
                RunIncrementalSerial(runner, totalPaths, workChunk, &combinedAgg, &baseAgg, &pairedStats);
            return FinalizeIncrementalResult(engine.Identity(), config, ExtractTradeIds(allTrades), ExtractTradeIds(baseTrades), combinedToBaseNs,
                                             pairedStats, &combinedAgg, &baseAgg);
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
