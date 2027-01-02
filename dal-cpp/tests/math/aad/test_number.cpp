//
// Created by wegam on 2021/1/18.
//

#include <gtest/gtest.h>

#include <iterator>

#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/aad/statistics.hpp>
#include <dal/math/aad/tapecapacity.hpp>
#include <dal/platform/platform.hpp>

using namespace Dal::AAD;

namespace {
    template <class F_> void CheckRejectedAssignment(const F_& assign) {
        Clear(*Tape());
        TapeCapacityBudget_ budget(MeasureTape(*Tape()).capacityBytes_);
        TapeCapacityScope_ capacity(&budget);
        Number_ input(1.0);
        NewRecording(*Tape());
        Number_ value = input;
        for (size_t i = 1; i < BLOCK_SIZE; ++i)
            value = value + 1.0;
        ASSERT_DOUBLE_EQ(Value(value), static_cast<double>(BLOCK_SIZE));
#if !defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        const auto* binding = &Adjoint(value);
#endif
        ASSERT_THROW(assign(&value), Dal::Exception_);
        ASSERT_DOUBLE_EQ(Value(value), static_cast<double>(BLOCK_SIZE));
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        ASSERT_THROW(Adjoint(value), Dal::Exception_);
#else
        ASSERT_EQ(&Adjoint(value), binding);
#endif
        Rewind(*Tape());
    }
} // namespace

TEST(AADTest, TestNumberExpressionAssignmentPreservesValueOnCapacityFailure) {
    CheckRejectedAssignment([](Number_* value) { *value = *value * 2.0 + 1.0; });
}

TEST(AADTest, TestNumberDoubleAssignmentPreservesValueOnCapacityFailure) {
    CheckRejectedAssignment([](Number_* value) { *value = 2.0; });
}

TEST(AADTest, TestNumberRegistrationPreservesValueOnCapacityFailure) {
    CheckRejectedAssignment([](Number_* value) { RegisterIndependent(*value, 3.0); });
}

TEST(AADTest, TestNumberAdd) {

    {
        Clear(*Tape());

        Number_ s1(1.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = s1 + s2;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_NEAR(Value(value), 3.0, 1e-10);
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 1.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = s1 + 2.0;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_NEAR(Value(value), 3.0, 1e-10);
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 2.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = 1.0 + s2;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_NEAR(Value(value), 3.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 1.0, 1e-10);
    }
}

TEST(AADTest, TestNumberSub) {

    {
        Clear(*Tape());

        Number_ s1(1.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = s1 - s2;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_NEAR(Value(value), -1.0, 1e-10);
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), -1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1(1.0);
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = s1 - 2.0;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2(2.0);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = 1.0 - s2;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), -1.0, 1e-10);
    }
}

TEST(AADTest, TestNumberMultiply) {

    {
        Clear(*Tape());

        Number_ s1(3.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = s1 * s2;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Value(value), 6.0, 1e-10);
        ASSERT_NEAR(Adjoint(s1), 2.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 3.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 3.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = s1 * 2.0;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 2.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 2.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = 3.0 * s2;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), 3.0, 1e-10);
    }
}

TEST(AADTest, TestNumberDivide) {
    {
        Clear(*Tape());

        Number_ s1(3.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = s1 / s2;
        ASSERT_NEAR(Value(value), 1.5, 1e-10);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1. / Value(s2), 1e-10);
        ASSERT_NEAR(Adjoint(s2), -Value(s1) / Value(s2) / Value(s2), 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 3.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = s1 / 2.0;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1. / 2.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 2.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = 3.0 / s2;
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), -3.0 / Value(s2) / Value(s2), 1e-10);
    }
}

TEST(AADTest, TestNumberPow) {

    {
        Clear(*Tape());

        Number_ s1(3.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = pow(s1, s2);
        ASSERT_NEAR(Value(value), std::pow(Value(s1), Value(s2)), 1e-10);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_NEAR(Adjoint(s1), Value(s2) * std::pow(Value(s1), Value(s2) - 1), 1e-10);
        ASSERT_NEAR(Adjoint(s2), Value(value) * std::log(Value(s1)), 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 3.0;
        Number_ s2(2.0);
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = pow(s1, 2.0);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), Value(s2) * std::pow(Value(s1), 1.0), 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 2.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = pow(3.0, s2);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), Value(value) * std::log(3.0), 1e-10);
    }
}

