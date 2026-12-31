#include <gtest/gtest.h>

#include <utility>

#include <dal/curve/aadjacobian.hpp>
#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/tapeguard.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/reverseevent.hpp>
#include <dal/math/aad/statistics.hpp>
#include <dal/math/aad/tapecapacity.hpp>
#include <dal/math/buffercapacity.hpp>

using namespace Dal;

namespace {
    class SwapInputsEvent_ final : public AAD::ReverseEvent_ {
        Vector_<AAD::Number_>& inputs_;
        int calls_ = 0;

    public:
        explicit SwapInputsEvent_(Vector_<AAD::Number_>& inputs) : inputs_(inputs) {}
        void Reverse(bool, size_t) override {
            if (++calls_ == 2)
                std::swap(inputs_[0], inputs_[1]);
        }
    };
} // namespace

TEST(AadJacobianTest, TestHarvestsAsymmetricRowsAndCleansLeaves) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    auto independents = RegisterCurveParameters(Vector_<>{1.0, 2.0, 3.0});
    AAD::NewRecording(*tape);

    Vector_<AAD::Number_> residuals(2);
    residuals[0] = 2.0 * independents[0] + independents[2];
    residuals[1] = independents[0] * independents[1] + 3.0 * independents[2];

    const Matrix_<> first = HarvestCurveJacobian(*tape, independents, residuals);
    ASSERT_EQ(first.Rows(), 2);
    ASSERT_EQ(first.Cols(), 3);
    ASSERT_DOUBLE_EQ(first(0, 0), 2.0);
    ASSERT_DOUBLE_EQ(first(0, 1), 0.0);
    ASSERT_DOUBLE_EQ(first(0, 2), 1.0);
    ASSERT_DOUBLE_EQ(first(1, 0), 2.0);
    ASSERT_DOUBLE_EQ(first(1, 1), 1.0);
    ASSERT_DOUBLE_EQ(first(1, 2), 3.0);

    const Matrix_<> repeated = HarvestCurveJacobian(*tape, independents, residuals);
    for (int row = 0; row < first.Rows(); ++row)
        for (int column = 0; column < first.Cols(); ++column)
            ASSERT_DOUBLE_EQ(repeated(row, column), first(row, column));
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestShortenedRowsStillCleanUnharvestedLeaves) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    auto independents = RegisterCurveParameters(Vector_<>{1.0, 2.0, 3.0});
    AAD::NewRecording(*tape);

    Vector_<AAD::Number_> residuals(2);
    residuals[0] = independents[0] + independents[2];
    residuals[1] = independents[1] + 2.0 * independents[2];
    const Matrix_<> shortened = HarvestCurveJacobian(*tape, independents, residuals, Vector_<int>{1, 3});
    ASSERT_DOUBLE_EQ(shortened(0, 0), 1.0);
    ASSERT_DOUBLE_EQ(shortened(0, 1), 0.0);
    ASSERT_DOUBLE_EQ(shortened(0, 2), 0.0);
    ASSERT_DOUBLE_EQ(shortened(1, 0), 0.0);
    ASSERT_DOUBLE_EQ(shortened(1, 1), 1.0);
    ASSERT_DOUBLE_EQ(shortened(1, 2), 2.0);

    const Matrix_<> full = HarvestCurveJacobian(*tape, independents, residuals);
    ASSERT_DOUBLE_EQ(full(0, 2), 1.0);
    ASSERT_DOUBLE_EQ(full(1, 2), 2.0);
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestVectorHarvestHandlesAliasesShortRowsAndTail) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    const auto mode = AAD::SetNumResultsForAAD(true, 2);
    auto inputs = RegisterCurveParameters(Vector_<>{2., 3.});
    AAD::NewRecording(*tape);
    const AAD::Number_ product = inputs[0] * inputs[1];
    Vector_<AAD::Number_> outputs{product, inputs[1], product};
    Vector_<AAD::Number_> columns{inputs[0], inputs[1], inputs[0]};
    ASSERT_THROW(HarvestCurveJacobian(*tape, columns, outputs, {3, 1, 4}), Exception_);
    const auto shortRows = HarvestCurveJacobian(*tape, columns, outputs, {0, 2, 3});
    ASSERT_DOUBLE_EQ(shortRows(0, 0), 0.);
    ASSERT_DOUBLE_EQ(shortRows(1, 1), 1.);
    ASSERT_DOUBLE_EQ(shortRows(2, 2), 3.);
    const auto full = HarvestCurveJacobian(*tape, columns, outputs);
    for (const auto row : {0, 2}) {
        ASSERT_DOUBLE_EQ(full(row, 0), 3.);
        ASSERT_DOUBLE_EQ(full(row, 1), 2.);
        ASSERT_DOUBLE_EQ(full(row, 2), 3.);
    }
    ASSERT_DOUBLE_EQ(full(1, 0), 0.);
    ASSERT_DOUBLE_EQ(full(1, 1), 1.);
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestDenseVectorHarvestUsesOnlyLiveLanesInFinalBatch) {
    auto* tape = AAD::Tape();
    for (const size_t width : {1U, 3U, 4U, 8U, 16U}) {
        AAD::Clear(*tape);
        const auto mode = AAD::SetNumResultsForAAD(true, width);
        auto inputs = RegisterCurveParameters({2., 3.});
        AAD::NewRecording(*tape);
        Vector_<AAD::Number_> outputs;
        const size_t rows = width + (width == 4 ? 3 : 1);
        for (size_t i = 0; i < rows; ++i)
            outputs.push_back((1. + i) * inputs[0] - (2. + i) * inputs[1]);
        const auto dense = HarvestCurveJacobian(*tape, inputs, outputs);
        const auto reference = HarvestCurveJacobian(*tape, inputs, outputs, Vector_<int>(outputs.size(), 2));
        ASSERT_EQ(dense.Rows(), static_cast<int>(rows));
        ASSERT_EQ(dense.Cols(), 2);
        ASSERT_EQ(reference.Rows(), dense.Rows());
        ASSERT_EQ(reference.Cols(), dense.Cols());
        for (int row = 0; row < dense.Rows(); ++row) {
            ASSERT_DOUBLE_EQ(dense(row, 0), 1. + row);
            ASSERT_DOUBLE_EQ(dense(row, 1), -2. - row);
            ASSERT_DOUBLE_EQ(dense(row, 0), reference(row, 0));
            ASSERT_DOUBLE_EQ(dense(row, 1), reference(row, 1));
        }
    }
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestScalarHarvestReadsAliasesBeforeClearingEveryColumn) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    auto inputs = RegisterCurveParameters({2., 3.});
    AAD::NewRecording(*tape);
    const AAD::Number_ product = inputs[0] * inputs[1];
    Vector_<AAD::Number_> outputs{product, inputs[1], product};
    Vector_<AAD::Number_> columns{inputs[0], inputs[1], inputs[0]};
    const auto shortened = HarvestCurveJacobian(*tape, columns, outputs, {0, 2, 3});
    ASSERT_DOUBLE_EQ(shortened(0, 0), 0.);
    ASSERT_DOUBLE_EQ(shortened(1, 0), 0.);
    ASSERT_DOUBLE_EQ(shortened(1, 1), 1.);
    ASSERT_DOUBLE_EQ(shortened(2, 0), 3.);
    ASSERT_DOUBLE_EQ(shortened(2, 1), 2.);
    ASSERT_DOUBLE_EQ(shortened(2, 2), 3.);
    ASSERT_DOUBLE_EQ(AAD::AdjointValue(inputs[0]), 0.);
    ASSERT_DOUBLE_EQ(AAD::AdjointValue(inputs[1]), 0.);
    const auto full = HarvestCurveJacobian(*tape, columns, outputs);
    ASSERT_DOUBLE_EQ(full(0, 2), 3.);
    ASSERT_DOUBLE_EQ(full(2, 2), 3.);
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestScalarHarvestConsumesInitialSeedsAndSkipsLeafSweeps) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    auto inputs = RegisterCurveParameters({2., 3.});
    AAD::NewRecording(*tape);
    const AAD::Number_ product = inputs[0] * inputs[1];
    const AAD::Number_ later = 5. * product + inputs[1];
    Vector_<AAD::Number_> outputs{product, inputs[1], later, product};
    AAD::Adjoint(later) = 2.;

    const auto before = AAD::SweepStatistics();
    const auto result = HarvestCurveJacobian(*tape, inputs, outputs);
    const auto after = AAD::SweepStatistics();
    ASSERT_EQ(result(0, 0), 33.);
    ASSERT_EQ(result(0, 1), 24.);
    ASSERT_EQ(result(1, 0), 0.);
    ASSERT_EQ(result(1, 1), 1.);
    ASSERT_EQ(result(2, 0), 15.);
    ASSERT_EQ(result(2, 1), 11.);
    ASSERT_EQ(result(3, 0), 3.);
    ASSERT_EQ(result(3, 1), 2.);
    for (const auto& input : inputs)
        ASSERT_EQ(AAD::AdjointValue(input), 0.);
    ASSERT_EQ(AAD::AdjointValue(product), 0.);
    ASSERT_EQ(AAD::AdjointValue(later), 0.);
    AAD::Clear(*tape);
    const auto sweeps = (after.jit_ - before.jit_) + (after.aadet_ - before.aadet_);
    ASSERT_EQ(sweeps, AAD::NativeOperations_::Capabilities().numberLifetimeDiagnosticsEnabled_ ? 4U : 3U);
}

