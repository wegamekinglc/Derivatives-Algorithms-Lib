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

        PortfolioXvaResult_ RunEngineXva(const GsrPathEngine_& engine, const Vector_<XvaTrade_>& trades, const XvaEvaluationConfig_& config) {
            REQUIRE(engine.EvaluationDate() == config.clockGrid_.valuationDate_,
                    "InvalidXvaConfig: model evaluation date does not match clockGrid valuation date");
            auto groupings = BuildNettingSetGroupings(trades);
            Vector_<String_> tradeIds;
            tradeIds.reserve(trades.size());
            for (const auto& trade : trades)
                tradeIds.push_back(trade.tradeId_);

            Vector_<std::optional<Date_>> inferredMaturities(groupings.size());
            for (size_t g = 0; g < groupings.size(); ++g) {
                const Date_ mat = InferNettingSetFinalMaturity(trades, groupings[g].tradeIndices_);
                if (mat.IsValid())
                    inferredMaturities[g] = mat;
            }

            const LinearRevaluator_ revaluator(engine, trades, config.clockGrid_.observationDates_, config.paymentBoundary_);
            StreamingXvaAggregator_ aggregator(config, std::move(groupings), config.simulation_.nPaths_, trades.size(), inferredMaturities);

            // Check whether any active CSA uses a margin-call payment boundary distinct from config.paymentBoundary_.
            std::optional<LinearRevaluator_> postMarginRevaluator;
            std::optional<LinearRevaluator_> preMarginRevaluator;
            for (size_t g = 0; g < aggregator.NumNettingSets(); ++g) {
                const auto* csa = aggregator.CsaForNettingSet(g);
                if (!csa || csa->marginCallBoundary_ == config.paymentBoundary_)
                    continue;
                if (csa->marginCallBoundary_ == PaymentBoundary_::Value_::PostPayment && !postMarginRevaluator.has_value())
                    postMarginRevaluator.emplace(engine, trades, config.clockGrid_.observationDates_, PaymentBoundary_::Value_::PostPayment);
                if (csa->marginCallBoundary_ == PaymentBoundary_::Value_::PrePayment && !preMarginRevaluator.has_value())
                    preMarginRevaluator.emplace(engine, trades, config.clockGrid_.observationDates_, PaymentBoundary_::Value_::PrePayment);
            }

            // Validate single consistent margin-call boundary if distinct from exposure boundary.
            REQUIRE(!(postMarginRevaluator.has_value() && preMarginRevaluator.has_value()),
                    "InvalidXvaConfig: mixed PrePayment and PostPayment CSA marginCallBoundary values are unsupported in one run");
            const LinearRevaluator_* marginRevaluator =
                postMarginRevaluator.has_value() ? &(*postMarginRevaluator) : (preMarginRevaluator.has_value() ? &(*preMarginRevaluator) : nullptr);

            const size_t totalPaths = config.simulation_.nPaths_;
            const size_t chunkSize = config.simulation_.chunkSize_;
            const size_t numObs = config.clockGrid_.observationDates_.size();
            const size_t numNs = aggregator.NumNettingSets();

            GsrPathChunk_ chunk;
            Vector_<> mtmBuffer;
            Vector_<> marginMtmBuffer;
            Vector_<> obsDiscounts;
            Vector_<Vector_<>> fxBuffers(numNs);
            Vector_<const Vector_<>*> fxPtrs(numNs, nullptr);

            for (size_t offset = 0; offset < totalPaths; offset += chunkSize) {
                const size_t count = std::min(chunkSize, totalPaths - offset);
                engine.GenerateChunk(offset, count, &chunk);
                revaluator.EvaluateChunk(chunk, &mtmBuffer);

                const Vector_<>* marginBufPtr = &mtmBuffer;
                if (marginRevaluator != nullptr) {
                    marginRevaluator->EvaluateChunk(chunk, &marginMtmBuffer);
                    marginBufPtr = &marginMtmBuffer;
                }

                obsDiscounts.Resize(count * numObs);
                for (size_t p = 0; p < count; ++p)
                    for (size_t o = 0; o < numObs; ++o)
                        obsDiscounts[p * numObs + o] = chunk.DiscountFactor(p, revaluator.ObservationSimDateIndex(o));

                for (size_t g = 0; g < numNs; ++g) {
                    const auto* csa = aggregator.CsaForNettingSet(g);
                    if (csa != nullptr && csa->fxSpec_.has_value()) {
                        SimulateCollateralFxChunk(engine, chunk, config.clockGrid_.observationDates_, *csa->fxSpec_, &fxBuffers[g]);
                        fxPtrs[g] = &fxBuffers[g];
                    } else {
                        fxPtrs[g] = nullptr;
                    }
                }

                aggregator.ConsumeChunk(count, trades.size(), mtmBuffer, *marginBufPtr, obsDiscounts, fxPtrs);
            }

            return aggregator.Finalize(engine.Identity(), tradeIds);
        }
    } // namespace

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

        const double rho = config_.integrationRightWeight_;
        const auto& co = config_.clockGrid_.closeoutDateIndex_;
        const size_t nIntervals = config_.clockGrid_.defaultGrid_.size() > 1 ? config_.clockGrid_.defaultGrid_.size() - 1 : 0;

        cvaObsWeights_.Resize(numObs_);
        std::fill(cvaObsWeights_.begin(), cvaObsWeights_.end(), 0.0);
        if (!cvaIntervalWeights_.empty()) {
            for (size_t k = 0; k < nIntervals; ++k) {
                cvaObsWeights_[co[k]] += (1.0 - rho) * cvaIntervalWeights_[k];
                cvaObsWeights_[co[k + 1]] += rho * cvaIntervalWeights_[k];
            }
        }

        dvaObsWeights_.Resize(numObs_);
        std::fill(dvaObsWeights_.begin(), dvaObsWeights_.end(), 0.0);
        if (!dvaIntervalWeights_.empty()) {
            for (size_t k = 0; k < nIntervals; ++k) {
                dvaObsWeights_[co[k]] += (1.0 - rho) * dvaIntervalWeights_[k];
                dvaObsWeights_[co[k + 1]] += rho * dvaIntervalWeights_[k];
            }
        }

        std::map<String_, const CsaTerms_*> csaByNs;
        for (const auto& csa : config_.csaAgreements_)
            csaByNs.emplace(csa.nettingSetId_, &csa);

        const bool retainNs = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::NettingSetOnly ||
                              config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;
        const bool retainTrade = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;

        nsAcc_.Resize(groupings_.size());
        for (size_t g = 0; g < groupings_.size(); ++g) {
            auto& acc = nsAcc_[g];
            const auto it = csaByNs.find(groupings_[g].nettingSetId_);
            if (it != csaByNs.end()) {
                acc.hasCsa_ = true;
                acc.csaTerms_ = *(it->second);
                const std::optional<Date_> inferredMat = g < inferredFinalMaturities.size() ? inferredFinalMaturities[g] : std::nullopt;
                acc.csaSchedule_ = BuildCsaScheduleMap(config_.clockGrid_, acc.csaTerms_, inferredMat);
            }

            acc.sumEe_.Resize(numObs_);
            acc.sumEne_.Resize(numObs_);
            acc.sumDiscEe_.Resize(numObs_);
            acc.sumDiscEne_.Resize(numObs_);
            acc.sumCollateral_.Resize(numObs_);
            acc.sumDiscCollateral_.Resize(numObs_);
            acc.sumCvaPeriod_.Resize(nIntervals);
            acc.sumDvaPeriod_.Resize(nIntervals);
            std::fill(acc.sumEe_.begin(), acc.sumEe_.end(), 0.0);
            std::fill(acc.sumEne_.begin(), acc.sumEne_.end(), 0.0);
            std::fill(acc.sumDiscEe_.begin(), acc.sumDiscEe_.end(), 0.0);
            std::fill(acc.sumDiscEne_.begin(), acc.sumDiscEne_.end(), 0.0);
            std::fill(acc.sumCollateral_.begin(), acc.sumCollateral_.end(), 0.0);
            std::fill(acc.sumDiscCollateral_.begin(), acc.sumDiscCollateral_.end(), 0.0);
            std::fill(acc.sumCvaPeriod_.begin(), acc.sumCvaPeriod_.end(), 0.0);
            std::fill(acc.sumDvaPeriod_.begin(), acc.sumDvaPeriod_.end(), 0.0);

            const size_t nt = groupings_[g].tradeIndices_.size();
            acc.sumTradeCva_.Resize(nt);
            acc.sumTradeDva_.Resize(nt);
            std::fill(acc.sumTradeCva_.begin(), acc.sumTradeCva_.end(), 0.0);
            std::fill(acc.sumTradeDva_.begin(), acc.sumTradeDva_.end(), 0.0);

            acc.posExposureByObs_.Resize(numObs_);
            for (size_t o = 0; o < numObs_; ++o)
                acc.posExposureByObs_[o].reserve(totalPaths_);

            if (retainNs) {
                acc.retainedMtm_.Resize(totalPaths_ * numObs_);
                if (acc.hasCsa_)
                    acc.retainedCollateral_.Resize(totalPaths_ * numObs_);
            }
        }

        sumDiscountFactors_.Resize(numObs_);
        std::fill(sumDiscountFactors_.begin(), sumDiscountFactors_.end(), 0.0);
        portfolioPosExposureByObs_.Resize(numObs_);
        for (size_t o = 0; o < numObs_; ++o)
            portfolioPosExposureByObs_[o].reserve(totalPaths_);

        if (retainNs)
            retainedDiscountFactors_.Resize(totalPaths_ * numObs_);
        if (retainTrade)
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
        const bool retainNs = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::NettingSetOnly ||
                              config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;
        const bool retainTrade = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;
        const size_t nIntervals = config_.clockGrid_.defaultGrid_.size() > 1 ? config_.clockGrid_.defaultGrid_.size() - 1 : 0;
        const bool usePathwiseCva = pathwiseWeights != nullptr && !pathwiseWeights->counterpartyIntervalProb_.empty();
        const bool usePathwiseDva = pathwiseWeights != nullptr && !pathwiseWeights->ownIntervalProb_.empty();
        if (pathwiseWeights != nullptr)
            pathwiseWeights->Validate(chunkPaths, nIntervals);
        const bool hasCva = (!cvaIntervalWeights_.empty() || (usePathwiseCva && config_.counterpartyCredit_.has_value())) && nIntervals > 0;
        const bool hasDva = (!dvaIntervalWeights_.empty() || (usePathwiseDva && config_.ownCredit_.has_value())) && nIntervals > 0;
        const double cvaLgd = config_.counterpartyCredit_.has_value() ? (1.0 - config_.counterpartyCredit_->recoveryRate_) : 0.0;
        const double dvaLgd = config_.ownCredit_.has_value() ? (1.0 - config_.ownCredit_->recoveryRate_) : 0.0;
        const double rho = config_.integrationRightWeight_;
        const auto& co = config_.clockGrid_.closeoutDateIndex_;
        const size_t numNs = groupings_.size();

        if (outPathPortfolioCva != nullptr) {
            outPathPortfolioCva->Resize(chunkPaths);
            std::fill(outPathPortfolioCva->begin(), outPathPortfolioCva->end(), 0.0);
        }
        if (outPathPortfolioDva != nullptr) {
            outPathPortfolioDva->Resize(chunkPaths);
            std::fill(outPathPortfolioDva->begin(), outPathPortfolioDva->end(), 0.0);
        }
        if (outPathNsCva != nullptr) {
            outPathNsCva->Resize(numNs);
            for (size_t g = 0; g < numNs; ++g) {
                (*outPathNsCva)[g].Resize(chunkPaths);
                std::fill((*outPathNsCva)[g].begin(), (*outPathNsCva)[g].end(), 0.0);
            }
        }
        if (outPathNsDva != nullptr) {
            outPathNsDva->Resize(numNs);
            for (size_t g = 0; g < numNs; ++g) {
                (*outPathNsDva)[g].Resize(chunkPaths);
                std::fill((*outPathNsDva)[g].begin(), (*outPathNsDva)[g].end(), 0.0);
            }
        }

        Vector_<> pathNetMtm(numObs_, 0.0);
        Vector_<> pathMarginMtm(numObs_, 0.0);
        Vector_<> settledBalanceCsa(numObs_, 0.0);
        Vector_<> effCollateralRep(numObs_, 0.0);
        Vector_<> pathPortfolioPos(numObs_, 0.0);
        Vector_<> pathDiscPos(numObs_, 0.0);
        Vector_<> pathDiscNeg(numObs_, 0.0);
        Vector_<> pathCvaObsW(numObs_, 0.0);
        Vector_<> pathDvaObsW(numObs_, 0.0);

        for (size_t p = 0; p < chunkPaths; ++p) {
            const size_t globalPath = pathsProcessed_ + p;
            std::fill(pathPortfolioPos.begin(), pathPortfolioPos.end(), 0.0);
            for (size_t o = 0; o < numObs_; ++o)
                sumDiscountFactors_[o] += discountFactors[p * numObs_ + o];

            if (usePathwiseCva) {
                std::fill(pathCvaObsW.begin(), pathCvaObsW.end(), 0.0);
                for (size_t k = 0; k < nIntervals; ++k) {
                    const double w = cvaLgd * pathwiseWeights->counterpartyIntervalProb_[p * nIntervals + k];
                    pathCvaObsW[co[k]] += (1.0 - rho) * w;
                    pathCvaObsW[co[k + 1]] += rho * w;
                }
            }
            if (usePathwiseDva) {
                std::fill(pathDvaObsW.begin(), pathDvaObsW.end(), 0.0);
                for (size_t k = 0; k < nIntervals; ++k) {
                    const double w = dvaLgd * pathwiseWeights->ownIntervalProb_[p * nIntervals + k];
                    pathDvaObsW[co[k]] += (1.0 - rho) * w;
                    pathDvaObsW[co[k + 1]] += rho * w;
                }
            }
            const Vector_<>& activeCvaObsW = usePathwiseCva ? pathCvaObsW : cvaObsWeights_;
            const Vector_<>& activeDvaObsW = usePathwiseDva ? pathDvaObsW : dvaObsWeights_;

            if (retainNs) {
                for (size_t o = 0; o < numObs_; ++o)
                    retainedDiscountFactors_[globalPath * numObs_ + o] = discountFactors[p * numObs_ + o];
            }
            if (retainTrade) {
                for (size_t o = 0; o < numObs_; ++o) {
                    const double* src = &mtmBuffer[(p * numObs_ + o) * tradeBufferStride];
                    double* dst = &retainedTradeCube_[(globalPath * numObs_ + o) * numTrades_];
                    for (size_t t = 0; t < numTrades_; ++t)
                        dst[t] = src[t];
                }
            }

            double totalPathCva = 0.0;
            double totalPathDva = 0.0;

            for (size_t g = 0; g < numNs; ++g) {
                auto& acc = nsAcc_[g];
                const auto& indices = groupings_[g].tradeIndices_;

                for (size_t o = 0; o < numObs_; ++o) {
                    const double* tradeMtm = &mtmBuffer[(p * numObs_ + o) * tradeBufferStride];
                    double net = 0.0;
                    for (const size_t idx : indices)
                        net += tradeMtm[idx];
                    pathNetMtm[o] = net;

                    if (acc.hasCsa_) {
                        if (&marginMtmBuffer == &mtmBuffer) {
                            pathMarginMtm[o] = net;
                        } else {
                            const double* mTradeMtm = &marginMtmBuffer[(p * numObs_ + o) * tradeBufferStride];
                            double mNet = 0.0;
                            for (const size_t idx : indices)
                                mNet += mTradeMtm[idx];
                            pathMarginMtm[o] = mNet;
                        }
                    }
                }

                if (acc.hasCsa_) {
                    const Vector_<>* fxVec = g < csaFxRatesByNs.size() ? csaFxRatesByNs[g] : nullptr;
                    const double* fxAtObs = fxVec != nullptr ? &(*fxVec)[p * numObs_] : nullptr;
                    EvaluatePathCollateral(acc.csaTerms_, acc.csaSchedule_, &pathMarginMtm[0], fxAtObs, numObs_, &settledBalanceCsa,
                                           &effCollateralRep);
                } else {
                    std::fill(effCollateralRep.begin(), effCollateralRep.end(), 0.0);
                }

                double pathNsCva = 0.0;
                double pathNsDva = 0.0;

                for (size_t o = 0; o < numObs_; ++o) {
                    const double df = discountFactors[p * numObs_ + o];
                    const double effColl = effCollateralRep[o];
                    const double netExposure = pathNetMtm[o] - effColl;

                    if (retainNs) {
                        acc.retainedMtm_[globalPath * numObs_ + o] = pathNetMtm[o];
                        if (acc.hasCsa_)
                            acc.retainedCollateral_[globalPath * numObs_ + o] = effColl;
                    }

                    const double pos = netExposure > 0.0 ? netExposure : 0.0;
                    const double neg = netExposure < 0.0 ? netExposure : 0.0;
                    pathPortfolioPos[o] += pos;
                    pathDiscPos[o] = df * pos;
                    pathDiscNeg[o] = df * neg;

                    acc.sumEe_[o] += pos;
                    acc.sumEne_[o] += neg;
                    acc.sumDiscEe_[o] += pathDiscPos[o];
                    acc.sumDiscEne_[o] += pathDiscNeg[o];
                    acc.sumCollateral_[o] += effColl;
                    acc.sumDiscCollateral_[o] += df * effColl;
                    acc.posExposureByObs_[o].push_back(pos);

                    const double cvaW = activeCvaObsW[o];
                    const double dvaW = activeDvaObsW[o];
                    const double* tradeMtm = &mtmBuffer[(p * numObs_ + o) * tradeBufferStride];

                    if (hasCva && pos > 0.0 && cvaW != 0.0) {
                        const double wDf = cvaW * df;
                        pathNsCva += wDf * pos;
                        for (size_t localT = 0; localT < indices.size(); ++localT)
                            acc.sumTradeCva_[localT] += wDf * tradeMtm[indices[localT]];
                        if (acc.hasCsa_)
                            acc.sumCollateralCva_ += wDf * (-effColl);
                    }
                    if (hasDva && neg < 0.0 && dvaW != 0.0) {
                        const double wDf = dvaW * df;
                        pathNsDva += wDf * neg;
                        for (size_t localT = 0; localT < indices.size(); ++localT)
                            acc.sumTradeDva_[localT] += wDf * tradeMtm[indices[localT]];
                        if (acc.hasCsa_)
                            acc.sumCollateralDva_ += wDf * (-effColl);
                    }
                }

                if (hasCva) {
                    for (size_t k = 0; k < nIntervals; ++k) {
                        const double w = usePathwiseCva ? (cvaLgd * pathwiseWeights->counterpartyIntervalProb_[p * nIntervals + k])
                                                        : cvaIntervalWeights_[k];
                        acc.sumCvaPeriod_[k] += w * ((1.0 - rho) * pathDiscPos[co[k]] + rho * pathDiscPos[co[k + 1]]);
                    }
                }
                if (hasDva) {
                    for (size_t k = 0; k < nIntervals; ++k) {
                        const double w = usePathwiseDva ? (dvaLgd * pathwiseWeights->ownIntervalProb_[p * nIntervals + k]) : dvaIntervalWeights_[k];
                        acc.sumDvaPeriod_[k] += w * ((1.0 - rho) * pathDiscNeg[co[k]] + rho * pathDiscNeg[co[k + 1]]);
                    }
                }

                if (hasCva) {
                    acc.cvaStats_.Add(pathNsCva);
                    totalPathCva += pathNsCva;
                    if (outPathNsCva != nullptr)
                        (*outPathNsCva)[g][p] = pathNsCva;
                }
                if (hasDva) {
                    acc.dvaStats_.Add(pathNsDva);
                    totalPathDva += pathNsDva;
                    if (outPathNsDva != nullptr)
                        (*outPathNsDva)[g][p] = pathNsDva;
                }
            }

            for (size_t o = 0; o < numObs_; ++o)
                portfolioPosExposureByObs_[o].push_back(pathPortfolioPos[o]);

            if (hasCva) {
                portfolioCvaStats_.Add(totalPathCva);
                if (outPathPortfolioCva != nullptr)
                    (*outPathPortfolioCva)[p] = totalPathCva;
            }
            if (hasDva) {
                portfolioDvaStats_.Add(totalPathDva);
                if (outPathPortfolioDva != nullptr)
                    (*outPathPortfolioDva)[p] = totalPathDva;
            }
        }

        pathsProcessed_ += chunkPaths;
    }

    PortfolioXvaResult_ StreamingXvaAggregator_::Finalize(const ScenarioIdentity_& identity, const Vector_<String_>& tradeIds) {
        REQUIRE(pathsProcessed_ == totalPaths_ && totalPaths_ > 0, "InvalidXvaAggregation: path count mismatch during finalization");
        const double invPaths = 1.0 / static_cast<double>(totalPaths_);
        const double cvaSign = config_.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
        const double dvaSign = config_.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;

        const double rho = config_.integrationRightWeight_;
        const auto& co = config_.clockGrid_.closeoutDateIndex_;
        const size_t nIntervals = config_.clockGrid_.defaultGrid_.size() > 1 ? config_.clockGrid_.defaultGrid_.size() - 1 : 0;

        PortfolioXvaResult_ result;
        result.identity_ = identity;
        result.signConvention_ = config_.signConvention_;
        result.observationDates_ = config_.clockGrid_.observationDates_;
        result.defaultGrid_ = config_.clockGrid_.defaultGrid_;
        result.tradeIds_ = tradeIds;
        result.portfolioEe_.Resize(numObs_);
        result.portfolioEne_.Resize(numObs_);
        result.portfolioDiscountedEe_.Resize(numObs_);
        result.portfolioDiscountedEne_.Resize(numObs_);
        result.portfolioPfe_.Resize(numObs_);
        result.meanDiscountFactors_.Resize(numObs_);
        std::fill(result.portfolioEe_.begin(), result.portfolioEe_.end(), 0.0);
        std::fill(result.portfolioEne_.begin(), result.portfolioEne_.end(), 0.0);
        std::fill(result.portfolioDiscountedEe_.begin(), result.portfolioDiscountedEe_.end(), 0.0);
        std::fill(result.portfolioDiscountedEne_.begin(), result.portfolioDiscountedEne_.end(), 0.0);
        for (size_t o = 0; o < numObs_; ++o)
            result.meanDiscountFactors_[o] = sumDiscountFactors_[o] * invPaths;

        result.nettingSets_.Resize(groupings_.size());
        for (size_t g = 0; g < groupings_.size(); ++g) {
            auto& acc = nsAcc_[g];
            auto& ns = result.nettingSets_[g];
            ns.nettingSetId_ = groupings_[g].nettingSetId_;
            ns.signConvention_ = config_.signConvention_;
            ns.hasCsa_ = acc.hasCsa_;
            ns.tradeIds_.reserve(groupings_[g].tradeIndices_.size());
            for (const size_t idx : groupings_[g].tradeIndices_)
                ns.tradeIds_.push_back(tradeIds[idx]);

            ns.ee_.Resize(numObs_);
            ns.ene_.Resize(numObs_);
            ns.discountedEe_.Resize(numObs_);
            ns.discountedEne_.Resize(numObs_);
            ns.pfe_.Resize(numObs_);
            ns.expectedCollateralBalance_.Resize(numObs_);
            ns.discountedExpectedCollateralBalance_.Resize(numObs_);
            for (size_t o = 0; o < numObs_; ++o) {
                ns.ee_[o] = acc.sumEe_[o] * invPaths;
                ns.ene_[o] = acc.sumEne_[o] * invPaths;
                ns.discountedEe_[o] = acc.sumDiscEe_[o] * invPaths;
                ns.discountedEne_[o] = acc.sumDiscEne_[o] * invPaths;
                ns.expectedCollateralBalance_[o] = acc.sumCollateral_[o] * invPaths;
                ns.discountedExpectedCollateralBalance_[o] = acc.sumDiscCollateral_[o] * invPaths;
                ns.pfe_[o] = LinearQuantile(&acc.posExposureByObs_[o], config_.pfeQuantile_);

                result.portfolioEe_[o] += ns.ee_[o];
                result.portfolioEne_[o] += ns.ene_[o];
                result.portfolioDiscountedEe_[o] += ns.discountedEe_[o];
                result.portfolioDiscountedEne_[o] += ns.discountedEne_[o];
            }

            if (config_.counterpartyCredit_.has_value() && nIntervals > 0) {
                ns.cvaPeriodContributions_.Resize(nIntervals);
                double total = 0.0;
                for (size_t k = 0; k < nIntervals; ++k) {
                    const double contrib = cvaSign * acc.sumCvaPeriod_[k] * invPaths;
                    ns.cvaPeriodContributions_[k] = contrib;
                    total += contrib;
                }
                ns.cva_ = total;
                ns.cvaStdError_ = acc.cvaStats_.StdError();
                ns.tradeCvaAllocation_.Resize(acc.sumTradeCva_.size());
                for (size_t i = 0; i < acc.sumTradeCva_.size(); ++i)
                    ns.tradeCvaAllocation_[i] = cvaSign * acc.sumTradeCva_[i] * invPaths;
                ns.collateralCvaAllocation_ = cvaSign * acc.sumCollateralCva_ * invPaths;
            }

            if (config_.ownCredit_.has_value() && nIntervals > 0) {
                ns.dvaPeriodContributions_.Resize(nIntervals);
                double total = 0.0;
                for (size_t k = 0; k < nIntervals; ++k) {
                    const double contrib = dvaSign * acc.sumDvaPeriod_[k] * invPaths;
                    ns.dvaPeriodContributions_[k] = contrib;
                    total += contrib;
                }
                ns.dva_ = total;
                ns.dvaStdError_ = acc.dvaStats_.StdError();
                ns.tradeDvaAllocation_.Resize(acc.sumTradeDva_.size());
                for (size_t i = 0; i < acc.sumTradeDva_.size(); ++i)
                    ns.tradeDvaAllocation_[i] = dvaSign * acc.sumTradeDva_[i] * invPaths;
                ns.collateralDvaAllocation_ = dvaSign * acc.sumCollateralDva_ * invPaths;
            }

            ns.retainedNettingSetMtm_ = std::move(acc.retainedMtm_);
            ns.retainedCollateralBalance_ = std::move(acc.retainedCollateral_);
            result.totalCva_ += ns.cva_;
            result.totalDva_ += ns.dva_;
        }

        for (size_t o = 0; o < numObs_; ++o)
            result.portfolioPfe_[o] = LinearQuantile(&portfolioPosExposureByObs_[o], config_.pfeQuantile_);

        if (!cvaIntervalWeights_.empty())
            result.totalCvaStdError_ = portfolioCvaStats_.StdError();
        if (!dvaIntervalWeights_.empty())
            result.totalDvaStdError_ = portfolioDvaStats_.StdError();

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
        if (counterpartyCredit_.has_value()) {
            REQUIRE(counterpartyCredit_->survivalCurve_.ValuationDate() == clockGrid_.valuationDate_,
                    "InvalidXvaConfig: counterparty survival curve valuation date mismatch");
            REQUIRE(std::isfinite(counterpartyCredit_->recoveryRate_) && counterpartyCredit_->recoveryRate_ >= 0.0 &&
                        counterpartyCredit_->recoveryRate_ < 1.0,
                    "InvalidXvaConfig: counterparty recovery rate must lie in [0, 1)");
        }
        if (ownCredit_.has_value()) {
            REQUIRE(ownCredit_->survivalCurve_.ValuationDate() == clockGrid_.valuationDate_,
                    "InvalidXvaConfig: own survival curve valuation date mismatch");
            REQUIRE(std::isfinite(ownCredit_->recoveryRate_) && ownCredit_->recoveryRate_ >= 0.0 && ownCredit_->recoveryRate_ < 1.0,
                    "InvalidXvaConfig: own recovery rate must lie in [0, 1)");
        }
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
