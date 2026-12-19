#pragma once

#include <dal/curve/discount.hpp>
#include <dal/time/date.hpp>

namespace Dal {
    struct ForwardLevel_ {
        String_ id_;
        Date_ effective_;
    };

    struct ForwardTurn_ {
        String_ id_;
        Date_ start_, end_;
    };

    class PreparedEventCurve_ {
        struct Range_ {
            size_t begin_, end_;
        };
        Vector_<String_> parameterIds_;
        Vector_<Date_> knotDates_;
        Vector_<size_t> levels_;
        Vector_<Range_> turns_;

    public:
        PreparedEventCurve_(const Date_& horizon, const Vector_<ForwardLevel_>& levels, const Vector_<ForwardTurn_>& turns = {});

        // Parameters follow declaration order, levels first and turns second.
        [[nodiscard]] const Vector_<String_>& ParameterIds() const { return parameterIds_; }
        [[nodiscard]] const Vector_<Date_>& KnotDates() const { return knotDates_; }
        [[nodiscard]] Vector_<> IntegralWeights(const Date_& from, const Date_& to) const;

        template <class T_> [[nodiscard]] Vector_<T_> Forwards(const Vector_<T_>& parameters) const;

        template <class T_>
        [[nodiscard]] Handle_<Tape::DiscountCurve_<T_>>
        Build(const String_& name, const String_& ccy, const Vector_<T_>& parameters, const Handle_<Tape::DiscountCurve_<T_>>& base = {}) const;
    };
} // namespace Dal