TEST(AADTest, TestNumberPowSmoothIntegerPowersAtZero) {
    for (const double exponent : {0.0, 1.0, 2.0, 3.0}) {
        Clear(*Tape());
        Number_ base(0.0);
        PutOnTape(base);
        NewRecording(*Tape());

        Number_ value = pow(base, exponent);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_DOUBLE_EQ(Value(value), exponent == 0.0 ? 1.0 : 0.0);
        ASSERT_DOUBLE_EQ(Adjoint(base), exponent == 1.0 ? 1.0 : 0.0);
    }
}

TEST(AADTest, TestNumberPowZeroBaseWithPositiveActiveExponent) {
    for (const double power : {1.0, 2.0, 3.0}) {
        Clear(*Tape());
        Number_ base(0.0), exponent(power);
        PutOnTape(base);
        PutOnTape(exponent);
        NewRecording(*Tape());

        Number_ value = pow(base, exponent) + pow(0.0, exponent);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_DOUBLE_EQ(Value(value), 0.0);
        ASSERT_DOUBLE_EQ(Adjoint(base), power == 1.0 ? 1.0 : 0.0);
        ASSERT_DOUBLE_EQ(Adjoint(exponent), 0.0);
    }
}

TEST(AADTest, TestNumberPowPreservesRealDomainBoundaries) {
    {
        Clear(*Tape());
        Number_ base(-2.0);
        PutOnTape(base);
        NewRecording(*Tape());

        Number_ value = pow(base, 3.0);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_DOUBLE_EQ(Value(value), -8.0);
        ASSERT_DOUBLE_EQ(Adjoint(base), 12.0);
    }
    {
        Clear(*Tape());
        Number_ base(0.0), exponent(0.0);
        PutOnTape(base);
        PutOnTape(exponent);
        NewRecording(*Tape());

        Number_ value = pow(base, 0.5) + pow(0.0, exponent);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());

        ASSERT_FALSE(std::isfinite(Adjoint(base)));
        ASSERT_FALSE(std::isfinite(Adjoint(exponent)));
    }
}

TEST(AADTest, TestNumberMinMaxTiesHaveZeroAdjoints) {
    Clear(*Tape());
    RecordingScope_ recording;
    Number_ left, right;
    recording.RegisterInput(left, 2.0);
    recording.RegisterInput(right, 2.0);
    recording.StartRecording();
    Number_ outputs[] = {min(left, right), min(left, 2.0), min(2.0, right), max(left, right), max(left, 2.0), max(2.0, right)};
    recording.FinishRecording();

    for (size_t i = 0; i < std::size(outputs); ++i) {
        SCOPED_TRACE(i);
        auto& output = outputs[i];
        recording.ClearAdjoints();
        Adjoint(output) = 1.0;
        recording.Reverse();
        ASSERT_DOUBLE_EQ(Value(output), 2.0);
        ASSERT_DOUBLE_EQ(Adjoint(left), 0.0);
        ASSERT_DOUBLE_EQ(Adjoint(right), 0.0);
    }
    recording.Close();
    Clear(*Tape());
}

TEST(AADTest, TestNumberMax) {

    {
        Clear(*Tape());

        Number_ s1(3.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = max(s1, s2);
        ASSERT_NEAR(Value(value), 3.0, 1e-10);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 0.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 3.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = max(s1, 2.0);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 2.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = max(3.0, s2);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), 0.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 2.0;
        Number_ s2 = 3.0;
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = max(s1, s2);
        ASSERT_NEAR(Value(value), 3.0, 1e-10);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 0.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 2.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = max(s1, 3.0);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 0.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 3.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = max(2.0, s2);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), 1.0, 1e-10);
    }
}

TEST(AADTest, TestNumberMin) {
    {
        Clear(*Tape());

        Number_ s1(3.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = min(s1, s2);
        ASSERT_NEAR(Value(value), 2.0, 1e-10);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 0.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 3.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = min(s1, 2.0);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 0.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 2.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = min(3.0, s2);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 2.0;
        Number_ s2 = 3.0;
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = min(s1, s2);
        ASSERT_NEAR(Value(value), 2.0, 1e-10);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 0.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 2.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ value = min(s1, 3.0);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s2 = 3.0;
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ value = min(2.0, s2);
        Adjoint(value) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s2), 0.0, 1e-10);
    }
}


