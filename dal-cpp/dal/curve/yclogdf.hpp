#pragma once

#include <memory>

#include <dal/curve/discount.hpp>
#include <dal/curve/fittable.hpp>
#include <dal/curve/logdfinterp.hpp>
#include <dal/curve/logdfscheme.hpp>
#include <dal/curve/yccomponent.hpp>
#include <dal/time/daybasis.hpp>

namespace Dal {
    namespace Tape {
        template <class T_, class B_ = DiscountCurve_<double>>
        class DiscountLogDF_ : public CurveWithBase_<DiscountCurve_<T_>, B_>, public FittableCurve_ {
            Vector_<Date_> nodeDates_;
            DayBasis_ dayCount_;
            Vector_<> yf_;
            Vector_<T_> logDF_;
            LogDfScheme_ scheme_;
            using Interpolation_ = std::conditional_t<std::is_same_v<T_, double>, Detail::PreparedLogDfInterpolation_, LogDfInterpolation_>;
            std::unique_ptr<Interpolation_> interpolation_;

            [[nodiscard]] T_ LogDfAt(double yf) const;

        public:
            DiscountLogDF_(const String_& name,
                           const String_& ccy,
                           const Vector_<Date_>& nodeDates,
                           const Vector_<T_>& logDF,
                           const DayBasis_& dayCount,
                           LogDfScheme_ scheme,
                           const Handle_<B_>& base = Handle_<B_>());

            T_ operator()(const Date_& from, const Date_& to) const override;
            [[nodiscard]] int NX() const override;
            void ApplyDX(Vector_<>::const_iterator dx, double leverage) override;
            void Write(Archive::Store_& dst) const override;
            [[nodiscard]] std::unique_ptr<YCComponent_> Clone(const String_& newName,
                                                              const YCComponent_::substitutions_t& baseChanges) const override;

            [[nodiscard]] const Vector_<Date_>& NodeDates() const { return nodeDates_; }
            [[nodiscard]] Vector_<> NodeLogDF() const;
            [[nodiscard]] const DayBasis_& DayCount() const { return dayCount_; }
            [[nodiscard]] LogDfScheme_ Scheme() const { return scheme_; }
            [[nodiscard]] Vector_<> NodeDF() const;
        };
    } // namespace Tape

    using DiscountLogDF_ = Tape::DiscountLogDF_<double>;

    std::unique_ptr<DiscountCurve_> NewDiscountLogDF(const String_& name,
                                     const String_& ccy,
                                     const Vector_<Date_>& nodeDates,
                                     const Vector_<>& logDF,
                                     const DayBasis_& dayCount,
                                     LogDfScheme_ scheme,
                                     const Handle_<DiscountCurve_>& base = Handle_<DiscountCurve_>());
} // namespace Dal