TEST(AadJacobianTest, TestScalarHarvestCrossesNodeBlocksInResidualOrder) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    auto inputs = RegisterCurveParameters({2., 3.});
    AAD::NewRecording(*tape);
    const AAD::Number_ first = inputs[0] * inputs[1];
    AAD::Number_ last = first;
    for (size_t i = 0; i < AAD::BLOCK_SIZE; ++i)
        last += inputs[1];
    Vector_<AAD::Number_> outputs{last, first, last};
    const auto shortened = HarvestCurveJacobian(*tape, inputs, outputs, {0, 1, 2});
    ASSERT_EQ(shortened(0, 0), 0.);
    ASSERT_EQ(shortened(1, 0), 3.);
    ASSERT_EQ(shortened(1, 1), 0.);
    ASSERT_EQ(shortened(2, 0), 3.);
    ASSERT_EQ(shortened(2, 1), 2. + AAD::BLOCK_SIZE);
    const auto repeated = HarvestCurveJacobian(*tape, inputs, outputs);
    ASSERT_EQ(repeated(0, 1), 2. + AAD::BLOCK_SIZE);
    ASSERT_EQ(repeated(1, 1), 2.);
    ASSERT_EQ(repeated(2, 1), 2. + AAD::BLOCK_SIZE);
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestScalarHarvestRespectsRebindingDuringReverse) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    Vector_<AAD::Number_> inputs(2);
    AAD::RecordingScope_ scope;
    scope.RegisterInput(inputs[0], 2.);
    scope.RegisterInput(inputs[1], 3.);
    scope.StartRecording();
    Vector_<AAD::Number_> outputs{2. * inputs[0] + 3. * inputs[1], 5. * inputs[0] + 7. * inputs[1]};
    AAD::NativeRecordedOperation_::Commit(&scope, AAD::NativeRecordedOperation_::MakeEvent<SwapInputsEvent_>(tape, inputs));
    scope.FinishRecording();
    const auto result = HarvestCurveJacobian(*tape, inputs, outputs);
    ASSERT_DOUBLE_EQ(result(0, 0), 2.);
    ASSERT_DOUBLE_EQ(result(0, 1), 3.);
    ASSERT_DOUBLE_EQ(result(1, 0), 7.);
    ASSERT_DOUBLE_EQ(result(1, 1), 5.);
    scope.Close();
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestScalarHarvestFitsExactResultBudget) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    auto inputs = RegisterCurveParameters({2., 3.});
    AAD::NewRecording(*tape);
    Vector_<AAD::Number_> outputs{inputs[0] * inputs[1], inputs[0] + inputs[1]};
    BufferCapacityBudget_ budget(4 * sizeof(double));
    {
        BufferCapacityScope_ capacity(&budget);
        const auto result = HarvestCurveJacobian(*tape, inputs, outputs);
        ASSERT_DOUBLE_EQ(result(0, 0), 3.);
        ASSERT_DOUBLE_EQ(result(1, 1), 1.);
    }
    ASSERT_EQ(budget.CapacityBytes(), 0U);
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestScalarHarvestValidatesInputsOnlyWhenVisitingRows) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    auto inputs = RegisterCurveParameters({2.});
    AAD::NewRecording(*tape);
    Vector_<AAD::Number_> empty, unbound(1);
    Vector_<AAD::Number_> outputs{inputs[0], inputs[0]};
    ASSERT_EQ(HarvestCurveJacobian(*tape, unbound, empty).Cols(), 1);
    ASSERT_THROW(HarvestCurveJacobian(*tape, empty, unbound), Exception_);
    ASSERT_THROW(HarvestCurveJacobian(*tape, inputs, outputs, {2, 1}), Exception_);
    ASSERT_DOUBLE_EQ(AAD::AdjointValue(inputs[0]), 0.);
    ASSERT_THROW(HarvestCurveJacobian(*tape, unbound, outputs, {0, 0}), Exception_);
    ASSERT_DOUBLE_EQ(AAD::AdjointValue(inputs[0]), 1.);
    AAD::Clear(*tape);
}

