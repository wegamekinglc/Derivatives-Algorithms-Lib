#pragma once

#include <memory>

#include <dal/script/calibrationmc.hpp>

namespace Dal::Script {
    class PreparedScript_;
}

namespace Dal::CalibrationMcInternal {
    struct CalibrationMcJitPlan_;

    CalibrationMcAffineEstimate_ AffineEstimate(const Vector_<CalibrationAffineCoefficients_>& batches,
                                                int annuitySign,
                                                double minAbsAnnuity,
                                                double sigma,
                                                const CalibrationDiagnostic_& diagnostic = {});

    std::shared_ptr<const CalibrationMcJitPlan_>
    PrepareCalibrationMcJitPlan(const Script::PreparedScript_& script,
                                const Handle_<ModelData_>& data,
                                const CalibrationMcSettings_& settings);

    bool TryJitCalibrationMc(const Script::PreparedScript_& script,
                             const Handle_<ModelData_>& data,
                             const CalibrationMcSettings_& settings,
                             const std::shared_ptr<const CalibrationMcJitPlan_>& plan,
                             CalibrationMcResult_* result);
} // namespace Dal::CalibrationMcInternal
