#pragma once

#include <exception>
#include <memory>

#include <dal/script/xccymc.hpp>

namespace Dal::XccyMcInternal {
    struct CompiledXccyKernel_;
    struct CouponViews_ {
        double low_, high_;
    };
    struct DirectBatchOutput_ {
        double sumA_ = 0.0;
        double sumB_ = 0.0;
        Vector_<> firstNormals_;
        Vector_<> gradA_;
        Vector_<> gradB_;
        size_t failedPathOffset_ = 0;
        std::exception_ptr error_;
    };
    class PreparedJitRunner_ {
    public:
        virtual ~PreparedJitRunner_() = default;
        virtual void RunDirectRange(int seed, size_t firstCoord, size_t paths, bool scalarRng, DirectBatchOutput_* out) const = 0;
    };
    class CoefficientExecution_ {
    public:
        virtual ~CoefficientExecution_() = default;
        [[nodiscard]] virtual size_t BatchWidth() const { return 1; }
        [[nodiscard]] virtual CalibrationAffineCoefficients_ Next(const Vector_<>& normals, CalibrationMcResult_* estimate) = 0;
        virtual void NextBatch(const Vector_<Vector_<>>& normalsBatch,
                               CalibrationMcResult_* estimate,
                               Vector_<CalibrationAffineCoefficients_>* out,
                               size_t* failedIndex);
        virtual void BeginBatchAccumulation() {}
        virtual void AccumulateBatch(const Vector_<Vector_<>>& normalsBatch,
                                     size_t totalBatchPaths,
                                     CalibrationMcResult_* estimate,
                                     CalibrationMcBatchValue_* batch,
                                     size_t* failedIndex);
        virtual void EndBatchAccumulation(size_t totalBatchPaths, CalibrationMcBatchValue_* batch) {
            (void)totalBatchPaths;
            (void)batch;
        }
    };
    struct Member_ {
        PreparedCalibrationInstrument_ admitted_;
        CouponViews_ views_;
        CalibrationPreparationContext_ frozenContext_;
        Script::PreparedXccyScript_ zero_, unit_;
        Handle_<XccyGaussianModelData_> model_;
        XccyMcSettings_ settings_;
        CalibrationMcMapping_ mapping_;
        XccyMcReservation_ reservation_;
        String_ identity_;
        double coupon_;
        std::shared_ptr<const CompiledXccyKernel_> compiledKernel_;
        struct DefaultDirectCache_;
        std::shared_ptr<DefaultDirectCache_> defaultDirectCache_;

        Member_(const Handle_<CalibrationInstrument_>& instrument,
                const String_& measure,
                const CalibrationPreparationContext_& context,
                const Handle_<XccyGaussianModelData_>& model,
                const XccyMcSettings_& settings);
        void Preflight(const Handle_<XccyGaussianModelData_>& data) const;
        [[nodiscard]] std::unique_ptr<CoefficientExecution_> Execution(const Handle_<XccyGaussianModelData_>& data) const;
        [[nodiscard]] std::shared_ptr<const PreparedJitRunner_> TryPrepareDirectRunner(const Handle_<XccyGaussianModelData_>& data) const;
        [[nodiscard]] std::shared_ptr<const PreparedJitRunner_> PreflightDirect(const Handle_<XccyGaussianModelData_>& data) const;
        void FinalizeDirectBatches(const Handle_<XccyGaussianModelData_>& data,
                                   const Vector_<DirectBatchOutput_>& outputs,
                                   const Vector_<size_t>& batchPaths,
                                   Vector_<CalibrationMcBatchValue_>* batches,
                                   CalibrationMcResult_* estimate) const;
    };
    void RequireDerivatives(const XccyGaussianModelData_& model, const XccyMcSettings_& settings);
    void Accumulate(const CalibrationAffineCoefficients_& c, size_t paths, CalibrationMcBatchValue_* batch);
    void FinishBatch(double coupon, CalibrationMcBatchValue_* batch);
    [[nodiscard]] String_ MappingIdentity(const CalibrationMcMapping_& mapping);
    void Summarize(XccyMcResult_* result, const PreparedCalibrationInstrument_& admitted, double coupon);
    [[nodiscard]] Handle_<CalibrationReport_> Report(const XccyMcResult_& result,
                                                     const PreparedCalibrationInstrument_& admitted,
                                                     const XccyGaussianModelData_& model,
                                                     const XccyMcSettings_& settings);
} // namespace Dal::XccyMcInternal
