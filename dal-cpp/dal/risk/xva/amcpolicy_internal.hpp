#pragma once

#include <optional>

#include <dal/math/vectors.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/amcexposure.hpp>
#include <dal/script/lsmc.hpp>

namespace Dal::Xva::Detail {
    struct TrainedBermudanPolicy_ {
        Vector_<Script::ExerciseRegression_> exerciseRegressions_;
        Vector_<bool> hasObsRegression_;
        Vector_<Script::ExerciseRegression_> obsRegressions_;
        Vector_<std::optional<double>> constantObsValues_;
        double t0HolderOptionValue_ = 0.0;
        size_t trainingPaths_ = 0;
    };

    [[nodiscard]] TrainedBermudanPolicy_ TrainBermudanPolicy1F(const GSRModelData_& model,
                                                               const BermudanSwaptionSpec_& spec,
                                                               const XvaEvaluationConfig_& config);

    [[nodiscard]] TrainedBermudanPolicy_ TrainBermudanPolicyMF(const MultiFactorGSRModelData_& model,
                                                               const BermudanSwaptionSpec_& spec,
                                                               const XvaEvaluationConfig_& config);
} // namespace Dal::Xva::Detail
