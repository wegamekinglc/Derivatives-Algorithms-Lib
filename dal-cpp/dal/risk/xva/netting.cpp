#include <dal/platform/platform.hpp>

#include <cmath>
#include <map>
#include <set>

#include <dal/risk/xva/netting.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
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
        for (const auto& [nsId, fx] : csaFxRates_) {
            REQUIRE(!nsId.empty() && fx.size() == nPaths * nObs, "InvalidTradeExposureChunk: csaFxRates size mismatch");
            for (const double rate : fx)
                REQUIRE(std::isfinite(rate) && rate > 0.0, "InvalidTradeExposureChunk: FX spot must be finite and positive");
        }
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
        const size_t nTotal = nL + nR;
        merged.tradeIds_.reserve(nTotal);
        merged.nettingSetIds_.reserve(nTotal);
        for (size_t i = 0; i < nL; ++i) {
            merged.tradeIds_.push_back(lhs.tradeIds_[i]);
            merged.nettingSetIds_.push_back(lhs.nettingSetIds_[i]);
        }
        for (size_t i = 0; i < nR; ++i) {
            merged.tradeIds_.push_back(rhs.tradeIds_[i]);
            merged.nettingSetIds_.push_back(rhs.nettingSetIds_[i]);
        }

        const size_t nPaths = lhs.NumPaths();
        const size_t nObs = lhs.NumObservationDates();
        merged.mtm_.Resize(nPaths * nObs * nTotal);
        for (size_t p = 0; p < nPaths; ++p) {
            for (size_t o = 0; o < nObs; ++o) {
                const double* srcL = &lhs.mtm_[(p * nObs + o) * nL];
                const double* srcR = &rhs.mtm_[(p * nObs + o) * nR];
                double* dst = &merged.mtm_[(p * nObs + o) * nTotal];
                for (size_t i = 0; i < nL; ++i)
                    dst[i] = srcL[i];
                for (size_t i = 0; i < nR; ++i)
                    dst[nL + i] = srcR[i];
            }
        }
        if (!lhs.marginMtm_.empty() || !rhs.marginMtm_.empty()) {
            const Vector_<>& lhsMargin = lhs.marginMtm_.empty() ? lhs.mtm_ : lhs.marginMtm_;
            const Vector_<>& rhsMargin = rhs.marginMtm_.empty() ? rhs.mtm_ : rhs.marginMtm_;
            merged.marginMtm_.Resize(nPaths * nObs * nTotal);
            for (size_t p = 0; p < nPaths; ++p) {
                for (size_t o = 0; o < nObs; ++o) {
                    const double* srcL = &lhsMargin[(p * nObs + o) * nL];
                    const double* srcR = &rhsMargin[(p * nObs + o) * nR];
                    double* dst = &merged.marginMtm_[(p * nObs + o) * nTotal];
                    for (size_t i = 0; i < nL; ++i)
                        dst[i] = srcL[i];
                    for (size_t i = 0; i < nR; ++i)
                        dst[nL + i] = srcR[i];
                }
            }
        }
        merged.csaFxRates_ = lhs.csaFxRates_;
        for (const auto& [nsId, fx] : rhs.csaFxRates_) {
            const auto it = merged.csaFxRates_.find(nsId);
            if (it == merged.csaFxRates_.end()) {
                merged.csaFxRates_.emplace(nsId, fx);
            } else {
                for (size_t i = 0; i < fx.size(); ++i)
                    REQUIRE(std::abs(it->second[i] - fx[i]) <= 1e-12 * std::max(1.0, std::abs(it->second[i])),
                            "ScenarioIdentityMismatch: csaFxRates diverge between merged chunks for '" + nsId + "'");
            }
        }
        if (lhs.pathwiseCreditWeights_.has_value() && rhs.pathwiseCreditWeights_.has_value()) {
            const auto& lw = *lhs.pathwiseCreditWeights_;
            const auto& rw = *rhs.pathwiseCreditWeights_;
            REQUIRE(lw.counterpartyIntervalProb_.size() == rw.counterpartyIntervalProb_.size() &&
                        lw.ownIntervalProb_.size() == rw.ownIntervalProb_.size(),
                    "ScenarioIdentityMismatch: pathwise credit weights size mismatch between merged chunks");
            for (size_t i = 0; i < lw.counterpartyIntervalProb_.size(); ++i)
                REQUIRE(std::abs(lw.counterpartyIntervalProb_[i] - rw.counterpartyIntervalProb_[i]) <= 1e-12,
                        "ScenarioIdentityMismatch: pathwise counterparty credit weights diverge between merged chunks");
            for (size_t i = 0; i < lw.ownIntervalProb_.size(); ++i)
                REQUIRE(std::abs(lw.ownIntervalProb_[i] - rw.ownIntervalProb_[i]) <= 1e-12,
                        "ScenarioIdentityMismatch: pathwise own credit weights diverge between merged chunks");
            merged.pathwiseCreditWeights_ = lhs.pathwiseCreditWeights_;
        } else if (lhs.pathwiseCreditWeights_.has_value()) {
            merged.pathwiseCreditWeights_ = lhs.pathwiseCreditWeights_;
        } else if (rhs.pathwiseCreditWeights_.has_value()) {
            merged.pathwiseCreditWeights_ = rhs.pathwiseCreditWeights_;
        }
        merged.Validate();
        return merged;
    }
} // namespace Dal::Xva
