#pragma once

#include <cstddef>
#include <map>
#include <optional>

#include <dal/math/vectors.hpp>
#include <dal/model/base.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/csa.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/incremental.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    enum class XvaAllocationMethod_ {
        Euler,
        AumannShapley
    };

    // Cached netting-set state snapshot for sub-20ms pre-trade incremental xVA on large portfolios.
    // Stores the shared path states (GSR factors + bank account), base netting-set MTMs, optional foreign CSA FX,
    // and base portfolio exposure profiles so candidate trades only revalue themselves and affected netting sets/CSAs.
    struct NettingSetSnapshot_ {
        ScenarioIdentity_ identity_;
        XvaEvaluationConfig_ config_;
        Handle_<ModelData_> model_;
        PortfolioXvaResult_ baseResult_;
        Vector_<Date_> simDates_;
        Vector_<Date_> observationDates_;
        size_t numPaths_ = 0;
        size_t numFactors_ = 0;
        // Cached GSR path states across all paths:
        //   pathStates_: flat [((path * numSimDates) + simIdx) * numFactors + f]
        //   pathLogNumeraire_: flat [path * numSimDates + simIdx]
        //   obsDiscountFactors_: flat [path * numObs + obs]
        Vector_<> pathStates_;
        Vector_<> pathLogNumeraire_;
        Vector_<> obsDiscountFactors_;
        // Per base netting set:
        Vector_<String_> nettingSetIds_;
        std::map<String_, size_t> nettingSetIndex_;
        Vector_<std::optional<Date_>> nettingSetFinalMaturity_;
        // Flat [path * numObs + obs] per base netting set:
        Vector_<Vector_<>> baseNsCloseoutMtm_;
        Vector_<Vector_<>> baseNsMarginMtm_; // Populated only when marginCallBoundary_ != paymentBoundary_
        Vector_<Vector_<>> baseNsCsaFx_;     // Populated only for foreign-FX CSAs
        Vector_<Vector_<>> baseNsPosExp_;    // max(U_g, 0) per [path * numObs + obs]
        Vector_<Vector_<>> baseNsNegExp_;    // min(U_g, 0) per [path * numObs + obs]
        // Per-path base CVA/DVA contributions for exact paired standard errors:
        Vector_<> basePortPathCva_;
        Vector_<> basePortPathDva_;
        Vector_<Vector_<>> baseNsPathCva_;
        Vector_<Vector_<>> baseNsPathDva_;
        // Portfolio total undiscounted positive and negative exposure across all base netting sets: [path * numObs + obs].
        Vector_<> basePortPosExp_;
        Vector_<> basePortNegExp_;

        [[nodiscard]] bool Empty() const noexcept { return numPaths_ == 0 || observationDates_.empty(); }
        [[nodiscard]] size_t MemoryBytes() const noexcept;
    };

    struct XvaTradeAllocationSettings_ {
        XvaAllocationMethod_ method_ = XvaAllocationMethod_::AumannShapley;
        // Number of Gauss-Legendre quadrature nodes along s in [0, 1] for Aumann-Shapley integration.
        size_t quadratureOrder_ = 16;
        // C^1 smooth width for CSA threshold/MTA differentiation in Aumann-Shapley (0 = auto-selected when MTA > 0).
        double csaSmoothEpsilon_ = 0.0;
        // Enforce exact efficiency sum_i phi_i + baselineCollateral == nsXva when discontinuous MTA jumps exist.
        bool exactEfficiencyReconciliation_ = true;
    };

    struct NettingSetAllocationResult_ {
        String_ nettingSetId_;
        XvaAllocationMethod_ method_ = XvaAllocationMethod_::AumannShapley;
        Vector_<String_> tradeIds_;
        double nettingSetCva_ = 0.0;
        double nettingSetDva_ = 0.0;
        // Standalone CVA/DVA at zero trade MTM (non-zero only when initialBalance or independentAmount != 0).
        double baselineCollateralCva_ = 0.0;
        double baselineCollateralDva_ = 0.0;
        Vector_<> tradeCvaAllocation_;
        Vector_<> tradeDvaAllocation_;
        // For Euler allocation, explicit residual collateral share; for Aumann-Shapley, raw quadrature gap before reconciliation.
        double residualCva_ = 0.0;
        double residualDva_ = 0.0;
    };

    struct PortfolioTradeAllocationResult_ {
        XvaAllocationMethod_ method_ = XvaAllocationMethod_::AumannShapley;
        double totalCva_ = 0.0;
        double totalDva_ = 0.0;
        Vector_<NettingSetAllocationResult_> nettingSets_;
    };

    // Builds a reusable cached netting-set snapshot on a 1F or MF GSR portfolio.
    // Pass extraSimulationDates if candidate trades will reference fixing dates outside the base portfolio.
    [[nodiscard]] NettingSetSnapshot_ BuildGsrNettingSetSnapshot(const GSRModelData_& model,
                                                                 const Vector_<XvaTrade_>& baseTrades,
                                                                 const XvaEvaluationConfig_& config,
                                                                 const Vector_<Date_>& extraSimulationDates = {});

    [[nodiscard]] NettingSetSnapshot_ BuildGsrNettingSetSnapshot(const MultiFactorGSRModelData_& model,
                                                                 const Vector_<XvaTrade_>& baseTrades,
                                                                 const XvaEvaluationConfig_& config,
                                                                 const Vector_<Date_>& extraSimulationDates = {});

    // Fast pre-trade incremental xVA using cached path states and unaffected netting sets.
    // Revalues ONLY candidateTrades and updates ONLY affected netting sets and their CSAs.
    // Bit-exact with EvaluateIncrementalGsrPortfolioXva when candidate fixing dates lie on snapshot.simDates_.
    [[nodiscard]] IncrementalXvaResult_ EvaluateFastIncrementalFromSnapshot(const NettingSetSnapshot_& snapshot,
                                                                            const Vector_<XvaTrade_>& candidateTrades);

    // Trade-level xVA allocation (Euler or Aumann-Shapley) preserving exact efficiency and symmetry under nonlinear bilateral CSAs.
    [[nodiscard]] PortfolioTradeAllocationResult_ ComputeXvaTradeAllocation(const GSRModelData_& model,
                                                                            const Vector_<XvaTrade_>& trades,
                                                                            const XvaEvaluationConfig_& config,
                                                                            const XvaTradeAllocationSettings_& settings = {});

    [[nodiscard]] PortfolioTradeAllocationResult_ ComputeXvaTradeAllocation(const MultiFactorGSRModelData_& model,
                                                                            const Vector_<XvaTrade_>& trades,
                                                                            const XvaEvaluationConfig_& config,
                                                                            const XvaTradeAllocationSettings_& settings = {});
} // namespace Dal::Xva