TEST(AADTest, TestNumberEqualAdd) {

    {
        Clear(*Tape());

        Number_ s1(1.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 += s2;
        ASSERT_NEAR(Value(s3), 3.0, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = Number_(1.0);
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 += 2.0;
        ASSERT_NEAR(Value(s3), 3.0, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
    }
}


TEST(AADTest, TestNumberEqualSub) {
    {
        Clear(*Tape());

        Number_ s1(1.0);
        Number_ s2(2.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 -= s2;
        ASSERT_NEAR(Value(s3), -1.0, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), -1.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = Number_(1.0);
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 -= 2.0;
        ASSERT_NEAR(Value(s3), -1.0, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
    }
}


TEST(AADTest, TestNumberEqualMultiply) {

    {
        Clear(*Tape());

        Number_ s1(2.0);
        Number_ s2(3.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 *= s2;
        ASSERT_NEAR(Value(s3), 6.0, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 3.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), 2.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 2.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 *= 3.0;
        ASSERT_NEAR(Value(s3), 6.0, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 3.0, 1e-10);
    }
}


TEST(AADTest, TestNumberEqualDivide) {

    {
        Clear(*Tape());

        Number_ s1(2.0);
        Number_ s2(3.0);
        PutOnTape(s1);
        PutOnTape(s2);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 /= s2;
        ASSERT_NEAR(Value(s3), 0.66666666666666, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1 / 3.0, 1e-10);
        ASSERT_NEAR(Adjoint(s2), -2.0 / 9.0, 1e-10);
    }

    {
        Clear(*Tape());

        Number_ s1 = 2.0;
        PutOnTape(s1);
        NewRecording(*Tape());

        Number_ s3 = s1;
        s3 /= 3.0;
        ASSERT_NEAR(Value(s3), 0.66666666666666, 1e-10);
        Adjoint( s3) = 1.0;
        PropagateToStart(*Tape());
        ASSERT_NEAR(Adjoint(s1), 1 / 3.0, 1e-10);
    }
}


TEST(AADTest, TestNumberNegative) {
    Clear(*Tape());

    Number_ s1(2.0);
    PutOnTape(s1);
    NewRecording(*Tape());

    Number_ value = -s1;
    ASSERT_NEAR(Value(value), -2.0, 1e-10);
    Adjoint( value) = 1.0;
    PropagateToStart(*Tape());
    ASSERT_NEAR(Adjoint(s1), -1.0, 1e-10);
}


TEST(AADTest, TestNumberPositive) {
    Clear(*Tape());

    Number_ s1(2.0);
    PutOnTape(s1);
    NewRecording(*Tape());

    Number_ value = +s1;
    ASSERT_NEAR(Value(value), 2.0, 1e-10);
    Adjoint( value) = 1.0;
    PropagateToStart(*Tape());
    ASSERT_NEAR(Adjoint(s1), 1.0, 1e-10);
}


TEST(AADTest, TestNumberExp) {
    Clear(*Tape());

    Number_ s1(2.0);
    PutOnTape(s1);
    NewRecording(*Tape());

    Number_ value = exp(s1);
    ASSERT_NEAR(Value(value), std::exp(2.0), 1e-10);
    Adjoint( value) = 1.0;
    PropagateToStart(*Tape());
    ASSERT_NEAR(Adjoint(s1), std::exp(2.0), 1e-10);
}


TEST(AADTest, TestNumberLog) {
    Clear(*Tape());

    Number_ s1(2.0);
    PutOnTape(s1);
    NewRecording(*Tape());

    Number_ value = log(s1);
    ASSERT_NEAR(Value(value), std::log(2.0), 1e-10);
    Adjoint( value) = 1.0;
    PropagateToStart(*Tape());
    ASSERT_NEAR(Adjoint(s1), 0.5, 1e-10);
}


TEST(AADTest, TestNumberSqrt) {
    Clear(*Tape());

    Number_ s1(2.0);
    PutOnTape(s1);
    NewRecording(*Tape());

    Number_ value = sqrt(s1);
    ASSERT_NEAR(Value(value), std::sqrt(2.0), 1e-10);
    Adjoint( value) = 1.0;
    PropagateToStart(*Tape());
    ASSERT_NEAR(Adjoint(s1), 0.5 / std::sqrt(2.0), 1e-10);
}


TEST(AADTest, TestNumberAbs) {
    Clear(*Tape());

    Number_ s1(-2.0);
    PutOnTape(s1);
    NewRecording(*Tape());

    Number_ value = abs(s1);
    ASSERT_NEAR(Value(value), 2.0, 1e-10);
    Adjoint( value) = 1.0;
    PropagateToStart(*Tape());
    ASSERT_NEAR(Adjoint(s1), -1.0, 1e-10);
}

TEST(AADTest, TestDefaultNumberAdjointRequiresTapeNode) {
    Number_ uninit;
    ASSERT_THROW(Adjoint(uninit), Dal::Exception_);
}
