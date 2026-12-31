#pragma once

#include <cmath>
#include <optional>

#include <dal/curve/survival.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/netting.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct CreditPartyInput_ {
        SurvivalCurve_ survivalCurve_;
        double recoveryRate_ = 0.4;
    };

    struct XvaEvaluationConfig_ {
        ExposureClockGrid_ clockGrid_;
        XvaSimulationSettings_ simulation_;
        PaymentBoundary_ paymentBoundary_ = PaymentBoundary_::Value_::PrePayment;
        XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
        CubeRetentionPolicy_ cubeRetention_ = CubeRetentionPolicy_::Value_::None;
        double pfeQuantile_ = 0.95;
        double integrationRightWeight_ = 0.5;
        std::optional<CreditPartyInput_> counterpartyCredit_;
        std::optional<CreditPartyInput_> ownCredit_;

        void Validate() const;
    };

    struct NettingSetResult_ {
        String_ nettingSetId_;
        XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
        Vector_<String_> tradeIds_;
        Vector_<> ee_;
        Vector_<> ene_;
        Vector_<> discountedEe_;
        Vector_<> discountedEne_;
        Vector_<> pfe_;
        Vector_<> cvaPeriodContributions_;
        Vector_<> dvaPeriodContributions_;
        double cva_ = 0.0;
        double cvaStdError_ = 0.0;
        double dva_ = 0.0;
        double dvaStdError_ = 0.0;
        Vector_<> tradeCvaAllocation_;
        Vector_<> tradeDvaAllocation_;
        // Retained when cubeRetention_ >= NettingSetOnly: flat [path * numObs + obs].
        Vector_<> retainedNettingSetMtm_;

        [[nodiscard]] double CvaCharge() const noexcept { return std::abs(cva_); }
        [[nodiscard]] double DvaBenefit() const noexcept { return std::abs(dva_); }
        [[nodiscard]] double TotalValueImpact() const noexcept {
            return signConvention_ == XvaSignConvention_::Value_::ValueImpact ? (cva_ + dva_) : -(cva_ + dva_);
        }
    };

    struct PortfolioXvaResult_ {
        ScenarioIdentity_ identity_;
        XvaSignConvention_ signConvention_ = XvaSignConvention_::Value_::ValueImpact;
        Vector_<Date_> observationDates_;
        Vector_<Date_> defaultGrid_;
        Vector_<NettingSetResult_> nettingSets_;
        Vector_<> portfolioEe_;
        Vector_<> portfolioEne_;
        Vector_<> portfolioDiscountedEe_;
        Vector_<> portfolioDiscountedEne_;
        Vector_<> portfolioPfe_;
        double totalCva_ = 0.0;
        double totalCvaStdError_ = 0.0;
        double totalDva_ = 0.0;
        double totalDvaStdError_ = 0.0;
        Vector_<String_> tradeIds_;
        // Retained when cubeRetention_ == FullTradeCube: flat [(path * numObs + obs) * numTrades + trade].
        Vector_<> retainedTradeCube_;
        // Retained when cubeRetention_ != None: flat [path * numObs + obs].
        Vector_<> retainedDiscountFactors_;

        [[nodiscard]] double CvaCharge() const noexcept { return std::abs(totalCva_); }
        [[nodiscard]] double DvaBenefit() const noexcept { return std::abs(totalDva_); }
        [[nodiscard]] double TotalValueImpact() const noexcept {
            return signConvention_ == XvaSignConvention_::Value_::ValueImpact ? (totalCva_ + totalDva_) : -(totalCva_ + totalDva_);
        }
    };

    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioXva(const GSRModelData_& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config);

    [[nodiscard]] PortfolioXvaResult_ EvaluateGsrPortfolioXva(const MultiFactorGSRModelData_& model,
                                                              const Vector_<XvaTrade_>& trades,
                                                              const XvaEvaluationConfig_& config);

    [[nodiscard]] PortfolioXvaResult_ AggregatePrecomputedExposures(const TradeExposureChunk_& exposures, const XvaEvaluationConfig_& config);
} // namespace Dal::Xva
