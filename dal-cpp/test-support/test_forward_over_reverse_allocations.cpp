#include <gtest/gtest.h>

#include <dal/math/aad/forwardoverreverse.hpp>
#include <dal/math/aad/native.hpp>

#include "bcg_allocation_probe.hpp"

using namespace Dal;
using namespace Dal::AAD;
using namespace Dal::BcgAllocationProbePrivate_;

TEST(AADForwardOverReverseAllocationTest, TestEveryRequestAllocationFailureRestoresModeAndRecovers) {
    if (MSVC_CHECKED_ITERATORS)
        GTEST_SKIP() << "MSVC checked iterators can allocate in noexcept STL operations";

    ForwardOverReverseRequest_ request;
    request.directions_ = Matrix_<>(1, 1, 1.0);
    const Vector_<> point{2.0};
    const NativeDirectionalFunction_ function = [](RecordingScope_*, const Vector_<ForwardOverReverseNumber_>& x) { return x[0] * x[0]; };
    const auto callerMode = SetNumResultsForAAD(true, 4);
    (void)EvaluateForwardOverReverse(function, point, request);
    Reset_();
    Measurement_ measurement;
    (void)EvaluateForwardOverReverse(function, point, request);
    const auto snapshot = measurement.Finish_();
    ASSERT_TRUE(snapshot.balanced_);
    ASSERT_GT(snapshot.allocationRequests_, 0);
    for (size_t allocation = 0; allocation < snapshot.allocationRequests_; ++allocation) {
        SCOPED_TRACE(allocation);
        FailAfter_(allocation);
        bool injected = false;
        try {
            (void)EvaluateForwardOverReverse(function, point, request);
        } catch (const std::bad_alloc&) {
            injected = true;
        } catch (...) {
            CancelFailure_();
            throw;
        }
        CancelFailure_();
        ASSERT_TRUE(injected);
        ASSERT_TRUE(Tape()->multi_);
        ASSERT_EQ(Tape()->numAdj_, 4);
        ASSERT_NEAR(EvaluateForwardOverReverse(function, point, request).HessianProducts()(0, 0), 2.0, 1e-10);
    }
}
