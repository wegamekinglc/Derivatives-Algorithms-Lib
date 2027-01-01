#pragma once

#include <map>
#include <optional>

#include <dal/math/vectors.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct NettingSetGrouping_ {
        String_ nettingSetId_;
        Vector_<size_t> tradeIndices_;
    };

    struct TradeExposureChunk_ {
        ScenarioIdentity_ identity_;
        Vector_<String_> tradeIds_;
        Vector_<String_> nettingSetIds_;
        Vector_<Date_> observationDates_;
        // Flat layout: [(localPath * numObs + obsIdx) * numTrades + tradeIdx].
        Vector_<> mtm_;
        // Optional post-settlement MTM for CSA margin calls (empty = reuse mtm_).
        Vector_<> marginMtm_;
        // Flat layout: [localPath * numObs + obsIdx], D_p(t) = 1 / N_p(t).
        Vector_<> discountFactors_;
        // Optional FX spot paths per nettingSetId (reporting ccy per 1 CSA ccy): flat [localPath * numObs + obsIdx].
        std::map<String_, Vector_<>> csaFxRates_;
        // Optional pathwise interval default probabilities for wrong-way risk (WWR).
        std::optional<PathwiseCreditWeights_> pathwiseCreditWeights_;

        [[nodiscard]] size_t NumPaths() const { return identity_.pathCount_; }
        [[nodiscard]] size_t NumObservationDates() const { return observationDates_.size(); }
        [[nodiscard]] size_t NumTrades() const { return tradeIds_.size(); }

        void Validate() const;
    };

    [[nodiscard]] Vector_<NettingSetGrouping_> BuildNettingSetGroupings(const Vector_<String_>& tradeIds, const Vector_<String_>& nettingSetIds);

    [[nodiscard]] Vector_<NettingSetGrouping_> BuildNettingSetGroupings(const Vector_<XvaTrade_>& trades);

    [[nodiscard]] TradeExposureChunk_ MergeTradeExposureChunks(const TradeExposureChunk_& lhs, const TradeExposureChunk_& rhs);
} // namespace Dal::Xva
