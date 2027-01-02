#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <utility>

#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/base.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/surface/lvmodel.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/multiccy.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    enum class EquityVolModel_ {
        BlackScholes,
        DupireLocalVol,
        Cev
    };

    struct EquityComponentSpec_ {
        String_ equityId_;
        String_ currency_; // Domestic or any configured foreign currency
        double spot_ = 100.0;
        double dividendYield_ = 0.0;
        EquityVolModel_ volModel_ = EquityVolModel_::BlackScholes;
        // Piecewise-constant vol (used for BlackScholes and CEV sigma_0(t)).
        Vector_<Date_> volKnotDates_;
        Vector_<> volValues_;
        // Used when volModel_ == DupireLocalVol (e.g. calibrated via CalibrateDupireLocalVolSurface).
        Handle_<LocalVolSurfaceData_> localVolSurface_;
        // Used when volModel_ == Cev: sigma_loc(S, t) = clamp(sigma_0(t) * (S / S0)^(beta - 1), minVol, maxVol).
        double cevBeta_ = 1.0;
        double minLocalVol_ = 0.01;
        double maxLocalVol_ = 3.0;
    };

    struct InflationComponentSpec_ {
        String_ indexId_;
        String_ currency_; // Domestic or any configured foreign currency
        double initialIndex_ = 100.0;
        // Real-rate single- or multi-factor GSR model (real discount curve + real rate volatility).
        Handle_<ModelData_> realRatesModel_;
        // Piecewise-constant CPI index volatility schedule.
        Vector_<Date_> cpiVolKnotDates_;
        Vector_<> cpiVolValues_;
    };

    // Unified Cross-Asset Hybrid Model under the domestic bank-account measure Q^d:
    //   Multi-currency GSR rates + FX spots + Equities (BS / Dupire LocalVol / CEV) + Inflation (Jarrow-Yildirim).
    // Canonical factor order for jointCorrelation_:
    //   [dom_rates..., (for_rates..., fx_c) for each foreign ccy, equity_0..E-1, (real_rates_k..., cpi_k) for each inflation k].
    struct CrossAssetHybridModel_ {
        String_ name_;
        MultiCcyGsrFxModel_ ratesFx_;
        Vector_<EquityComponentSpec_> equities_;
        Vector_<InflationComponentSpec_> inflations_;
        // Full joint correlation matrix across all end-of-step Brownian drivers.
        // If empty, block-diagonal correlation using ratesFx_.jointCorrelation_ and identity on extra factors is built.
        Matrix_<> jointCorrelation_;
        int maxStepDays_ = 91;

        void Validate() const;
    };

    struct CrossAssetPathChunk_ {
        size_t pathOffset_ = 0;
        size_t pathCount_ = 0;
        size_t numDates_ = 0;
        // Nominal currencies: 0 = domestic, 1..M-1 = foreign.
        Vector_<GsrPathChunk_> currencyChunks_;
        // Foreign FX spots S_m(t) (domestic per foreign): [m][p * numDates + d].
        Vector_<Vector_<>> fxSpots_;
        // Equities S_e(t) (in their local currency): [e][p * numDates + d].
        Vector_<Vector_<>> equitySpots_;
        // Inflation real-rate chunks (X_real, log N_real): [k].
        Vector_<GsrPathChunk_> realRateChunks_;
        // CPI index I_k(t): [k][p * numDates + d].
        Vector_<Vector_<>> cpiLevels_;

        [[nodiscard]] double FxSpot(size_t fIdx, size_t p, size_t d) const { return fxSpots_[fIdx][p * numDates_ + d]; }
        [[nodiscard]] double EquitySpot(size_t eIdx, size_t p, size_t d) const { return equitySpots_[eIdx][p * numDates_ + d]; }
        [[nodiscard]] double CpiLevel(size_t kIdx, size_t p, size_t d) const { return cpiLevels_[kIdx][p * numDates_ + d]; }
    };

    struct CrossAssetDiagnostics_ {
        Vector_<Date_> observationDates_;
        Vector_<String_> foreignCurrencies_;
        Vector_<String_> equityIds_;
        Vector_<String_> inflationIds_;
        Vector_<double> maxFxMartingaleError_;
        Vector_<double> maxEquityMartingaleError_;
        Vector_<double> maxCpiMartingaleError_;
    };

    class CrossAssetPathEngine_ {
        struct NominalCcyMeta_ {
            String_ currency_;
            size_t nFactors_ = 0;
            size_t rateOffset_ = 0;
            size_t fxDriverIdx_ = 0;
            double fxSpot_ = 1.0;
            Vector_<Date_> fxVolDates_;
            Vector_<> fxVolVals_;
            Vector_<> xccyBasisLogDf_;
            Vector_<Date_> xccyBasisDates_;
        };

        struct EquityMeta_ {
            EquityComponentSpec_ spec_;
            size_t ccyIdx_ = 0;
            size_t driverIdx_ = 0;
            Vector_<> logSpots_;
            Vector_<> lvTimes_;
            Matrix_<> lvGrid_;
        };

        struct InflationMeta_ {
            String_ indexId_;
            size_t ccyIdx_ = 0;
            double initialIndex_ = 100.0;
            size_t nRealFactors_ = 0;
            size_t realRateOffset_ = 0;
            size_t cpiDriverIdx_ = 0;
            Vector_<Date_> cpiVolDates_;
            Vector_<> cpiVolVals_;
        };

        struct Step_ {
            double from_ = 0.0;
            double dt_ = 0.0;
            double sqrtDt_ = 0.0;
            // Nominal currencies [0..M-1]:
            Vector_<Vector_<>> nomLoadings_;
            Vector_<Vector_<>> nomStateVols_;
            Vector_<Vector_<>> nomHalfLoadVols_;
            Vector_<Vector_<>> nomQuantoDrifts_;
            Vector_<> nomRateDrifts_;
            Vector_<> fxVols_;
            Vector_<> xccyBasisStep_;
            // Inflation real rates [0..K-1]:
            Vector_<Vector_<>> realLoadings_;
            Vector_<Vector_<>> realStateVols_;
            Vector_<Vector_<>> realHalfLoadVols_;
            Vector_<Vector_<>> realQuantoDrifts_;
            Vector_<> realRateDrifts_;
            Vector_<> cpiVols_;
            Vector_<> cpiQuantoDrifts_;
            // Equities [0..E-1]:
            Vector_<> eqBaseVols_;
            // Joint bridge Cholesky across all M nominal + K real bank accounts:
            Matrix_<> bridgeLower_;
        };

        Date_ evaluationDate_;
        Vector_<AAD::GSR_<double>> nomKernels_;
        Vector_<NominalCcyMeta_> nomCcys_;
        std::map<String_, size_t> ccyIndex_;
        Vector_<EquityMeta_> equities_;
        std::map<String_, size_t> eqIndex_;
        Vector_<AAD::GSR_<double>> realKernels_;
        Vector_<InflationMeta_> inflations_;
        std::map<String_, size_t> infIndex_;
        Vector_<Date_> simDates_;
        Vector_<> simTimes_;
        Vector_<double> stepGrid_;
        Vector_<size_t> simDateStepIdx_;
        Matrix_<> jointCorr_;
        Matrix_<> endCorrLower_;
        size_t totalEndDrivers_ = 0;
        size_t totalBankAccounts_ = 0;
        Vector_<Step_> steps_;
        XvaSimulationSettings_ settings_;
        ScenarioIdentity_ identity_;

        [[nodiscard]] Vector_<> DiscountedStateMean(const AAD::GSR_<double>& kernel, double time) const;
        void InitCurrenciesAndEquities(const CrossAssetHybridModel_& model, size_t* drvOff);
        void InitInflationsAndCorrelation(const CrossAssetHybridModel_& model, size_t* drvOff);
        void InitTimelineAndGrid(const CrossAssetHybridModel_& model, const Vector_<Date_>& requiredDates);
        void PrepareOneStepNominal(size_t s, double from, double to, double sqrtDt);
        void PrepareOneStepInflationAndBridge(size_t s, double from, double to, double dt, double sqrtDt);
        void CollectTimelineModelKnots(const Date_& evalDate, const Date_& maxDate);
        void PrepareOneStepBridge(size_t s);
        struct PathWork_;
        void AllocateChunkBuffers(size_t chunkPaths, size_t localPathOffset, CrossAssetPathChunk_* chunk) const;
        void ResetPathWork(PathWork_* pw) const;
        void AdvancePathStep(size_t s, const double* zEnd, const double* zBr, PathWork_* pw) const;
        void RecordPathDate(size_t p, size_t outIdx, const PathWork_& pw, CrossAssetPathChunk_* chunk) const;
        void SimulateOnePath(size_t p, const Vector_<>& draw, size_t perStep, PathWork_* pw, CrossAssetPathChunk_* chunk) const;

    public:
        CrossAssetPathEngine_(const CrossAssetHybridModel_& model,
                              const Vector_<Date_>& requiredDates,
                              const XvaSimulationSettings_& settings,
                              PaymentBoundary_ boundary = PaymentBoundary_::Value_::PrePayment);

        [[nodiscard]] const Date_& EvaluationDate() const { return evaluationDate_; }
        [[nodiscard]] size_t NumCurrencies() const { return nomCcys_.size(); }
        [[nodiscard]] size_t NumEquities() const { return equities_.size(); }
        [[nodiscard]] size_t NumInflations() const { return inflations_.size(); }
        [[nodiscard]] const String_& DomesticCurrency() const { return nomCcys_[0].currency_; }
        [[nodiscard]] const String_& Currency(size_t ccyIdx) const { return nomCcys_[ccyIdx].currency_; }
        [[nodiscard]] size_t CurrencyIndex(const String_& ccy) const;
        [[nodiscard]] size_t EquityIndex(const String_& id) const;
        [[nodiscard]] size_t InflationIndex(const String_& id) const;
        [[nodiscard]] size_t EquityCurrencyIndex(size_t eIdx) const { return equities_[eIdx].ccyIdx_; }
        [[nodiscard]] size_t InflationCurrencyIndex(size_t kIdx) const { return inflations_[kIdx].ccyIdx_; }
        [[nodiscard]] const EquityComponentSpec_& EquitySpec(size_t eIdx) const { return equities_[eIdx].spec_; }
        [[nodiscard]] double FxSpot(size_t fIdx) const { return nomCcys_[fIdx + 1].fxSpot_; }
        [[nodiscard]] double InitialCpi(size_t kIdx) const { return inflations_[kIdx].initialIndex_; }
        [[nodiscard]] const Vector_<Date_>& SimDates() const { return simDates_; }
        [[nodiscard]] const Vector_<>& SimTimes() const { return simTimes_; }
        [[nodiscard]] const ScenarioIdentity_& Identity() const { return identity_; }
        [[nodiscard]] const Matrix_<>& JointCorrelation() const { return jointCorr_; }
        [[nodiscard]] size_t SimDim() const { return steps_.size() * (totalEndDrivers_ + totalBankAccounts_); }

        [[nodiscard]] double Time(const Date_& date) const;
        [[nodiscard]] size_t DateIndex(const Date_& date) const;
        [[nodiscard]] double InitialDiscount(size_t ccyIdx, const Date_& date) const;
        [[nodiscard]] double InitialRealDiscount(size_t kIdx, const Date_& date) const;
        [[nodiscard]] double ProjectionScale(size_t ccyIdx, const Date_& start, const Date_& end, const String_& tenor) const;
        [[nodiscard]] Vector_<> NominalBondLoading(size_t ccyIdx, double from, double to) const;
        [[nodiscard]] Matrix_<> NominalStateVariance(size_t ccyIdx, double from, double to) const;
        [[nodiscard]] PreparedBond_ PrepareNominalBond(size_t ccyIdx, const Date_& obsDate, const Date_& maturity) const;
        [[nodiscard]] PreparedBond_ PrepareRealBond(size_t kIdx, const Date_& obsDate, const Date_& maturity) const;

        // Integrated variance of log(FX_forward(t, T)) from tObs to tExp under T-forward measure (exact GSR-FX).
        [[nodiscard]] double FxForwardLogVariance(size_t fIdx, double tObs, double tExp) const;
        // Integrated local/BS variance of equity forward from tObs to tExp given current spot.
        [[nodiscard]] double EquityIntegratedVariance(size_t eIdx, double tObs, double tExp, double currentSpot) const;
        // Exact Jarrow-Yildirim Year-on-Year inflation convexity log-factor C_YoY(tObs; tPrev, tPay).
        [[nodiscard]] double YoyInflationConvexity(size_t kIdx, double tObs, double tPrev, double tPay) const;
        // Exact cross-currency reset convexity for MTM resetting XCCY swaps.
        [[nodiscard]] double ResetQuantoConvexity(size_t fIdx, double tObs, double tReset, const Vector_<>& domLoading) const;

        void GenerateChunk(size_t localPathOffset, size_t chunkPaths, CrossAssetPathChunk_* chunk) const;
    };
} // namespace Dal::Xva
