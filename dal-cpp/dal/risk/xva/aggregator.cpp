#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include <dal/risk/xva/aggregator.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        double LinearQuantile(Vector_<>* samples, double q) {
            const size_t n = samples->size();
            if (n == 0)
                return 0.0;
            if (n == 1)
                return (*samples)[0];
            const double pos = q * static_cast<double>(n - 1);
            const size_t lo = static_cast<size_t>(std::floor(pos));
            const size_t hi = static_cast<size_t>(std::ceil(pos));
            std::nth_element(samples->begin(), samples->begin() + static_cast<ptrdiff_t>(lo), samples->end());
            const double vLo = (*samples)[lo];
            if (hi == lo)
                return vLo;
            std::nth_element(samples->begin() + static_cast<ptrdiff_t>(lo + 1), samples->begin() + static_cast<ptrdiff_t>(hi), samples->end());
            const double vHi = (*samples)[hi];
            return vLo + (pos - static_cast<double>(lo)) * (vHi - vLo);
        }

        Vector_<> BuildCreditIntervalWeights(const std::optional<CreditPartyInput_>& party,
                                             const std::optional<CreditPartyInput_>& otherParty,
                                             const Vector_<Date_>& defaultGrid,
                                             DefaultWeightMode_ mode) {
            const size_t m = defaultGrid.size();
            if (!party.has_value() || m < 2)
                return {};
            const double lgd = 1.0 - party->recoveryRate_;
            const SurvivalCurve_* otherPtr = otherParty.has_value() ? &otherParty->survivalCurve_ : nullptr;
            auto probs = ComputeIntervalDefaultProbabilities<double>(party->survivalCurve_, otherPtr, defaultGrid, mode);
            for (double& p : probs)
                p *= lgd;
            return probs;
        }

        Vector_<std::optional<Date_>> InferMaturitiesForGroupings(const Vector_<XvaTrade_>& trades,
                                                                  const Vector_<NettingSetGrouping_>& groupings) {
            Vector_<std::optional<Date_>> maturities(groupings.size());
            for (size_t g = 0; g < groupings.size(); ++g) {
                const Date_ mat = InferNettingSetFinalMaturity(trades, groupings[g].tradeIndices_);
                if (mat.IsValid())
                    maturities[g] = mat;
            }
            return maturities;
        }

        std::optional<LinearRevaluator_> BuildOptionalMarginRevaluator(const GsrPathEngine_& engine,
                                                                       const Vector_<XvaTrade_>& trades,
                                                                       const XvaEvaluationConfig_& config,
                                                                       const StreamingXvaAggregator_& aggregator) {
            std::optional<PaymentBoundary_> distinctBoundary;
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (!csa || csa->marginCallBoundary_ == config.paymentBoundary_)
                    continue;
                REQUIRE(!distinctBoundary.has_value() || *distinctBoundary == csa->marginCallBoundary_,
                        "InvalidXvaConfig: mixed PrePayment and PostPayment CSA marginCallBoundary values are unsupported in one run");
                distinctBoundary = csa->marginCallBoundary_;
            }
            if (!distinctBoundary.has_value())
                return std::nullopt;
            return LinearRevaluator_(engine, trades, config.clockGrid_.observationDates_, *distinctBoundary);
        }

        void FillObservationDiscounts(const GsrPathChunk_& chunk,
                                      const LinearRevaluator_& revaluator,
                                      size_t count,
                                      size_t numObs,
                                      Vector_<>* obsDiscounts) {
            obsDiscounts->Resize(count * numObs);
            for (size_t p = 0; p < count; ++p)
                for (size_t o = 0; o < numObs; ++o)
                    (*obsDiscounts)[p * numObs + o] = chunk.DiscountFactor(p, revaluator.ObservationSimDateIndex(o));
        }

        void SimulateChunkCsaFx(const GsrPathEngine_& engine,
                                const GsrPathChunk_& chunk,
                                const Vector_<Date_>& obsDates,
                                const StreamingXvaAggregator_& aggregator,
                                Vector_<Vector_<>>* fxBuffers,
                                Vector_<const Vector_<>*>* fxPtrs) {
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (csa != nullptr && csa->fxSpec_.has_value()) {
                    SimulateCollateralFxChunk(engine, chunk, obsDates, *csa->fxSpec_, &(*fxBuffers)[g]);
                    (*fxPtrs)[g] = &(*fxBuffers)[g];
                } else {
                    (*fxPtrs)[g] = nullptr;
                }
            }
        }

        PortfolioXvaResult_ RunEngineXva(const GsrPathEngine_& engine, const Vector_<XvaTrade_>& trades, const XvaEvaluationConfig_& config) {
            REQUIRE(engine.EvaluationDate() == config.clockGrid_.valuationDate_,
                    "InvalidXvaConfig: model evaluation date does not match clockGrid valuation date");
            auto groupings = BuildNettingSetGroupings(trades);
            Vector_<String_> tradeIds;
            tradeIds.reserve(trades.size());
            for (const auto& trade : trades)
                tradeIds.push_back(trade.tradeId_);

            const auto inferredMaturities = InferMaturitiesForGroupings(trades, groupings);
            const LinearRevaluator_ revaluator(engine, trades, config.clockGrid_.observationDates_, config.paymentBoundary_);
            StreamingXvaAggregator_ aggregator(config, std::move(groupings), config.simulation_.nPaths_, trades.size(), inferredMaturities);
            const auto marginRevaluator = BuildOptionalMarginRevaluator(engine, trades, config, aggregator);

            const size_t totalPaths = config.simulation_.nPaths_;
            const size_t chunkSize = config.simulation_.chunkSize_;
            const size_t numObs = config.clockGrid_.observationDates_.size();
            const size_t numNs = aggregator.NumNettingSets();

            GsrPathChunk_ chunk;
            Vector_<> mtmBuffer, marginMtmBuffer, obsDiscounts;
            Vector_<Vector_<>> fxBuffers(numNs);
            Vector_<const Vector_<>*> fxPtrs(numNs, nullptr);

            for (size_t offset = 0; offset < totalPaths; offset += chunkSize) {
                const size_t count = std::min(chunkSize, totalPaths - offset);
                engine.GenerateChunk(offset, count, &chunk);
                revaluator.EvaluateChunk(chunk, &mtmBuffer);
                const Vector_<>* marginBufPtr = &mtmBuffer;
                if (marginRevaluator.has_value()) {
                    marginRevaluator->EvaluateChunk(chunk, &marginMtmBuffer);
                    marginBufPtr = &marginMtmBuffer;
                }
                FillObservationDiscounts(chunk, revaluator, count, numObs, &obsDiscounts);
                SimulateChunkCsaFx(engine, chunk, config.clockGrid_.observationDates_, aggregator, &fxBuffers, &fxPtrs);
                aggregator.ConsumeChunk(count, trades.size(), mtmBuffer, *marginBufPtr, obsDiscounts, fxPtrs);
            }
            return aggregator.Finalize(engine.Identity(), tradeIds);
        }

        Vector_<> BuildObsCreditWeights(const Vector_<>& intervalWeights, const Vector_<size_t>& co, size_t numObs, double rho) {
            Vector_<> out(numObs, 0.0);
            for (size_t k = 0; k < intervalWeights.size(); ++k) {
                out[co[k]] += (1.0 - rho) * intervalWeights[k];
                out[co[k + 1]] += rho * intervalWeights[k];
            }
            return out;
        }

        void BuildPathwiseObsWeights(const Vector_<>& intervalProbs,
                                     size_t pathIdx,
                                     size_t nIntervals,
                                     const Vector_<size_t>& co,
                                     double lgd,
                                     double rho,
                                     Vector_<>* out) {
            std::fill(out->begin(), out->end(), 0.0);
            for (size_t k = 0; k < nIntervals; ++k) {
                const double w = lgd * intervalProbs[pathIdx * nIntervals + k];
                (*out)[co[k]] += (1.0 - rho) * w;
                (*out)[co[k + 1]] += rho * w;
            }
        }

        void ZeroOptionalPathVector(size_t chunkPaths, Vector_<double>* out) {
            if (out != nullptr) {
                out->Resize(chunkPaths);
                std::fill(out->begin(), out->end(), 0.0);
            }
        }

        void ZeroOptionalNsPathVectors(size_t numNs, size_t chunkPaths, Vector_<Vector_<double>>* out) {
            if (out == nullptr)
                return;
            out->Resize(numNs);
            for (size_t g = 0; g < numNs; ++g) {
                (*out)[g].Resize(chunkPaths);
                std::fill((*out)[g].begin(), (*out)[g].end(), 0.0);
            }
        }

        void ComputeNettingSetPathMtm(const Vector_<size_t>& indices,
                                      size_t p,
                                      size_t numObs,
                                      size_t tradeStride,
                                      const Vector_<>& mtmBuffer,
                                      const Vector_<>& marginMtmBuffer,
                                      bool hasCsa,
                                      Vector_<>* pathNetMtm,
                                      Vector_<>* pathMarginMtm) {
            const bool separateMargin = hasCsa && (&marginMtmBuffer != &mtmBuffer);
            for (size_t o = 0; o < numObs; ++o) {
                const double* tradeMtm = &mtmBuffer[(p * numObs + o) * tradeStride];
                double net = 0.0;
                for (const size_t idx : indices)
                    net += tradeMtm[idx];
                (*pathNetMtm)[o] = net;
                if (separateMargin) {
                    const double* mTrade = &marginMtmBuffer[(p * numObs + o) * tradeStride];
                    double mNet = 0.0;
                    for (const size_t idx : indices)
                        mNet += mTrade[idx];
                    (*pathMarginMtm)[o] = mNet;
                } else if (hasCsa) {
                    (*pathMarginMtm)[o] = net;
                }
            }
        }

        void AccumulateCreditIntervals(const Vector_<>& pathDiscExp,
                                       const Vector_<size_t>& co,
                                       size_t nIntervals,
                                       double rho,
                                       bool usePathwise,
                                       double lgd,
                                       const Vector_<>& pathwiseProbs,
                                       size_t pathIdx,
                                       const Vector_<>& staticWeights,
                                       Vector_<>* sumPeriod) {
            for (size_t k = 0; k < nIntervals; ++k) {
                const double w = usePathwise ? (lgd * pathwiseProbs[pathIdx * nIntervals + k]) : staticWeights[k];
                (*sumPeriod)[k] += w * ((1.0 - rho) * pathDiscExp[co[k]] + rho * pathDiscExp[co[k + 1]]);
            }
        }

        void ValidateCreditParty(const std::optional<CreditPartyInput_>& party, const Date_& valDate, const char* label) {
            if (!party.has_value())
                return;
            REQUIRE(party->survivalCurve_.ValuationDate() == valDate, String_("InvalidXvaConfig: ") + label + " survival curve valuation date mismatch");
            REQUIRE(std::isfinite(party->recoveryRate_) && party->recoveryRate_ >= 0.0 && party->recoveryRate_ < 1.0,
                    String_("InvalidXvaConfig: ") + label + " recovery rate must lie in [0, 1)");
        }

        void FinalizeCreditSide(const Vector_<>& sumPeriod,
                                const Vector_<>& sumTrade,
                                double sumCollateral,
                                double stdErr,
                                double sign,
                                double invPaths,
                                Vector_<>* periodOut,
                                double* totalOut,
                                double* stdErrOut,
                                Vector_<>* tradeAllocOut,
                                double* collAllocOut) {
            periodOut->Resize(sumPeriod.size());
            double total = 0.0;
            for (size_t k = 0; k < sumPeriod.size(); ++k) {
                const double contrib = sign * sumPeriod[k] * invPaths;
                (*periodOut)[k] = contrib;
                total += contrib;
            }
            *totalOut = total;
            *stdErrOut = stdErr;
            tradeAllocOut->Resize(sumTrade.size());
            for (size_t i = 0; i < sumTrade.size(); ++i)
                (*tradeAllocOut)[i] = sign * sumTrade[i] * invPaths;
            *collAllocOut = sign * sumCollateral * invPaths;
        }
    } // namespace

    struct StreamingXvaAggregator_::Detail_ {
        struct ChunkContext_ {
            bool retainNs_ = false;
            bool retainTrade_ = false;
            size_t nIntervals_ = 0;
            bool usePathwiseCva_ = false;
            bool usePathwiseDva_ = false;
            bool hasCva_ = false;
            bool hasDva_ = false;
            double cvaLgd_ = 0.0;
            double dvaLgd_ = 0.0;
            double rho_ = 0.5;
        };

        static bool IsSideActive(const Vector_<>& staticWeights,
                                 bool usePathwise,
                                 const std::optional<CreditPartyInput_>& party,
                                 size_t nIntervals) {
            if (nIntervals == 0)
                return false;
            return !staticWeights.empty() || (usePathwise && party.has_value());
        }

        static ChunkContext_ BuildChunkContext(const XvaEvaluationConfig_& config,
                                               const Vector_<>& cvaIntervalWeights,
                                               const Vector_<>& dvaIntervalWeights,
                                               size_t chunkPaths,
                                               const PathwiseCreditWeights_* pathwiseWeights) {
            ChunkContext_ ctx;
            ctx.retainNs_ = config.cubeRetention_ != CubeRetentionPolicy_::Value_::None;
            ctx.retainTrade_ = config.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;
            ctx.nIntervals_ = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
            if (pathwiseWeights != nullptr) {
                pathwiseWeights->Validate(chunkPaths, ctx.nIntervals_);
                ctx.usePathwiseCva_ = !pathwiseWeights->counterpartyIntervalProb_.empty();
                ctx.usePathwiseDva_ = !pathwiseWeights->ownIntervalProb_.empty();
            }
            ctx.hasCva_ = IsSideActive(cvaIntervalWeights, ctx.usePathwiseCva_, config.counterpartyCredit_, ctx.nIntervals_);
            ctx.hasDva_ = IsSideActive(dvaIntervalWeights, ctx.usePathwiseDva_, config.ownCredit_, ctx.nIntervals_);
            ctx.cvaLgd_ = config.counterpartyCredit_.has_value() ? (1.0 - config.counterpartyCredit_->recoveryRate_) : 0.0;
            ctx.dvaLgd_ = config.ownCredit_.has_value() ? (1.0 - config.ownCredit_->recoveryRate_) : 0.0;
            ctx.rho_ = config.integrationRightWeight_;
            return ctx;
        }

        static void InitNettingSetAccum(const XvaEvaluationConfig_& config,
                                        const NettingSetGrouping_& grp,
                                        const std::map<String_, const CsaTerms_*>& csaByNs,
                                        const std::optional<Date_>& inferredMat,
                                        size_t totalPaths,
                                        size_t numObs,
                                        size_t nIntervals,
                                        bool retainNs,
                                        NsAccumulator_* acc) {
            const auto it = csaByNs.find(grp.nettingSetId_);
            if (it != csaByNs.end()) {
                acc->hasCsa_ = true;
                acc->csaTerms_ = *(it->second);
                acc->csaSchedule_ = BuildCsaScheduleMap(config.clockGrid_, acc->csaTerms_, inferredMat);
            }
            acc->sumEe_ = Vector_<>(numObs, 0.0);
            acc->sumEne_ = Vector_<>(numObs, 0.0);
            acc->sumDiscEe_ = Vector_<>(numObs, 0.0);
            acc->sumDiscEne_ = Vector_<>(numObs, 0.0);
            acc->sumCollateral_ = Vector_<>(numObs, 0.0);
            acc->sumDiscCollateral_ = Vector_<>(numObs, 0.0);
            acc->sumCvaPeriod_ = Vector_<>(nIntervals, 0.0);
            acc->sumDvaPeriod_ = Vector_<>(nIntervals, 0.0);
            acc->sumTradeCva_ = Vector_<>(grp.tradeIndices_.size(), 0.0);
            acc->sumTradeDva_ = Vector_<>(grp.tradeIndices_.size(), 0.0);
            acc->posExposureByObs_.Resize(numObs);
            for (size_t o = 0; o < numObs; ++o)
                acc->posExposureByObs_[o].reserve(totalPaths);
            if (retainNs) {
                acc->retainedMtm_.Resize(totalPaths * numObs);
                if (acc->hasCsa_)
                    acc->retainedCollateral_.Resize(totalPaths * numObs);
            }
        }

        static void RecordPathDiscountsAndCube(size_t p,
                                               size_t globalPath,
                                               size_t numObs,
                                               size_t numTrades,
                                               size_t tradeStride,
                                               bool retainNs,
                                               bool retainTrade,
                                               const Vector_<>& discountFactors,
                                               const Vector_<>& mtmBuffer,
                                               Vector_<>* sumDiscountFactors,
                                               Vector_<>* retainedDiscounts,
                                               Vector_<>* retainedCube) {
            for (size_t o = 0; o < numObs; ++o) {
                const double df = discountFactors[p * numObs + o];
                (*sumDiscountFactors)[o] += df;
                if (retainNs)
                    (*retainedDiscounts)[globalPath * numObs + o] = df;
                if (retainTrade)
                    std::copy_n(&mtmBuffer[(p * numObs + o) * tradeStride], numTrades, &(*retainedCube)[(globalPath * numObs + o) * numTrades]);
            }
        }

        static void AccumulateObsAllocation(const Vector_<size_t>& indices,
                                            const double* tradeMtm,
                                            double cvaScale,
                                            double dvaScale,
                                            double effColl,
                                            NsAccumulator_* acc) {
            for (size_t localT = 0; localT < indices.size(); ++localT) {
                acc->sumTradeCva_[localT] += cvaScale * tradeMtm[indices[localT]];
                acc->sumTradeDva_[localT] += dvaScale * tradeMtm[indices[localT]];
            }
            if (acc->hasCsa_) {
                acc->sumCollateralCva_ += cvaScale * (-effColl);
                acc->sumCollateralDva_ += dvaScale * (-effColl);
            }
        }

        static void AccumulateNsPathObs(NsAccumulator_* acc,
                                        const Vector_<size_t>& indices,
                                        size_t p,
                                        size_t globalPath,
                                        size_t numObs,
                                        size_t tradeStride,
                                        bool retainNs,
                                        bool hasCva,
                                        bool hasDva,
                                        const Vector_<>& mtmBuffer,
                                        const Vector_<>& discountFactors,
                                        const Vector_<>& pathNetMtm,
                                        const Vector_<>& effCollateralRep,
                                        const Vector_<>& activeCvaObsW,
                                        const Vector_<>& activeDvaObsW,
                                        Vector_<>* pathPortfolioPos,
                                        Vector_<>* pathDiscPos,
                                        Vector_<>* pathDiscNeg,
                                        double* pathNsCva,
                                        double* pathNsDva) {
            for (size_t o = 0; o < numObs; ++o) {
                const double df = discountFactors[p * numObs + o];
                const double effColl = effCollateralRep[o];
                const double netExp = pathNetMtm[o] - effColl;
                if (retainNs) {
                    acc->retainedMtm_[globalPath * numObs + o] = pathNetMtm[o];
                    if (acc->hasCsa_)
                        acc->retainedCollateral_[globalPath * numObs + o] = effColl;
                }
                const double pos = std::max(netExp, 0.0);
                const double neg = std::min(netExp, 0.0);
                (*pathPortfolioPos)[o] += pos;
                (*pathDiscPos)[o] = df * pos;
                (*pathDiscNeg)[o] = df * neg;
                acc->sumEe_[o] += pos;
                acc->sumEne_[o] += neg;
                acc->sumDiscEe_[o] += (*pathDiscPos)[o];
                acc->sumDiscEne_[o] += (*pathDiscNeg)[o];
                acc->sumCollateral_[o] += effColl;
                acc->sumDiscCollateral_[o] += df * effColl;
                acc->posExposureByObs_[o].push_back(pos);

                const double cvaScale = (hasCva && pos > 0.0) ? activeCvaObsW[o] * df : 0.0;
                const double dvaScale = (hasDva && neg < 0.0) ? activeDvaObsW[o] * df : 0.0;
                *pathNsCva += cvaScale * pos;
                *pathNsDva += dvaScale * neg;
                AccumulateObsAllocation(indices, &mtmBuffer[(p * numObs + o) * tradeStride], cvaScale, dvaScale, effColl, acc);
            }
        }

        static void UpdateNsPathCredit(bool active,
                                       const Vector_<>& pathDiscExp,
                                       const Vector_<size_t>& co,
                                       size_t nIntervals,
                                       double rho,
                                       bool usePathwise,
                                       double lgd,
                                       const Vector_<>& probs,
                                       size_t p,
                                       const Vector_<>& staticW,
                                       double pathNsVal,
                                       size_t g,
                                       Vector_<>* sumPeriod,
                                       RunningStats_* stats,
                                       double* totalPathVal,
                                       Vector_<Vector_<double>>* outPathNs) {
            if (!active)
                return;
            AccumulateCreditIntervals(pathDiscExp, co, nIntervals, rho, usePathwise, lgd, probs, p, staticW, sumPeriod);
            stats->Add(pathNsVal);
            *totalPathVal += pathNsVal;
            if (outPathNs != nullptr)
                (*outPathNs)[g][p] = pathNsVal;
        }

        static void EvaluateNsEffectiveCollateral(const NsAccumulator_& acc,
                                                  size_t g,
                                                  size_t p,
                                                  size_t numObs,
                                                  const Vector_<const Vector_<>*>& csaFxRatesByNs,
                                                  const Vector_<>& pathMarginMtm,
                                                  Vector_<>* settledBalanceCsa,
                                                  Vector_<>* effCollateralRep) {
            if (!acc.hasCsa_) {
                std::fill(effCollateralRep->begin(), effCollateralRep->end(), 0.0);
                return;
            }
            const Vector_<>* fxVec = g < csaFxRatesByNs.size() ? csaFxRatesByNs[g] : nullptr;
            const double* fxAtObs = fxVec != nullptr ? &(*fxVec)[p * numObs] : nullptr;
            EvaluatePathCollateral(acc.csaTerms_, acc.csaSchedule_, &pathMarginMtm[0], fxAtObs, numObs, settledBalanceCsa, effCollateralRep);
        }

        static void RecordPortfolioPathCredit(bool active,
                                              double totalVal,
                                              size_t p,
                                              RunningStats_* stats,
                                              Vector_<double>* outPathPort) {
            if (!active)
                return;
            stats->Add(totalVal);
            if (outPathPort != nullptr)
                (*outPathPort)[p] = totalVal;
        }

        static const Vector_<>& ActiveObsWeights(bool usePathwise,
                                                 const Vector_<>& probs,
                                                 size_t p,
                                                 size_t nIntervals,
                                                 const Vector_<size_t>& co,
                                                 double lgd,
                                                 double rho,
                                                 const Vector_<>& staticObsWeights,
                                                 Vector_<>* pathBuf) {
            if (!usePathwise)
                return staticObsWeights;
            BuildPathwiseObsWeights(probs, p, nIntervals, co, lgd, rho, pathBuf);
            return *pathBuf;
        }

        struct PathScratch_ {
            Vector_<> netMtm_, marginMtm_, settledCsa_, effCollRep_, portfolioPos_, discPos_, discNeg_, cvaObsW_, dvaObsW_;
            explicit PathScratch_(size_t nObs)
                : netMtm_(nObs, 0.0), marginMtm_(nObs, 0.0), settledCsa_(nObs, 0.0), effCollRep_(nObs, 0.0), portfolioPos_(nObs, 0.0),
                  discPos_(nObs, 0.0), discNeg_(nObs, 0.0), cvaObsW_(nObs, 0.0), dvaObsW_(nObs, 0.0) {}
        };

        static void ProcessSinglePath(StreamingXvaAggregator_* self,
                                      const ChunkContext_& ctx,
                                      size_t p,
                                      size_t tradeStride,
                                      const Vector_<>& mtmBuffer,
                                      const Vector_<>& marginMtmBuffer,
                                      const Vector_<>& discountFactors,
                                      const Vector_<const Vector_<>*>& csaFxRatesByNs,
                                      const Vector_<>& cvaProbs,
                                      const Vector_<>& dvaProbs,
                                      PathScratch_* sc,
                                      Vector_<double>* outPathPortfolioCva,
                                      Vector_<double>* outPathPortfolioDva,
                                      Vector_<Vector_<double>>* outPathNsCva,
                                      Vector_<Vector_<double>>* outPathNsDva) {
            const size_t globalPath = self->pathsProcessed_ + p;
            const auto& co = self->config_.clockGrid_.closeoutDateIndex_;
            std::fill(sc->portfolioPos_.begin(), sc->portfolioPos_.end(), 0.0);
            RecordPathDiscountsAndCube(p, globalPath, self->numObs_, self->numTrades_, tradeStride, ctx.retainNs_, ctx.retainTrade_, discountFactors,
                                       mtmBuffer, &self->sumDiscountFactors_, &self->retainedDiscountFactors_, &self->retainedTradeCube_);
            const auto& activeCvaW = ActiveObsWeights(ctx.usePathwiseCva_, cvaProbs, p, ctx.nIntervals_, co, ctx.cvaLgd_, ctx.rho_,
                                                      self->cvaObsWeights_, &sc->cvaObsW_);
            const auto& activeDvaW = ActiveObsWeights(ctx.usePathwiseDva_, dvaProbs, p, ctx.nIntervals_, co, ctx.dvaLgd_, ctx.rho_,
                                                      self->dvaObsWeights_, &sc->dvaObsW_);
            double totalPathCva = 0.0, totalPathDva = 0.0;
            for (size_t g = 0; g < self->groupings_.size(); ++g) {
                auto& acc = self->nsAcc_[g];
                const auto& indices = self->groupings_[g].tradeIndices_;
                ComputeNettingSetPathMtm(indices, p, self->numObs_, tradeStride, mtmBuffer, marginMtmBuffer, acc.hasCsa_, &sc->netMtm_,
                                         &sc->marginMtm_);
                EvaluateNsEffectiveCollateral(acc, g, p, self->numObs_, csaFxRatesByNs, sc->marginMtm_, &sc->settledCsa_, &sc->effCollRep_);
                double pathNsCva = 0.0, pathNsDva = 0.0;
                AccumulateNsPathObs(&acc, indices, p, globalPath, self->numObs_, tradeStride, ctx.retainNs_, ctx.hasCva_, ctx.hasDva_, mtmBuffer,
                                    discountFactors, sc->netMtm_, sc->effCollRep_, activeCvaW, activeDvaW, &sc->portfolioPos_, &sc->discPos_,
                                    &sc->discNeg_, &pathNsCva, &pathNsDva);
                UpdateNsPathCredit(ctx.hasCva_, sc->discPos_, co, ctx.nIntervals_, ctx.rho_, ctx.usePathwiseCva_, ctx.cvaLgd_, cvaProbs, p,
                                   self->cvaIntervalWeights_, pathNsCva, g, &acc.sumCvaPeriod_, &acc.cvaStats_, &totalPathCva, outPathNsCva);
                UpdateNsPathCredit(ctx.hasDva_, sc->discNeg_, co, ctx.nIntervals_, ctx.rho_, ctx.usePathwiseDva_, ctx.dvaLgd_, dvaProbs, p,
                                   self->dvaIntervalWeights_, pathNsDva, g, &acc.sumDvaPeriod_, &acc.dvaStats_, &totalPathDva, outPathNsDva);
            }
            for (size_t o = 0; o < self->numObs_; ++o)
                self->portfolioPosExposureByObs_[o].push_back(sc->portfolioPos_[o]);
            RecordPortfolioPathCredit(ctx.hasCva_, totalPathCva, p, &self->portfolioCvaStats_, outPathPortfolioCva);
            RecordPortfolioPathCredit(ctx.hasDva_, totalPathDva, p, &self->portfolioDvaStats_, outPathPortfolioDva);
        }

        static NettingSetResult_ FinalizeNettingSetResult(const XvaEvaluationConfig_& config,
                                                          const NettingSetGrouping_& grp,
                                                          const Vector_<String_>& tradeIds,
                                                          size_t numObs,
                                                          size_t nIntervals,
                                                          double invPaths,
                                                          double sign,
                                                          NsAccumulator_* acc,
                                                          PortfolioXvaResult_* result) {
            NettingSetResult_ ns;
            ns.nettingSetId_ = grp.nettingSetId_;
            ns.signConvention_ = config.signConvention_;
            ns.hasCsa_ = acc->hasCsa_;
            ns.tradeIds_.reserve(grp.tradeIndices_.size());
            for (const size_t idx : grp.tradeIndices_)
                ns.tradeIds_.push_back(tradeIds[idx]);
            ns.ee_.Resize(numObs);
            ns.ene_.Resize(numObs);
            ns.discountedEe_.Resize(numObs);
            ns.discountedEne_.Resize(numObs);
            ns.pfe_.Resize(numObs);
            ns.expectedCollateralBalance_.Resize(numObs);
            ns.discountedExpectedCollateralBalance_.Resize(numObs);
            for (size_t o = 0; o < numObs; ++o) {
                ns.ee_[o] = acc->sumEe_[o] * invPaths;
                ns.ene_[o] = acc->sumEne_[o] * invPaths;
                ns.discountedEe_[o] = acc->sumDiscEe_[o] * invPaths;
                ns.discountedEne_[o] = acc->sumDiscEne_[o] * invPaths;
                ns.expectedCollateralBalance_[o] = acc->sumCollateral_[o] * invPaths;
                ns.discountedExpectedCollateralBalance_[o] = acc->sumDiscCollateral_[o] * invPaths;
                ns.pfe_[o] = LinearQuantile(&acc->posExposureByObs_[o], config.pfeQuantile_);
                result->portfolioEe_[o] += ns.ee_[o];
                result->portfolioEne_[o] += ns.ene_[o];
                result->portfolioDiscountedEe_[o] += ns.discountedEe_[o];
                result->portfolioDiscountedEne_[o] += ns.discountedEne_[o];
            }
            if (config.counterpartyCredit_.has_value() && nIntervals > 0)
                FinalizeCreditSide(acc->sumCvaPeriod_, acc->sumTradeCva_, acc->sumCollateralCva_, acc->cvaStats_.StdError(), sign, invPaths,
                                   &ns.cvaPeriodContributions_, &ns.cva_, &ns.cvaStdError_, &ns.tradeCvaAllocation_, &ns.collateralCvaAllocation_);
            if (config.ownCredit_.has_value() && nIntervals > 0)
                FinalizeCreditSide(acc->sumDvaPeriod_, acc->sumTradeDva_, acc->sumCollateralDva_, acc->dvaStats_.StdError(), sign, invPaths,
                                   &ns.dvaPeriodContributions_, &ns.dva_, &ns.dvaStdError_, &ns.tradeDvaAllocation_, &ns.collateralDvaAllocation_);
            ns.retainedNettingSetMtm_ = std::move(acc->retainedMtm_);
            ns.retainedCollateralBalance_ = std::move(acc->retainedCollateral_);
            return ns;
        }

        static PortfolioXvaResult_ InitResultShell(const XvaEvaluationConfig_& config,
                                                   const ScenarioIdentity_& identity,
                                                   const Vector_<String_>& tradeIds,
                                                   size_t numObs,
                                                   const Vector_<>& sumDiscountFactors,
                                                   double invPaths) {
            PortfolioXvaResult_ result;
            result.identity_ = identity;
            result.signConvention_ = config.signConvention_;
            result.observationDates_ = config.clockGrid_.observationDates_;
            result.defaultGrid_ = config.clockGrid_.defaultGrid_;
            result.tradeIds_ = tradeIds;
            result.portfolioEe_ = Vector_<>(numObs, 0.0);
            result.portfolioEne_ = Vector_<>(numObs, 0.0);
            result.portfolioDiscountedEe_ = Vector_<>(numObs, 0.0);
            result.portfolioDiscountedEne_ = Vector_<>(numObs, 0.0);
            result.portfolioPfe_ = Vector_<>(numObs, 0.0);
            result.meanDiscountFactors_ = Vector_<>(numObs, 0.0);
            for (size_t o = 0; o < numObs; ++o)
                result.meanDiscountFactors_[o] = sumDiscountFactors[o] * invPaths;
            return result;
        }
    };

    void StreamingXvaAggregator_::RunningStats_::Add(double x) {
        ++count_;
        const double delta = x - mean_;
        mean_ += delta / static_cast<double>(count_);
        const double delta2 = x - mean_;
        m2_ += delta * delta2;
    }

    double StreamingXvaAggregator_::RunningStats_::StdError() const {
        if (count_ <= 1)
            return 0.0;
        const double variance = m2_ / static_cast<double>(count_ - 1);
        return std::sqrt(std::max(0.0, variance) / static_cast<double>(count_));
    }

    StreamingXvaAggregator_::StreamingXvaAggregator_(const XvaEvaluationConfig_& config,
                                                     Vector_<NettingSetGrouping_> groupings,
                                                     size_t totalPaths,
                                                     size_t numTrades,
                                                     const Vector_<std::optional<Date_>>& inferredFinalMaturities)
        : config_(config), groupings_(std::move(groupings)), totalPaths_(totalPaths), numObs_(config.clockGrid_.observationDates_.size()),
          numTrades_(numTrades) {
        cvaIntervalWeights_ =
            BuildCreditIntervalWeights(config_.counterpartyCredit_, config_.ownCredit_, config_.clockGrid_.defaultGrid_, config_.defaultWeightMode_);
        dvaIntervalWeights_ =
            BuildCreditIntervalWeights(config_.ownCredit_, config_.counterpartyCredit_, config_.clockGrid_.defaultGrid_, config_.defaultWeightMode_);
        const size_t nIntervals = config_.clockGrid_.defaultGrid_.size() > 1 ? config_.clockGrid_.defaultGrid_.size() - 1 : 0;
        cvaObsWeights_ =
            BuildObsCreditWeights(cvaIntervalWeights_, config_.clockGrid_.closeoutDateIndex_, numObs_, config_.integrationRightWeight_);
        dvaObsWeights_ =
            BuildObsCreditWeights(dvaIntervalWeights_, config_.clockGrid_.closeoutDateIndex_, numObs_, config_.integrationRightWeight_);

        std::map<String_, const CsaTerms_*> csaByNs;
        for (const auto& csa : config_.csaAgreements_)
            csaByNs.emplace(csa.nettingSetId_, &csa);

        const bool retainNs = config_.cubeRetention_ != CubeRetentionPolicy_::Value_::None;
        nsAcc_.Resize(groupings_.size());
        for (size_t g = 0; g < groupings_.size(); ++g) {
            const auto inferredMat = g < inferredFinalMaturities.size() ? inferredFinalMaturities[g] : std::nullopt;
            Detail_::InitNettingSetAccum(config_, groupings_[g], csaByNs, inferredMat, totalPaths_, numObs_, nIntervals, retainNs, &nsAcc_[g]);
        }

        sumDiscountFactors_ = Vector_<>(numObs_, 0.0);
        portfolioPosExposureByObs_.Resize(numObs_);
        for (size_t o = 0; o < numObs_; ++o)
            portfolioPosExposureByObs_[o].reserve(totalPaths_);
        if (retainNs)
            retainedDiscountFactors_.Resize(totalPaths_ * numObs_);
        if (config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube)
            retainedTradeCube_.Resize(totalPaths_ * numObs_ * numTrades_);
    }

    bool StreamingXvaAggregator_::HasAnyCsa() const {
        for (const auto& acc : nsAcc_)
            if (acc.hasCsa_)
                return true;
        return false;
    }

    const CsaTerms_* StreamingXvaAggregator_::CsaForNettingSet(size_t nsIdx) const {
        return nsAcc_[nsIdx].hasCsa_ ? &nsAcc_[nsIdx].csaTerms_ : nullptr;
    }

    void StreamingXvaAggregator_::ConsumeChunk(size_t chunkPaths,
                                               size_t tradeBufferStride,
                                               const Vector_<>& mtmBuffer,
                                               const Vector_<>& marginMtmBuffer,
                                               const Vector_<>& discountFactors,
                                               const Vector_<const Vector_<>*>& csaFxRatesByNs,
                                               Vector_<double>* outPathPortfolioCva,
                                               Vector_<double>* outPathPortfolioDva,
                                               Vector_<Vector_<double>>* outPathNsCva,
                                               Vector_<Vector_<double>>* outPathNsDva,
                                               const PathwiseCreditWeights_* pathwiseWeights) {
        const auto ctx = Detail_::BuildChunkContext(config_, cvaIntervalWeights_, dvaIntervalWeights_, chunkPaths, pathwiseWeights);
        ZeroOptionalPathVector(chunkPaths, outPathPortfolioCva);
        ZeroOptionalPathVector(chunkPaths, outPathPortfolioDva);
        ZeroOptionalNsPathVectors(groupings_.size(), chunkPaths, outPathNsCva);
        ZeroOptionalNsPathVectors(groupings_.size(), chunkPaths, outPathNsDva);

        Detail_::PathScratch_ scratch(numObs_);
        const Vector_<> emptyProbs;
        const Vector_<>& cvaProbs = ctx.usePathwiseCva_ ? pathwiseWeights->counterpartyIntervalProb_ : emptyProbs;
        const Vector_<>& dvaProbs = ctx.usePathwiseDva_ ? pathwiseWeights->ownIntervalProb_ : emptyProbs;
        for (size_t p = 0; p < chunkPaths; ++p)
            Detail_::ProcessSinglePath(this, ctx, p, tradeBufferStride, mtmBuffer, marginMtmBuffer, discountFactors, csaFxRatesByNs, cvaProbs,
                                       dvaProbs, &scratch, outPathPortfolioCva, outPathPortfolioDva, outPathNsCva, outPathNsDva);
        pathsProcessed_ += chunkPaths;
    }

    PortfolioXvaResult_ StreamingXvaAggregator_::Finalize(const ScenarioIdentity_& identity, const Vector_<String_>& tradeIds) {
        REQUIRE(pathsProcessed_ == totalPaths_ && totalPaths_ > 0, "InvalidXvaAggregation: path count mismatch during finalization");
        const double invPaths = 1.0 / static_cast<double>(totalPaths_);
        const double sign = config_.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
        const size_t nIntervals = config_.clockGrid_.defaultGrid_.size() > 1 ? config_.clockGrid_.defaultGrid_.size() - 1 : 0;

        PortfolioXvaResult_ result = Detail_::InitResultShell(config_, identity, tradeIds, numObs_, sumDiscountFactors_, invPaths);
        result.nettingSets_.Resize(groupings_.size());
        for (size_t g = 0; g < groupings_.size(); ++g) {
            result.nettingSets_[g] =
                Detail_::FinalizeNettingSetResult(config_, groupings_[g], tradeIds, numObs_, nIntervals, invPaths, sign, &nsAcc_[g], &result);
            result.totalCva_ += result.nettingSets_[g].cva_;
            result.totalDva_ += result.nettingSets_[g].dva_;
        }
        for (size_t o = 0; o < numObs_; ++o)
            result.portfolioPfe_[o] = LinearQuantile(&portfolioPosExposureByObs_[o], config_.pfeQuantile_);
        result.totalCvaStdError_ = cvaIntervalWeights_.empty() ? 0.0 : portfolioCvaStats_.StdError();
        result.totalDvaStdError_ = dvaIntervalWeights_.empty() ? 0.0 : portfolioDvaStats_.StdError();
        result.retainedTradeCube_ = std::move(retainedTradeCube_);
        result.retainedDiscountFactors_ = std::move(retainedDiscountFactors_);
        return result;
    }

    void XvaEvaluationConfig_::Validate() const {
        clockGrid_.Validate();
        REQUIRE(simulation_.nPaths_ > 0 && simulation_.chunkSize_ > 0, "InvalidXvaConfig: nPaths and chunkSize must be positive");
        REQUIRE(paymentBoundary_ != PaymentBoundary_::Value_::_NOT_SET, "InvalidXvaConfig: payment boundary must be set");
        REQUIRE(signConvention_ != XvaSignConvention_::Value_::_NOT_SET, "InvalidXvaConfig: sign convention must be set");
        REQUIRE(cubeRetention_ != CubeRetentionPolicy_::Value_::_NOT_SET, "InvalidXvaConfig: cube retention policy must be set");
        REQUIRE(defaultWeightMode_ != DefaultWeightMode_::Value_::_NOT_SET, "InvalidXvaConfig: defaultWeightMode must be set");
        REQUIRE(std::isfinite(pfeQuantile_) && pfeQuantile_ > 0.0 && pfeQuantile_ < 1.0, "InvalidXvaConfig: pfeQuantile must lie in (0, 1)");
        REQUIRE(std::isfinite(integrationRightWeight_) && integrationRightWeight_ >= 0.0 && integrationRightWeight_ <= 1.0,
                "InvalidXvaConfig: integrationRightWeight must lie in [0, 1]");
        ValidateCreditParty(counterpartyCredit_, clockGrid_.valuationDate_, "counterparty");
        ValidateCreditParty(ownCredit_, clockGrid_.valuationDate_, "own");
        std::set<String_> seenCsa;
        for (const auto& csa : csaAgreements_) {
            csa.Validate();
            REQUIRE(seenCsa.insert(csa.nettingSetId_).second,
                    "InvalidXvaConfig: duplicate CSA agreement for nettingSetId '" + csa.nettingSetId_ + "'");
        }
    }

    PortfolioXvaResult_ EvaluateGsrPortfolioXva(const GSRModelData_& model,
                                                const Vector_<XvaTrade_>& trades,
                                                const XvaEvaluationConfig_& config) {
        config.Validate();
        REQUIRE(!trades.empty(), "InvalidXvaPortfolio: trades must be non-empty");
        const auto requiredDates = CollectRequiredSimulationDates(trades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_);
        const GsrPathEngine_ engine(model, requiredDates, config.simulation_, config.paymentBoundary_);
        return RunEngineXva(engine, trades, config);
    }

    PortfolioXvaResult_ EvaluateGsrPortfolioXva(const MultiFactorGSRModelData_& model,
                                                const Vector_<XvaTrade_>& trades,
                                                const XvaEvaluationConfig_& config) {
        config.Validate();
        REQUIRE(!trades.empty(), "InvalidXvaPortfolio: trades must be non-empty");
        const auto requiredDates = CollectRequiredSimulationDates(trades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_);
        const GsrPathEngine_ engine(model, requiredDates, config.simulation_, config.paymentBoundary_);
        return RunEngineXva(engine, trades, config);
    }

    PortfolioXvaResult_ AggregatePrecomputedExposures(const TradeExposureChunk_& exposures, const XvaEvaluationConfig_& config) {
        config.Validate();
        exposures.Validate();
        REQUIRE(exposures.observationDates_ == config.clockGrid_.observationDates_,
                "InvalidXvaAggregation: exposure chunk observation dates differ from clockGrid");
        REQUIRE(exposures.identity_.boundary_ == config.paymentBoundary_,
                "InvalidXvaAggregation: exposure chunk payment boundary differs from config");
        auto groupings = BuildNettingSetGroupings(exposures.tradeIds_, exposures.nettingSetIds_);
        Vector_<const Vector_<>*> fxPtrs(groupings.size(), nullptr);
        for (size_t g = 0; g < groupings.size(); ++g) {
            const auto it = exposures.csaFxRates_.find(groupings[g].nettingSetId_);
            if (it != exposures.csaFxRates_.end())
                fxPtrs[g] = &it->second;
        }
        StreamingXvaAggregator_ aggregator(config, std::move(groupings), exposures.NumPaths(), exposures.NumTrades());
        const Vector_<>& marginMtm = exposures.marginMtm_.empty() ? exposures.mtm_ : exposures.marginMtm_;
        const PathwiseCreditWeights_* pw = exposures.pathwiseCreditWeights_.has_value() ? &(*exposures.pathwiseCreditWeights_) : nullptr;
        aggregator.ConsumeChunk(exposures.NumPaths(), exposures.NumTrades(), exposures.mtm_, marginMtm, exposures.discountFactors_, fxPtrs, nullptr,
                                nullptr, nullptr, nullptr, pw);
        return aggregator.Finalize(exposures.identity_, exposures.tradeIds_);
    }
} // namespace Dal::Xva
