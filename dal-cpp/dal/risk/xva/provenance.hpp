#pragma once

#include <dal/math/vectors.hpp>
#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/platform.hpp>
#include <dal/string/strings.hpp>
#include <dal/time/date.hpp>
#include <dal/utilities/exceptions.hpp>

/*IF--------------------------------------------------------------------------
enumeration PaymentBoundary
    Valuation boundary on a cashflow payment date
switchable
alternative PrePayment
alternative PostPayment
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
enumeration XvaSignConvention
    Sign convention for xVA valuation adjustments
switchable
alternative ValueImpact
alternative ChargePositive
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
enumeration CubeRetentionPolicy
    Memory retention level for simulated future mark-to-market arrays
switchable
alternative None
alternative NettingSetOnly
alternative FullTradeCube
-IF-------------------------------------------------------------------------*/

namespace Dal {
#include <dal/auto/MG_CubeRetentionPolicy_enum.hpp>
#include <dal/auto/MG_PaymentBoundary_enum.hpp>
#include <dal/auto/MG_XvaSignConvention_enum.hpp>

    namespace Xva {
        struct ScenarioIdentity_ {
            String_ modelDigest_;
            String_ numeraireCcy_;
            Vector_<Date_> simGrid_;
            String_ rngSignature_;
            size_t pathOffset_ = 0;
            size_t pathCount_ = 0;
            PaymentBoundary_ boundary_ = PaymentBoundary_::Value_::PrePayment;

            [[nodiscard]] bool IsValid() const noexcept;
            [[nodiscard]] bool MatchesForNetting(const ScenarioIdentity_& rhs) const noexcept;
            [[nodiscard]] String_ CanonicalSummary() const;
        };

        struct ExposureClockGrid_ {
            Date_ valuationDate_;
            Vector_<Date_> observationDates_;
            Vector_<Date_> marginCallDates_;
            Vector_<Date_> defaultGrid_;
            Vector_<size_t> closeoutDateIndex_;

            void Validate() const;
            [[nodiscard]] static ExposureClockGrid_ Uniform(const Date_& valuationDate, const Vector_<Date_>& observationDates);
            [[nodiscard]] static ExposureClockGrid_ WithMpor(const Date_& valuationDate,
                                                             const Vector_<Date_>& defaultGrid,
                                                             int mporDays,
                                                             const Vector_<Date_>& extraMarginCallDates = {});
        };

        [[nodiscard]] String_ ComputeModelDigest(const GSRModelData_& model);
        [[nodiscard]] String_ ComputeModelDigest(const MultiFactorGSRModelData_& model);
    } // namespace Xva
} // namespace Dal
