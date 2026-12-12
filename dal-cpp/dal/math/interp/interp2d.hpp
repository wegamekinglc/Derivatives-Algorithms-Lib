//
// Created by wegam on 2022/5/2.
//

#pragma once

#include <dal/storage/archive.hpp>
#include <dal/math/interp/interp.hpp>

/*IF--------------------------------------------------------------------------
storable Interp2Linear
        Linear interpolator on known values in two dimensions
version 1
&members
name is ?string
x is number[]
y is number[]
f is number[][]
-IF-------------------------------------------------------------------------*/

namespace Dal {
    class BASE_EXPORT Interp2_: public Storable_ {
    public:
        explicit Interp2_(const String_& name);
        virtual double operator()(double x, double y) const = 0;
        [[nodiscard]] virtual bool IsInBounds(double x, double y) const { return true; }
    };

    template <class T_ = double>
    inline T_ Interp2DLinearImplX(const Vector_<>& x, const Vector_<>& y, const Matrix_<T_>& f, double x0, double y0) {
        ASSERT(!x.empty() && !y.empty() && x.size() == f.Rows() && y.size() == f.Cols(), "Bilinear grid shape mismatch");
        // At repeated knots use the last matching row and the first matching column.
        const auto upper = LowerBound(y, y0);
        const int col = upper == y.end() ? f.Cols() - 1 : static_cast<int>(upper - y.begin());
        const bool single = upper == y.end() || col == 0 || IsZero(y0 - *upper);
        const double fraction = single ? 0.0 : (y0 - y[col - 1]) / (y[col] - y[col - 1]);
        const auto atRow = [&](int row) -> T_ {
            if (single)
                return f(row, col);
            const auto& left = f(row, col - 1);
            return left + fraction * (f(row, col) - left);
        };

        const int row = static_cast<int>(UpperBound(x, x0) - x.begin());
        if (row == 0)
            return atRow(0);
        if (row == f.Rows())
            return atRow(row - 1);
        const auto lower = atRow(row - 1);
        const auto higher = atRow(row);
        const double t = (x0 - x[row - 1]) / (x[row] - x[row - 1]);
        return lower + (higher - lower) * t;
    }

    class BASE_EXPORT Interp2Linear_ : public Interp2_ {
        Vector_<> x_;
        Vector_<> y_;
        Matrix_<> f_;

    public:
        Interp2Linear_(const String_& name, const Vector_<>& x, const Vector_<>& y, const Matrix_<>& f);
        void Write(Archive::Store_& dst) const override;
        double operator()(double x, double y) const override;
        [[nodiscard]] const Vector_<>& x() const { return x_; }
        [[nodiscard]] const Vector_<>& y() const { return y_; }
    };

    namespace Interp {
        BASE_EXPORT void ValidateLinear2Axes(const Vector_<>& x, const Vector_<>& y);
        std::unique_ptr<Interp2_> NewLinear2(const String_& name, const Vector_<>& x, const Vector_<>& y, const Matrix_<>& f);
    } // namespace Interp
} // namespace Dal
