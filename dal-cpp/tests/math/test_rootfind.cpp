//
// Created by wegam on 2021/1/2.
//

#include <gtest/gtest.h>
#include <dal/platform/platform.hpp>
#include <dal/math/rootfind.hpp>
#include <dal/utilities/exceptions.hpp>

using namespace Dal;

class F1_ {
public:
    double operator()(double x) const {
        return x * x - 1.0;
    }
};

TEST(RootFinderTest, TestBrent) {
    Brent_ finder(0.0, 1e-8, 0.01);
    Converged_ check(1e-8, 1e-8);
    F1_ func;

    double e = func(finder.NextX());
    while (!check(finder, e)) {
        e = func(finder.NextX());
    }
    ASSERT_NEAR(e, 0.0, 1e-8);
}

TEST(RootFinderTest, TestBrentWithNegtiveStepSize) {
    Brent_ finder(0.0, 1e-8, -0.01);
    Converged_ check(1e-8, 1e-8);
    F1_ func;

    double e = func(finder.NextX());
    while (!check(finder, e)) {
        e = func(finder.NextX());
    }
    ASSERT_NEAR(e, 0.0, 1e-8);
}


TEST(RootFinderTest, TestBracketedBrent) {
    F1_ func;
    BracketedBrent_ finder(std::make_pair(0.0, func(0.0)),
                           std::make_pair(2.0, func(2.0)),
                           1e-8);

    Converged_ check(1e-8, 1e-8);

    double e = func(finder.NextX());
    while (!check(finder, e)) {
        e = func(finder.NextX());
    }
    ASSERT_NEAR(e, 0.0, 1e-8);
}

TEST(RootFinderTest, TestBracketedBrentWithNonBracketedInterval) {
    F1_ func;
    ASSERT_THROW(BracketedBrent_(std::make_pair(0.0, func(0.0)), std::make_pair(0.2, func(0.2)), 1e-8),
                 Exception_);
}

TEST(RootFinderTest, TestBrentPreservesSignsOfTinyResiduals) {
    auto finder = Brent_::WithSafeResiduals(0.0, 1e-12, 1.0);
    ASSERT_DOUBLE_EQ(finder.NextX(), 0.0);
    finder.PutY(-2e-200);
    ASSERT_DOUBLE_EQ(finder.NextX(), 1.0);
    finder.PutY(-1e-200);
    ASSERT_EQ(finder.BracketWidth(), Dal::INF);

    const double upper = finder.NextX();
    ASSERT_GT(upper, 1.0);
    finder.PutY(1e-200);
    const double candidate = finder.NextX();
    finder.PutY(-0.5e-200);
    ASSERT_NEAR(finder.BracketWidth(), upper - candidate, 1e-12);
}

TEST(RootFinderTest, TestBracketedBrentBisectsAfterNonFiniteInterpolation) {
    auto finder = Brent_::WithSafeResiduals(0.0, 1e-12, 2.0);
    ASSERT_DOUBLE_EQ(finder.NextX(), 0.0);
    finder.PutY(-2e-200);
    ASSERT_DOUBLE_EQ(finder.NextX(), 2.0);
    finder.PutY(1e-200);
    const double first = finder.NextX();
    ASSERT_NEAR(first, 4.0 / 3.0, 1e-12);
    finder.PutY(0.5e-200);
    ASSERT_NEAR(finder.NextX(), first / 2.0, 1e-12);
}
