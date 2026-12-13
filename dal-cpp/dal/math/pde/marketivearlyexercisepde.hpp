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

    struct MarketIvEarlyExercisePdeQuoteRiskBudget_ {
        size_t maxRefits_ = 0, maxRollbacks_ = 0, maxModelRowEvaluations_ = 0, maxGridWorkUnits_ = 0, maxPeakNumericBytes_ = 0;
    };
    struct MarketIvEarlyExercisePdeQuoteRiskRequest_ {
        EarlyExercisePdeContract_ contract_;
        MarketIvCalibrationSnapshot_ snapshot_;
        MarketIvDupireRequest_ grid_;
        Vector_<String_> quoteIds_;
        Vector_<> steps_;
        MarketIvEarlyExercisePdeQuoteRiskBudget_ budget_;
        EarlyExercisePdeSettings_ settings_;
    };
    struct MarketIvEarlyExercisePdeQuoteRiskSide_ {
        std::optional<double> pv_;
        std::optional<String_> fitStatus_, pdeStatus_, failureStage_, failure_;
        std::optional<int> selectedStart_;
        std::optional<bool> regimeChanged_;
    };
    struct MarketIvEarlyExercisePdeQuoteRiskStep_ {
        double step_ = 0.0;
        MarketIvEarlyExercisePdeQuoteRiskSide_ plus_, minus_;
        std::optional<double> slope_;
        String_ status_ = "INCOMPLETE";
        std::optional<String_> slopeFailure_;
    };
    struct MarketIvEarlyExercisePdeQuoteRiskBucket_ {
        size_t quoteIndex_ = 0;
        String_ id_, inputUnit_;
        MarketIvEarlyExercisePdeQuoteRiskStep_ fullStep_, halfStep_;
    };
    struct MarketIvEarlyExercisePdeQuoteRiskWork_ {
        size_t refits_ = 0, rollbacks_ = 0, modelRowEvaluations_ = 0, dupireNodes_ = 0, coefficientEvaluations_ = 0, solveWorkUnits_ = 0,
               gridWorkUnits_ = 0, peakNumericBytes_ = 0;
    };
    struct MarketIvEarlyExercisePdeQuoteRiskExecution_ {
        size_t stepUpperBound_ = 0, commonSteps_ = 0;
        MarketIvEarlyExercisePdeQuoteRiskWork_ upperBound_, actual_;
    };
    struct MarketIvEarlyExercisePdeQuoteRiskResult_ {
        String_ status_ = "BASE_FAILED";
        MarketIvEarlyExercisePdeQuoteRiskSide_ base_;
        Vector_<MarketIvEarlyExercisePdeQuoteRiskBucket_> buckets_;
        Vector_<EarlyExercisePdeTimeNode_> commonTimeGrid_;
        MarketIvEarlyExercisePdeQuoteRiskExecution_ execution_;
    };

    void ValidateMarketIvEarlyExercisePdeQuoteRiskRequest(const MarketIvEarlyExercisePdeQuoteRiskRequest_&);
    [[nodiscard]] MarketIvEarlyExercisePdeQuoteRiskResult_
    EvaluateMarketIvEarlyExercisePdeQuoteRisk(const MarketIvEarlyExercisePdeQuoteRiskRequest_&);

    struct MarketIvEarlyExercisePdeTrade_ {
        String_ id_;
        EarlyExercisePdeContract_ contract_;
        double weight_ = std::numeric_limits<double>::quiet_NaN();
    };
    struct MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_ {
        Vector_<MarketIvEarlyExercisePdeTrade_> trades_;
        MarketIvCalibrationSnapshot_ snapshot_;
        MarketIvDupireRequest_ grid_;
        Vector_<String_> quoteIds_;
        Vector_<> steps_;
        MarketIvEarlyExercisePdeQuoteRiskBudget_ budget_;
        EarlyExercisePdeSettings_ settings_;
    };
    struct MarketIvEarlyExercisePdeTradeQuoteRisk_ {
        String_ id_;
        double weight_ = 0.;
        MarketIvEarlyExercisePdeQuoteRiskResult_ risk_;
    };
    struct MarketIvEarlyExercisePdePortfolioQuoteRiskResult_ {
        String_ status_ = "BASE_FAILED";
        MarketIvEarlyExercisePdeQuoteRiskSide_ base_;
        Vector_<MarketIvEarlyExercisePdeQuoteRiskBucket_> buckets_;
        Vector_<MarketIvEarlyExercisePdeTradeQuoteRisk_> trades_;
        MarketIvEarlyExercisePdeQuoteRiskExecution_ execution_;
    };

    void ValidateMarketIvEarlyExercisePdePortfolioQuoteRiskRequest(const MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_&);
    [[nodiscard]] MarketIvEarlyExercisePdePortfolioQuoteRiskResult_
    EvaluateMarketIvEarlyExercisePdePortfolioQuoteRisk(const MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_&);
} // namespace Dal::PDE
