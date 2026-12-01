#pragma once

#include <dal/math/pde/earlyexercisepde.hpp>
#include <dal/model/surface/marketivsurface.hpp>

namespace Dal::PDE {
    struct MarketIvEarlyExercisePdeRequest_ {
        EarlyExercisePdeContract_ contract_;
        MarketIvDupireResult_ grid_;
        EarlyExercisePdeSettings_ settings_;
        size_t maxCoefficientEvaluations_ = 100000000;
    };

    class MarketIvEarlyExercisePdeResult_ {
        EarlyExercisePdeResult_ result_;
        MarketIvDupireResult_ source_;
        size_t maxCoefficientEvaluations_, plannedCoefficientEvaluations_, coefficientEvaluations_;
        friend MarketIvEarlyExercisePdeResult_ EvaluateMarketIvEarlyExercisePde(const MarketIvEarlyExercisePdeRequest_&);
        MarketIvEarlyExercisePdeResult_(EarlyExercisePdeResult_ result,
                                        const MarketIvEarlyExercisePdeRequest_& request,
                                        size_t planned,
                                        size_t actual)
            : result_(std::move(result)), source_(request.grid_), maxCoefficientEvaluations_(request.maxCoefficientEvaluations_),
              plannedCoefficientEvaluations_(planned), coefficientEvaluations_(actual) {}

    public:
        [[nodiscard]] EarlyExercisePdeStatus_ Status() const { return result_.Status(); }
        [[nodiscard]] bool IsSuccess() const { return result_.IsSuccess(); }
        [[nodiscard]] double Price() const { return result_.Price(); }
        [[nodiscard]] const Vector_<double>& Grid() const { return result_.Grid(); }
        [[nodiscard]] const Vector_<double>& Values() const { return result_.Values(); }
        [[nodiscard]] const Vector_<EarlyExercisePdeTimeNode_>& TimeGrid() const { return result_.TimeGrid(); }
        [[nodiscard]] const Vector_<EarlyExercisePdeStepDiagnostic_>& StepDiagnostics() const { return result_.StepDiagnostics(); }
        [[nodiscard]] const Vector_<EarlyExercisePdeExerciseLevel_>& ExerciseLevels() const { return result_.ExerciseLevels(); }
        [[nodiscard]] const Vector_<EarlyExercisePdeExerciseRegion_>& ExerciseRegions() const { return result_.ExerciseRegions(); }
        [[nodiscard]] const EarlyExercisePdeExecution_& Execution() const { return result_.Execution(); }
        [[nodiscard]] const std::optional<EarlyExercisePdeFailure_>& Failure() const { return result_.Failure(); }
        [[nodiscard]] const MarketIvDupireResult_& Source() const { return source_; }
        [[nodiscard]] const EarlyExercisePdeSettings_& Settings() const { return result_.Request().settings_; }
        [[nodiscard]] MarketIvEarlyExercisePdeRequest_ Request() const {
            return {result_.Request().contract_, source_, result_.Request().settings_, maxCoefficientEvaluations_};
        }
        [[nodiscard]] size_t PlannedCoefficientEvaluations() const { return plannedCoefficientEvaluations_; }
        [[nodiscard]] size_t CoefficientEvaluations() const { return coefficientEvaluations_; }
        [[nodiscard]] bool ExtendsVolToTimeZero() const { return source_.Request().times_.front() > 0.0; }
        [[nodiscard]] bool ExtendsVolBelowGrid() const { return Grid()[1] < source_.Request().spots_.front(); }
        [[nodiscard]] bool ExtendsVolAboveGrid() const { return Grid()[Grid().size() - 2] > source_.Request().spots_.back(); }
        [[nodiscard]] String_ Method() const;
    };

    void ValidateMarketIvEarlyExercisePdeRequest(const MarketIvEarlyExercisePdeRequest_& request);
    [[nodiscard]] MarketIvEarlyExercisePdeResult_ EvaluateMarketIvEarlyExercisePde(const MarketIvEarlyExercisePdeRequest_& request);
} // namespace Dal::PDE
