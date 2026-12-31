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

        IncrementalXvaResult_ RunIncrementalEngine(const GsrPathEngine_& engine,
                                                   const Vector_<XvaTrade_>& baseTrades,
                                                   const Vector_<XvaTrade_>& allTrades,
                                                   const XvaEvaluationConfig_& config) {
            REQUIRE(engine.EvaluationDate() == config.clockGrid_.valuationDate_,
                    "InvalidXvaConfig: model evaluation date does not match clockGrid valuation date");
            const size_t nBase = baseTrades.size();
            const size_t nAll = allTrades.size();
            const size_t numObs = config.clockGrid_.observationDates_.size();

            Vector_<String_> allTradeIds;
            allTradeIds.reserve(nAll);
            for (const auto& t : allTrades)
                allTradeIds.push_back(t.tradeId_);

            Vector_<String_> baseTradeIds;
            baseTradeIds.reserve(nBase);
            for (const auto& t : baseTrades)
                baseTradeIds.push_back(t.tradeId_);

            auto combinedGroupings = BuildNettingSetGroupings(allTrades);
            Vector_<std::optional<Date_>> combinedMaturities(combinedGroupings.size());
            for (size_t g = 0; g < combinedGroupings.size(); ++g) {
                const Date_ mat = InferNettingSetFinalMaturity(allTrades, combinedGroupings[g].tradeIndices_);
                if (mat.IsValid())
                    combinedMaturities[g] = mat;
            }

            Vector_<NettingSetGrouping_> baseGroupings;
            Vector_<std::optional<Date_>> baseMaturities;
            if (nBase > 0) {
                baseGroupings = BuildNettingSetGroupings(baseTrades);
                baseMaturities.Resize(baseGroupings.size());
                for (size_t g = 0; g < baseGroupings.size(); ++g) {
                    const Date_ mat = InferNettingSetFinalMaturity(baseTrades, baseGroupings[g].tradeIndices_);
                    if (mat.IsValid())
                        baseMaturities[g] = mat;
                }
            }

            // Map each combined netting set index to its base netting set index (if present in base).
            std::map<String_, size_t> baseNsLookup;
            for (size_t g = 0; g < baseGroupings.size(); ++g)
                baseNsLookup.emplace(baseGroupings[g].nettingSetId_, g);
            Vector_<std::optional<size_t>> combinedToBaseNs(combinedGroupings.size());
            for (size_t g = 0; g < combinedGroupings.size(); ++g) {
                const auto it = baseNsLookup.find(combinedGroupings[g].nettingSetId_);
                if (it != baseNsLookup.end())
                    combinedToBaseNs[g] = it->second;
            }

            const LinearRevaluator_ revaluator(engine, allTrades, config.clockGrid_.observationDates_, config.paymentBoundary_);

            StreamingXvaAggregator_ combinedAgg(config, std::move(combinedGroupings), config.simulation_.nPaths_, nAll, combinedMaturities);
            std::optional<StreamingXvaAggregator_> baseAgg;
            if (nBase > 0)
                baseAgg.emplace(config, std::move(baseGroupings), config.simulation_.nPaths_, nBase, baseMaturities);

            std::optional<LinearRevaluator_> postMarginRevaluator;
            std::optional<LinearRevaluator_> preMarginRevaluator;
            for (size_t g = 0; g < combinedAgg.NumNettingSets(); ++g) {
                const auto* csa = combinedAgg.CsaForNettingSet(g);
                if (!csa || csa->marginCallBoundary_ == config.paymentBoundary_)
                    continue;
                if (csa->marginCallBoundary_ == PaymentBoundary_::Value_::PostPayment && !postMarginRevaluator.has_value())
                    postMarginRevaluator.emplace(engine, allTrades, config.clockGrid_.observationDates_, PaymentBoundary_::Value_::PostPayment);
                if (csa->marginCallBoundary_ == PaymentBoundary_::Value_::PrePayment && !preMarginRevaluator.has_value())
                    preMarginRevaluator.emplace(engine, allTrades, config.clockGrid_.observationDates_, PaymentBoundary_::Value_::PrePayment);
            }
            REQUIRE(!(postMarginRevaluator.has_value() && preMarginRevaluator.has_value()),
                    "InvalidXvaConfig: mixed PrePayment and PostPayment CSA marginCallBoundary values are unsupported in one run");
            const LinearRevaluator_* marginRevaluator =
                postMarginRevaluator.has_value() ? &(*postMarginRevaluator) : (preMarginRevaluator.has_value() ? &(*preMarginRevaluator) : nullptr);

            const size_t totalPaths = config.simulation_.nPaths_;
            const size_t chunkSize = config.simulation_.chunkSize_;
            const size_t numCombNs = combinedAgg.NumNettingSets();
            const size_t numBaseNs = baseAgg.has_value() ? baseAgg->NumNettingSets() : 0;

            GsrPathChunk_ chunk;
            Vector_<> mtmBuffer;
            Vector_<> marginMtmBuffer;
            Vector_<> obsDiscounts;
            Vector_<Vector_<>> combinedFxBuffers(numCombNs);
            Vector_<const Vector_<>*> combinedFxPtrs(numCombNs, nullptr);
            Vector_<const Vector_<>*> baseFxPtrs(numBaseNs, nullptr);

            Vector_<double> basePortCva, basePortDva, combPortCva, combPortDva;
            Vector_<Vector_<double>> baseNsCva, baseNsDva, combNsCva, combNsDva;

            PairedRunningStats_ pairedPortCvaStats;
            PairedRunningStats_ pairedPortDvaStats;
            Vector_<PairedRunningStats_> pairedNsCvaStats(numCombNs);
            Vector_<PairedRunningStats_> pairedNsDvaStats(numCombNs);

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

                std::fill(baseFxPtrs.begin(), baseFxPtrs.end(), nullptr);
                for (size_t g = 0; g < numCombNs; ++g) {
                    const auto* csa = combinedAgg.CsaForNettingSet(g);
                    if (csa != nullptr && csa->fxSpec_.has_value()) {
                        SimulateCollateralFxChunk(engine, chunk, config.clockGrid_.observationDates_, *csa->fxSpec_, &combinedFxBuffers[g]);
                        combinedFxPtrs[g] = &combinedFxBuffers[g];
                        if (combinedToBaseNs[g].has_value())
                            baseFxPtrs[*combinedToBaseNs[g]] = &combinedFxBuffers[g];
                    } else {
                        combinedFxPtrs[g] = nullptr;
                    }
                }

                combinedAgg.ConsumeChunk(count, nAll, mtmBuffer, *marginBufPtr, obsDiscounts, combinedFxPtrs, &combPortCva, &combPortDva, &combNsCva,
                                         &combNsDva);
                if (baseAgg.has_value()) {
                    baseAgg->ConsumeChunk(count, nAll, mtmBuffer, *marginBufPtr, obsDiscounts, baseFxPtrs, &basePortCva, &basePortDva, &baseNsCva,
                                          &baseNsDva);
                } else {
                    basePortCva.Resize(count);
                    basePortDva.Resize(count);
                    std::fill(basePortCva.begin(), basePortCva.end(), 0.0);
                    std::fill(basePortDva.begin(), basePortDva.end(), 0.0);
                }

                for (size_t p = 0; p < count; ++p) {
                    pairedPortCvaStats.Add(combPortCva[p] - basePortCva[p]);
                    pairedPortDvaStats.Add(combPortDva[p] - basePortDva[p]);
                    for (size_t g = 0; g < numCombNs; ++g) {
                        const double bCva = combinedToBaseNs[g].has_value() ? baseNsCva[*combinedToBaseNs[g]][p] : 0.0;
                        const double bDva = combinedToBaseNs[g].has_value() ? baseNsDva[*combinedToBaseNs[g]][p] : 0.0;
                        pairedNsCvaStats[g].Add(combNsCva[g][p] - bCva);
                        pairedNsDvaStats[g].Add(combNsDva[g][p] - bDva);
                    }
                }
            }

            IncrementalXvaResult_ out;
            out.combined_ = combinedAgg.Finalize(engine.Identity(), allTradeIds);
            out.base_ = baseAgg.has_value() ? baseAgg->Finalize(engine.Identity(), baseTradeIds) : EmptyBaseResult(engine.Identity(), config);

            out.incrementalCva_ = out.combined_.totalCva_ - out.base_.totalCva_;
            out.incrementalDva_ = out.combined_.totalDva_ - out.base_.totalDva_;
            if (config.counterpartyCredit_.has_value())
                out.incrementalCvaStdError_ = pairedPortCvaStats.StdError();
            if (config.ownCredit_.has_value())
                out.incrementalDvaStdError_ = pairedPortDvaStats.StdError();

            out.incrementalEe_.Resize(numObs);
            out.incrementalPfe_.Resize(numObs);
            for (size_t o = 0; o < numObs; ++o) {
                out.incrementalEe_[o] = out.combined_.portfolioEe_[o] - out.base_.portfolioEe_[o];
                out.incrementalPfe_[o] = out.combined_.portfolioPfe_[o] - out.base_.portfolioPfe_[o];
            }

            out.nettingSets_.Resize(numCombNs);
            for (size_t g = 0; g < numCombNs; ++g) {
                auto& ins = out.nettingSets_[g];
                const auto& cNs = out.combined_.nettingSets_[g];
                ins.nettingSetId_ = cNs.nettingSetId_;
                ins.combinedCva_ = cNs.cva_;
                ins.combinedDva_ = cNs.dva_;
                ins.incrementalEe_.Resize(numObs);
                ins.incrementalPfe_.Resize(numObs);

                if (combinedToBaseNs[g].has_value()) {
                    const auto& bNs = out.base_.nettingSets_[*combinedToBaseNs[g]];
                    ins.baseCva_ = bNs.cva_;
                    ins.baseDva_ = bNs.dva_;
                    for (size_t o = 0; o < numObs; ++o) {
                        ins.incrementalEe_[o] = cNs.ee_[o] - bNs.ee_[o];
                        ins.incrementalPfe_[o] = cNs.pfe_[o] - bNs.pfe_[o];
                    }
                } else {
                    for (size_t o = 0; o < numObs; ++o) {
                        ins.incrementalEe_[o] = cNs.ee_[o];
                        ins.incrementalPfe_[o] = cNs.pfe_[o];
                    }
                }
                ins.incrementalCva_ = ins.combinedCva_ - ins.baseCva_;
                ins.incrementalDva_ = ins.combinedDva_ - ins.baseDva_;
                if (config.counterpartyCredit_.has_value())
                    ins.incrementalCvaStdError_ = pairedNsCvaStats[g].StdError();
                if (config.ownCredit_.has_value())
                    ins.incrementalDvaStdError_ = pairedNsDvaStats[g].StdError();
            }
            return out;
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
