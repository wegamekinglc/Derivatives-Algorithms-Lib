#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/risk/xva/snapshot.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        struct RunningStatsPair_ {
            size_t count_ = 0;
            double mean_ = 0.0;
            double m2_ = 0.0;

            void Add(double x) {
                ++count_;
                const double d = x - mean_;
                mean_ += d / static_cast<double>(count_);
                m2_ += d * (x - mean_);
            }

            void MergeFrom(const RunningStatsPair_& o) {
                if (o.count_ == 0)
                    return;
                if (count_ == 0) {
                    *this = o;
                    return;
                }
                const size_t tot = count_ + o.count_;
                const double d = o.mean_ - mean_;
                mean_ += d * (static_cast<double>(o.count_) / static_cast<double>(tot));
                m2_ += o.m2_ + d * d * (static_cast<double>(count_) * static_cast<double>(o.count_) / static_cast<double>(tot));
                count_ = tot;
            }

            [[nodiscard]] double StdError() const {
                if (count_ <= 1)
                    return 0.0;
                return std::sqrt(std::max(0.0, m2_ / static_cast<double>(count_ - 1)) / static_cast<double>(count_));
            }
        };

        struct CreditWeightsPack_ {
            Vector_<> cvaW_, dvaW_, cvaProbs_, dvaProbs_;
            double cvaLgd_ = 0.0, dvaLgd_ = 0.0, signScale_ = -1.0;
        };

        void AccumulatePartyCreditWeights(const SurvivalCurve_* primary,
                                          const SurvivalCurve_* other,
                                          const XvaEvaluationConfig_& cfg,
                                          double scaleLgd,
                                          Vector_<>* periodProbs,
                                          Vector_<>* obsW) {
            if (primary == nullptr)
                return;
            const auto& co = cfg.clockGrid_.closeoutDateIndex_;
            const double rho = cfg.integrationRightWeight_;
            *periodProbs = ComputeIntervalDefaultProbabilities(*primary, other, cfg.clockGrid_.defaultGrid_, cfg.defaultWeightMode_);
            for (size_t k = 0; k < periodProbs->size(); ++k) {
                const double term = scaleLgd * (*periodProbs)[k];
                (*obsW)[co[k]] += (1.0 - rho) * term;
                (*obsW)[co[k + 1]] += rho * term;
            }
        }

        CreditWeightsPack_ ComputeCreditWeightsPack(const XvaEvaluationConfig_& cfg) {
            CreditWeightsPack_ out;
            const size_t nObs = cfg.clockGrid_.observationDates_.size();
            out.cvaW_ = Vector_<>(nObs, 0.0);
            out.dvaW_ = Vector_<>(nObs, 0.0);
            out.cvaLgd_ = cfg.counterpartyCredit_.has_value() ? (1.0 - cfg.counterpartyCredit_->recoveryRate_) : 0.0;
            out.dvaLgd_ = cfg.ownCredit_.has_value() ? (1.0 - cfg.ownCredit_->recoveryRate_) : 0.0;
            out.signScale_ = cfg.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
            if (cfg.clockGrid_.defaultGrid_.size() < 2)
                return out;
            const SurvivalCurve_* cC = cfg.counterpartyCredit_.has_value() ? &cfg.counterpartyCredit_->survivalCurve_ : nullptr;
            const SurvivalCurve_* cO = cfg.ownCredit_.has_value() ? &cfg.ownCredit_->survivalCurve_ : nullptr;
            AccumulatePartyCreditWeights(cC, cO, cfg, out.signScale_ * out.cvaLgd_, &out.cvaProbs_, &out.cvaW_);
            AccumulatePartyCreditWeights(cO, cC, cfg, out.signScale_ * out.dvaLgd_, &out.dvaProbs_, &out.dvaW_);
            return out;
        }

        void EvaluateChunkMtmByBoundary(const LinearRevaluator_& reval,
                                        const GsrPathChunk_& chunk,
                                        PaymentBoundary_ closeBoundary,
                                        bool dualBoundary,
                                        Vector_<>* closeMtm,
                                        Vector_<>* marginMtm) {
            if (!dualBoundary) {
                reval.EvaluateChunk(chunk, closeMtm);
                return;
            }
            if (closeBoundary == PaymentBoundary_::Value_::PrePayment)
                reval.EvaluateChunkDualBoundary(chunk, closeMtm, marginMtm);
            else
                reval.EvaluateChunkDualBoundary(chunk, marginMtm, closeMtm);
        }

        std::optional<PaymentBoundary_> ResolveDistinctMarginBoundary(const XvaEvaluationConfig_& cfg) {
            std::optional<PaymentBoundary_> distinct;
            for (const auto& csa : cfg.csaAgreements_) {
                if (csa.marginCallBoundary_ == cfg.paymentBoundary_)
                    continue;
                REQUIRE(!distinct.has_value() || *distinct == csa.marginCallBoundary_,
                        "InvalidXvaConfig: mixed PrePayment and PostPayment CSA marginCallBoundary values are unsupported");
                distinct = csa.marginCallBoundary_;
            }
            return distinct;
        }

        void ExtractChunkObsDiscountFactors(const GsrPathChunk_& chunk, const Vector_<size_t>& obsSimIdx, Vector_<>* discOut) {
            const size_t nObs = obsSimIdx.size();
            const size_t count = chunk.pathCount_;
            discOut->Resize(count * nObs);
            for (size_t p = 0; p < count; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    (*discOut)[p * nObs + o] = chunk.LogNumeraire(p, obsSimIdx[o]);
            BatchNegExp(discOut->data(), discOut->data(), count * nObs);
        }

        void ApplyCsaChunk(size_t count,
                           size_t nObs,
                           const Vector_<>& marginMtm,
                           const CsaTerms_& terms,
                           const CsaScheduleMap_& sched,
                           const Vector_<>* fxRates,
                           Vector_<>* effCollOut) {
            effCollOut->Resize(count * nObs);
            Vector_<> settledBuf(nObs), effBuf(nObs);
            for (size_t p = 0; p < count; ++p) {
                const double* fxPtr = fxRates != nullptr ? &(*fxRates)[p * nObs] : nullptr;
                EvaluatePathCollateral(terms, sched, &marginMtm[p * nObs], fxPtr, nObs, &settledBuf, &effBuf);
                std::copy(effBuf.begin(), effBuf.end(), effCollOut->begin() + static_cast<ptrdiff_t>(p * nObs));
            }
        }

        Vector_<String_> ExtractTradeIdsSnap(const Vector_<XvaTrade_>& trades) {
            Vector_<String_> ids;
            ids.reserve(trades.size());
            for (const auto& t : trades)
                ids.push_back(t.tradeId_);
            return ids;
        }

        void InitSnapshotLayout(const GsrPathEngine_& engine,
                                const Handle_<ModelData_>& modelHandle,
                                const Vector_<NettingSetGrouping_>& groupings,
                                const Vector_<std::optional<Date_>>& nsMats,
                                const XvaEvaluationConfig_& config,
                                NettingSetSnapshot_* snap,
                                Vector_<const CsaTerms_*>* nsCsa,
                                Vector_<CsaScheduleMap_>* nsCsaSched) {
            const size_t nObs = config.clockGrid_.observationDates_.size();
            const size_t nPaths = config.simulation_.nPaths_;
            const size_t nSim = engine.SimDates().size();
            const size_t nF = engine.NumFactors();
            const size_t nNs = groupings.size();
            snap->identity_ = engine.Identity();
            snap->config_ = config;
            snap->model_ = modelHandle;
            snap->simDates_ = engine.SimDates();
            snap->observationDates_ = config.clockGrid_.observationDates_;
            snap->numPaths_ = nPaths;
            snap->numFactors_ = nF;
            snap->pathStates_.Resize(nPaths * nSim * nF);
            snap->pathLogNumeraire_.Resize(nPaths * nSim);
            snap->obsDiscountFactors_.Resize(nPaths * nObs);
            snap->nettingSetIds_.Resize(nNs);
            snap->nettingSetFinalMaturity_ = nsMats;
            snap->baseNsCloseoutMtm_.Resize(nNs);
            snap->baseNsMarginMtm_.Resize(nNs);
            snap->baseNsCsaFx_.Resize(nNs);
            snap->baseNsPosExp_.Resize(nNs);
            snap->baseNsNegExp_.Resize(nNs);
            snap->baseNsPathCva_.Resize(nNs);
            snap->baseNsPathDva_.Resize(nNs);
            snap->basePortPathCva_.Resize(nPaths);
            snap->basePortPathDva_.Resize(nPaths);
            snap->basePortPosExp_ = Vector_<>(nPaths * nObs, 0.0);
            snap->basePortNegExp_ = Vector_<>(nPaths * nObs, 0.0);

            std::map<String_, const CsaTerms_*> csaByNs;
            for (const auto& csa : config.csaAgreements_)
                csaByNs.emplace(csa.nettingSetId_, &csa);
            *nsCsa = Vector_<const CsaTerms_*>(nNs, nullptr);
            nsCsaSched->Resize(nNs);
            for (size_t g = 0; g < nNs; ++g) {
                snap->nettingSetIds_[g] = groupings[g].nettingSetId_;
                snap->nettingSetIndex_.emplace(groupings[g].nettingSetId_, g);
                snap->baseNsCloseoutMtm_[g].Resize(nPaths * nObs);
                snap->baseNsPosExp_[g].Resize(nPaths * nObs);
                snap->baseNsNegExp_[g].Resize(nPaths * nObs);
                snap->baseNsPathCva_[g].Resize(nPaths);
                snap->baseNsPathDva_[g].Resize(nPaths);
                const auto it = csaByNs.find(groupings[g].nettingSetId_);
                if (it != csaByNs.end()) {
                    (*nsCsa)[g] = it->second;
                    (*nsCsaSched)[g] = BuildCsaScheduleMap(config.clockGrid_, *it->second, nsMats[g]);
                    if (it->second->marginCallBoundary_ != config.paymentBoundary_)
                        snap->baseNsMarginMtm_[g].Resize(nPaths * nObs);
                    if (it->second->fxSpec_.has_value())
                        snap->baseNsCsaFx_[g].Resize(nPaths * nObs);
                }
            }
        }

        void SumTradesIntoNsBuffer(size_t count,
                                   size_t nObs,
                                   size_t nTrades,
                                   const Vector_<size_t>& tradeIndices,
                                   const Vector_<>& tradeMtm,
                                   Vector_<>* nsBuf) {
            nsBuf->Resize(count * nObs);
            for (size_t p = 0; p < count; ++p)
                for (size_t o = 0; o < nObs; ++o) {
                    double s = 0.0;
                    const size_t rowBase = (p * nObs + o) * nTrades;
                    for (const size_t idx : tradeIndices)
                        s += tradeMtm[rowBase + idx];
                    (*nsBuf)[p * nObs + o] = s;
                }
        }

        void StoreChunkNsIntoSnapshot(size_t g,
                                      size_t pStart,
                                      size_t count,
                                      size_t nObs,
                                      const Vector_<>& nsMtmBuf,
                                      const Vector_<>& effCollBuf,
                                      bool hasCsa,
                                      const Vector_<>& discBuf,
                                      const CreditWeightsPack_& cw,
                                      NettingSetSnapshot_* snap) {
            for (size_t p = 0; p < count; ++p) {
                double nsCvaP = 0.0, nsDvaP = 0.0;
                for (size_t o = 0; o < nObs; ++o) {
                    const size_t loc = p * nObs + o;
                    const size_t glob = (pStart + p) * nObs + o;
                    const double u = nsMtmBuf[loc] - (hasCsa ? effCollBuf[loc] : 0.0);
                    const double pos = std::max(u, 0.0);
                    const double neg = std::min(u, 0.0);
                    snap->baseNsPosExp_[g][glob] = pos;
                    snap->baseNsNegExp_[g][glob] = neg;
                    snap->basePortPosExp_[glob] += pos;
                    snap->basePortNegExp_[glob] += neg;
                    nsCvaP += cw.cvaW_[o] * discBuf[loc] * pos;
                    nsDvaP += cw.dvaW_[o] * discBuf[loc] * neg;
                }
                snap->baseNsPathCva_[g][pStart + p] = nsCvaP;
                snap->baseNsPathDva_[g][pStart + p] = nsDvaP;
                snap->basePortPathCva_[pStart + p] += nsCvaP;
                snap->basePortPathDva_[pStart + p] += nsDvaP;
            }
        }

        struct SnapshotChunkCtx_ {
            const GsrPathEngine_& engine_;
            const LinearRevaluator_& reval_;
            const Vector_<XvaTrade_>& baseTrades_;
            const Vector_<NettingSetGrouping_>& groupings_;
            const Vector_<const CsaTerms_*>& nsCsa_;
            const Vector_<CsaScheduleMap_>& nsCsaSched_;
            const Vector_<size_t>& obsSimIdx_;
            const CreditWeightsPack_& cw_;
            const XvaEvaluationConfig_& config_;
            bool dualBoundary_ = false;
        };

        struct SnapshotScratch_ {
            GsrPathChunk_ chunk_;
            Vector_<> tradeMtm_, marginTradeMtm_, discBuf_, nsMtmBuf_, nsMgnBuf_, effCollBuf_;
            Vector_<Vector_<>> fxChunkBufs_;
            Vector_<const Vector_<>*> fxPtrs_;
        };

        void StoreChunkNsSnapshotOne(const SnapshotChunkCtx_& ctx,
                                     size_t g,
                                     size_t pStart,
                                     size_t count,
                                     const Vector_<>* fxPtr,
                                     SnapshotScratch_* sc,
                                     NettingSetSnapshot_* snap) {
            const size_t nObs = ctx.obsSimIdx_.size();
            SumTradesIntoNsBuffer(count, nObs, ctx.baseTrades_.size(), ctx.groupings_[g].tradeIndices_, sc->tradeMtm_, &sc->nsMtmBuf_);
            std::copy(sc->nsMtmBuf_.begin(), sc->nsMtmBuf_.end(), snap->baseNsCloseoutMtm_[g].begin() + static_cast<ptrdiff_t>(pStart * nObs));
            const Vector_<>* mgnPtr = &sc->nsMtmBuf_;
            if (ctx.nsCsa_[g] != nullptr && ctx.nsCsa_[g]->marginCallBoundary_ != ctx.config_.paymentBoundary_) {
                SumTradesIntoNsBuffer(count, nObs, ctx.baseTrades_.size(), ctx.groupings_[g].tradeIndices_, sc->marginTradeMtm_, &sc->nsMgnBuf_);
                std::copy(sc->nsMgnBuf_.begin(), sc->nsMgnBuf_.end(), snap->baseNsMarginMtm_[g].begin() + static_cast<ptrdiff_t>(pStart * nObs));
                mgnPtr = &sc->nsMgnBuf_;
            }
            if (ctx.nsCsa_[g] != nullptr)
                ApplyCsaChunk(count, nObs, *mgnPtr, *ctx.nsCsa_[g], ctx.nsCsaSched_[g], fxPtr, &sc->effCollBuf_);
            StoreChunkNsIntoSnapshot(g, pStart, count, nObs, sc->nsMtmBuf_, sc->effCollBuf_, ctx.nsCsa_[g] != nullptr, sc->discBuf_, ctx.cw_, snap);
        }

        void ProcessSnapshotChunk(const SnapshotChunkCtx_& ctx,
                                  size_t pStart,
                                  size_t count,
                                  SnapshotScratch_* sc,
                                  StreamingXvaAggregator_* chunkAgg,
                                  NettingSetSnapshot_* snap) {
            const size_t nObs = ctx.obsSimIdx_.size();
            const size_t nSim = ctx.engine_.SimDates().size();
            const size_t nF = ctx.engine_.NumFactors();
            const size_t nNs = ctx.groupings_.size();
            sc->fxChunkBufs_.Resize(nNs);
            sc->fxPtrs_ = Vector_<const Vector_<>*>(nNs, nullptr);

            ctx.engine_.GenerateChunk(pStart, count, &sc->chunk_);
            std::copy(sc->chunk_.states_.begin(), sc->chunk_.states_.end(),
                      snap->pathStates_.begin() + static_cast<ptrdiff_t>(pStart * nSim * nF));
            std::copy(sc->chunk_.logNumeraires_.begin(), sc->chunk_.logNumeraires_.end(),
                      snap->pathLogNumeraire_.begin() + static_cast<ptrdiff_t>(pStart * nSim));
            ExtractChunkObsDiscountFactors(sc->chunk_, ctx.obsSimIdx_, &sc->discBuf_);
            std::copy(sc->discBuf_.begin(), sc->discBuf_.end(), snap->obsDiscountFactors_.begin() + static_cast<ptrdiff_t>(pStart * nObs));
            if (!ctx.baseTrades_.empty())
                EvaluateChunkMtmByBoundary(ctx.reval_, sc->chunk_, ctx.config_.paymentBoundary_, ctx.dualBoundary_, &sc->tradeMtm_,
                                           &sc->marginTradeMtm_);
            for (size_t g = 0; g < nNs; ++g) {
                if (ctx.nsCsa_[g] != nullptr && ctx.nsCsa_[g]->fxSpec_.has_value()) {
                    SimulateCollateralFxChunk(ctx.engine_, sc->chunk_, ctx.config_.clockGrid_.observationDates_, *ctx.nsCsa_[g]->fxSpec_,
                                              &sc->fxChunkBufs_[g]);
                    std::copy(sc->fxChunkBufs_[g].begin(), sc->fxChunkBufs_[g].end(),
                              snap->baseNsCsaFx_[g].begin() + static_cast<ptrdiff_t>(pStart * nObs));
                    sc->fxPtrs_[g] = &sc->fxChunkBufs_[g];
                }
            }
            chunkAgg->ConsumeChunk(count, ctx.baseTrades_.size(), sc->tradeMtm_, ctx.dualBoundary_ ? sc->marginTradeMtm_ : sc->tradeMtm_,
                                   sc->discBuf_, sc->fxPtrs_);
            for (size_t g = 0; g < nNs; ++g)
                StoreChunkNsSnapshotOne(ctx, g, pStart, count, sc->fxPtrs_[g], sc, snap);
        }

        size_t ComputeCacheCappedChunk(size_t userChunk, size_t nObs, size_t nTrades) {
            const size_t bytesPerPath = std::max<size_t>(1, nObs * std::max<size_t>(1, nTrades)) * sizeof(double);
            const size_t memCapPaths = std::max<size_t>(64, ((4U * 1024U * 1024U) / bytesPerPath) & ~size_t(63));
            return std::min(userChunk, memCapPaths);
        }

        void RunSnapshotBuildTasks(const SnapshotChunkCtx_& ctx,
                                   const Vector_<std::optional<Date_>>& nsMats,
                                   size_t nPaths,
                                   size_t subChunk,
                                   StreamingXvaAggregator_* masterAgg,
                                   NettingSetSnapshot_* snap) {
            const size_t nThreads = ThreadPool_::GetInstance()->NumThreads();
            const size_t nTasks = std::max<size_t>(1, std::min<size_t>(nThreads * 2, std::max<size_t>(1, nPaths / 128)));
            const size_t taskPaths = (nPaths + nTasks - 1) / nTasks;
            std::vector<std::unique_ptr<StreamingXvaAggregator_>> taskAggs(nTasks);
            std::vector<size_t> taskOffsets(nTasks, 0);
            const auto runRange = [&](size_t begin, size_t end) {
                SnapshotScratch_ sc;
                for (size_t t = begin; t < end; ++t) {
                    const size_t tStart = t * taskPaths;
                    if (tStart >= nPaths)
                        continue;
                    const size_t tCount = std::min(taskPaths, nPaths - tStart);
                    taskOffsets[t] = tStart;
                    auto part = std::make_unique<StreamingXvaAggregator_>(ctx.config_, ctx.groupings_, tCount, ctx.baseTrades_.size(), nsMats,
                                                                          nPaths);
                    for (size_t off = 0; off < tCount; off += subChunk)
                        ProcessSnapshotChunk(ctx, tStart + off, std::min(subChunk, tCount - off), &sc, part.get(), snap);
                    taskAggs[t] = std::move(part);
                }
            };
            if (ShouldUseXvaParallel(nTasks))
                ThreadPool_::GetInstance()->ParallelFor(nTasks, runRange, 1U);
            else
                runRange(0, nTasks);
            for (size_t t = 0; t < nTasks; ++t)
                if (taskAggs[t])
                    masterAgg->MergeFrom(*taskAggs[t], taskOffsets[t]);
        }

        Vector_<Date_> CollectSnapshotReqDates(const Vector_<XvaTrade_>& baseTrades,
                                               const Vector_<Date_>& obsDates,
                                               const Date_& valDate,
                                               const Vector_<Date_>& extraSimDates) {
            Vector_<Date_> reqDates = CollectRequiredSimulationDates(baseTrades, obsDates, valDate);
            for (const Date_& d : extraSimDates)
                if (d >= valDate)
                    reqDates.push_back(d);
            std::sort(reqDates.begin(), reqDates.end());
            reqDates.erase(std::unique(reqDates.begin(), reqDates.end()), reqDates.end());
            return reqDates;
        }

        Vector_<std::optional<Date_>> InferAllNsFinalMaturities(const Vector_<XvaTrade_>& baseTrades, const Vector_<NettingSetGrouping_>& groupings) {
            Vector_<std::optional<Date_>> nsMats(groupings.size());
            for (size_t g = 0; g < groupings.size(); ++g) {
                const Date_ m = InferNettingSetFinalMaturity(baseTrades, groupings[g].tradeIndices_);
                if (m.IsValid())
                    nsMats[g] = m;
            }
            return nsMats;
        }

        template <class ModelDataT_>
        NettingSetSnapshot_ BuildGsrSnapshotImpl(const ModelDataT_& model,
                                                 const Handle_<ModelData_>& modelHandle,
                                                 const Vector_<XvaTrade_>& baseTrades,
                                                 const XvaEvaluationConfig_& config,
                                                 const Vector_<Date_>& extraSimDates) {
            config.Validate();
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nPaths = config.simulation_.nPaths_;
            const GsrPathEngine_ engine(model, CollectSnapshotReqDates(baseTrades, obsDates, config.clockGrid_.valuationDate_, extraSimDates),
                                        config.simulation_, config.paymentBoundary_);
            const auto groupings = BuildNettingSetGroupings(baseTrades);
            const auto nsMats = InferAllNsFinalMaturities(baseTrades, groupings);
            NettingSetSnapshot_ snap;
            Vector_<const CsaTerms_*> nsCsa;
            Vector_<CsaScheduleMap_> nsCsaSched;
            InitSnapshotLayout(engine, modelHandle, groupings, nsMats, config, &snap, &nsCsa, &nsCsaSched);

            const CreditWeightsPack_ cw = ComputeCreditWeightsPack(config);
            Vector_<size_t> obsSimIdx(obsDates.size());
            for (size_t o = 0; o < obsDates.size(); ++o)
                obsSimIdx[o] = engine.DateIndex(obsDates[o]);
            const LinearRevaluator_ reval(engine, baseTrades, obsDates, config.paymentBoundary_);
            const SnapshotChunkCtx_ ctx{engine, reval, baseTrades, groupings, nsCsa, nsCsaSched, obsSimIdx, cw, config,
                                        ResolveDistinctMarginBoundary(config).has_value()};

            const size_t subChunk = ComputeCacheCappedChunk(config.simulation_.chunkSize_, obsDates.size(), baseTrades.size());
            StreamingXvaAggregator_ masterAgg(config, groupings, nPaths, baseTrades.size(), nsMats);
            RunSnapshotBuildTasks(ctx, nsMats, nPaths, subChunk, &masterAgg, &snap);
            snap.baseResult_ = masterAgg.Finalize(engine.Identity(), ExtractTradeIdsSnap(baseTrades));
            return snap;
        }

        GsrPathEngine_ MakeEngineFromModelHandle(const Handle_<ModelData_>& model,
                                                 const Vector_<Date_>& simDates,
                                                 const XvaSimulationSettings_& sim,
                                                 PaymentBoundary_ boundary) {
            if (const auto* g1 = dynamic_cast<const GSRModelData_*>(model.get()))
                return GsrPathEngine_(*g1, simDates, sim, boundary);
            if (const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
                return GsrPathEngine_(*gm, simDates, sim, boundary);
            THROW("UnsupportedSnapshotModel: expected GSRModelData_ or MultiFactorGSRModelData_");
        }

        void ValidateCandidateDatesInSnapshot(const NettingSetSnapshot_& snap, const Vector_<XvaTrade_>& candidateTrades) {
            const auto req = CollectRequiredSimulationDates(candidateTrades, snap.observationDates_, snap.config_.clockGrid_.valuationDate_);
            for (const Date_& d : req) {
                REQUIRE(std::binary_search(snap.simDates_.begin(), snap.simDates_.end(), d),
                        "InvalidSnapshotIncremental: candidate fixing/simulation date not found in snapshot.simDates_; "
                        "pass extraSimulationDates to BuildGsrNettingSetSnapshot or use EvaluateIncrementalGsrPortfolioXva");
            }
        }

        // -------------------- Gauss-Legendre & 1D Smooth CSA Reverse Pass for Aumann-Shapley --------------------

        void ComputeGaussLegendreUnitInterval(size_t order, Vector_<>* nodes, Vector_<>* weights) {
            REQUIRE(order >= 1, "InvalidQuadratureOrder");
            nodes->Resize(order);
            weights->Resize(order);
            const size_t half = (order + 1) / 2;
            constexpr double PI = 3.1415926535897932384626433832795;
            for (size_t i = 0; i < half; ++i) {
                double z = std::cos(PI * (static_cast<double>(i) + 0.75) / (static_cast<double>(order) + 0.5));
                double pp = 0.0;
                for (int it = 0; it < 30; ++it) {
                    double p1 = 1.0, p2 = 0.0;
                    for (size_t j = 1; j <= order; ++j) {
                        const double p3 = p2;
                        p2 = p1;
                        p1 = ((2.0 * static_cast<double>(j) - 1.0) * z * p2 - (static_cast<double>(j) - 1.0) * p3) / static_cast<double>(j);
                    }
                    pp = static_cast<double>(order) * (z * p1 - p2) / (z * z - 1.0);
                    const double dz = p1 / pp;
                    z -= dz;
                    if (std::abs(dz) < 1e-15)
                        break;
                }
                const double w = 1.0 / ((1.0 - z * z) * pp * pp);
                (*nodes)[i] = 0.5 * (1.0 - z);
                (*nodes)[order - 1 - i] = 0.5 * (1.0 + z);
                (*weights)[i] = w;
                (*weights)[order - 1 - i] = w;
            }
        }

        struct SmoothPosDeriv_ {
            double val_ = 0.0;
            double dVal_ = 0.0;
        };

        SmoothPosDeriv_ EvalSmoothPosDeriv(double x, double eps) {
            if (eps <= 0.0)
                return {x > 0.0 ? x : 0.0, x > 0.0 ? 1.0 : 0.0};
            if (x >= eps)
                return {x, 1.0};
            if (x <= -eps)
                return {0.0, 0.0};
            const double sh = x + eps;
            return {(sh * sh) / (4.0 * eps), sh / (2.0 * eps)};
        }

        SmoothPosDeriv_ EvalSmoothStepDeriv(double x, double eps) {
            if (eps <= 0.0)
                return {x >= 0.0 ? 1.0 : 0.0, 0.0};
            if (x >= eps)
                return {1.0, 0.0};
            if (x <= -eps)
                return {0.0, 0.0};
            const double u = (x + eps) / (2.0 * eps);
            return {u * u * (3.0 - 2.0 * u), 6.0 * u * (1.0 - u) / (2.0 * eps)};
        }

        struct SmoothCsaRayState_ {
            Vector_<> settled_, dSettledDMargin_, dSettledDPrev_;
        };

        void EvalSmoothCsaCallStep(double mCsa,
                                   double fx,
                                   double prev,
                                   const CsaTerms_& terms,
                                   bool postMat,
                                   double csaEps,
                                   double* curOut,
                                   double* dMOut,
                                   double* dPrevOut) {
            const auto pPos = EvalSmoothPosDeriv(mCsa - terms.counterpartyThreshold_, csaEps);
            const auto pNeg = EvalSmoothPosDeriv(-(mCsa + terms.ownThreshold_), csaEps);
            const double target = pPos.val_ - pNeg.val_ + terms.independentAmount_;
            const double dTargetDM = pPos.dVal_ + pNeg.dVal_;
            const bool zeroInside = terms.insideThresholdPolicy_ == InsideThresholdPolicy_::Value_::ZeroInsideThreshold &&
                                    mCsa < terms.counterpartyThreshold_ && mCsa > -terms.ownThreshold_;
            if ((postMat && terms.waiveMtaOnMaturityRelease_) || zeroInside) {
                *curOut = target;
                *dMOut = dTargetDM / fx;
                *dPrevOut = 0.0;
                return;
            }
            const double delta = target - prev;
            const double mta = delta > 0.0 ? terms.counterpartyMta_ : terms.ownMta_;
            const auto gate = EvalSmoothStepDeriv(std::abs(delta) - mta, csaEps);
            const double dCurDDelta = gate.val_ + gate.dVal_ * (delta >= 0.0 ? 1.0 : -1.0) * delta;
            *curOut = prev + gate.val_ * delta;
            *dMOut = dCurDDelta * dTargetDM / fx;
            *dPrevOut = 1.0 - dCurDDelta;
        }

        SmoothCsaRayState_ ForwardSmoothCsaRay(const double* marginMtm,
                                               const double* fxObs,
                                               const CsaTerms_& terms,
                                               const CsaScheduleMap_& sched,
                                               size_t nObs,
                                               double s,
                                               double csaEps) {
            SmoothCsaRayState_ st{Vector_<>(nObs, 0.0), Vector_<>(nObs, 0.0), Vector_<>(nObs, 1.0)};
            double prev = terms.initialBalance_;
            for (size_t o = 0; o < nObs; ++o) {
                if (!sched.isMarginCallObs_[o]) {
                    st.settled_[o] = prev;
                    continue;
                }
                const double fx = fxObs != nullptr ? fxObs[o] : 1.0;
                EvalSmoothCsaCallStep((s * marginMtm[o]) / fx, fx, prev, terms, sched.isPostMaturityCall_[o], csaEps, &st.settled_[o],
                                      &st.dSettledDMargin_[o], &st.dSettledDPrev_[o]);
                prev = st.settled_[o];
            }
            return st;
        }

        struct RayBackpropInput_ {
            const double* closeMtm_;
            const double* discFactors_;
            const double* fxObs_;
            const CsaTerms_& terms_;
            const CsaScheduleMap_& sched_;
            const SmoothCsaRayState_& ray_;
            double s_;
            double wQuad_;
        };

        void SeedRaySideObsAdjoints(const RayBackpropInput_& in,
                                    const Vector_<>& obsW,
                                    bool isCva,
                                    Vector_<>* gClose,
                                    Vector_<>* adjSettled) {
            const double sideSign = isCva ? 1.0 : -1.0;
            for (size_t o = 0; o < obsW.size(); ++o) {
                if (obsW[o] == 0.0)
                    continue;
                const double fx = in.fxObs_ != nullptr ? in.fxObs_[o] : 1.0;
                const auto effIdx = in.sched_.effectiveCallObsIndex_[o];
                const double effColl = (effIdx.has_value() ? in.ray_.settled_[*effIdx] : in.terms_.initialBalance_) * fx;
                if (sideSign * (in.s_ * in.closeMtm_[o] - effColl) <= 0.0)
                    continue;
                const double dU = in.wQuad_ * obsW[o] * in.discFactors_[o];
                (*gClose)[o] += dU;
                if (effIdx.has_value())
                    (*adjSettled)[*effIdx] -= dU * fx;
            }
        }

        void BackpropSmoothCsaRaySide(const RayBackpropInput_& in,
                                      const Vector_<>& obsW,
                                      bool isCva,
                                      Vector_<>* gClose,
                                      Vector_<>* gMgn) {
            const size_t nObs = obsW.size();
            Vector_<> adjSettled(nObs, 0.0);
            SeedRaySideObsAdjoints(in, obsW, isCva, gClose, &adjSettled);
            double carryAdj = 0.0;
            for (size_t o = nObs; o-- > 0;) {
                const double totAdj = adjSettled[o] + carryAdj;
                if (in.sched_.isMarginCallObs_[o])
                    (*gMgn)[o] += totAdj * in.ray_.dSettledDMargin_[o];
                carryAdj = totAdj * in.ray_.dSettledDPrev_[o];
            }
        }

        struct RayGrads_ {
            Vector_<> closeCva_, marginCva_, closeDva_, marginDva_;
        };

        void AccumulateAumannShapleyRayGrad(const double* closeMtm,
                                            const double* marginMtm,
                                            const double* discFactors,
                                            const double* fxObs,
                                            const CsaTerms_& terms,
                                            const CsaScheduleMap_& sched,
                                            const CreditWeightsPack_& cw,
                                            double s,
                                            double wQuad,
                                            double csaEps,
                                            RayGrads_* grads) {
            const SmoothCsaRayState_ ray = ForwardSmoothCsaRay(marginMtm, fxObs, terms, sched, cw.cvaW_.size(), s, csaEps);
            const RayBackpropInput_ in{closeMtm, discFactors, fxObs, terms, sched, ray, s, wQuad};
            BackpropSmoothCsaRaySide(in, cw.cvaW_, true, &grads->closeCva_, &grads->marginCva_);
            BackpropSmoothCsaRaySide(in, cw.dvaW_, false, &grads->closeDva_, &grads->marginDva_);
        }

        void ReconcileSymmetricEfficiency(double targetDelta, Vector_<>* shares, double* gapOut) {
            double rawSum = 0.0;
            double absSum = 0.0;
            for (const double v : *shares) {
                rawSum += v;
                absSum += std::abs(v);
            }
            const double gap = targetDelta - rawSum;
            *gapOut = gap;
            if (shares->empty() || std::abs(gap) <= 1e-14)
                return;
            if (absSum > 1e-15) {
                for (double& v : *shares)
                    v += gap * (std::abs(v) / absSum);
            } else {
                const double eq = gap / static_cast<double>(shares->size());
                for (double& v : *shares)
                    v += eq;
            }
        }

        struct ChunkAllocAcc_ {
            Vector_<Vector_<>> tradeCva_, tradeDva_;
            Vector_<> baseCollCva_, baseCollDva_;
        };

        struct AllocRunCtx_ {
            const GsrPathEngine_& engine_;
            const LinearRevaluator_& reval_;
            const Vector_<XvaTrade_>& trades_;
            const Vector_<NettingSetGrouping_>& groupings_;
            const Vector_<const CsaTerms_*>& nsCsa_;
            const Vector_<CsaScheduleMap_>& nsSched_;
            const Vector_<>& nsAutoEps_;
            const Vector_<size_t>& obsSimIdx_;
            const CreditWeightsPack_& cw_;
            const Vector_<>& glNodes_;
            const Vector_<>& glWeights_;
            const XvaEvaluationConfig_& config_;
            bool dualBoundary_ = false;
        };

        void BuildEulerAllocNettingSets(const PortfolioXvaResult_& baseRes, PortfolioTradeAllocationResult_* out) {
            for (size_t g = 0; g < baseRes.nettingSets_.size(); ++g) {
                const auto& ns = baseRes.nettingSets_[g];
                out->nettingSets_[g] = {ns.nettingSetId_,         XvaAllocationMethod_::Euler, ns.tradeIds_,
                                        ns.cva_,                  ns.dva_,                     0.0,
                                        0.0,                      ns.tradeCvaAllocation_,      ns.tradeDvaAllocation_,
                                        ns.collateralCvaAllocation_, ns.collateralDvaAllocation_};
            }
        }

        void PrepareAllocPathMtm(const AllocRunCtx_& ctx,
                                 size_t g,
                                 size_t p,
                                 bool useDistMgn,
                                 const Vector_<>& tradeMtm,
                                 const Vector_<>& mgnTradeMtm,
                                 const Vector_<>& baseCollBuf,
                                 const double* dfRow,
                                 Vector_<>* nsClose,
                                 Vector_<>* nsMgn,
                                 ChunkAllocAcc_* acc) {
            const size_t nObs = ctx.obsSimIdx_.size();
            const size_t nTrades = ctx.trades_.size();
            const auto& tIdxs = ctx.groupings_[g].tradeIndices_;
            for (size_t o = 0; o < nObs; ++o) {
                const double u0 = -baseCollBuf[p * nObs + o];
                acc->baseCollCva_[g] += ctx.cw_.cvaW_[o] * dfRow[o] * std::max(u0, 0.0);
                acc->baseCollDva_[g] += ctx.cw_.dvaW_[o] * dfRow[o] * std::min(u0, 0.0);
                double sC = 0.0, sM = 0.0;
                const size_t rowBase = (p * nObs + o) * nTrades;
                for (const size_t idx : tIdxs) {
                    sC += tradeMtm[rowBase + idx];
                    if (useDistMgn)
                        sM += mgnTradeMtm[rowBase + idx];
                }
                (*nsClose)[o] = sC;
                (*nsMgn)[o] = useDistMgn ? sM : sC;
            }
        }

        void AccumulateAllocPathForNs(const AllocRunCtx_& ctx,
                                      size_t g,
                                      size_t p,
                                      bool useDistMgn,
                                      const Vector_<>& tradeMtm,
                                      const Vector_<>& mgnTradeMtm,
                                      const Vector_<>& baseCollBuf,
                                      const double* dfRow,
                                      const double* fxRow,
                                      ChunkAllocAcc_* acc) {
            const size_t nObs = ctx.obsSimIdx_.size();
            const size_t nTrades = ctx.trades_.size();
            const auto& tIdxs = ctx.groupings_[g].tradeIndices_;
            Vector_<> nsClose(nObs), nsMgn(nObs);
            PrepareAllocPathMtm(ctx, g, p, useDistMgn, tradeMtm, mgnTradeMtm, baseCollBuf, dfRow, &nsClose, &nsMgn, acc);
            RayGrads_ grads{Vector_<>(nObs, 0.0), Vector_<>(nObs, 0.0), Vector_<>(nObs, 0.0), Vector_<>(nObs, 0.0)};
            for (size_t q = 0; q < ctx.glNodes_.size(); ++q)
                AccumulateAumannShapleyRayGrad(nsClose.data(), nsMgn.data(), dfRow, fxRow, *ctx.nsCsa_[g], ctx.nsSched_[g], ctx.cw_, ctx.glNodes_[q],
                                               ctx.glWeights_[q], ctx.nsAutoEps_[g], &grads);
            for (size_t o = 0; o < nObs; ++o) {
                const size_t rowBase = (p * nObs + o) * nTrades;
                for (size_t li = 0; li < tIdxs.size(); ++li) {
                    const double vC = tradeMtm[rowBase + tIdxs[li]];
                    const double vM = useDistMgn ? mgnTradeMtm[rowBase + tIdxs[li]] : vC;
                    acc->tradeCva_[g][li] += grads.closeCva_[o] * vC + grads.marginCva_[o] * vM;
                    acc->tradeDva_[g][li] += grads.closeDva_[o] * vC + grads.marginDva_[o] * vM;
                }
            }
        }

        void ProcessAllocChunk(const AllocRunCtx_& ctx, size_t pStart, size_t count, GsrPathChunk_* chunk, ChunkAllocAcc_* acc) {
            const size_t nObs = ctx.obsSimIdx_.size();
            Vector_<> tradeMtm, mgnTradeMtm, discBuf, baseCollBuf, fxBuf;
            ctx.engine_.GenerateChunk(pStart, count, chunk);
            ExtractChunkObsDiscountFactors(*chunk, ctx.obsSimIdx_, &discBuf);
            EvaluateChunkMtmByBoundary(ctx.reval_, *chunk, ctx.config_.paymentBoundary_, ctx.dualBoundary_, &tradeMtm, &mgnTradeMtm);
            const Vector_<> zeroMtm(count * nObs, 0.0);
            for (size_t g = 0; g < ctx.groupings_.size(); ++g) {
                if (ctx.nsCsa_[g] == nullptr)
                    continue;
                const Vector_<>* fxPtr = nullptr;
                if (ctx.nsCsa_[g]->fxSpec_.has_value()) {
                    SimulateCollateralFxChunk(ctx.engine_, *chunk, ctx.config_.clockGrid_.observationDates_, *ctx.nsCsa_[g]->fxSpec_, &fxBuf);
                    fxPtr = &fxBuf;
                }
                ApplyCsaChunk(count, nObs, zeroMtm, *ctx.nsCsa_[g], ctx.nsSched_[g], fxPtr, &baseCollBuf);
                const bool useDistMgn = ctx.dualBoundary_ && ctx.nsCsa_[g]->marginCallBoundary_ != ctx.config_.paymentBoundary_;
                for (size_t p = 0; p < count; ++p)
                    AccumulateAllocPathForNs(ctx, g, p, useDistMgn, tradeMtm, mgnTradeMtm, baseCollBuf, &discBuf[p * nObs],
                                             fxPtr != nullptr ? &(*fxPtr)[p * nObs] : nullptr, acc);
            }
        }

        void FinalizeAumannShapleyAlloc(const PortfolioXvaResult_& baseRes,
                                        const Vector_<NettingSetGrouping_>& groupings,
                                        const Vector_<const CsaTerms_*>& nsCsa,
                                        const std::vector<ChunkAllocAcc_>& chunkAccs,
                                        size_t nPaths,
                                        bool reconcile,
                                        PortfolioTradeAllocationResult_* out) {
            const double invN = 1.0 / static_cast<double>(nPaths);
            for (size_t g = 0; g < groupings.size(); ++g) {
                const auto& ns = baseRes.nettingSets_[g];
                auto& dst = out->nettingSets_[g];
                dst.nettingSetId_ = ns.nettingSetId_;
                dst.method_ = XvaAllocationMethod_::AumannShapley;
                dst.tradeIds_ = ns.tradeIds_;
                dst.nettingSetCva_ = ns.cva_;
                dst.nettingSetDva_ = ns.dva_;
                if (nsCsa[g] == nullptr) {
                    dst.tradeCvaAllocation_ = ns.tradeCvaAllocation_;
                    dst.tradeDvaAllocation_ = ns.tradeDvaAllocation_;
                    continue;
                }
                const size_t nT = groupings[g].tradeIndices_.size();
                dst.tradeCvaAllocation_ = Vector_<>(nT, 0.0);
                dst.tradeDvaAllocation_ = Vector_<>(nT, 0.0);
                double baseC = 0.0, baseD = 0.0;
                for (const auto& ca : chunkAccs) {
                    baseC += ca.baseCollCva_[g];
                    baseD += ca.baseCollDva_[g];
                    for (size_t li = 0; li < nT; ++li) {
                        dst.tradeCvaAllocation_[li] += ca.tradeCva_[g][li];
                        dst.tradeDvaAllocation_[li] += ca.tradeDva_[g][li];
                    }
                }
                dst.baselineCollateralCva_ = baseC * invN;
                dst.baselineCollateralDva_ = baseD * invN;
                for (double& v : dst.tradeCvaAllocation_)
                    v *= invN;
                for (double& v : dst.tradeDvaAllocation_)
                    v *= invN;
                if (reconcile) {
                    ReconcileSymmetricEfficiency(dst.nettingSetCva_ - dst.baselineCollateralCva_, &dst.tradeCvaAllocation_, &dst.residualCva_);
                    ReconcileSymmetricEfficiency(dst.nettingSetDva_ - dst.baselineCollateralDva_, &dst.tradeDvaAllocation_, &dst.residualDva_);
                }
            }
        }

        void BuildAllocCsaMeta(const XvaEvaluationConfig_& config,
                               const Vector_<XvaTrade_>& trades,
                               const Vector_<NettingSetGrouping_>& groupings,
                               double userEps,
                               Vector_<const CsaTerms_*>* nsCsa,
                               Vector_<CsaScheduleMap_>* nsSched,
                               Vector_<>* nsAutoEps) {
            std::map<String_, const CsaTerms_*> csaByNs;
            for (const auto& csa : config.csaAgreements_)
                csaByNs.emplace(csa.nettingSetId_, &csa);
            const size_t nNs = groupings.size();
            *nsCsa = Vector_<const CsaTerms_*>(nNs, nullptr);
            nsSched->Resize(nNs);
            *nsAutoEps = Vector_<>(nNs, 0.0);
            for (size_t g = 0; g < nNs; ++g) {
                const auto it = csaByNs.find(groupings[g].nettingSetId_);
                if (it == csaByNs.end())
                    continue;
                (*nsCsa)[g] = it->second;
                const Date_ mat = InferNettingSetFinalMaturity(trades, groupings[g].tradeIndices_);
                (*nsSched)[g] = BuildCsaScheduleMap(config.clockGrid_, *it->second, mat.IsValid() ? std::optional<Date_>(mat) : std::nullopt);
                const double maxMta = std::max(it->second->counterpartyMta_, it->second->ownMta_);
                (*nsAutoEps)[g] = userEps > 0.0 ? userEps : (maxMta > 0.0 ? std::max(1.0, 0.02 * maxMta) : 0.0);
            }
        }

        template <class ModelDataT_>
        PortfolioTradeAllocationResult_ ComputeAllocationImpl(const ModelDataT_& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config,
                                                              const XvaTradeAllocationSettings_& settings) {
            config.Validate();
            REQUIRE(!trades.empty(), "InvalidXvaAllocation: trades must be non-empty");
            const auto baseRes = EvaluateGsrPortfolioXva(model, trades, config);
            PortfolioTradeAllocationResult_ out;
            out.method_ = settings.method_;
            out.totalCva_ = baseRes.totalCva_;
            out.totalDva_ = baseRes.totalDva_;
            out.nettingSets_.Resize(baseRes.nettingSets_.size());
            if (settings.method_ == XvaAllocationMethod_::Euler) {
                BuildEulerAllocNettingSets(baseRes, &out);
                return out;
            }
            const auto& obsDates = config.clockGrid_.observationDates_;
            const size_t nPaths = config.simulation_.nPaths_;
            const auto groupings = BuildNettingSetGroupings(trades);
            const GsrPathEngine_ engine(model, CollectRequiredSimulationDates(trades, obsDates, config.clockGrid_.valuationDate_),
                                        config.simulation_, config.paymentBoundary_);
            Vector_<size_t> obsSimIdx(obsDates.size());
            for (size_t o = 0; o < obsDates.size(); ++o)
                obsSimIdx[o] = engine.DateIndex(obsDates[o]);
            const LinearRevaluator_ reval(engine, trades, obsDates, config.paymentBoundary_);
            const CreditWeightsPack_ cw = ComputeCreditWeightsPack(config);
            Vector_<const CsaTerms_*> nsCsa;
            Vector_<CsaScheduleMap_> nsSched;
            Vector_<> nsAutoEps, glNodes, glWeights;
            BuildAllocCsaMeta(config, trades, groupings, settings.csaSmoothEpsilon_, &nsCsa, &nsSched, &nsAutoEps);
            ComputeGaussLegendreUnitInterval(settings.quadratureOrder_, &glNodes, &glWeights);

            const size_t nThreads = ThreadPool_::GetInstance()->NumThreads();
            const size_t targetChunks = std::max<size_t>(1, std::min<size_t>(nThreads * 2, std::max<size_t>(1, nPaths / 128)));
            const size_t subChunk = ComputeCacheCappedChunk(std::max<size_t>(64, (nPaths + targetChunks - 1) / targetChunks), obsDates.size(),
                                                            trades.size());
            const size_t nChunks = (nPaths + subChunk - 1) / subChunk;
            std::vector<ChunkAllocAcc_> chunkAccs(nChunks);
            for (auto& ca : chunkAccs) {
                ca.tradeCva_.Resize(groupings.size());
                ca.tradeDva_.Resize(groupings.size());
                ca.baseCollCva_ = Vector_<>(groupings.size(), 0.0);
                ca.baseCollDva_ = Vector_<>(groupings.size(), 0.0);
                for (size_t g = 0; g < groupings.size(); ++g) {
                    ca.tradeCva_[g] = Vector_<>(groupings[g].tradeIndices_.size(), 0.0);
                    ca.tradeDva_[g] = Vector_<>(groupings[g].tradeIndices_.size(), 0.0);
                }
            }
            const AllocRunCtx_ ctx{engine, reval, trades,  groupings, nsCsa, nsSched, nsAutoEps, obsSimIdx, cw, glNodes,
                                   glWeights, config, ResolveDistinctMarginBoundary(config).has_value()};
            const auto runRange = [&](size_t begin, size_t end) {
                GsrPathChunk_ chunk;
                for (size_t c = begin; c < end; ++c) {
                    const size_t pStart = c * subChunk;
                    ProcessAllocChunk(ctx, pStart, std::min(subChunk, nPaths - pStart), &chunk, &chunkAccs[c]);
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
            FinalizeAumannShapleyAlloc(baseRes, groupings, nsCsa, chunkAccs, nPaths, settings.exactEfficiencyReconciliation_, &out);
            return out;
        }

        struct FastIncPlan_ {
            Vector_<String_> combNsIds_;
            Vector_<std::optional<size_t>> combToBase_;
            Vector_<Vector_<size_t>> combCandIndices_;
            Vector_<size_t> affectedCombNs_;
            Vector_<const CsaTerms_*> combCsa_;
            Vector_<CsaScheduleMap_> combSched_;
        };

        void PopulateFastIncCsaSchedules(const NettingSetSnapshot_& snapshot, const Vector_<XvaTrade_>& candidateTrades, FastIncPlan_* p) {
            std::map<String_, const CsaTerms_*> csaByNs;
            for (const auto& csa : snapshot.config_.csaAgreements_)
                csaByNs.emplace(csa.nettingSetId_, &csa);
            p->combCsa_ = Vector_<const CsaTerms_*>(p->combNsIds_.size(), nullptr);
            p->combSched_.Resize(p->combNsIds_.size());
            for (const size_t g : p->affectedCombNs_) {
                const auto it = csaByNs.find(p->combNsIds_[g]);
                if (it == csaByNs.end())
                    continue;
                p->combCsa_[g] = it->second;
                std::optional<Date_> mat = p->combToBase_[g].has_value() ? snapshot.nettingSetFinalMaturity_[*p->combToBase_[g]] : std::nullopt;
                const Date_ cMat = InferNettingSetFinalMaturity(candidateTrades, p->combCandIndices_[g]);
                if (cMat.IsValid() && (!mat.has_value() || cMat > *mat))
                    mat = cMat;
                p->combSched_[g] = BuildCsaScheduleMap(snapshot.config_.clockGrid_, *it->second, mat);
            }
        }

        FastIncPlan_ BuildFastIncPlan(const NettingSetSnapshot_& snapshot, const Vector_<XvaTrade_>& candidateTrades) {
            std::map<String_, Vector_<size_t>> candByNs;
            for (size_t i = 0; i < candidateTrades.size(); ++i)
                candByNs[candidateTrades[i].nettingSetId_].push_back(i);
            FastIncPlan_ p;
            p.combNsIds_ = snapshot.nettingSetIds_;
            for (const auto& [nsId, _] : candByNs)
                if (snapshot.nettingSetIndex_.find(nsId) == snapshot.nettingSetIndex_.end())
                    p.combNsIds_.push_back(nsId);
            std::sort(p.combNsIds_.begin(), p.combNsIds_.end());
            const size_t nComb = p.combNsIds_.size();
            p.combToBase_.Resize(nComb);
            p.combCandIndices_.Resize(nComb);
            for (size_t g = 0; g < nComb; ++g) {
                const auto bit = snapshot.nettingSetIndex_.find(p.combNsIds_[g]);
                if (bit != snapshot.nettingSetIndex_.end())
                    p.combToBase_[g] = bit->second;
                const auto cit = candByNs.find(p.combNsIds_[g]);
                if (cit != candByNs.end()) {
                    p.combCandIndices_[g] = cit->second;
                    p.affectedCombNs_.push_back(g);
                }
            }
            PopulateFastIncCsaSchedules(snapshot, candidateTrades, &p);
            return p;
        }

        struct AffNsAcc_ {
            Vector_<> sumEe_, sumEne_, sumDiscEe_, sumDiscEne_, sumColl_, sumDiscColl_;
            Vector_<ExactQuantileTracker_> pfe_;
            RunningStatsPair_ cvaStats_, dvaStats_, incCvaStats_, incDvaStats_;
        };

        struct FastChunkAcc_ {
            Vector_<> portSumEe_, portSumEne_, portSumDiscEe_, portSumDiscEne_;
            Vector_<ExactQuantileTracker_> portPfe_;
            RunningStatsPair_ portCvaStats_, portDvaStats_, portIncCvaStats_, portIncDvaStats_;
            Vector_<AffNsAcc_> aff_;
        };

        std::vector<FastChunkAcc_> InitFastChunkAccs(size_t nChunks, size_t nObs, size_t nPaths, size_t nAff, double q) {
            std::vector<FastChunkAcc_> accs(nChunks);
            for (auto& ca : accs) {
                ca.portSumEe_ = Vector_<>(nObs, 0.0);
                ca.portSumEne_ = Vector_<>(nObs, 0.0);
                ca.portSumDiscEe_ = Vector_<>(nObs, 0.0);
                ca.portSumDiscEne_ = Vector_<>(nObs, 0.0);
                ca.portPfe_.Resize(nObs);
                for (size_t o = 0; o < nObs; ++o)
                    ca.portPfe_[o].Configure(nPaths, q);
                ca.aff_.Resize(nAff);
                for (size_t a = 0; a < nAff; ++a) {
                    ca.aff_[a].sumEe_ = Vector_<>(nObs, 0.0);
                    ca.aff_[a].sumEne_ = Vector_<>(nObs, 0.0);
                    ca.aff_[a].sumDiscEe_ = Vector_<>(nObs, 0.0);
                    ca.aff_[a].sumDiscEne_ = Vector_<>(nObs, 0.0);
                    ca.aff_[a].sumColl_ = Vector_<>(nObs, 0.0);
                    ca.aff_[a].sumDiscColl_ = Vector_<>(nObs, 0.0);
                    ca.aff_[a].pfe_.Resize(nObs);
                    for (size_t o = 0; o < nObs; ++o)
                        ca.aff_[a].pfe_[o].Configure(nPaths, q);
                }
            }
            return accs;
        }

        double LookupBaseMtmAt(const Vector_<Vector_<>>& table, std::optional<size_t> baseG, size_t glob, double fallback) {
            if (!baseG.has_value() || table[*baseG].empty())
                return fallback;
            return table[*baseG][glob];
        }

        void BuildCombinedMtmForAffectedNs(const NettingSetSnapshot_& snap,
                                           std::optional<size_t> baseG,
                                           const Vector_<size_t>& cIdxs,
                                           size_t nCand,
                                           size_t pStart,
                                           size_t count,
                                           bool distMgn,
                                           const Vector_<>& candMtm,
                                           const Vector_<>& candMgnMtm,
                                           Vector_<>* combMtm,
                                           Vector_<>* combMgn) {
            const size_t nObs = snap.observationDates_.size();
            combMtm->Resize(count * nObs);
            if (distMgn)
                combMgn->Resize(count * nObs);
            for (size_t p = 0; p < count; ++p)
                for (size_t o = 0; o < nObs; ++o) {
                    const size_t loc = p * nObs + o;
                    const size_t glob = (pStart + p) * nObs + o;
                    double addC = 0.0, addM = 0.0;
                    for (const size_t ci : cIdxs) {
                        addC += candMtm[loc * nCand + ci];
                        if (distMgn)
                            addM += candMgnMtm[loc * nCand + ci];
                    }
                    const double baseC = LookupBaseMtmAt(snap.baseNsCloseoutMtm_, baseG, glob, 0.0);
                    (*combMtm)[loc] = baseC + addC;
                    if (distMgn)
                        (*combMgn)[loc] = LookupBaseMtmAt(snap.baseNsMarginMtm_, baseG, glob, baseC) + addM;
                }
        }

        void AccumulateAffectedNsChunkStats(const NettingSetSnapshot_& snap,
                                            std::optional<size_t> baseG,
                                            bool hasCsa,
                                            size_t pStart,
                                            size_t count,
                                            const Vector_<>& combMtm,
                                            const Vector_<>& effColl,
                                            const CreditWeightsPack_& cw,
                                            AffNsAcc_* nsAcc,
                                            Vector_<>* deltaPortPos,
                                            Vector_<>* deltaPortNeg,
                                            Vector_<>* deltaPortCva,
                                            Vector_<>* deltaPortDva) {
            const size_t nObs = snap.observationDates_.size();
            for (size_t p = 0; p < count; ++p) {
                double nsCvaP = 0.0, nsDvaP = 0.0;
                for (size_t o = 0; o < nObs; ++o) {
                    const size_t loc = p * nObs + o;
                    const size_t glob = (pStart + p) * nObs + o;
                    const double df = snap.obsDiscountFactors_[glob];
                    const double effC = hasCsa ? effColl[loc] : 0.0;
                    const double pos = std::max(combMtm[loc] - effC, 0.0);
                    const double neg = std::min(combMtm[loc] - effC, 0.0);
                    nsAcc->sumEe_[o] += pos;
                    nsAcc->sumEne_[o] += neg;
                    nsAcc->sumDiscEe_[o] += df * pos;
                    nsAcc->sumDiscEne_[o] += df * neg;
                    nsAcc->pfe_[o].Add(pos);
                    nsAcc->sumColl_[o] += effC;
                    nsAcc->sumDiscColl_[o] += df * effC;
                    nsCvaP += cw.cvaW_[o] * df * pos;
                    nsDvaP += cw.dvaW_[o] * df * neg;
                    (*deltaPortPos)[loc] += pos - LookupBaseMtmAt(snap.baseNsPosExp_, baseG, glob, 0.0);
                    (*deltaPortNeg)[loc] += neg - LookupBaseMtmAt(snap.baseNsNegExp_, baseG, glob, 0.0);
                }
                const double oldC = LookupBaseMtmAt(snap.baseNsPathCva_, baseG, pStart + p, 0.0);
                const double oldD = LookupBaseMtmAt(snap.baseNsPathDva_, baseG, pStart + p, 0.0);
                nsAcc->cvaStats_.Add(nsCvaP);
                nsAcc->dvaStats_.Add(nsDvaP);
                nsAcc->incCvaStats_.Add(nsCvaP - oldC);
                nsAcc->incDvaStats_.Add(nsDvaP - oldD);
                (*deltaPortCva)[p] += nsCvaP - oldC;
                (*deltaPortDva)[p] += nsDvaP - oldD;
            }
        }

        void AccumulateFastIncPortfolioChunk(const NettingSetSnapshot_& snap,
                                             size_t pStart,
                                             size_t count,
                                             const Vector_<>& deltaPos,
                                             const Vector_<>& deltaNeg,
                                             const Vector_<>& deltaCva,
                                             const Vector_<>& deltaDva,
                                             FastChunkAcc_* acc) {
            const size_t nObs = snap.observationDates_.size();
            for (size_t p = 0; p < count; ++p) {
                for (size_t o = 0; o < nObs; ++o) {
                    const size_t loc = p * nObs + o;
                    const size_t glob = (pStart + p) * nObs + o;
                    const double df = snap.obsDiscountFactors_[glob];
                    const double pPos = snap.basePortPosExp_[glob] + deltaPos[loc];
                    const double pNeg = snap.basePortNegExp_[glob] + deltaNeg[loc];
                    acc->portSumEe_[o] += pPos;
                    acc->portSumEne_[o] += pNeg;
                    acc->portSumDiscEe_[o] += df * pPos;
                    acc->portSumDiscEne_[o] += df * pNeg;
                    acc->portPfe_[o].Add(pPos);
                }
                acc->portCvaStats_.Add(snap.basePortPathCva_[pStart + p] + deltaCva[p]);
                acc->portDvaStats_.Add(snap.basePortPathDva_[pStart + p] + deltaDva[p]);
                acc->portIncCvaStats_.Add(deltaCva[p]);
                acc->portIncDvaStats_.Add(deltaDva[p]);
            }
        }

        const Vector_<>* ResolveFastIncCsaFx(const NettingSetSnapshot_& snap,
                                             const GsrPathEngine_& engine,
                                             const GsrPathChunk_& viewChunk,
                                             std::optional<size_t> baseG,
                                             const CsaTerms_* csa,
                                             size_t pStart,
                                             size_t count,
                                             Vector_<>* fxBuf) {
            if (csa == nullptr || !csa->fxSpec_.has_value())
                return nullptr;
            const size_t nObs = snap.observationDates_.size();
            if (baseG.has_value() && !snap.baseNsCsaFx_[*baseG].empty()) {
                fxBuf->Resize(count * nObs);
                std::copy_n(snap.baseNsCsaFx_[*baseG].begin() + static_cast<ptrdiff_t>(pStart * nObs), count * nObs, fxBuf->begin());
            } else {
                SimulateCollateralFxChunk(engine, viewChunk, snap.observationDates_, *csa->fxSpec_, fxBuf);
            }
            return fxBuf;
        }

        struct FastIncScratch_ {
            GsrPathChunk_ viewChunk_;
            Vector_<> candMtm_, candMgnMtm_, combMtm_, combMgn_, effColl_, fxBuf_;
            Vector_<> deltaPos_, deltaNeg_, deltaCva_, deltaDva_;
        };

        void ProcessFastIncChunk(const NettingSetSnapshot_& snap,
                                 const FastIncPlan_& plan,
                                 const GsrPathEngine_& engine,
                                 const LinearRevaluator_& candReval,
                                 const CreditWeightsPack_& cw,
                                 size_t nCand,
                                 bool dualBoundary,
                                 size_t pStart,
                                 size_t count,
                                 FastIncScratch_* sc,
                                 FastChunkAcc_* acc) {
            const size_t nObs = snap.observationDates_.size();
            const size_t nSim = snap.simDates_.size();
            const size_t nF = snap.numFactors_;
            sc->viewChunk_.pathOffset_ = snap.config_.simulation_.pathOffset_ + pStart;
            sc->viewChunk_.pathCount_ = count;
            sc->viewChunk_.numDates_ = nSim;
            sc->viewChunk_.numFactors_ = nF;
            sc->viewChunk_.states_.Resize(count * nSim * nF);
            std::copy_n(snap.pathStates_.begin() + static_cast<ptrdiff_t>(pStart * nSim * nF), count * nSim * nF, sc->viewChunk_.states_.begin());
            sc->viewChunk_.logNumeraires_.Resize(count * nSim);
            std::copy_n(snap.pathLogNumeraire_.begin() + static_cast<ptrdiff_t>(pStart * nSim), count * nSim,
                        sc->viewChunk_.logNumeraires_.begin());

            EvaluateChunkMtmByBoundary(candReval, sc->viewChunk_, snap.config_.paymentBoundary_, dualBoundary, &sc->candMtm_, &sc->candMgnMtm_);
            sc->deltaPos_.Resize(count * nObs);
            sc->deltaNeg_.Resize(count * nObs);
            sc->deltaCva_.Resize(count);
            sc->deltaDva_.Resize(count);
            std::fill(sc->deltaPos_.begin(), sc->deltaPos_.end(), 0.0);
            std::fill(sc->deltaNeg_.begin(), sc->deltaNeg_.end(), 0.0);
            std::fill(sc->deltaCva_.begin(), sc->deltaCva_.end(), 0.0);
            std::fill(sc->deltaDva_.begin(), sc->deltaDva_.end(), 0.0);
            for (size_t a = 0; a < plan.affectedCombNs_.size(); ++a) {
                const size_t g = plan.affectedCombNs_[a];
                const CsaTerms_* csa = plan.combCsa_[g];
                const bool distMgn = csa != nullptr && csa->marginCallBoundary_ != snap.config_.paymentBoundary_;
                BuildCombinedMtmForAffectedNs(snap, plan.combToBase_[g], plan.combCandIndices_[g], nCand, pStart, count, distMgn, sc->candMtm_,
                                              sc->candMgnMtm_, &sc->combMtm_, &sc->combMgn_);
                const Vector_<>* fxPtr = ResolveFastIncCsaFx(snap, engine, sc->viewChunk_, plan.combToBase_[g], csa, pStart, count, &sc->fxBuf_);
                if (csa != nullptr)
                    ApplyCsaChunk(count, nObs, distMgn ? sc->combMgn_ : sc->combMtm_, *csa, plan.combSched_[g], fxPtr, &sc->effColl_);
                AccumulateAffectedNsChunkStats(snap, plan.combToBase_[g], csa != nullptr, pStart, count, sc->combMtm_, sc->effColl_, cw,
                                               &acc->aff_[a], &sc->deltaPos_, &sc->deltaNeg_, &sc->deltaCva_, &sc->deltaDva_);
            }
            AccumulateFastIncPortfolioChunk(snap, pStart, count, sc->deltaPos_, sc->deltaNeg_, sc->deltaCva_, sc->deltaDva_, acc);
        }

        void MergeFastChunkAccs(size_t nObs, std::vector<FastChunkAcc_>* chunkAccs) {
            auto& root = (*chunkAccs)[0];
            for (size_t c = 1; c < chunkAccs->size(); ++c) {
                const auto& oAcc = (*chunkAccs)[c];
                for (size_t o = 0; o < nObs; ++o) {
                    root.portSumEe_[o] += oAcc.portSumEe_[o];
                    root.portSumEne_[o] += oAcc.portSumEne_[o];
                    root.portSumDiscEe_[o] += oAcc.portSumDiscEe_[o];
                    root.portSumDiscEne_[o] += oAcc.portSumDiscEne_[o];
                    root.portPfe_[o].MergeFrom(oAcc.portPfe_[o]);
                }
                root.portCvaStats_.MergeFrom(oAcc.portCvaStats_);
                root.portDvaStats_.MergeFrom(oAcc.portDvaStats_);
                root.portIncCvaStats_.MergeFrom(oAcc.portIncCvaStats_);
                root.portIncDvaStats_.MergeFrom(oAcc.portIncDvaStats_);
                for (size_t a = 0; a < root.aff_.size(); ++a) {
                    for (size_t o = 0; o < nObs; ++o) {
                        root.aff_[a].sumEe_[o] += oAcc.aff_[a].sumEe_[o];
                        root.aff_[a].sumEne_[o] += oAcc.aff_[a].sumEne_[o];
                        root.aff_[a].sumDiscEe_[o] += oAcc.aff_[a].sumDiscEe_[o];
                        root.aff_[a].sumDiscEne_[o] += oAcc.aff_[a].sumDiscEne_[o];
                        root.aff_[a].sumColl_[o] += oAcc.aff_[a].sumColl_[o];
                        root.aff_[a].sumDiscColl_[o] += oAcc.aff_[a].sumDiscColl_[o];
                        root.aff_[a].pfe_[o].MergeFrom(oAcc.aff_[a].pfe_[o]);
                    }
                    root.aff_[a].cvaStats_.MergeFrom(oAcc.aff_[a].cvaStats_);
                    root.aff_[a].dvaStats_.MergeFrom(oAcc.aff_[a].dvaStats_);
                    root.aff_[a].incCvaStats_.MergeFrom(oAcc.aff_[a].incCvaStats_);
                    root.aff_[a].incDvaStats_.MergeFrom(oAcc.aff_[a].incDvaStats_);
                }
            }
        }

        void PopulateFastIncPeriodContribs(const Vector_<>& probs,
                                           double scaleLgd,
                                           const XvaEvaluationConfig_& cfg,
                                           const Vector_<>& discExp,
                                           Vector_<>* out) {
            if (probs.empty())
                return;
            const auto& co = cfg.clockGrid_.closeoutDateIndex_;
            const double rho = cfg.integrationRightWeight_;
            out->Resize(probs.size());
            for (size_t k = 0; k < probs.size(); ++k)
                (*out)[k] = scaleLgd * probs[k] * ((1.0 - rho) * discExp[co[k]] + rho * discExp[co[k + 1]]);
        }

        void FillFastIncNsProfiles(const AffNsAcc_& aAcc,
                                   const NettingSetResult_* baseNs,
                                   size_t nObs,
                                   double invN,
                                   NettingSetResult_* nsOut,
                                   Vector_<>* incEe,
                                   Vector_<>* incPfe) {
            nsOut->ee_.Resize(nObs);
            nsOut->ene_.Resize(nObs);
            nsOut->discountedEe_.Resize(nObs);
            nsOut->discountedEne_.Resize(nObs);
            nsOut->pfe_.Resize(nObs);
            nsOut->expectedCollateralBalance_.Resize(nObs);
            nsOut->discountedExpectedCollateralBalance_.Resize(nObs);
            incEe->Resize(nObs);
            incPfe->Resize(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                nsOut->ee_[o] = aAcc.sumEe_[o] * invN;
                nsOut->ene_[o] = aAcc.sumEne_[o] * invN;
                nsOut->discountedEe_[o] = aAcc.sumDiscEe_[o] * invN;
                nsOut->discountedEne_[o] = aAcc.sumDiscEne_[o] * invN;
                nsOut->pfe_[o] = aAcc.pfe_[o].Quantile();
                nsOut->expectedCollateralBalance_[o] = aAcc.sumColl_[o] * invN;
                nsOut->discountedExpectedCollateralBalance_[o] = aAcc.sumDiscColl_[o] * invN;
                (*incEe)[o] = nsOut->ee_[o] - (baseNs != nullptr ? baseNs->ee_[o] : 0.0);
                (*incPfe)[o] = nsOut->pfe_[o] - (baseNs != nullptr ? baseNs->pfe_[o] : 0.0);
            }
        }

        void BuildFastIncAffectedNsResult(const NettingSetSnapshot_& snap,
                                          const FastIncPlan_& plan,
                                          const Vector_<XvaTrade_>& candidateTrades,
                                          const AffNsAcc_& aAcc,
                                          const CreditWeightsPack_& cw,
                                          size_t g,
                                          double invN,
                                          NettingSetResult_* nsOut,
                                          IncrementalNettingSetResult_* incOut) {
            const NettingSetResult_* baseNs =
                plan.combToBase_[g].has_value() ? &snap.baseResult_.nettingSets_[*plan.combToBase_[g]] : nullptr;
            nsOut->nettingSetId_ = plan.combNsIds_[g];
            nsOut->signConvention_ = snap.config_.signConvention_;
            nsOut->hasCsa_ = plan.combCsa_[g] != nullptr;
            if (baseNs != nullptr)
                nsOut->tradeIds_ = baseNs->tradeIds_;
            for (const size_t ci : plan.combCandIndices_[g])
                nsOut->tradeIds_.push_back(candidateTrades[ci].tradeId_);
            Vector_<> incEe, incPfe;
            FillFastIncNsProfiles(aAcc, baseNs, snap.observationDates_.size(), invN, nsOut, &incEe, &incPfe);
            PopulateFastIncPeriodContribs(cw.cvaProbs_, cw.signScale_ * cw.cvaLgd_, snap.config_, nsOut->discountedEe_,
                                          &nsOut->cvaPeriodContributions_);
            PopulateFastIncPeriodContribs(cw.dvaProbs_, cw.signScale_ * cw.dvaLgd_, snap.config_, nsOut->discountedEne_,
                                          &nsOut->dvaPeriodContributions_);
            nsOut->cva_ = aAcc.cvaStats_.mean_;
            nsOut->cvaStdError_ = aAcc.cvaStats_.StdError();
            nsOut->dva_ = aAcc.dvaStats_.mean_;
            nsOut->dvaStdError_ = aAcc.dvaStats_.StdError();
            const double baseCva = baseNs != nullptr ? baseNs->cva_ : 0.0;
            const double baseDva = baseNs != nullptr ? baseNs->dva_ : 0.0;
            *incOut = {nsOut->nettingSetId_, baseCva, nsOut->cva_, nsOut->cva_ - baseCva, aAcc.incCvaStats_.StdError(), baseDva, nsOut->dva_,
                       nsOut->dva_ - baseDva, aAcc.incDvaStats_.StdError(), std::move(incEe), std::move(incPfe)};
        }

        IncrementalXvaResult_ FinalizeFastIncResult(const NettingSetSnapshot_& snap,
                                                    const FastIncPlan_& plan,
                                                    const Vector_<XvaTrade_>& candidateTrades,
                                                    const FastChunkAcc_& root,
                                                    const CreditWeightsPack_& cw) {
            const size_t nObs = snap.observationDates_.size();
            const double invN = 1.0 / static_cast<double>(snap.numPaths_);
            IncrementalXvaResult_ out;
            out.base_ = snap.baseResult_;
            out.combined_ = snap.baseResult_;
            for (const auto& t : candidateTrades)
                out.combined_.tradeIds_.push_back(t.tradeId_);
            out.combined_.portfolioEe_.Resize(nObs);
            out.combined_.portfolioEne_.Resize(nObs);
            out.combined_.portfolioDiscountedEe_.Resize(nObs);
            out.combined_.portfolioDiscountedEne_.Resize(nObs);
            out.combined_.portfolioPfe_.Resize(nObs);
            out.incrementalEe_.Resize(nObs);
            out.incrementalPfe_.Resize(nObs);
            for (size_t o = 0; o < nObs; ++o) {
                out.combined_.portfolioEe_[o] = root.portSumEe_[o] * invN;
                out.combined_.portfolioEne_[o] = root.portSumEne_[o] * invN;
                out.combined_.portfolioDiscountedEe_[o] = root.portSumDiscEe_[o] * invN;
                out.combined_.portfolioDiscountedEne_[o] = root.portSumDiscEne_[o] * invN;
                out.combined_.portfolioPfe_[o] = root.portPfe_[o].Quantile();
                out.incrementalEe_[o] = out.combined_.portfolioEe_[o] - out.base_.portfolioEe_[o];
                out.incrementalPfe_[o] = out.combined_.portfolioPfe_[o] - out.base_.portfolioPfe_[o];
            }
            out.combined_.totalCva_ = root.portCvaStats_.mean_;
            out.combined_.totalCvaStdError_ = root.portCvaStats_.StdError();
            out.combined_.totalDva_ = root.portDvaStats_.mean_;
            out.combined_.totalDvaStdError_ = root.portDvaStats_.StdError();
            out.incrementalCva_ = out.combined_.totalCva_ - out.base_.totalCva_;
            out.incrementalCvaStdError_ = root.portIncCvaStats_.StdError();
            out.incrementalDva_ = out.combined_.totalDva_ - out.base_.totalDva_;
            out.incrementalDvaStdError_ = root.portIncDvaStats_.StdError();

            std::map<size_t, size_t> combToAffIdx;
            for (size_t a = 0; a < plan.affectedCombNs_.size(); ++a)
                combToAffIdx.emplace(plan.affectedCombNs_[a], a);
            const size_t nCombNs = plan.combNsIds_.size();
            out.combined_.nettingSets_.Resize(nCombNs);
            out.nettingSets_.Resize(nCombNs);
            for (size_t g = 0; g < nCombNs; ++g) {
                const auto affIt = combToAffIdx.find(g);
                if (affIt == combToAffIdx.end()) {
                    const auto& bNs = snap.baseResult_.nettingSets_[*plan.combToBase_[g]];
                    out.combined_.nettingSets_[g] = bNs;
                    out.nettingSets_[g] = {bNs.nettingSetId_, bNs.cva_, bNs.cva_, 0.0, 0.0, bNs.dva_, bNs.dva_, 0.0, 0.0, Vector_<>(nObs, 0.0),
                                           Vector_<>(nObs, 0.0)};
                } else {
                    BuildFastIncAffectedNsResult(snap, plan, candidateTrades, root.aff_[affIt->second], cw, g, invN, &out.combined_.nettingSets_[g],
                                                 &out.nettingSets_[g]);
                }
            }
            return out;
        }
    } // namespace

    size_t NettingSetSnapshot_::MemoryBytes() const noexcept {
        size_t doubles = pathStates_.size() + pathLogNumeraire_.size() + obsDiscountFactors_.size() + basePortPathCva_.size() +
                         basePortPathDva_.size() + basePortPosExp_.size() + basePortNegExp_.size();
        for (const auto& v : baseNsCloseoutMtm_)
            doubles += v.size();
        for (const auto& v : baseNsMarginMtm_)
            doubles += v.size();
        for (const auto& v : baseNsCsaFx_)
            doubles += v.size();
        for (const auto& v : baseNsPosExp_)
            doubles += v.size();
        for (const auto& v : baseNsNegExp_)
            doubles += v.size();
        for (const auto& v : baseNsPathCva_)
            doubles += v.size();
        for (const auto& v : baseNsPathDva_)
            doubles += v.size();
        return doubles * sizeof(double);
    }

    NettingSetSnapshot_ BuildGsrNettingSetSnapshot(const GSRModelData_& model,
                                                   const Vector_<XvaTrade_>& baseTrades,
                                                   const XvaEvaluationConfig_& config,
                                                   const Vector_<Date_>& extraSimulationDates) {
        Handle_<ModelData_> handle(new GSRModelData_(model.name_, model.curve_, model.vol_));
        return BuildGsrSnapshotImpl(model, handle, baseTrades, config, extraSimulationDates);
    }

    NettingSetSnapshot_ BuildGsrNettingSetSnapshot(const MultiFactorGSRModelData_& model,
                                                   const Vector_<XvaTrade_>& baseTrades,
                                                   const XvaEvaluationConfig_& config,
                                                   const Vector_<Date_>& extraSimulationDates) {
        Handle_<ModelData_> handle(new MultiFactorGSRModelData_(model.name_, model.curve_, model.vol_));
        return BuildGsrSnapshotImpl(model, handle, baseTrades, config, extraSimulationDates);
    }

    IncrementalXvaResult_ EvaluateFastIncrementalFromSnapshot(const NettingSetSnapshot_& snapshot, const Vector_<XvaTrade_>& candidateTrades) {
        REQUIRE(!snapshot.Empty() && bool(snapshot.model_), "InvalidSnapshotIncremental: snapshot is empty");
        REQUIRE(!candidateTrades.empty(), "InvalidSnapshotIncremental: candidateTrades must be non-empty");
        ValidateCandidateDatesInSnapshot(snapshot, candidateTrades);

        const auto& cfg = snapshot.config_;
        const size_t nObs = snapshot.observationDates_.size();
        const size_t nPaths = snapshot.numPaths_;
        const FastIncPlan_ plan = BuildFastIncPlan(snapshot, candidateTrades);
        const GsrPathEngine_ engine = MakeEngineFromModelHandle(snapshot.model_, snapshot.simDates_, cfg.simulation_, cfg.paymentBoundary_);
        const LinearRevaluator_ candReval(engine, candidateTrades, snapshot.observationDates_, cfg.paymentBoundary_);
        const bool dualBoundary = ResolveDistinctMarginBoundary(cfg).has_value();
        const CreditWeightsPack_ cw = ComputeCreditWeightsPack(cfg);

        const size_t nThreads = ThreadPool_::GetInstance()->NumThreads();
        const size_t nTasks = std::max<size_t>(1, std::min<size_t>(nThreads * 2, std::max<size_t>(1, nPaths / 256)));
        const size_t taskPaths = (nPaths + nTasks - 1) / nTasks;
        const size_t subChunk = ComputeCacheCappedChunk(256, nObs, candidateTrades.size());
        auto chunkAccs = InitFastChunkAccs(nTasks, nObs, nPaths, plan.affectedCombNs_.size(), cfg.pfeQuantile_);
        const auto runRange = [&](size_t begin, size_t end) {
            FastIncScratch_ sc;
            for (size_t t = begin; t < end; ++t) {
                const size_t tStart = t * taskPaths;
                if (tStart >= nPaths)
                    continue;
                const size_t tCount = std::min(taskPaths, nPaths - tStart);
                for (size_t off = 0; off < tCount; off += subChunk)
                    ProcessFastIncChunk(snapshot, plan, engine, candReval, cw, candidateTrades.size(), dualBoundary, tStart + off,
                                        std::min(subChunk, tCount - off), &sc, &chunkAccs[t]);
            }
        };
        if (ShouldUseXvaParallel(nTasks))
            ThreadPool_::GetInstance()->ParallelFor(nTasks, runRange, 1U);
        else
            runRange(0, nTasks);
        MergeFastChunkAccs(nObs, &chunkAccs);
        return FinalizeFastIncResult(snapshot, plan, candidateTrades, chunkAccs[0], cw);
    }

    PortfolioTradeAllocationResult_ ComputeXvaTradeAllocation(const GSRModelData_& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config,
                                                              const XvaTradeAllocationSettings_& settings) {
        return ComputeAllocationImpl(model, trades, config, settings);
    }

    PortfolioTradeAllocationResult_ ComputeXvaTradeAllocation(const MultiFactorGSRModelData_& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config,
                                                              const XvaTradeAllocationSettings_& settings) {
        return ComputeAllocationImpl(model, trades, config, settings);
    }
} // namespace Dal::Xva
