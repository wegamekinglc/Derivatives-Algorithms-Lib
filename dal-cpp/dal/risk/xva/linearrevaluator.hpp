#pragma once

#include <limits>
#include <map>
#include <optional>

#include <dal/curve/compoundedois.hpp>
#include <dal/math/vectors.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/provenance.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>

namespace Dal::Xva {
    struct FixedCouponSpec_ {
        Date_ paymentDate_;
        double amount_ = 0.0;
    };

    struct FloatCouponSpec_ {
        Date_ fixingDate_;
        Date_ accrualStart_;
        Date_ accrualEnd_;
        Date_ paymentDate_;
        double notional_ = 0.0;
        double rateAccrual_ = 0.0;
        double payAccrual_ = 0.0;
        double spread_ = 0.0;
        String_ projectionTenor_;
        std::optional<double> historicalFixing_;
    };

    struct FraSpec_ {
        Date_ fixingDate_;
        Date_ accrualStart_;
        Date_ accrualEnd_;
        Date_ paymentDate_;
        double notional_ = 0.0;
        double fixedRate_ = 0.0;
        double accrual_ = 0.0;
        String_ projectionTenor_;
        bool inAdvanceDiscounted_ = true;
        std::optional<double> historicalFixing_;
    };

    struct OisObservationInput_ {
        Date_ rateStart_;
        Date_ rateEnd_;
        double rateAccrual_ = 0.0;
        double compoundingAccrual_ = 0.0;
        std::optional<double> historicalFixing_;
    };

    struct OisCouponSpec_ {
        Date_ accrualStart_;
        Date_ accrualEnd_;
        Date_ paymentDate_;
        double notional_ = 0.0;
        double spread_ = 0.0;
        Vector_<OisObservationInput_> observations_;
        bool useBankAccountTelescoping_ = false;
    };

    struct XvaTrade_ {
        String_ tradeId_;
        String_ nettingSetId_;
        Vector_<FixedCouponSpec_> fixedCoupons_;
        Vector_<FloatCouponSpec_> floatCoupons_;
        Vector_<FraSpec_> fras_;
        Vector_<OisCouponSpec_> oisCoupons_;
    };

    [[nodiscard]] XvaTrade_ MakeCompoundedOisTrade(const String_& tradeId,
                                                   const String_& nettingSetId,
                                                   const Handle_<PreparedCompoundedOis_>& prepared,
                                                   const std::map<Date_, double>& historicalFixings = {},
                                                   bool useBankAccountTelescoping = false);

    [[nodiscard]] Vector_<Date_> CollectRequiredSimulationDates(const Vector_<XvaTrade_>& trades,
                                                              const Vector_<Date_>& observationDates,
                                                              const Date_& valuationDate);

    class LinearRevaluator_ {
        static constexpr size_t UNIT_BOND_IDX = std::numeric_limits<size_t>::max();

        struct IndexedFixBond_ {
            size_t simDateIdx_ = 0;
            PreparedBond_ bond_;
        };

        struct PreparedFixedAtObs_ {
            size_t tradeIndex_ = 0;
            double amount_ = 0.0;
            size_t payBondIdx_ = UNIT_BOND_IDX;
            bool paysOnObsDate_ = false;
        };

        struct PreparedFloatFixedAtObs_ {
            size_t tradeIndex_ = 0;
            bool hasKnownRate_ = false;
            double knownRate_ = 0.0;
            double notional_ = 0.0;
            double rateAccrual_ = 0.0;
            double payAccrual_ = 0.0;
            double spread_ = 0.0;
            double scale_ = 1.0;
            size_t fixStartBondIdx_ = UNIT_BOND_IDX;
            size_t fixEndBondIdx_ = UNIT_BOND_IDX;
            size_t payBondIdx_ = UNIT_BOND_IDX;
            bool paysOnObsDate_ = false;
        };

        struct PreparedFloatUnfixedAtObs_ {
            size_t tradeIndex_ = 0;
            double notional_ = 0.0;
            double rateAccrual_ = 0.0;
            double payAccrual_ = 0.0;
            double spread_ = 0.0;
            double scaledConvexity_ = 1.0;
            size_t fwdRatioBondIdx_ = UNIT_BOND_IDX;
            size_t payBondIdx_ = UNIT_BOND_IDX;
            bool paysOnObsDate_ = false;
        };

