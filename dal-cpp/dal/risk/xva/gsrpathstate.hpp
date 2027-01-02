#pragma once

#include <cmath>
#include <memory>

#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct XvaSimulationSettings_ {
        size_t nPaths_ = 16384;
        size_t chunkSize_ = 2048;
        size_t pathOffset_ = 0;
        String_ rsg_ = "mrg32";
        int seed_ = 42;
    };

    struct PreparedBond_ {
        Vector_<> loading_;
        double intercept_ = 0.0;
    };

    struct GsrPathChunk_ {
        size_t pathOffset_ = 0;
        size_t pathCount_ = 0;
        size_t numFactors_ = 0;
        size_t numDates_ = 0;
        Vector_<> states_;
        Vector_<> logNumeraires_;

        void Resize(size_t pathOffset, size_t pathCount, size_t numFactors, size_t numDates) {
            pathOffset_ = pathOffset;
            pathCount_ = pathCount;
            numFactors_ = numFactors;
            numDates_ = numDates;
            states_.Resize(pathCount * numDates * numFactors);
            logNumeraires_.Resize(pathCount * numDates);
        }

        [[nodiscard]] const double* State(size_t localPath, size_t dateIdx) const {
            return &states_[(localPath * numDates_ + dateIdx) * numFactors_];
        }

        [[nodiscard]] double* MutableState(size_t localPath, size_t dateIdx) {
            return &states_[(localPath * numDates_ + dateIdx) * numFactors_];
        }

        [[nodiscard]] double LogNumeraire(size_t localPath, size_t dateIdx) const { return logNumeraires_[localPath * numDates_ + dateIdx]; }

        [[nodiscard]] double DiscountFactor(size_t localPath, size_t dateIdx) const { return std::exp(-LogNumeraire(localPath, dateIdx)); }
    };

    class GsrPathEngine_ {
        struct Step_ {
            Vector_<> loading_;
            Vector_<> stateVol_;
            Vector_<> normals_;
            double bridgeVol_ = 0.0;
            double drift_ = 0.0;
            bool advances_ = false;
        };

        AAD::GSR_<double> kernel_;
        Date_ evaluationDate_;
        Vector_<Date_> simDates_;
        Vector_<> simTimes_;
        Matrix_<> corrLower_;
        Vector_<Step_> steps_;
        XvaSimulationSettings_ settings_;
        ScenarioIdentity_ identity_;

        GsrPathEngine_(AAD::GSR_<double> kernel,
                       const String_& modelDigest,
                       const Vector_<Date_>& requiredDates,
                       const XvaSimulationSettings_& settings,
                       PaymentBoundary_ boundary);

        [[nodiscard]] Vector_<> DiscountedStateMean(double time) const;
        struct Detail_;

    public:
        GsrPathEngine_(const GSRModelData_& model,
                       const Vector_<Date_>& requiredDates,
                       const XvaSimulationSettings_& settings,
                       PaymentBoundary_ boundary = PaymentBoundary_::Value_::PrePayment);

        GsrPathEngine_(const MultiFactorGSRModelData_& model,
                       const Vector_<Date_>& requiredDates,
                       const XvaSimulationSettings_& settings,
                       PaymentBoundary_ boundary = PaymentBoundary_::Value_::PrePayment);

        [[nodiscard]] const Date_& EvaluationDate() const { return evaluationDate_; }
        [[nodiscard]] const String_& Currency() const { return kernel_.Currency(); }
        [[nodiscard]] size_t NumFactors() const { return kernel_.NumFactors(); }
        [[nodiscard]] const Matrix_<>& FactorCorrelations() const { return kernel_.FactorCorrelations(); }
        [[nodiscard]] const Vector_<Date_>& SimDates() const { return simDates_; }
        [[nodiscard]] const Vector_<>& SimTimes() const { return simTimes_; }
        [[nodiscard]] const XvaSimulationSettings_& Settings() const { return settings_; }
        [[nodiscard]] const ScenarioIdentity_& Identity() const { return identity_; }
        [[nodiscard]] size_t SimDim() const;

        [[nodiscard]] double Time(const Date_& date) const;
        [[nodiscard]] size_t DateIndex(const Date_& date) const;
        [[nodiscard]] bool HasDate(const Date_& date) const;

        [[nodiscard]] double InitialLogDiscount(double time) const { return kernel_.InitialLogDiscount(time); }
        [[nodiscard]] double InitialDiscount(const Date_& date) const { return std::exp(kernel_.InitialLogDiscount(Time(date))); }
        [[nodiscard]] double ProjectionScale(const Date_& start, const Date_& end, const String_& projectionTenor) const;
        [[nodiscard]] Matrix_<> StateVariance(double from, double to) const;
        [[nodiscard]] Vector_<> BondLoading(double from, double to) const { return kernel_.GaussianBondLoading(from, to); }
        [[nodiscard]] PreparedBond_ PrepareBond(const Date_& obsDate, const Date_& maturity) const;
        [[nodiscard]] static double EvaluateBond(const PreparedBond_& bond, const double* state);

        void GenerateChunk(size_t localPathOffset, size_t chunkPaths, GsrPathChunk_* chunk) const;
    };
} // namespace Dal::Xva
