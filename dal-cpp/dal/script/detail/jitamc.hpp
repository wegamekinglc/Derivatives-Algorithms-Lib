#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <dal/math/vectors.hpp>
#include <dal/model/gsr.hpp>
#include <dal/script/jitdiagnostics.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/preparation.hpp>

namespace Dal::Script::Detail {
    struct JitAmcExerciseDay_ {
        size_t stateSample_ = 0;
        size_t streamSlot_ = 0;
        Vector_<size_t> knownSlots_;
    };

    struct JitAmcPolicyDay_ {
        Vector_<size_t> columns_;
        const ExerciseRegression_* take_ = nullptr;
        const ExerciseRegression_* wait_ = nullptr;
    };

    struct JitAmcRecordRequest_ {
        const PreparedScript_& prepared_;
        const AAD::GSR_<double>& model_;
        const Vector_<JitAmcExerciseDay_>& days_;
        size_t factors_ = 1;
        size_t nPaths_ = 0;
        size_t offset_ = 0;
        std::optional<uint64_t> scrambleKey_;
        const Vector_<>* constants_ = nullptr;
        Vector_<Vector_<Vector_<double>>*> featuresOut_;
        Vector_<Vector_<double>*> takeOut_;
        Vector_<Vector_<double>*> numeraireOut_;
    };

    struct JitAmcPriceRequest_ {
        const PreparedScript_& prepared_;
        const AAD::GSR_<double>& model_;
        const Vector_<JitAmcExerciseDay_>& days_;
        const Vector_<JitAmcPolicyDay_>& policy_;
        std::optional<size_t> selectedSlot_;
        size_t factors_ = 1;
        size_t nPaths_ = 0;
        size_t pricingOffset_ = 0;
        size_t replicates_ = 1;
        double* sumOut_ = nullptr;
        double* sumSqOut_ = nullptr;
        Vector_<size_t>* exerciseCountsOut_ = nullptr;
        Vector_<double>* replicateMeansOut_ = nullptr;
        AadExecution_* execution_ = nullptr;
    };

    struct JitAmcAadRequest_ {
        const PreparedScript_& prepared_;
        const AAD::GSR_<double>& model_;
        const ModelData_& modelData_;
        const Vector_<JitAmcExerciseDay_>& days_;
        const Vector_<JitAmcPolicyDay_>& policy_;
        std::optional<size_t> selectedSlot_;
        size_t factors_ = 1;
        size_t nPaths_ = 0;
        size_t pricingOffset_ = 0;
        size_t replicates_ = 1;
        double smoothing_ = 0.0;
        double* aggregatedOut_ = nullptr;
        Vector_<double>* risksOut_ = nullptr;
        AadExecution_* execution_ = nullptr;
    };

    struct JitAmcPolicyDiffRequest_ {
        const PreparedScript_& prepared_;
        const AAD::GSR_<double>& model_;
        const Vector_<JitAmcExerciseDay_>& days_;
        const Vector_<JitAmcPolicyDay_>& retrained_;
        const Vector_<JitAmcPolicyDay_>& frozen_;
        std::optional<size_t> selectedSlot_;
        size_t factors_ = 1;
        size_t nPaths_ = 0;
        size_t pricingOffset_ = 0;
        size_t replicates_ = 1;
        double smoothing_ = 0.0;
        const Vector_<>* constants_ = nullptr;
        double* diffOut_ = nullptr;
    };

    struct JitAmcSecondOrderRequest_ {
        const PreparedScript_& prepared_;
        const AAD::GSR_<double>& model_;
        const ModelData_& modelData_;
        const Vector_<JitAmcExerciseDay_>& days_;
        const Vector_<JitAmcPolicyDay_>& policy_;
        std::optional<size_t> selectedSlot_;
        size_t factors_ = 1;
        size_t nPaths_ = 0;
        size_t pricingOffset_ = 0;
        size_t replicates_ = 1;
        double smoothing_ = 0.0;
        const std::vector<size_t>& secondOrderCols_;
        SimResults_* result_ = nullptr;
    };

    bool TryJitAmcRecord(const JitAmcRecordRequest_& request);
    bool TryJitAmcPrice(const JitAmcPriceRequest_& request);
    bool TryJitAmcPriceAad(const JitAmcAadRequest_& request);
    bool TryJitAmcPolicyDiff(const JitAmcPolicyDiffRequest_& request);
    bool TryJitAmcSecondOrder(const JitAmcSecondOrderRequest_& request);
} // namespace Dal::Script::Detail
