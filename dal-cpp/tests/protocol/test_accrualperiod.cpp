//
// Created by wegam on 2023/5/21.
//

#include <gtest/gtest.h>
#include <dal/platform/platform.hpp>
#include <dal/protocol/accrualperiod.hpp>

using namespace Dal;

TEST(ProtocolTest, TestAccrualPeriod) {
    Date_ start(2023, 5, 21);
    Date_ end(2023, 8, 21);
    AccrualPeriod_ ap(start, end, 1.0, DayBasis_("Act_365F"));
    ASSERT_NEAR(ap.dcf_, 92.0 / 365.0, 1e-12);
    ASSERT_FALSE(ap.isStub_);

    Handle_<DayBasis::Context_> ctx(new DayBasis::Context_(false, start, end, 12));
    AccrualPeriod_ ap2(start, end, 1.0, DayBasis_("Act_365F"), ctx, false);
    ASSERT_NEAR(ap2.dcf_, 92.0 / 365.0, 1e-12);
    ASSERT_FALSE(ap2.isStub_);
}

TEST(ProtocolTest, TestAccrualPeriodUsesNominalEndForAct365LStub) {
    const Date_ start(2023, 6, 15), end(2023, 12, 15);
    const DayBasis_ basis("ACT_365L");
    ASSERT_THROW(AccrualPeriod_(start, end, 1.0, basis), Exception_);

    const Handle_<DayBasis::Context_> context(new DayBasis::Context_(true, start, Date_(2024, 6, 15), 12));
    const AccrualPeriod_ stub(start, end, 1.0, basis, context, true);
    ASSERT_TRUE(stub.isStub_);
    ASSERT_EQ(stub.context_, context);
    ASSERT_NEAR(stub.dcf_, 183.0 / 366.0, 1e-12);
}
