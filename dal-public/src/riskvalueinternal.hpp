#pragma once

#include <dal/model/base.hpp>
#include <dal/script/event.hpp>
#include <dal/script/riskresults.hpp>

namespace Dal::Script {
    class PreparedScript_;
} // namespace Dal::Script

namespace Dal::Detail {
    [[nodiscard]] Vector_<Script::RiskObservationSnapshot_> CaptureScriptRiskObservations(const Script::PreparedScript_& prepared);
    [[nodiscard]] Vector_<Script::RiskCoordinate_> ScriptRiskInputAxis(const AAD::Model_<double>& model, const Script::ScriptProduct_& product);
    [[nodiscard]] Script::RiskResultProvenance_ CaptureScriptRiskProvenance(const Script::PreparedScript_& prepared,
                                                                            const Script::ScriptProductData_& product,
                                                                            const ModelData_& model,
                                                                            int paths,
                                                                            const String_* modelSnapshotJson = nullptr);
} // namespace Dal::Detail
