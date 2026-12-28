#include <gtest/gtest.h>

#include <dal/platform/platform.hpp>
#include <dal/script/amcsource.hpp>
#include <dal/script/event.hpp>

using Dal::Cell_;
using Dal::Date_;
using Dal::String_;
using Dal::Vector_;
using Dal::Script::AmcSource_;
using Dal::Script::ParseAmcSource;
using Dal::Script::ScriptProductData_;

TEST(AmcSourceTest, TestLowersCouponsAndKeepsOriginalSource) {
    const Date_ fixing(2027, 9, 24), early(2027, 9, 28), late(2028, 9, 28), payment(2027, 12, 28), maturity(2029, 9, 28);
    const ScriptProductData_ data("physical",
                                  {Cell_("STREAM LongSwap"), Cell_("STREAM ShortSwap"), Cell_("K"), Cell_("RATE"), Cell_(late), Cell_(fixing),
                                   Cell_(early), Cell_(maturity), Cell_(early)},
                                  {"USD", "USD", "0.03", "FIX(IR[USD,LIBOR_3M_CME,2027-09-28])", "EXERCISE INTO ShortSwap",
                                   "LongSwap PAYS RATE-K ON 2027-12-28", "EXERCISE INTO LongSwap", "ShortSwap PAYS -K", "PV(LongSwap)"});
    const auto source = ParseAmcSource(data);
    ASSERT_TRUE(source);
    ASSERT_EQ(source->streams_.size(), 2);
    ASSERT_EQ(source->exercises_.size(), 2);
    ASSERT_EQ(source->exercises_[0].date_, early);
    ASSERT_EQ(source->exercises_[0].sourceRow_, 7);
    ASSERT_EQ(source->exercises_[1].date_, late);
    ASSERT_EQ(source->pvs_.size(), 1);
    ASSERT_EQ(source->pvs_[0].date_, early);
    ASSERT_EQ(source->pvs_[0].stream_, 0);
    ASSERT_EQ(source->coupons_.size(), 2);
    ASSERT_EQ(source->coupons_[0].amountDate_, fixing);
    ASSERT_EQ(source->coupons_[0].paymentDate_, payment);
    ASSERT_TRUE(source->coupons_[0].containsFixing_);
    ASSERT_EQ(source->coupons_[0].fixings_.size(), 1);
    ASSERT_EQ(source->coupons_[0].fixings_[0].date_, fixing);
    ASSERT_FALSE(source->coupons_[1].containsFixing_);
    ASSERT_EQ(source->dates_.size(), source->rowCoupons_.size());
    ASSERT_EQ(source->events_.size(), source->rowCoupons_.size());
    ASSERT_EQ(source->rowCoupons_[2], 0);
    ASSERT_EQ(source->events_[2], "AMC_INTERNAL_AMOUNT_1 = FIX(IR[USD,LIBOR_3M_CME,2027-09-28])-K");
    ASSERT_EQ(source->dates_[3], Cell_(payment));
    ASSERT_EQ(source->rowCoupons_[3], 0);
    ASSERT_EQ(source->events_[3], "LongSwap PAYS AMC_INTERNAL_AMOUNT_1");
    const auto description = DescribeAmcSource(*source, data.Name());
    ASSERT_NE(description.find("\"schema\":\"dal.script-amc-product/1\""), String_::npos);
    ASSERT_NE(description.find("\"payment_date\":\"2027-12-28\""), String_::npos);
    ASSERT_NE(description.find("\"pv_queries\":[{\"stream\":\"LongSwap\""), String_::npos);
}

TEST(AmcSourceTest, TestPaymentLagUsesCouponAmountDate) {
    const Date_ fixing(2020, 9, 30), payment(2020, 10, 12);
    const ScriptProductData_ data("physical", {Cell_("STREAM Swap"), Cell_(Date_(2020, 9, 29)), Cell_(fixing)},
                                  {"USD", "EXERCISE INTO Swap", "Swap PAYS 1 ON T+2BD CALENDAR: CN.SSE"});
    const auto source = ParseAmcSource(data);
    ASSERT_TRUE(source);
    ASSERT_EQ(source->coupons_.size(), 1u);
    ASSERT_EQ(source->coupons_[0].amountDate_, fixing);
    ASSERT_EQ(source->coupons_[0].paymentDate_, payment);
    ASSERT_EQ(source->dates_.back(), Cell_(payment));
}

TEST(AmcSourceTest, TestLegacyRowsKeepTheirMeaning) {
    const Date_ exercise(2027, 9, 28);
    const ScriptProductData_ data("legacy", {Cell_("STREAM"), Cell_(exercise)}, {"1", "EXERCISE INTO"});
    ASSERT_FALSE(ParseAmcSource(data));
}

TEST(AmcSourceTest, TestSwapTemplateProducesUniqueDatedCoupons) {
    const Date_ exercise(2027, 9, 28), maturity(2029, 9, 28);
    const ScriptProductData_ data("physical", {Cell_("N"), Cell_("K"), Cell_("STREAM Swap"), Cell_(exercise)},
                                  {"1", "0.03", "SWAP USD 2027-09-28 2029-09-28 PAYER N K", "EXERCISE INTO Swap"});
    const auto source = ParseAmcSource(data);
    ASSERT_TRUE(source);
    ASSERT_EQ(source->coupons_.size(), 12);
    ASSERT_EQ(source->coupons_.front().sourceRow_, 3);
    ASSERT_EQ(source->coupons_.back().sourceRow_, 3);
    ASSERT_EQ(source->coupons_.back().paymentDate_, maturity);
    ASSERT_NE(source->coupons_.front().variable_, source->coupons_.back().variable_);
    ASSERT_FALSE(source->coupons_.front().containsFixing_);
    ASSERT_TRUE(source->coupons_.back().containsFixing_);
}

TEST(AmcSourceTest, TestRejectsInvalidCouponAndBranchReferences) {
    const Date_ exercise(2027, 9, 28), later(2028, 9, 28), payment(2029, 9, 28);
    const Vector_<Cell_> dates{Cell_("STREAM Swap"), Cell_(exercise), Cell_(later), Cell_(payment)};
    const auto source = [&](const Vector_<String_>& events) { return ParseAmcSource(ScriptProductData_("physical", dates, events)); };
    ASSERT_THROW(source({"USD", "EXERCISE INTO Other", "Swap PAYS 1", "Swap PAYS 1"}), Dal::ScriptError_);
    ASSERT_THROW(source({"USD", "EXERCISE INTO Swap", "Swap PAYS Unknown", "Swap PAYS 1"}), Dal::ScriptError_);
    ASSERT_THROW(source({"USD", "EXERCISE INTO Swap", "Swap PAYS 1 Swap PAYS 2", "Swap PAYS 1"}), Dal::ScriptError_);
    ASSERT_THROW(source({"USD", "EXERCISE INTO Swap", "Swap PAYS 1", "EXERCISE INTO Swap"}), Dal::ScriptError_);
    ASSERT_THROW(source({"USD", "EXERCISE INTO Swap", "PV(Unknown)", "Swap PAYS 1"}), Dal::ScriptError_);
    ASSERT_THROW(source({"USD", "EXERCISE INTO Swap", "PV(Swap) PAYS 1", "Swap PAYS 1"}), Dal::ScriptError_);
}
