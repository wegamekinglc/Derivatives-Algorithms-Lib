#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>

#include <dal/risk/xva/aggregator.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        struct RunningStats_ {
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

        Vector_<> BuildCreditIntervalWeights(const std::optional<CreditPartyInput_>& party, const Vector_<Date_>& defaultGrid) {
            const size_t m = defaultGrid.size();
            if (!party.has_value() || m < 2)
                return {};
            const double lgd = 1.0 - party->recoveryRate_;
            Vector_<> weights(m - 1, 0.0);
            for (size_t k = 1; k < m; ++k)
                weights[k - 1] = lgd * party->survivalCurve_.DefaultProbability(defaultGrid[k - 1], defaultGrid[k]);
            return weights;
        }

        class StreamingAggregator_ {
            const XvaEvaluationConfig_& config_;
            Vector_<NettingSetGrouping_> groupings_;
            size_t totalPaths_ = 0;
            size_t numObs_ = 0;
            size_t numTrades_ = 0;
            size_t pathsProcessed_ = 0;

            Vector_<> cvaIntervalWeights_;
            Vector_<> dvaIntervalWeights_;
            // Precomputed observation-date weights from credit trapezoidal quadrature:
            //   sum_{k=1}^{m-1} w_k * ((1 - rho) * A(co_{k-1}) + rho * A(co_k)) = sum_o obsWeight[o] * A(o).
            Vector_<> cvaObsWeights_;
            Vector_<> dvaObsWeights_;

            struct NsAccumulator_ {
                Vector_<> sumEe_;
                Vector_<> sumEne_;
                Vector_<> sumDiscEe_;
                Vector_<> sumDiscEne_;
                Vector_<> sumTradeCva_;
                Vector_<> sumTradeDva_;
                RunningStats_ cvaStats_;
                RunningStats_ dvaStats_;
                // Per-obs-date undiscounted positive exposures across all paths for exact PFE quantile.
                Vector_<Vector_<>> posExposureByObs_;
                Vector_<> retainedMtm_;
            };

            Vector_<NsAccumulator_> nsAcc_;
            Vector_<Vector_<>> portfolioPosExposureByObs_;
            RunningStats_ portfolioCvaStats_;
            RunningStats_ portfolioDvaStats_;
            Vector_<> retainedTradeCube_;
            Vector_<> retainedDiscountFactors_;

        public:
            StreamingAggregator_(const XvaEvaluationConfig_& config,
                                 Vector_<NettingSetGrouping_> groupings,
                                 size_t totalPaths,
                                 size_t numTrades)
                : config_(config), groupings_(std::move(groupings)), totalPaths_(totalPaths),
                  numObs_(config.clockGrid_.observationDates_.size()), numTrades_(numTrades) {
                cvaIntervalWeights_ = BuildCreditIntervalWeights(config_.counterpartyCredit_, config_.clockGrid_.defaultGrid_);
                dvaIntervalWeights_ = BuildCreditIntervalWeights(config_.ownCredit_, config_.clockGrid_.defaultGrid_);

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

                const bool retainNs = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::NettingSetOnly ||
                                      config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;
                const bool retainTrade = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;

                nsAcc_.Resize(groupings_.size());
                for (size_t g = 0; g < groupings_.size(); ++g) {
                    auto& acc = nsAcc_[g];
                    acc.sumEe_.Resize(numObs_);
                    acc.sumEne_.Resize(numObs_);
                    acc.sumDiscEe_.Resize(numObs_);
                    acc.sumDiscEne_.Resize(numObs_);
                    std::fill(acc.sumEe_.begin(), acc.sumEe_.end(), 0.0);
                    std::fill(acc.sumEne_.begin(), acc.sumEne_.end(), 0.0);
                    std::fill(acc.sumDiscEe_.begin(), acc.sumDiscEe_.end(), 0.0);
                    std::fill(acc.sumDiscEne_.begin(), acc.sumDiscEne_.end(), 0.0);

                    const size_t nt = groupings_[g].tradeIndices_.size();
                    acc.sumTradeCva_.Resize(nt);
                    acc.sumTradeDva_.Resize(nt);
                    std::fill(acc.sumTradeCva_.begin(), acc.sumTradeCva_.end(), 0.0);
                    std::fill(acc.sumTradeDva_.begin(), acc.sumTradeDva_.end(), 0.0);

                    acc.posExposureByObs_.Resize(numObs_);
                    for (size_t o = 0; o < numObs_; ++o)
                        acc.posExposureByObs_[o].reserve(totalPaths_);

                    if (retainNs)
                        acc.retainedMtm_.Resize(totalPaths_ * numObs_);
                }

                portfolioPosExposureByObs_.Resize(numObs_);
                for (size_t o = 0; o < numObs_; ++o)
                    portfolioPosExposureByObs_[o].reserve(totalPaths_);

                if (retainNs)
                    retainedDiscountFactors_.Resize(totalPaths_ * numObs_);
                if (retainTrade)
                    retainedTradeCube_.Resize(totalPaths_ * numObs_ * numTrades_);
            }

            void ConsumeChunk(size_t chunkPaths, const Vector_<>& mtmBuffer, const Vector_<>& discountFactors) {
                const bool retainNs = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::NettingSetOnly ||
                                      config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;
                const bool retainTrade = config_.cubeRetention_ == CubeRetentionPolicy_::Value_::FullTradeCube;
                const bool hasCva = !cvaIntervalWeights_.empty();
                const bool hasDva = !dvaIntervalWeights_.empty();

                Vector_<> pathNsCva(groupings_.size(), 0.0);
                Vector_<> pathNsDva(groupings_.size(), 0.0);

                for (size_t p = 0; p < chunkPaths; ++p) {
                    const size_t globalPath = pathsProcessed_ + p;
                    std::fill(pathNsCva.begin(), pathNsCva.end(), 0.0);
                    std::fill(pathNsDva.begin(), pathNsDva.end(), 0.0);

                    for (size_t o = 0; o < numObs_; ++o) {
                        const double df = discountFactors[p * numObs_ + o];
                        const double* tradeMtm = &mtmBuffer[(p * numObs_ + o) * numTrades_];

                        if (retainNs)
                            retainedDiscountFactors_[globalPath * numObs_ + o] = df;
                        if (retainTrade) {
                            double* dst = &retainedTradeCube_[(globalPath * numObs_ + o) * numTrades_];
                            for (size_t t = 0; t < numTrades_; ++t)
                                dst[t] = tradeMtm[t];
                        }

                        double portfolioPos = 0.0;
                        const double cvaW = cvaObsWeights_[o];
                        const double dvaW = dvaObsWeights_[o];

                        for (size_t g = 0; g < groupings_.size(); ++g) {
                            const auto& indices = groupings_[g].tradeIndices_;
                            double netMtm = 0.0;
                            for (const size_t idx : indices)
                                netMtm += tradeMtm[idx];

                            auto& acc = nsAcc_[g];
                            if (retainNs)
                                acc.retainedMtm_[globalPath * numObs_ + o] = netMtm;

                            const double pos = netMtm > 0.0 ? netMtm : 0.0;
                            const double neg = netMtm < 0.0 ? netMtm : 0.0;
                            portfolioPos += pos;

                            acc.sumEe_[o] += pos;
                            acc.sumEne_[o] += neg;
                            acc.sumDiscEe_[o] += df * pos;
                            acc.sumDiscEne_[o] += df * neg;
                            acc.posExposureByObs_[o].push_back(pos);

                            if (hasCva && pos > 0.0 && cvaW != 0.0) {
                                const double wDf = cvaW * df;
                                pathNsCva[g] += wDf * pos;
                                for (size_t localT = 0; localT < indices.size(); ++localT)
                                    acc.sumTradeCva_[localT] += wDf * tradeMtm[indices[localT]];
                            }
                            if (hasDva && neg < 0.0 && dvaW != 0.0) {
                                const double wDf = dvaW * df;
                                pathNsDva[g] += wDf * neg;
                                for (size_t localT = 0; localT < indices.size(); ++localT)
                                    acc.sumTradeDva_[localT] += wDf * tradeMtm[indices[localT]];
                            }
                        }

                        portfolioPosExposureByObs_[o].push_back(portfolioPos);
                    }

                    double totalPathCva = 0.0;
                    double totalPathDva = 0.0;
                    for (size_t g = 0; g < groupings_.size(); ++g) {
                        if (hasCva) {
                            nsAcc_[g].cvaStats_.Add(pathNsCva[g]);
                            totalPathCva += pathNsCva[g];
                        }
                        if (hasDva) {
                            nsAcc_[g].dvaStats_.Add(pathNsDva[g]);
                            totalPathDva += pathNsDva[g];
                        }
                    }
                    if (hasCva)
                        portfolioCvaStats_.Add(totalPathCva);
                    if (hasDva)
                        portfolioDvaStats_.Add(totalPathDva);
                }

                pathsProcessed_ += chunkPaths;
            }

            [[nodiscard]] PortfolioXvaResult_ Finalize(const ScenarioIdentity_& identity, const Vector_<String_>& tradeIds) {
                REQUIRE(pathsProcessed_ == totalPaths_ && totalPaths_ > 0, "InvalidXvaAggregation: path count mismatch during finalization");
                const double invPaths = 1.0 / static_cast<double>(totalPaths_);
                const double cvaSign = config_.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
                // Raw pathNsDva integrates negative exposure (<= 0). ValueImpact makes DVA >= 0 (-1 * raw); ChargePositive keeps DVA <= 0 (+1 * raw).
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
                std::fill(result.portfolioEe_.begin(), result.portfolioEe_.end(), 0.0);
                std::fill(result.portfolioEne_.begin(), result.portfolioEne_.end(), 0.0);
                std::fill(result.portfolioDiscountedEe_.begin(), result.portfolioDiscountedEe_.end(), 0.0);
                std::fill(result.portfolioDiscountedEne_.begin(), result.portfolioDiscountedEne_.end(), 0.0);

                result.nettingSets_.Resize(groupings_.size());
                for (size_t g = 0; g < groupings_.size(); ++g) {
                    auto& acc = nsAcc_[g];
                    auto& ns = result.nettingSets_[g];
                    ns.nettingSetId_ = groupings_[g].nettingSetId_;
                    ns.signConvention_ = config_.signConvention_;
                    ns.tradeIds_.reserve(groupings_[g].tradeIndices_.size());
                    for (const size_t idx : groupings_[g].tradeIndices_)
                        ns.tradeIds_.push_back(tradeIds[idx]);

                    ns.ee_.Resize(numObs_);
                    ns.ene_.Resize(numObs_);
                    ns.discountedEe_.Resize(numObs_);
                    ns.discountedEne_.Resize(numObs_);
                    ns.pfe_.Resize(numObs_);
                    for (size_t o = 0; o < numObs_; ++o) {
                        ns.ee_[o] = acc.sumEe_[o] * invPaths;
                        ns.ene_[o] = acc.sumEne_[o] * invPaths;
                        ns.discountedEe_[o] = acc.sumDiscEe_[o] * invPaths;
                        ns.discountedEne_[o] = acc.sumDiscEne_[o] * invPaths;
                        ns.pfe_[o] = LinearQuantile(&acc.posExposureByObs_[o], config_.pfeQuantile_);

                        result.portfolioEe_[o] += ns.ee_[o];
                        result.portfolioEne_[o] += ns.ene_[o];
                        result.portfolioDiscountedEe_[o] += ns.discountedEe_[o];
                        result.portfolioDiscountedEne_[o] += ns.discountedEne_[o];
                    }

                    if (!cvaIntervalWeights_.empty()) {
                        ns.cvaPeriodContributions_.Resize(nIntervals);
                        double total = 0.0;
                        for (size_t k = 0; k < nIntervals; ++k) {
                            const double aPrev = ns.discountedEe_[co[k]];
                            const double aCurr = ns.discountedEe_[co[k + 1]];
                            const double contrib = cvaSign * cvaIntervalWeights_[k] * ((1.0 - rho) * aPrev + rho * aCurr);
                            ns.cvaPeriodContributions_[k] = contrib;
                            total += contrib;
                        }
                        ns.cva_ = total;
                        ns.cvaStdError_ = acc.cvaStats_.StdError();
                        ns.tradeCvaAllocation_.Resize(acc.sumTradeCva_.size());
                        for (size_t i = 0; i < acc.sumTradeCva_.size(); ++i)
                            ns.tradeCvaAllocation_[i] = cvaSign * acc.sumTradeCva_[i] * invPaths;
                    }

                    if (!dvaIntervalWeights_.empty()) {
                        ns.dvaPeriodContributions_.Resize(nIntervals);
                        double total = 0.0;
                        for (size_t k = 0; k < nIntervals; ++k) {
                            const double aPrev = ns.discountedEne_[co[k]];
                            const double aCurr = ns.discountedEne_[co[k + 1]];
                            const double contrib = dvaSign * dvaIntervalWeights_[k] * ((1.0 - rho) * aPrev + rho * aCurr);
                            ns.dvaPeriodContributions_[k] = contrib;
                            total += contrib;
                        }
                        ns.dva_ = total;
                        ns.dvaStdError_ = acc.dvaStats_.StdError();
                        ns.tradeDvaAllocation_.Resize(acc.sumTradeDva_.size());
                        for (size_t i = 0; i < acc.sumTradeDva_.size(); ++i)
                            ns.tradeDvaAllocation_[i] = dvaSign * acc.sumTradeDva_[i] * invPaths;
                    }

                    ns.retainedNettingSetMtm_ = std::move(acc.retainedMtm_);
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
        };

        PortfolioXvaResult_ RunEngineXva(const GsrPathEngine_& engine, const Vector_<XvaTrade_>& trades, const XvaEvaluationConfig_& config) {
            REQUIRE(engine.EvaluationDate() == config.clockGrid_.valuationDate_,
                    "InvalidXvaConfig: model evaluation date does not match clockGrid valuation date");
            auto groupings = BuildNettingSetGroupings(trades);
            Vector_<String_> tradeIds;
            tradeIds.reserve(trades.size());
            for (const auto& trade : trades)
                tradeIds.push_back(trade.tradeId_);

            const LinearRevaluator_ revaluator(engine, trades, config.clockGrid_.observationDates_, config.paymentBoundary_);
            StreamingAggregator_ aggregator(config, std::move(groupings), config.simulation_.nPaths_, trades.size());

            const size_t totalPaths = config.simulation_.nPaths_;
            const size_t chunkSize = config.simulation_.chunkSize_;
            const size_t numObs = config.clockGrid_.observationDates_.size();

            GsrPathChunk_ chunk;
            Vector_<> mtmBuffer;
            Vector_<> obsDiscounts;

            for (size_t offset = 0; offset < totalPaths; offset += chunkSize) {
                const size_t count = std::min(chunkSize, totalPaths - offset);
                engine.GenerateChunk(offset, count, &chunk);
                revaluator.EvaluateChunk(chunk, &mtmBuffer);

                obsDiscounts.Resize(count * numObs);
                for (size_t p = 0; p < count; ++p)
                    for (size_t o = 0; o < numObs; ++o)
                        obsDiscounts[p * numObs + o] = chunk.DiscountFactor(p, revaluator.ObservationSimDateIndex(o));

                aggregator.ConsumeChunk(count, mtmBuffer, obsDiscounts);
            }

            return aggregator.Finalize(engine.Identity(), tradeIds);
        }
    } // namespace

    void XvaEvaluationConfig_::Validate() const {
        clockGrid_.Validate();
        REQUIRE(simulation_.nPaths_ > 0 && simulation_.chunkSize_ > 0, "InvalidXvaConfig: nPaths and chunkSize must be positive");
        REQUIRE(paymentBoundary_ != PaymentBoundary_::Value_::_NOT_SET, "InvalidXvaConfig: payment boundary must be set");
        REQUIRE(signConvention_ != XvaSignConvention_::Value_::_NOT_SET, "InvalidXvaConfig: sign convention must be set");
        REQUIRE(cubeRetention_ != CubeRetentionPolicy_::Value_::_NOT_SET, "InvalidXvaConfig: cube retention policy must be set");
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
        StreamingAggregator_ aggregator(config, std::move(groupings), exposures.NumPaths(), exposures.NumTrades());
        aggregator.ConsumeChunk(exposures.NumPaths(), exposures.mtm_, exposures.discountFactors_);
        return aggregator.Finalize(exposures.identity_, exposures.tradeIds_);
    }
} // namespace Dal::Xva
