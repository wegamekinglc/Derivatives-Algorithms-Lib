#pragma once

#include <cmath>
#include <limits>
#include <vector>

#include <dal/math/compensatedsum.hpp>
#include <dal/script/marketivlocalvol.hpp>

namespace Dal::AAD {
    class MarketIvLocalVolModel_;
}

namespace Dal::Script::Detail {
    struct MarketBlockTrade_ {
        const PreparedScript_& script_;
        double weight_;
    };

    [[nodiscard]] bool TryJitMarketBlocks(const AAD::MarketIvLocalVolModel_& model,
                                          const std::vector<MarketBlockTrade_>& trades,
                                          size_t pathsPerBlock,
                                          MarketIvScriptBlockPvs_* result);
} // namespace Dal::Script::Detail

namespace Dal::Script::MarketIvScriptRefitInternal {
    [[nodiscard]] Vector_<MarketIvScriptRefitRow_> RefitRows(const MarketIvScriptRefitRequest_& request);
    [[nodiscard]] MarketIvScriptRefitWork_ RefitWork(const MarketIvScriptRefitRequest_& request);
    [[nodiscard]] MarketIvScriptRefitPair_ BuildPair(const MarketIvScriptRefitRequest_& request, const MarketIvScriptRefitRow_& row);
    [[nodiscard]] MarketIvScriptRiskSide_ RiskSide(const MarketIvScriptRefitSide_& side, MarketIvScriptRefitExecution_* work);
    [[nodiscard]] size_t AdditionalModelBytes(const MarketIvScriptModelPair_& pair, const Handle_<MarketIvLocalVolModelData_>& base);
    void CheckSamplingTimes(const Vector_<>& expected, const Vector_<>& times, const String_& modelField);

    struct PayoffMean_ {
        // A power of two leaves room for any size_t path count without rounding individual normal terms.
        static constexpr double SCALE = .5 / (1. + static_cast<double>(std::numeric_limits<size_t>::max()));
        Dal::Detail::CompensatedSum_ scaled_, tiny_;
        size_t count_ = 0;

        void operator+=(double value) {
            ++count_;
            if (std::abs(value) < std::numeric_limits<double>::min() / SCALE)
                tiny_.Add(value);
            else
                scaled_.Add(value * SCALE);
        }

        [[nodiscard]] double Sum() const { return scaled_.Value() / SCALE + tiny_.Value(); }

        [[nodiscard]] double Mean() const {
            const double sum = scaled_.Value();
            if (std::abs(sum) < 1.)
                return (sum / SCALE + tiny_.Value()) / count_;
            // Bound rounding at the largest finite payoff.
            constexpr double LIMIT = std::numeric_limits<double>::max() * SCALE;
            return std::clamp(sum / count_, -LIMIT, LIMIT) / SCALE;
        }
    };
} // namespace Dal::Script::MarketIvScriptRefitInternal
