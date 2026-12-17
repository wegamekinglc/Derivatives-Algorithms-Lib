#pragma once

#include <cmath>

#include <dal/curve/curveinstrumentcalibration.hpp>
#include <dal/indice/index/termrate.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    struct TermCollateral_ {
        Ccy_ currency_;
        CollateralType_ type_;
        String_ agreement_;

        [[nodiscard]] String_ DiscountRoute() const;
        [[nodiscard]] String_ ProjectionRoute(const TermIndex_& index) const;
    };

    struct TermCoupon_ {
        TermCollateral_ collateral_;
        TermIndex_ receive_;
        std::optional<TermIndex_> pay_;
        Date_ fixing_, start_, end_, payment_;
        DayBasis_ basis_;
        double notional_ = 0., strike_ = 0.;
    };

    class TermCurveBook_ {
        struct Curve_ {
            Handle_<DiscountCurve_> handle_;
            std::pair<Date_, Date_> domain_;
            Curve_() = default;
            Curve_(const Handle_<DiscountCurve_>& curve, const Ccy_& ccy);
            [[nodiscard]] double Factor(const Date_& from, const Date_& to) const;
        };
        struct Projection_ {
            TermIndex_ index_;
            Curve_ curve_, base_;

            [[nodiscard]] double Factor(const Date_& from, const Date_& to) const {
                double df = curve_.Factor(from, to);
                if (base_.handle_)
                    df *= base_.Factor(from, to);
                REQUIRE(std::isfinite(df) && df > 0., "Invalid composite term factor");
                return df;
            }
        };
        struct Market_ {
            Curve_ discount_;
            std::map<std::string, Projection_> projections_;
        };
        std::map<std::string, Market_> markets_;

        [[nodiscard]] const Market_& Market(const String_& route) const;
        [[nodiscard]] const Projection_& Find(const TermCollateral_& csa, const TermIndex_& index) const;
        void Insert(const TermCollateral_& csa, const Projection_& projection);

    public:
        void AddDiscount(const TermCollateral_& csa, const Handle_<DiscountCurve_>& curve);
        void AddProjection(const TermCollateral_& csa, const TermIndex_& index, const Handle_<DiscountCurve_>& curve);
        void AddSpreadProjection(const TermCollateral_& csa, const TermIndex_& index, const TermIndex_& base, const Handle_<DiscountCurve_>& spread);
        [[nodiscard]] double Discount(const TermCollateral_& csa, const Date_& from, const Date_& to) const;
        [[nodiscard]] double ProjectionFactor(const TermCollateral_& csa, const TermIndex_& index, const Date_& from, const Date_& to) const;
        [[nodiscard]] double Forward(const TermCollateral_& csa, const Index::TermRate_& rate) const;
        [[nodiscard]] double Price(const TermCoupon_& coupon, const Script::ScriptValuationSettings_& valuation) const;

        // No index selects the discount curve. A derived index selects its spread curve.
        [[nodiscard]] CurveInstrumentCalibrationSpec_
        Bind(const TermCollateral_& csa, const std::optional<TermIndex_>& target, CurveInstrumentGeometry_ geometry) const;
    };

    Handle_<CalibrationInstrument_> NewTermCouponScriptInstrument(const String_& id, const TermCoupon_& coupon);

    class PreparedTermScript_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;

    public:
        PreparedTermScript_(const Handle_<CalibrationInstrument_>& instrument, const CurveInstrumentCalibrationSpec_& spec);
        template <class T_> [[nodiscard]] T_ Price(const Vector_<T_>& parameters, bool compiled) const;
    };
} // namespace Dal
