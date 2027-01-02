//
// Created by wegam on 2022/5/11.
//

#include <gtest/gtest.h>
#include <dal/math/aad/aad.hpp>
#include <dal/math/buffercapacity.hpp>
#include <dal/math/interp/interp2d.hpp>
#include <dal/platform/platform.hpp>

using Dal::Interp2Linear_;
using Dal::Matrix_;
using Dal::Vector_;
using Dal::Interp2_;
using Dal::Handle_;
using Dal::Interp::NewLinear2;

TEST(InterpTest, TestBilinearReadsOnlyTheBracketingRowsWithoutScratch) {
    const Vector_<> x{0., 1., 1., 3.};
    const Vector_<> y{0., 1., 1., 5.};
    Matrix_<> f(4, 4);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            f(i, j) = 10. * i + j;
    const auto interp = NewLinear2("repeated", x, y, f);
    Dal::BufferCapacityBudget_ budget(0);
    const Dal::BufferCapacityScope_ scope(&budget);
    ASSERT_DOUBLE_EQ((*interp)(2., 3.), 27.5);
    ASSERT_DOUBLE_EQ((*interp)(1., 1.), 21.);
    ASSERT_DOUBLE_EQ((*interp)(-2., 3.), 2.5);
    ASSERT_DOUBLE_EQ((*interp)(4., -1.), 30.);
    ASSERT_DOUBLE_EQ((*interp)(0.5, 6.), 8.);
    ASSERT_EQ(budget.PeakCapacityBytes(), 0);
}

TEST(InterpTest, TestBilinearActiveOrdinateWeights) {
    using namespace Dal::AAD;
    auto* tape = Tape();
    Clear(*tape);
    Matrix_<Number_> f(2, 2);
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j)
            RegisterIndependent(f(i, j), 2. * i + j);
    NewRecording(*tape);
    Number_ result = Dal::Interp2DLinearImplX({0., 2.}, {0., 1.}, f, 0.5, 0.75);
    Adjoint(result) = 1.;
    PropagateToStart(*tape);
    ASSERT_DOUBLE_EQ(Value(result), 1.25);
    ASSERT_DOUBLE_EQ(AdjointValue(f(0, 0)), 0.1875);
    ASSERT_DOUBLE_EQ(AdjointValue(f(0, 1)), 0.5625);
    ASSERT_DOUBLE_EQ(AdjointValue(f(1, 0)), 0.0625);
    ASSERT_DOUBLE_EQ(AdjointValue(f(1, 1)), 0.1875);
    Clear(*tape);
}

TEST(InterpTest, TestInterp2LinearRejectsEmptyAxes) {
    ASSERT_THROW(NewLinear2("empty", {}, {}, Matrix_<>()), Dal::Exception_);
    ASSERT_THROW(NewLinear2("empty x", {}, {1.0}, Matrix_<>(0, 1)), Dal::Exception_);
    ASSERT_THROW(NewLinear2("empty y", {1.0}, {}, Matrix_<>(1, 0)), Dal::Exception_);
    const auto singleton = NewLinear2("singleton", {1.0}, {2.0}, Matrix_<>(1, 1, 7.0));
    ASSERT_DOUBLE_EQ((*singleton)(0.0, 3.0), 7.0);
}

TEST(InterpTest, TestInterp2Linear) {
    Vector_<> x = {1., 2.};
    Vector_<> y = {1., 2.};
    Matrix_<> f(2, 2);
    f(0, 0) = 1.0; f(0, 1) = 2.0;
    f(1, 0) = 3.0; f(1, 1) = 4.0;
    Interp2Linear_ interp("interp", x, y, f);
    ASSERT_DOUBLE_EQ(f(0, 1), interp(x[0], y[1]));
}

TEST(InterpTest, TestInterp2LinearRejectsUnorderedAxes) {
    const Vector_<> ordered{1., 2.}, reversed{2., 1.};
    const Matrix_<> f(2, 2);
    ASSERT_THROW(Interp2Linear_("interp", reversed, ordered, f), Dal::Exception_);
    ASSERT_THROW(Interp2Linear_("interp", ordered, reversed, f), Dal::Exception_);
}

TEST(InterpTest, TestNewLinear2RejectsMismatchedGridDimensions) {
    const Vector_<> x{1., 2.}, y{1., 2., 3.};
    ASSERT_THROW(NewLinear2("rows", x, y, Matrix_<>(1, 3)), Dal::Exception_);
    ASSERT_THROW(NewLinear2("columns", x, y, Matrix_<>(2, 2)), Dal::Exception_);
}

TEST(InterpTest, TestNewLinear2) {
    Vector_<> x = {1., 2.};
    Vector_<> y = {1., 2.};
    Matrix_<> f(2, 2);
    f(0, 1) = 4.;
    f(1, 0) = 8.;
    Handle_<Interp2_> interp(NewLinear2("interp", x, y, f));

    ASSERT_EQ(interp->name_, "interp");
    ASSERT_DOUBLE_EQ(f(0, 1), (*interp)(x[0], y[1]));
    ASSERT_DOUBLE_EQ(f(1, 0), (*interp)(x[1], y[0]));
}
