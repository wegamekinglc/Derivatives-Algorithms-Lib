#pragma once

#include <dal/script/xccymc.hpp>

namespace Dal::XccyMcInternal {
    struct CompiledXccyKernel_;
    struct CouponViews_ {
        double low_, high_;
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

        Member_(const Handle_<CalibrationInstrument_>& instrument,
                const String_& measure,
                const CalibrationPreparationContext_& context,
                const Handle_<XccyGaussianModelData_>& model,
                const XccyMcSettings_& settings);
        void Preflight(const Handle_<XccyGaussianModelData_>& data) const;
        [[nodiscard]] std::unique_ptr<CoefficientExecution_> Execution(const Handle_<XccyGaussianModelData_>& data) const;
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
