#pragma once

#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/string/strings.hpp>

namespace Dal::Xva {
    struct IncrementalNettingSetResult_ {
        String_ nettingSetId_;
        double baseCva_ = 0.0;
        double combinedCva_ = 0.0;
        double incrementalCva_ = 0.0;
        double incrementalCvaStdError_ = 0.0;
        double baseDva_ = 0.0;
        double combinedDva_ = 0.0;
        double incrementalDva_ = 0.0;
        double incrementalDvaStdError_ = 0.0;
        Vector_<> incrementalEe_;
        Vector_<> incrementalPfe_;
    };

    struct IncrementalXvaResult_ {
        PortfolioXvaResult_ base_;
        PortfolioXvaResult_ combined_;
        double incrementalCva_ = 0.0;
        double incrementalCvaStdError_ = 0.0;
        double incrementalDva_ = 0.0;
        double incrementalDvaStdError_ = 0.0;
        Vector_<> incrementalEe_;
        Vector_<> incrementalPfe_;
        Vector_<IncrementalNettingSetResult_> nettingSets_;

        [[nodiscard]] double IncrementalCvaCharge() const noexcept { return combined_.CvaCharge() - base_.CvaCharge(); }
        [[nodiscard]] double IncrementalDvaBenefit() const noexcept { return combined_.DvaBenefit() - base_.DvaBenefit(); }
        [[nodiscard]] double IncrementalValueImpact() const noexcept { return combined_.TotalValueImpact() - base_.TotalValueImpact(); }
    };

    [[nodiscard]] IncrementalXvaResult_ EvaluateIncrementalGsrPortfolioXva(const GSRModelData_& model,
                                                                           const Vector_<XvaTrade_>& baseTrades,
                                                                           const Vector_<XvaTrade_>& incrementalTrades,
                                                                           const XvaEvaluationConfig_& config);

    [[nodiscard]] IncrementalXvaResult_ EvaluateIncrementalGsrPortfolioXva(const MultiFactorGSRModelData_& model,
                                                                           const Vector_<XvaTrade_>& baseTrades,
                                                                           const Vector_<XvaTrade_>& incrementalTrades,
                                                                           const XvaEvaluationConfig_& config);
} // namespace Dal::Xva
