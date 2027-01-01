#pragma once

#include <cmath>
#include <optional>

#include <dal/curve/survival.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/netting.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct CreditPartyInput_ {
        SurvivalCurve_ survivalCurve_;
        double recoveryRate_ = 0.4;
    };

    struct XvaEvaluationConfig_ {
        ExposureClockGrid_ clockGrid_;
        XvaSimulationSettings_ simulation_;
        PaymentBoundary_ paymentBoundary_ = PaymentBoundary_::Value_::PrePayment;
        XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
        CubeRetentionPolicy_ cubeRetention_ = CubeRetentionPolicy_::Value_::None;
        double pfeQuantile_ = 0.95;
        double integrationRightWeight_ = 0.5;
        DefaultWeightMode_ defaultWeightMode_ = DefaultWeightMode_::Value_::Unilateral;
        std::optional<CreditPartyInput_> counterpartyCredit_;
        std::optional<CreditPartyInput_> ownCredit_;
        Vector_<CsaTerms_> csaAgreements_;

        void Validate() const;
    };

    struct NettingSetResult_ {
        String_ nettingSetId_;
        XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
        bool hasCsa_ = false;
        Vector_<String_> tradeIds_;
        Vector_<> ee_;
        Vector_<> ene_;
        Vector_<> discountedEe_;
        Vector_<> discountedEne_;
        Vector_<> pfe_;
        Vector_<> expectedCollateralBalance_;
        Vector_<> discountedExpectedCollateralBalance_;
        Vector_<> cvaPeriodContributions_;
        Vector_<> dvaPeriodContributions_;
        double cva_ = 0.0;
        double cvaStdError_ = 0.0;
        double dva_ = 0.0;
        double dvaStdError_ = 0.0;
        Vector_<> tradeCvaAllocation_;
        Vector_<> tradeDvaAllocation_;
        double collateralCvaAllocation_ = 0.0;
        double collateralDvaAllocation_ = 0.0;
        // Retained when cubeRetention_ >= NettingSetOnly: flat [path * numObs + obs].
        Vector_<> retainedNettingSetMtm_;
        Vector_<> retainedCollateralBalance_;

        [[nodiscard]] double CvaCharge() const noexcept { return std::abs(cva_); }
        [[nodiscard]] double DvaBenefit() const noexcept { return std::abs(dva_); }
        [[nodiscard]] double TotalValueImpact() const noexcept {
            return signConvention_ == XvaSignConvention_::Value_::ValueImpact ? (cva_ + dva_) : -(cva_ + dva_);
        }
    };

    struct PortfolioXvaResult_ {
        ScenarioIdentity_ identity_;
        XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
        Vector_<Date_> observationDates_;
        Vector_<Date_> defaultGrid_;
        Vector_<NettingSetResult_> nettingSets_;
        Vector_<> portfolioEe_;
        Vector_<> portfolioEne_;
        Vector_<> portfolioDiscountedEe_;
        Vector_<> portfolioDiscountedEne_;
        Vector_<> portfolioPfe_;
        Vector_<> meanDiscountFactors_;
        double totalCva_ = 0.0;
        double totalCvaStdError_ = 0.0;
        double totalDva_ = 0.0;
        double totalDvaStdError_ = 0.0;
        Vector_<String_> tradeIds_;
        // Retained when cubeRetention_ == FullTradeCube: flat [(path * numObs + obs) * numTrades + trade].
        Vector_<> retainedTradeCube_;
        // Retained when cubeRetention_ != None: flat [path * numObs + obs].
        Vector_<> retainedDiscountFactors_;

        [[nodiscard]] double CvaCharge() const noexcept { return std::abs(totalCva_); }
        [[nodiscard]] double DvaBenefit() const noexcept { return std::abs(totalDva_); }
        [[nodiscard]] double TotalValueImpact() const noexcept {
            return signConvention_ == XvaSignConvention_::Value_::ValueImpact ? (totalCva_ + totalDva_) : -(totalCva_ + totalDva_);
        }
    };

    // Bounded-memory exact quantile tracker using a top-K min-heap (for q >= 0.5) or bottom-K max-heap (for q < 0.5).
    // Bit-exact with linear interpolation on the full sorted sample while storing only min(N - lo, hi + 1) entries.
    class ExactQuantileTracker_ {
        size_t targetTotal_ = 0;
        size_t k_ = 0;
        size_t lo_ = 0;
        size_t hi_ = 0;
        double quantile_ = 0.95;
        double frac_ = 0.0;
        bool keepUpper_ = true;
        bool heapBuilt_ = false;
        Vector_<> heap_;

        void SiftDownMin(size_t idx);
        void SiftDownMax(size_t idx);

    public:
        void Configure(size_t totalPaths, double quantile);
        void Add(double x);
        void MergeFrom(const ExactQuantileTracker_& other);
        [[nodiscard]] double Quantile() const;
        [[nodiscard]] size_t Capacity() const noexcept { return k_; }
        [[nodiscard]] size_t Size() const noexcept { return heap_.size(); }
    };

    class StreamingXvaAggregator_ {
        struct RunningStats_ {
            size_t count_ = 0;
            double mean_ = 0.0;
            double m2_ = 0.0;

            void Add(double x);
            void MergeFrom(const RunningStats_& other);
            [[nodiscard]] double StdError() const;
        };

        struct NsAccumulator_ {
            bool hasCsa_ = false;
            CsaTerms_ csaTerms_;
            CsaScheduleMap_ csaSchedule_;
            Vector_<> sumEe_;
            Vector_<> sumEne_;
            Vector_<> sumDiscEe_;
            Vector_<> sumDiscEne_;
            Vector_<> sumCollateral_;
            Vector_<> sumDiscCollateral_;
            Vector_<> sumCvaPeriod_;
            Vector_<> sumDvaPeriod_;
            Vector_<> sumTradeCva_;
            Vector_<> sumTradeDva_;
            double sumCollateralCva_ = 0.0;
            double sumCollateralDva_ = 0.0;
            RunningStats_ cvaStats_;
            RunningStats_ dvaStats_;
            Vector_<ExactQuantileTracker_> posExposureByObs_;
            Vector_<> retainedMtm_;
            Vector_<> retainedCollateral_;
        };

        const XvaEvaluationConfig_& config_;
        Vector_<NettingSetGrouping_> groupings_;
        size_t totalPaths_ = 0;
        size_t quantileTotalPaths_ = 0;
        size_t numObs_ = 0;
        size_t numTrades_ = 0;
        size_t pathsProcessed_ = 0;
        Vector_<> cvaIntervalWeights_;
        Vector_<> dvaIntervalWeights_;
        Vector_<> cvaObsWeights_;
        Vector_<> dvaObsWeights_;
        Vector_<NsAccumulator_> nsAcc_;
        Vector_<> sumDiscountFactors_;
        Vector_<ExactQuantileTracker_> portfolioPosExposureByObs_;
        RunningStats_ portfolioCvaStats_;
        RunningStats_ portfolioDvaStats_;
        Vector_<> retainedTradeCube_;
        Vector_<> retainedDiscountFactors_;

        struct Detail_;

    public:
        StreamingXvaAggregator_(const XvaEvaluationConfig_& config,
                                Vector_<NettingSetGrouping_> groupings,
                                size_t totalPaths,
                                size_t numTrades,
                                const Vector_<std::optional<Date_>>& inferredFinalMaturities = {},
                                size_t quantileTotalPaths = 0);

        [[nodiscard]] size_t NumNettingSets() const { return groupings_.size(); }
        [[nodiscard]] const Vector_<NettingSetGrouping_>& Groupings() const { return groupings_; }
        [[nodiscard]] bool HasAnyCsa() const;
        [[nodiscard]] const CsaTerms_* CsaForNettingSet(size_t nsIdx) const;

        void ConsumeChunk(size_t chunkPaths,
                          size_t tradeBufferStride,
                          const Vector_<>& mtmBuffer,
                          const Vector_<>& marginMtmBuffer,
                          const Vector_<>& discountFactors,
                          const Vector_<const Vector_<>*>& csaFxRatesByNs,
                          Vector_<double>* outPathPortfolioCva = nullptr,
                          Vector_<double>* outPathPortfolioDva = nullptr,
                          Vector_<Vector_<double>>* outPathNsCva = nullptr,
                          Vector_<Vector_<double>>* outPathNsDva = nullptr,
                          const PathwiseCreditWeights_* pathwiseWeights = nullptr);

        // Merges a worker chunk aggregator into this master aggregator in deterministic path order.
        void MergeFrom(const StreamingXvaAggregator_& partial, size_t pathOffset);

        [[nodiscard]] PortfolioXvaResult_ Finalize(const ScenarioIdentity_& identity, const Vector_<String_>& tradeIds);
    };

    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioXva(const GSRModelData_& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config);

    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioXva(const MultiFactorGSRModelData_& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config);

    [[nodiscard]] PortfolioXvaResult_ AggregatePrecomputedExposures(const TradeExposureChunk_& exposures, const XvaEvaluationConfig_& config);
} // namespace Dal::Xva
