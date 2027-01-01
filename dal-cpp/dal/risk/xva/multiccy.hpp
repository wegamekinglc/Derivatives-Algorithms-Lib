#pragma once

#include <map>
#include <optional>
#include <utility>

#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/vectors.hpp>
#include <dal/model/base.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/xccygaussiandata.hpp>
#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/linearrevaluator.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct ForeignCcySpec_ {
        String_ currency_;
        // Single- or multi-factor GSR model for the foreign currency.
        Handle_<ModelData_> ratesModel_;
        // Reporting (domestic) currency per 1 unit of foreign currency at t = 0.
        double fxSpot_ = 1.0;
        // Piecewise-constant FX volatility schedule (right-continuous from each knot).
        Vector_<Date_> fxVolKnotDates_;
        Vector_<> fxVolValues_;
        // Optional cross-currency basis log-DF curve aligned with foreign curve nodeDates_
        // (effective domestic-collateralized foreign logDF = foreignDiscountLogDF - xccyBasisLogDf).
        Vector_<> xccyBasisLogDf_;
    };

    struct MultiCcyGsrFxModel_ {
        String_ name_;
        // Domestic (reporting/numeraire) single- or multi-factor GSR model.
        Handle_<ModelData_> domesticModel_;
        Vector_<ForeignCcySpec_> foreignCurrencies_;
        // Joint correlation matrix in canonical factor order:
        //   [dom_rate_0..d0-1, for_0_rate_0..d1-1, fx_0, for_1_rate_0..d2-1, fx_1, ...].
        Matrix_<> jointCorrelation_;

        void Validate() const;

        // Constructs an aligned 2-currency MultiCcyGsrFxModel_ from a DAL XccyGaussianModelData_,
        // matching Hull-White 1F interval integrals on sub-steps up to maxDate.
        [[nodiscard]] static MultiCcyGsrFxModel_ FromXccyGaussianModel(const XccyGaussianModelData_& xccyModel,
                                                                       const Date_& maxDate,
                                                                       int maxStepDays = 91);
    };

    struct FxForwardSpec_ {
        String_ foreignCurrency_;
        Date_ maturityDate_;
        // Signed foreign notional (positive = receive foreign at maturity).
        double foreignNotional_ = 0.0;
        // Signed domestic notional (positive = receive domestic at maturity).
        double domesticNotional_ = 0.0;
    };

    struct XccyResettingCouponSpec_ {
        // FX fixing date that determines the domestic notional = foreignNotionalScale_ * S(fxResetDate_).
        Date_ fxResetDate_;
        Date_ fixingDate_;
        Date_ accrualStart_;
        Date_ accrualEnd_;
        Date_ paymentDate_;
        // Signed multiplier on S(fxResetDate_) (positive = receive domestic cashflow).
        double foreignNotionalScale_ = 0.0;
        bool isPrincipalExchange_ = false;
        bool isFloating_ = true;
        double fixedRateOrSpread_ = 0.0;
        double rateAccrual_ = 1.0;
        double payAccrual_ = 1.0;
        String_ projectionTenor_;
        std::optional<double> historicalResetFx_;
        std::optional<double> historicalRateFixing_;
    };

    struct MultiCcyXvaTrade_ {
        String_ tradeId_;
        String_ nettingSetId_;
        // Single-currency fixed/float/FRA/OIS legs keyed by currency code (domestic or foreign).
        Vector_<std::pair<String_, XvaTrade_>> currencyLegs_;
        Vector_<FxForwardSpec_> fxForwards_;
        // Optional domestic resetting coupons (MTM XCCY swap legs and principal resets) linked to resettingForeignCurrency_.
        String_ resettingForeignCurrency_;
        Vector_<XccyResettingCouponSpec_> resettingDomesticCoupons_;
    };

    struct MultiCcyPathChunk_ {
        size_t pathOffset_ = 0;
        size_t pathCount_ = 0;
        size_t numDates_ = 0;
        // Per currency c (0 = domestic, 1..M-1 = foreign): GsrPathChunk_ holding X_c(t) and log N_c(t).
        Vector_<GsrPathChunk_> currencyChunks_;
        // Per foreign currency index m in [0..M-2]: flat [localPath * numDates + dateIdx] of S_m(t) (domestic per foreign).
        Vector_<Vector_<>> fxSpots_;

        [[nodiscard]] double FxSpot(size_t foreignIdx, size_t localPath, size_t dateIdx) const {
            return fxSpots_[foreignIdx][localPath * numDates_ + dateIdx];
        }
    };

    struct MultiCcyDiagnostics_ {
        Vector_<Date_> observationDates_;
        Vector_<String_> foreignCurrencies_;
        // Per foreign currency: E^Qd[S_m(t) / N_d(t)] vs analytic S_m(0) * P_m^eff(0, t).
        Vector_<Vector_<>> meanDiscountedFx_;
        Vector_<Vector_<>> analyticDiscountedFx_;
        // Per foreign currency: E^Qd[S_m(t) * N_m(t) / N_d(t)] vs exact martingale S_m(0).
        Vector_<Vector_<>> meanDiscountedForeignBankAccount_;
        Vector_<> fxSpots_;
    };

    class MultiCcyPathEngine_ {
        struct CurrencyMeta_ {
            String_ currency_;
            size_t numFactors_ = 0;
            size_t globalRateOffset_ = 0;
            size_t globalFxIdx_ = 0; // Only used for c >= 1.
            double fxSpot_ = 1.0;
            Vector_<Date_> fxVolKnotDates_;
            Vector_<> fxVolValues_;
        };

        struct Step_ {
            double dt_ = 0.0;
            double sqrtDt_ = 0.0;
            // Per currency c:
            Vector_<Vector_<>> loadings_;
            Vector_<Vector_<>> stateVols_;
            Vector_<Vector_<>> halfLoadVols_;
            Vector_<Vector_<>> quantoDrifts_;
            Vector_<> rateDrifts_;
            // Per foreign currency m (size M - 1):
            Vector_<> fxVols_;
            // Exact M x M lower Cholesky factor of joint cross-currency bank-account bridge residuals.
            Matrix_<> bridgeLower_;
        };

        Date_ evaluationDate_;
        Vector_<AAD::GSR_<double>> kernels_;
        Vector_<CurrencyMeta_> currencies_;
        std::map<String_, size_t> currencyIndex_;
        Vector_<Date_> simDates_;
        Vector_<> simTimes_;
        Matrix_<> jointCorr_;
        Matrix_<> endCorrLower_;
        size_t totalEndFactors_ = 0;
        Vector_<Step_> steps_;
        XvaSimulationSettings_ settings_;
        ScenarioIdentity_ identity_;

        [[nodiscard]] Vector_<> DiscountedStateMean(size_t ccyIdx, double time) const;
        struct Detail_;

    public:
        MultiCcyPathEngine_(const MultiCcyGsrFxModel_& model,
                            const Vector_<Date_>& requiredDates,
                            const XvaSimulationSettings_& settings,
                            PaymentBoundary_ boundary = PaymentBoundary_::Value_::PrePayment);

        [[nodiscard]] const Date_& EvaluationDate() const { return evaluationDate_; }
        [[nodiscard]] size_t NumCurrencies() const { return currencies_.size(); }
        [[nodiscard]] const String_& DomesticCurrency() const { return currencies_[0].currency_; }
        [[nodiscard]] const String_& Currency(size_t ccyIdx) const { return currencies_[ccyIdx].currency_; }
        [[nodiscard]] size_t CurrencyIndex(const String_& ccy) const;
        [[nodiscard]] double FxSpot(size_t foreignIdx) const { return currencies_[foreignIdx + 1].fxSpot_; }
        [[nodiscard]] const Vector_<Date_>& SimDates() const { return simDates_; }
        [[nodiscard]] const Vector_<>& SimTimes() const { return simTimes_; }
        [[nodiscard]] const ScenarioIdentity_& Identity() const { return identity_; }
        [[nodiscard]] size_t SimDim() const;

        [[nodiscard]] double Time(const Date_& date) const;
        [[nodiscard]] size_t DateIndex(const Date_& date) const;
        [[nodiscard]] double InitialDiscount(size_t ccyIdx, const Date_& date) const;
        [[nodiscard]] double ProjectionScale(size_t ccyIdx, const Date_& start, const Date_& end, const String_& tenor) const;
        [[nodiscard]] Vector_<> BondLoading(size_t ccyIdx, double from, double to) const;
        [[nodiscard]] Matrix_<> StateVariance(size_t ccyIdx, double from, double to) const;
        [[nodiscard]] PreparedBond_ PrepareBond(size_t ccyIdx, const Date_& obsDate, const Date_& maturity) const;

        // Exact closed-form cross-currency reset convexity:
        //   -int_{tObs}^{tReset} qDom^T (C_dd(u) B_d(u, tReset) - C_df(u) B_f(u, tReset) + c_{d, S_f}(u)) du.
        [[nodiscard]] double ResetQuantoConvexity(size_t foreignIdx, double tObs, double tReset, const Vector_<>& domLoading) const;

        void GenerateChunk(size_t localPathOffset, size_t chunkPaths, MultiCcyPathChunk_* chunk) const;
    };

    [[nodiscard]] Vector_<Date_> CollectRequiredMultiCcyDates(const Vector_<MultiCcyXvaTrade_>& trades,
                                                              const Vector_<Date_>& observationDates,
                                                              const Date_& valuationDate);

    // Evaluates multi-currency portfolio exposure and CVA/DVA in domestic reporting currency under Q^d.
    [[nodiscard]] PortfolioXvaResult_ EvaluateMultiCcyPortfolioXva(const MultiCcyGsrFxModel_& model,
                                                                   const Vector_<MultiCcyXvaTrade_>& trades,
                                                                   const XvaEvaluationConfig_& config,
                                                                   MultiCcyDiagnostics_* diagnostics = nullptr);
} // namespace Dal::Xva
