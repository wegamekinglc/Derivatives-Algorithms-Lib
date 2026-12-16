#include <gtest/gtest.h>

#include <dal/math/aad/recording.hpp>

using namespace Dal;

TEST(AADHiddenConsumerTest, TestInlineArithmeticAndSharedRecordingUseOneTape) {
    AAD::RecordingScope_ recording;
    ASSERT_EQ(AAD::NativeThread::retainedTape, AAD::Tape());
    AAD::Number_ input;
    recording.RegisterInput(input, 3.);
    recording.StartRecording();
    AAD::Number_ output = input * input;
    recording.FinishRecording();
    AAD::Adjoint(output) = 1.;
    recording.Reverse();
    ASSERT_DOUBLE_EQ(AAD::AdjointValue(input), 6.);
}