TEST(AadJacobianTest, TestVectorBudgetRejectsGrowthAndAllowsAnotherRecording) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);
    const auto limit = AAD::MeasureTape(*tape).capacityBytes_;
    AAD::TapeCapacityBudget_ budget(limit);
    AAD::TapeCapacityScope_ capacity(&budget);
    const auto mode = AAD::SetNumResultsForAAD(true, 8);
    const auto record = [&](size_t steps) {
        TapeGuard_ guard(tape);
        auto inputs = RegisterCurveParameters({1.});
        guard.recording_.StartRecording();
        auto value = inputs.front();
        for (size_t i = 0; i < steps; ++i)
            value = value + inputs.front();
        Vector_<AAD::Number_> outputs{value};
        guard.recording_.FinishRecording();
        return HarvestCurveJacobian(*tape, inputs, outputs);
    };
    ASSERT_THROW(record(AAD::ADJ_SIZE / 8), Exception_);
    ASSERT_LE(budget.PeakCapacityBytes(), limit);
    ASSERT_DOUBLE_EQ(record(3)(0, 0), 4.);
    capacity.Close();
}

TEST(AadJacobianTest, TestTapeGuardRewindsDirtyRecordingAfterException) {
    auto* tape = AAD::Tape();
    AAD::Clear(*tape);

    const auto recordAndThrow = [&]() {
        TapeGuard_ guard(tape);
        auto independents = RegisterCurveParameters(Vector_<>{2.0, 3.0});
        AAD::NewRecording(*tape);
        Vector_<AAD::Number_> residuals(1);
        residuals[0] = independents[0] * independents[1];
        const Matrix_<> jacobian = HarvestCurveJacobian(*tape, independents, residuals);
        ASSERT_DOUBLE_EQ(jacobian(0, 0), 3.0);
        ASSERT_DOUBLE_EQ(jacobian(0, 1), 2.0);
        AAD::Adjoint(independents[0]) = 123.0;
        THROW("forced unwind after a dirty AAD recording");
    };
    ASSERT_THROW(recordAndThrow(), Exception_);

    {
        TapeGuard_ guard(tape);
        auto independents = RegisterCurveParameters(Vector_<>{5.0, 7.0});
        AAD::NewRecording(*tape);
        Vector_<AAD::Number_> residuals(1);
        residuals[0] = independents[0] + 2.0 * independents[1];
        const Matrix_<> jacobian = HarvestCurveJacobian(*tape, independents, residuals);
        ASSERT_DOUBLE_EQ(jacobian(0, 0), 1.0);
        ASSERT_DOUBLE_EQ(jacobian(0, 1), 2.0);
    }
    AAD::Clear(*tape);
}