        struct PreparedFraFixedAtObs_ {
            size_t tradeIndex_ = 0;
            bool hasKnownRate_ = false;
            double knownRate_ = 0.0;
            bool inAdvanceDiscounted_ = true;
            double notional_ = 0.0;
            double fixedRate_ = 0.0;
            double accrual_ = 0.0;
            double scale_ = 1.0;
            size_t fixStartBondIdx_ = UNIT_BOND_IDX;
            size_t fixEndBondIdx_ = UNIT_BOND_IDX;
            size_t payBondIdx_ = UNIT_BOND_IDX;
            bool paysOnObsDate_ = false;
        };

        struct PreparedFraUnfixedAtObs_ {
            size_t tradeIndex_ = 0;
            double notional_ = 0.0;
            double fixedRate_ = 0.0;
            double accrual_ = 0.0;
            double scaledConvexity_ = 1.0;
            size_t fwdRatioBondIdx_ = UNIT_BOND_IDX;
            size_t payBondIdx_ = UNIT_BOND_IDX;
            bool paysOnObsDate_ = false;
        };

        struct PreparedOisSimFixing_ {
            double rateAccrual_ = 0.0;
            double compoundingAccrual_ = 0.0;
            size_t overnightBondIdx_ = UNIT_BOND_IDX;
        };

        struct PreparedOisAtObs_ {
            size_t tradeIndex_ = 0;
            double notional_ = 0.0;
            double spreadTerm_ = 0.0;
            double historicalFactor_ = 1.0;
            bool useBankAccount_ = false;
            size_t bankStartSimIdx_ = 0;
            size_t bankEndSimIdx_ = 0;
            Vector_<PreparedOisSimFixing_> realizedSimFixings_;
            size_t tailBondIdx_ = UNIT_BOND_IDX;
            size_t payBondIdx_ = UNIT_BOND_IDX;
            bool paysOnObsDate_ = false;
        };

        struct ObsPlan_ {
            size_t obsSimDateIdx_ = 0;
            bool hasOnObsPayments_ = false;
            Vector_<PreparedBond_> obsUniqueBonds_;
            Vector_<IndexedFixBond_> fixUniqueBonds_;
            Vector_<PreparedFixedAtObs_> fixed_;
            Vector_<PreparedFloatFixedAtObs_> floatFixed_;
            Vector_<PreparedFloatUnfixedAtObs_> floatUnfixed_;
            Vector_<PreparedFraFixedAtObs_> fraFixed_;
            Vector_<PreparedFraUnfixedAtObs_> fraUnfixed_;
            Vector_<PreparedOisAtObs_> ois_;
        };

        size_t numTrades_ = 0;
        size_t numObsDates_ = 0;
        size_t maxObsBonds_ = 0;
        size_t maxFixBonds_ = 0;
        PaymentBoundary_ boundary_ = PaymentBoundary_::Value_::PrePayment;
        Vector_<ObsPlan_> obsPlans_;

        [[nodiscard]] bool IsCashflowAlive(const Date_& paymentDate, const Date_& obsDate) const noexcept;

        struct Detail_;

    public:
        LinearRevaluator_(const GsrPathEngine_& engine,
                          const Vector_<XvaTrade_>& trades,
                          const Vector_<Date_>& observationDates,
                          PaymentBoundary_ boundary = PaymentBoundary_::Value_::PrePayment);

        [[nodiscard]] size_t NumTrades() const { return numTrades_; }
        [[nodiscard]] size_t NumObservationDates() const { return numObsDates_; }
        [[nodiscard]] PaymentBoundary_ Boundary() const { return boundary_; }
        [[nodiscard]] size_t ObservationSimDateIndex(size_t obsIdx) const { return obsPlans_[obsIdx].obsSimDateIdx_; }

        // Writes signed undiscounted MTM into flat layout [(localPath * numObsDates + obsIdx) * numTrades + tradeIdx].
        void EvaluateChunk(const GsrPathChunk_& chunk, Vector_<>* mtmBuffer) const;

        // Evaluates both PrePayment (mtmBuffer) and PostPayment (postPaymentMtmBuffer) in a single shared-bond pass.
        // Requires boundary_ == PaymentBoundary_::PrePayment.
        void EvaluateChunkDualBoundary(const GsrPathChunk_& chunk, Vector_<>* mtmBuffer, Vector_<>* postPaymentMtmBuffer) const;
    };
} // namespace Dal::Xva
