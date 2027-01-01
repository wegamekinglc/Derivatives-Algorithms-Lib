#pragma once

#include <cstddef>
#include <optional>

#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/model/gsrslvenhanced.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    // Path chunk for GSR-SLV (enhanced multi-factor per-factor leverage + AndersenQE/Euler CIR variance).
    // Stores Markov state (X_t, packed upper-triangular Y_t, v_t, log N_t) on all simulation dates.
    struct GsrSlvPathChunk_ {
        size_t pathOffset_ = 0;
        size_t pathCount_ = 0;
        size_t numFactors_ = 0;
        size_t symCovSize_ = 0; // numFactors * (numFactors + 1) / 2
        size_t numDates_ = 0;
        Vector_<> states_;        // [(p * numDates + d) * numFactors + f]
        Vector_<> covariances_;   // [(p * numDates + d) * symCovSize + symIdx]
        Vector_<> variances_;     // [p * numDates + d]
        Vector_<> logNumeraires_; // [p * numDates + d]

        void Resize(size_t pathOffset, size_t pathCount, size_t numFactors, size_t numDates) {
            pathOffset_ = pathOffset;
            pathCount_ = pathCount;
            numFactors_ = numFactors;
            symCovSize_ = (numFactors * (numFactors + 1)) / 2;
            numDates_ = numDates;
            states_.Resize(pathCount * numDates * numFactors);
            covariances_.Resize(pathCount * numDates * symCovSize_);
            variances_.Resize(pathCount * numDates);
            logNumeraires_.Resize(pathCount * numDates);
        }

        [[nodiscard]] const double* State(size_t localPath, size_t dateIdx) const {
            return &states_[(localPath * numDates_ + dateIdx) * numFactors_];
        }

        [[nodiscard]] const double* Covariance(size_t localPath, size_t dateIdx) const {
            return &covariances_[(localPath * numDates_ + dateIdx) * symCovSize_];
        }

        [[nodiscard]] double Variance(size_t localPath, size_t dateIdx) const { return variances_[localPath * numDates_ + dateIdx]; }
        [[nodiscard]] double LogNumeraire(size_t localPath, size_t dateIdx) const { return logNumeraires_[localPath * numDates_ + dateIdx]; }
    };

    struct GsrSlvXvaDiagnostics_ {
        Vector_<Date_> observationDates_;
        Vector_<> meanDiscountFactor_;
        Vector_<> initialDiscountFactor_;
        Vector_<> meanVariance_;
        double maxNumeraireMartingaleError_ = 0.0;
    };

    // Streaming GSR-SLV path engine built on GSRSLVEnhancedModelData_ (per-factor/scalar leverage + AndersenQE/Euler variance).
    class GsrSlvPathEngine_ {
        struct Step_ {
            double from_ = 0.0;
            double dt_ = 0.0;
            double sqrtDt_ = 0.0;
            double bankBase_ = 0.0;
            Vector_<> g_;
            Vector_<> h_;
        };

        GSRSLVEnhancedModelData_ model_;
        AAD::GSR_<double> kernel_;
        Date_ evaluationDate_;
        Vector_<Date_> simDates_;
        Vector_<> simTimes_;
        Vector_<double> stepGrid_;
        Vector_<size_t> simDateStepIdx_;
        Matrix_<> rateCorr_;
        Matrix_<> condRateLower_;
        Vector_<> rhoV_;
        Vector_<Step_> steps_;
        XvaSimulationSettings_ settings_;
        ScenarioIdentity_ identity_;
        size_t numFactors_ = 0;

    public:
        GsrSlvPathEngine_(const GSRSLVEnhancedModelData_& model,
                          const Vector_<Date_>& requiredDates,
                          const XvaSimulationSettings_& settings,
                          PaymentBoundary_ boundary = PaymentBoundary_::Value_::PrePayment);

        [[nodiscard]] const Date_& EvaluationDate() const { return evaluationDate_; }
        [[nodiscard]] const String_& Currency() const { return kernel_.Currency(); }
        [[nodiscard]] size_t NumFactors() const { return numFactors_; }
        [[nodiscard]] const Vector_<Date_>& SimDates() const { return simDates_; }
        [[nodiscard]] const Vector_<>& SimTimes() const { return simTimes_; }
        [[nodiscard]] const ScenarioIdentity_& Identity() const { return identity_; }
        [[nodiscard]] const GSRSLVEnhancedModelData_& ModelData() const { return model_; }
        [[nodiscard]] const Matrix_<>& RateCorrelations() const { return rateCorr_; }
        [[nodiscard]] size_t SimDim() const { return steps_.size() * (numFactors_ + 2); }

        [[nodiscard]] double Time(const Date_& date) const;
        [[nodiscard]] size_t DateIndex(const Date_& date) const;
        [[nodiscard]] double InitialLogDiscount(double time) const { return kernel_.InitialLogDiscount(time); }
        [[nodiscard]] double InitialDiscount(const Date_& date) const { return std::exp(kernel_.InitialLogDiscount(Time(date))); }
        [[nodiscard]] double ProjectionScale(const Date_& start, const Date_& end, const String_& tenor) const;
        [[nodiscard]] Vector_<> BondLoading(double from, double to) const { return kernel_.GaussianBondLoading(from, to); }
        [[nodiscard]] Matrix_<> BaseStateVariance(double from, double to) const;

        // Evaluates P(t, T; X_t, Y_t) = (P0(T)/P0(t)) * exp(-B^T X_t - 0.5 * B^T Y_t B).
        [[nodiscard]] static double EvaluateSlvBond(double initLogRatio,
                                                    const Vector_<>& loading,
                                                    const double* stateX,
                                                    const double* symCovY);

        void GenerateChunk(size_t localPathOffset, size_t chunkPaths, GsrSlvPathChunk_* chunk) const;
    };

    // Streaming Gaussian short-rate path engine with stochastic multiplicative tenor basis factors (GSRBasisModelData_).
    class GsrBasisPathEngine_ {
        struct Step_ {
            Vector_<> loading_;
            Vector_<> stateVol_;
            Vector_<> normals_;
            double bridgeVol_ = 0.0;
            double drift_ = 0.0;
            bool advances_ = false;
        };

        AAD::GSR_<double> kernel_;
        Vector_<String_> tenors_;
        Vector_<size_t> basisFactorIndices_;
        Date_ evaluationDate_;
        Vector_<Date_> simDates_;
        Vector_<> simTimes_;
        Matrix_<> corrLower_;
        Vector_<Step_> steps_;
        XvaSimulationSettings_ settings_;
        ScenarioIdentity_ identity_;

        [[nodiscard]] Vector_<> DiscountedStateMean(double time) const;

    public:
        GsrBasisPathEngine_(const GSRBasisModelData_& model,
                            const Vector_<Date_>& requiredDates,
                            const XvaSimulationSettings_& settings,
                            PaymentBoundary_ boundary = PaymentBoundary_::Value_::PrePayment);

        [[nodiscard]] const Date_& EvaluationDate() const { return evaluationDate_; }
        [[nodiscard]] const String_& Currency() const { return kernel_.Currency(); }
        [[nodiscard]] size_t NumFactors() const { return kernel_.NumFactors(); }
        [[nodiscard]] const Vector_<Date_>& SimDates() const { return simDates_; }
        [[nodiscard]] const Vector_<>& SimTimes() const { return simTimes_; }
        [[nodiscard]] const ScenarioIdentity_& Identity() const { return identity_; }
        [[nodiscard]] size_t SimDim() const;

        [[nodiscard]] double Time(const Date_& date) const;
        [[nodiscard]] size_t DateIndex(const Date_& date) const;
        [[nodiscard]] double InitialLogDiscount(double time) const { return kernel_.InitialLogDiscount(time); }
        [[nodiscard]] double InitialDiscount(const Date_& date) const { return std::exp(kernel_.InitialLogDiscount(Time(date))); }
        [[nodiscard]] double ProjectionScale(const Date_& start, const Date_& end, const String_& tenor) const;
        [[nodiscard]] int BasisFactorSlot(const String_& tenor) const;
        [[nodiscard]] Vector_<> BondLoading(double from, double to) const { return kernel_.GaussianBondLoading(from, to); }
        [[nodiscard]] Matrix_<> StateVariance(double from, double to) const;
        [[nodiscard]] PreparedBond_ PrepareBond(const Date_& obsDate, const Date_& maturity, int basisSlot = -1) const;

        void GenerateChunk(size_t localPathOffset, size_t chunkPaths, GsrPathChunk_* chunk) const;
    };

    // Evaluates a single-currency linear xVA portfolio under GSR-SLV smile dynamics (per-factor/scalar leverage + AndersenQE/Euler variance).
    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrSlvPortfolioXva(const GSRSLVEnhancedModelData_& model,
                                                                 const Vector_<XvaTrade_>& trades,
                                                                 const XvaEvaluationConfig_& config,
                                                                 GsrSlvXvaDiagnostics_* diagnostics = nullptr,
                                                                 const PathwiseCreditWeights_* pathwiseWeights = nullptr);

    // Evaluates a single-currency multi-curve linear xVA portfolio under stochastic multiplicative tenor basis dynamics (GSRBasisModelData_).
    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrBasisPortfolioXva(const GSRBasisModelData_& model,
                                                                   const Vector_<XvaTrade_>& trades,
                                                                   const XvaEvaluationConfig_& config,
                                                                   const PathwiseCreditWeights_* pathwiseWeights = nullptr);
} // namespace Dal::Xva
