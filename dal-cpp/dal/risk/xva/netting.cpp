#include <dal/platform/platform.hpp>

#include <cmath>
#include <map>
#include <set>

#include <dal/risk/xva/netting.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        void ValidateCsaFxMap(const std::map<String_, Vector_<>>& csaFxRates, size_t expectedSize) {
            for (const auto& [nsId, fx] : csaFxRates) {
                REQUIRE(!nsId.empty() && fx.size() == expectedSize, "InvalidTradeExposureChunk: csaFxRates size mismatch");
                for (const double rate : fx)
                    REQUIRE(std::isfinite(rate) && rate > 0.0, "InvalidTradeExposureChunk: FX spot must be finite and positive");
            }
        }

        void InterleaveTradeBuffers(const Vector_<>& lhs,
                                    const Vector_<>& rhs,
                                    size_t nPaths,
                                    size_t nObs,
                                    size_t nL,
                                    size_t nR,
                                    Vector_<>* out) {
            const size_t nTotal = nL + nR;
            out->Resize(nPaths * nObs * nTotal);
            for (size_t p = 0; p < nPaths; ++p) {
                for (size_t o = 0; o < nObs; ++o) {
                    const double* srcL = &lhs[(p * nObs + o) * nL];
                    const double* srcR = &rhs[(p * nObs + o) * nR];
                    double* dst = &(*out)[(p * nObs + o) * nTotal];
                    for (size_t i = 0; i < nL; ++i)
                        dst[i] = srcL[i];
                    for (size_t i = 0; i < nR; ++i)
                        dst[nL + i] = srcR[i];
                }
            }
        }

        void MergeCsaFxMaps(const std::map<String_, Vector_<>>& rhsFx, std::map<String_, Vector_<>>* mergedFx) {
            for (const auto& [nsId, fx] : rhsFx) {
                const auto it = mergedFx->find(nsId);
                if (it == mergedFx->end()) {
                    mergedFx->emplace(nsId, fx);
                } else {
                    for (size_t i = 0; i < fx.size(); ++i)
                        REQUIRE(std::abs(it->second[i] - fx[i]) <= 1e-12 * std::max(1.0, std::abs(it->second[i])),
                                "ScenarioIdentityMismatch: csaFxRates diverge between merged chunks for '" + nsId + "'");
                }
            }
        }

        void VerifyCreditWeightMatch(const Vector_<>& lhs, const Vector_<>& rhs, const char* msg) {
            REQUIRE(lhs.size() == rhs.size(), "ScenarioIdentityMismatch: pathwise credit weights size mismatch between merged chunks");
            for (size_t i = 0; i < lhs.size(); ++i)
                REQUIRE(std::abs(lhs[i] - rhs[i]) <= 1e-12, msg);
        }

        std::optional<PathwiseCreditWeights_> MergePathwiseWeights(const std::optional<PathwiseCreditWeights_>& lhs,
                                                                   const std::optional<PathwiseCreditWeights_>& rhs) {
            if (lhs.has_value() && rhs.has_value()) {
                VerifyCreditWeightMatch(lhs->counterpartyIntervalProb_, rhs->counterpartyIntervalProb_,
                                        "ScenarioIdentityMismatch: pathwise counterparty credit weights diverge between merged chunks");
                VerifyCreditWeightMatch(lhs->ownIntervalProb_, rhs->ownIntervalProb_,
                                        "ScenarioIdentityMismatch: pathwise own credit weights diverge between merged chunks");
                return lhs;
            }
            return lhs.has_value() ? lhs : rhs;
        }
    } // namespace

    void TradeExposureChunk_::Validate() const {
        REQUIRE(identity_.IsValid(), "InvalidTradeExposureChunk: invalid scenario identity");
        REQUIRE(!tradeIds_.empty() && tradeIds_.size() == nettingSetIds_.size(),
                "InvalidTradeExposureChunk: tradeIds and nettingSetIds must be non-empty and match in size");
        REQUIRE(!observationDates_.empty(), "InvalidTradeExposureChunk: observationDates must be non-empty");
        std::set<String_> seenTrades;
        for (size_t i = 0; i < tradeIds_.size(); ++i) {
            REQUIRE(!tradeIds_[i].empty() && !nettingSetIds_[i].empty(), "InvalidTradeExposureChunk: empty tradeId or nettingSetId");
            REQUIRE(seenTrades.insert(tradeIds_[i]).second, "InvalidTradeExposureChunk: duplicate tradeId '" + tradeIds_[i] + "'");
        }
        const size_t nPaths = identity_.pathCount_;
        const size_t nObs = observationDates_.size();
        const size_t nTrades = tradeIds_.size();
        REQUIRE(mtm_.size() == nPaths * nObs * nTrades, "InvalidTradeExposureChunk: mtm buffer size mismatch");
        if (!marginMtm_.empty())
            REQUIRE(marginMtm_.size() == mtm_.size(), "InvalidTradeExposureChunk: marginMtm buffer size mismatch");
        REQUIRE(discountFactors_.size() == nPaths * nObs, "InvalidTradeExposureChunk: discount factor buffer size mismatch");
        ValidateCsaFxMap(csaFxRates_, nPaths * nObs);
    }

    Vector_<NettingSetGrouping_> BuildNettingSetGroupings(const Vector_<String_>& tradeIds, const Vector_<String_>& nettingSetIds) {
        REQUIRE(!tradeIds.empty() && tradeIds.size() == nettingSetIds.size(),
                "InvalidNettingSetGrouping: tradeIds and nettingSetIds must be non-empty and match in size");
        std::set<String_> seenTrades;
        std::map<String_, Vector_<size_t>> grouped;
        for (size_t i = 0; i < tradeIds.size(); ++i) {
            REQUIRE(!tradeIds[i].empty() && !nettingSetIds[i].empty(), "InvalidNettingSetGrouping: empty tradeId or nettingSetId");
            REQUIRE(seenTrades.insert(tradeIds[i]).second, "InvalidNettingSetGrouping: duplicate tradeId '" + tradeIds[i] + "'");
            grouped[nettingSetIds[i]].push_back(i);
        }
        Vector_<NettingSetGrouping_> result;
        result.reserve(grouped.size());
        for (auto& [nsId, indices] : grouped)
            result.push_back({nsId, std::move(indices)});
        return result;
    }

    Vector_<NettingSetGrouping_> BuildNettingSetGroupings(const Vector_<XvaTrade_>& trades) {
        Vector_<String_> tradeIds;
        Vector_<String_> nettingSetIds;
        tradeIds.reserve(trades.size());
        nettingSetIds.reserve(trades.size());
        for (const auto& trade : trades) {
            tradeIds.push_back(trade.tradeId_);
            nettingSetIds.push_back(trade.nettingSetId_);
        }
        return BuildNettingSetGroupings(tradeIds, nettingSetIds);
    }

    TradeExposureChunk_ MergeTradeExposureChunks(const TradeExposureChunk_& lhs, const TradeExposureChunk_& rhs) {
        lhs.Validate();
        rhs.Validate();
        REQUIRE(lhs.identity_.MatchesForNetting(rhs.identity_),
                "ScenarioIdentityMismatch: cannot merge exposure chunks with incompatible scenario identities");
        REQUIRE(lhs.observationDates_ == rhs.observationDates_, "ScenarioIdentityMismatch: observation dates differ between merged chunks");
        for (size_t i = 0; i < lhs.discountFactors_.size(); ++i)
            REQUIRE(std::abs(lhs.discountFactors_[i] - rhs.discountFactors_[i]) <= 1e-12 * std::max(1.0, std::abs(lhs.discountFactors_[i])),
                    "ScenarioIdentityMismatch: pathwise discount factors diverge between merged chunks");

        TradeExposureChunk_ merged;
        merged.identity_ = lhs.identity_;
        merged.observationDates_ = lhs.observationDates_;
        merged.discountFactors_ = lhs.discountFactors_;
        const size_t nL = lhs.NumTrades();
        const size_t nR = rhs.NumTrades();
        merged.tradeIds_.reserve(nL + nR);
        merged.nettingSetIds_.reserve(nL + nR);
        for (size_t i = 0; i < nL; ++i) {
            merged.tradeIds_.push_back(lhs.tradeIds_[i]);
            merged.nettingSetIds_.push_back(lhs.nettingSetIds_[i]);
        }
        for (size_t i = 0; i < nR; ++i) {
            merged.tradeIds_.push_back(rhs.tradeIds_[i]);
            merged.nettingSetIds_.push_back(rhs.nettingSetIds_[i]);
        }

        InterleaveTradeBuffers(lhs.mtm_, rhs.mtm_, lhs.NumPaths(), lhs.NumObservationDates(), nL, nR, &merged.mtm_);
        if (!lhs.marginMtm_.empty() || !rhs.marginMtm_.empty()) {
            const Vector_<>& lhsM = lhs.marginMtm_.empty() ? lhs.mtm_ : lhs.marginMtm_;
            const Vector_<>& rhsM = rhs.marginMtm_.empty() ? rhs.mtm_ : rhs.marginMtm_;
            InterleaveTradeBuffers(lhsM, rhsM, lhs.NumPaths(), lhs.NumObservationDates(), nL, nR, &merged.marginMtm_);
        }
        merged.csaFxRates_ = lhs.csaFxRates_;
        MergeCsaFxMaps(rhs.csaFxRates_, &merged.csaFxRates_);
        merged.pathwiseCreditWeights_ = MergePathwiseWeights(lhs.pathwiseCreditWeights_, rhs.pathwiseCreditWeights_);
        merged.Validate();
        return merged;
    }
} // namespace Dal::Xva
