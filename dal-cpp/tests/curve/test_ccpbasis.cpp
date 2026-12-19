#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/curve/ccpbasis.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/script/event.hpp>
#include <dal/storage/json.hpp>

using Dal::CcpBasisMarket_;
using Dal::CcpBasisSwap_;
using Dal::Date_;
using Dal::DayBasis_;
using Dal::Exception_;
using Dal::Handle_;
using Dal::PreparedCcpBasisScript_;
using Dal::ValueCcpBasis;
using Dal::Vector_;

namespace {
    const Date_ TODAY(2027, 1, 4);
    const Dal::Ccy_ USD("USD");
    const DayBasis_ ACT365("ACT_365F");

    template <class T_> Handle_<Dal::Tape::DiscountCurve_<T_>> Curve(const T_& rate, bool step = false) {
        using Curve_ = Dal::Tape::DiscountPWC_<T_>;
        if (step)
            return Handle_<Dal::Tape::DiscountCurve_<T_>>(new Curve_("step", "USD", {TODAY, TODAY.AddDays(250)}, {rate, rate + .009}));
        return Handle_<Dal::Tape::DiscountCurve_<T_>>(new Curve_("flat", "USD", {TODAY}, {rate}));
    }

    CcpBasisSwap_ Swap(int years) {
        CcpBasisSwap_ swap{USD, "SOFR", 1.e7, ACT365, ACT365, {}};
        for (int i = 0; i < years; ++i) {
            const auto end = TODAY.AddDays(365 * (i + 1));
            swap.periods_.push_back({end.AddDays(-365), end, end});
        }
        return swap;
    }
    CcpBasisMarket_<> Market(int years) {
        Vector_<> balances;
        for (int i = 0; i < years; ++i)
            balances.push_back(1.e7 * .005 * (years - i - .5));
        const auto zero = Curve(0.), forward = Curve(.03);
        return {TODAY, {"A", "SOFR", .03525, .005, balances, zero, forward}, {"B", "SOFR", .035, .005, balances, zero, forward}};
    }

    CcpBasisSwap_ Irregular() {
        const auto split = TODAY.AddDays(180);
        return {
            USD, "SOFR", 2.e6, DayBasis_("ACT_360"), ACT365, {{TODAY, split, TODAY.AddDays(182)}, {split, TODAY.AddDays(545), TODAY.AddDays(550)}}};
    }
    const Vector_<> INPUTS{.034, .035, .006, .004, .029, .031, .032, .0323, 90000., 18000.};
    template <class T_> CcpBasisMarket_<T_> SplitMarket(const Vector_<T_>& x) {
        return {TODAY,
                {"A", "SOFR", x[0], x[2], {x[8], T_(31000.)}, Curve(x[4], true), Curve(x[6])},
                {"B", "SOFR", x[1], x[3], {T_(81000.), x[9]}, Curve(x[5], true), Curve(x[7])}};
    }
    PreparedCcpBasisScript_ Replay(const CcpBasisSwap_& swap) {
        const auto json = Dal::JSON::WriteString(*Dal::NewCcpBasisScript(swap));
        const auto source = Dal::handle_cast<Dal::Script::ScriptProductData_>(Dal::JSON::ReadString(json, false));
        return {swap, *source};
    }
} // namespace

TEST(CcpBasisTest, TestLinearMarginAtTwoClearingHouses) {
    for (int n : {5, 10, 30}) {
        const auto result = ValueCcpBasis(Swap(n), Market(n));
        const double cost = 1.e7 * n * n * .005 * .005;
        ASSERT_NEAR(result.quotedBasis_ * 1.e4, 2.5, 1.e-10);
        ASSERT_NEAR(result.breakEvenBasis_ * 1.e4, .25 * n, 1.e-10);
        ASSERT_NEAR(result.receiveFundingPv_, .5 * cost, 1.e-7);
        ASSERT_NEAR(result.payFundingPv_, .5 * cost, 1.e-7);
        ASSERT_NEAR(result.grossPv_, 1.e7 * .00025 * n, 1.e-7);
        ASSERT_NEAR(result.netPv_, 1.e7 * .00025 * n - cost, 1.e-7);
        ASSERT_NEAR(result.discountPv_, 0., 1.e-8);
        ASSERT_NEAR(result.projectionPv_, 0., 1.e-8);
    }
}

TEST(CcpBasisTest, TestSeparateDiscountProjectionAndFunding) {
    const auto result = ValueCcpBasis(Irregular(), SplitMarket(INPUTS));
    ASSERT_NEAR(result.quotedBasis_, -.001, 1.e-14);
    ASSERT_NEAR(result.receiveAnnuity_, 2912412.976918765, 1.e-7);
    ASSERT_NEAR(result.payAnnuity_, 2905632.562834205, 1.e-7);
    ASSERT_NEAR(result.quotePv_, -2912.412976919, 1.e-7);
    ASSERT_NEAR(result.discountPv_, 20.108148828, 1.e-7);
    ASSERT_NEAR(result.projectionPv_, 882.975842772, 1.e-7);
    ASSERT_NEAR(result.receiveFundingPv_, 439.213171850, 1.e-7);
    ASSERT_NEAR(result.payFundingPv_, 225.537631509, 1.e-7);
    ASSERT_NEAR(result.fundingBasis_, .000228247439023, 1.e-13);
    ASSERT_NEAR(result.breakEvenBasis_, -.000081833582713, 1.e-13);
    ASSERT_NEAR(result.grossPv_, -2009.328985318, 1.e-7);
    ASSERT_NEAR(result.netPv_, -2674.079788677, 1.e-7);
}

TEST(CcpBasisTest, TestScriptArchiveAndMarketRebinding) {
    const auto swap = Irregular();
    const auto prepared = Replay(swap);
    auto market = SplitMarket(INPUTS);
    for (bool compiled : {false, true}) {
        const auto actual = prepared.Value(market, compiled);
        const auto expected = ValueCcpBasis(swap, market);
        ASSERT_NEAR(actual.receiveAnnuity_, expected.receiveAnnuity_, 1.e-7);
        ASSERT_NEAR(actual.payAnnuity_, expected.payAnnuity_, 1.e-7);
        ASSERT_NEAR(actual.quotedBasis_, expected.quotedBasis_, 1.e-14);
        ASSERT_NEAR(actual.fundingBasis_, expected.fundingBasis_, 1.e-14);
        ASSERT_NEAR(actual.breakEvenBasis_, expected.breakEvenBasis_, 1.e-14);
        ASSERT_NEAR(actual.receiveFundingPv_, expected.receiveFundingPv_, 1.e-7);
        ASSERT_NEAR(actual.payFundingPv_, expected.payFundingPv_, 1.e-7);
        ASSERT_NEAR(actual.discountPv_, expected.discountPv_, 1.e-7);
        ASSERT_NEAR(actual.projectionPv_, expected.projectionPv_, 1.e-7);
        ASSERT_NEAR(actual.quotePv_, expected.quotePv_, 1.e-7);
        ASSERT_NEAR(actual.grossPv_, expected.grossPv_, 1.e-7);
        ASSERT_NEAR(actual.netPv_, expected.netPv_, 1.e-7);
        auto atPar = market;
        atPar.receive_.fixedRate_ = market.pay_.fixedRate_ + actual.breakEvenBasis_;
        ASSERT_NEAR(prepared.Value(atPar, compiled).netPv_, 0., 1.e-7);
        std::swap(market.receive_, market.pay_);
    }
}

TEST(CcpBasisTest, TestRejectInconsistentInputs) {
    const auto swap = Irregular();
    const auto script = Replay(swap);
    const auto reject = [&](const CcpBasisMarket_<>& m) {
        ASSERT_THROW((void)ValueCcpBasis(swap, m), Exception_);
        ASSERT_THROW((void)script.Value(m, true), Exception_);
        ASSERT_THROW((void)script.Value(m, false), Exception_);
    };
    auto market = SplitMarket(INPUTS);
    market.receive_.averageMargin_.pop_back();
    reject(market);
    market = SplitMarket(INPUTS);
    market.pay_.averageMargin_[1] = -1.;
    reject(market);
    market = SplitMarket(INPUTS);
    market.pay_.id_ = market.receive_.id_;
    reject(market);
    market = SplitMarket(INPUTS);
    market.receive_.index_ = "OTHER";
    reject(market);
    market = SplitMarket(INPUTS);
    market.pay_.discount_.reset();
    reject(market);
    market = SplitMarket(INPUTS);
    market.pay_.projection_.reset(new Dal::Tape::DiscountPWC_<double>("bad", "EUR", {TODAY}, {.01}));
    reject(market);
    market = SplitMarket(INPUTS);
    market.receive_.fundingSpread_ = std::numeric_limits<double>::quiet_NaN();
    reject(market);
    market = SplitMarket(INPUTS);
    market.today_ = TODAY.AddDays(1);
    reject(market);
}

namespace {
    double BumpedRisk(size_t i, bool breakEven) {
        const auto reprice = [&](const Vector_<>& x) {
            const auto pv = ValueCcpBasis(Irregular(), SplitMarket(x));
            return breakEven ? pv.breakEvenBasis_ : pv.netPv_;
        };
        const double h = i < 8 ? 1.e-6 : 1.;
        auto up = INPUTS, down = INPUTS;
        up[i] += h;
        down[i] -= h;
        return (reprice(up) - reprice(down)) / (2. * h);
    }

    template <class F_> void CheckRisk(const F_& value, bool breakEven) {
        namespace AAD = Dal::AAD;
        AAD::RecordingScope_ recording;
        Vector_<AAD::Number_> inputs(INPUTS.size());
        for (size_t i = 0; i < inputs.size(); ++i)
            recording.RegisterInput(inputs[i], INPUTS[i]);
        recording.StartRecording();
        auto result = value(SplitMarket(inputs));
        recording.FinishRecording();
        auto& output = breakEven ? result.breakEvenBasis_ : result.netPv_;
        ASSERT_NEAR(AAD::Value(output), breakEven ? -.000081833582713 : -2674.079788677, breakEven ? 1.e-13 : 1.e-7);
        AAD::Adjoint(output) = 1.;
        recording.Reverse();
        for (size_t i = 0; i < inputs.size(); ++i) {
            const double unit = i < 8 ? 1.e-4 : 1.;
            const double fd = BumpedRisk(i, breakEven) * unit;
            ASSERT_NEAR(AAD::Adjoint(inputs[i]) * unit, fd, breakEven ? 1.e-11 : 1.e-6) << "Input " << i;
        }
    }
} // namespace

TEST(CcpBasisTest, TestActiveNetAndBreakEvenAgainstBumps) {
    const auto swap = Irregular();
    const auto script = Replay(swap);
    for (bool breakEven : {false, true}) {
        CheckRisk([&](const auto& m) { return ValueCcpBasis(swap, m); }, breakEven);
        for (bool compiled : {false, true})
            CheckRisk([&](const auto& m) { return script.Value(m, compiled); }, breakEven);
    }
}

TEST(CcpBasisTest, TestReverseVenuesReversesGrossAndPreservesFunding) {
    const auto swap = Irregular();
    auto market = SplitMarket(INPUTS);
    const auto a = ValueCcpBasis(swap, market);
    std::swap(market.receive_, market.pay_);
    const auto b = ValueCcpBasis(swap, market);
    ASSERT_DOUBLE_EQ(a.quotedBasis_, -b.quotedBasis_);
    ASSERT_NEAR(a.grossPv_, -b.grossPv_, 1.e-9);
    ASSERT_DOUBLE_EQ(a.receiveFundingPv_, b.payFundingPv_);
    ASSERT_DOUBLE_EQ(a.payFundingPv_, b.receiveFundingPv_);
    ASSERT_NEAR(a.netPv_ + b.netPv_, -2. * (a.receiveFundingPv_ + a.payFundingPv_), 1.e-8);
    ASSERT_NEAR(b.netPv_, (b.quotedBasis_ - b.breakEvenBasis_) * b.receiveAnnuity_, 1.e-8);
    ASSERT_NEAR(b.grossPv_, b.quotePv_ + b.discountPv_ + b.projectionPv_, 1.e-8);
}

TEST(CcpBasisTest, TestZeroCostAndNegativeRates) {
    const auto swap = Swap(10);
    auto m = Market(10);
    m.receive_.fundingSpread_ = 0.;
    m.pay_.averageMargin_ = Vector_<>(10, 0.);
    m.receive_.fixedRate_ = m.pay_.fixedRate_ = -.001;
    m.receive_.discount_ = m.pay_.discount_ = Curve(-.002);
    m.receive_.projection_ = m.pay_.projection_ = Curve(-.001);
    const auto r = Replay(swap).Value(m, true);
    ASSERT_NEAR(r.netPv_, 0., 1.e-8);
    ASSERT_DOUBLE_EQ(r.fundingBasis_, 0.);
    ASSERT_NEAR(r.breakEvenBasis_, 0., 1.e-13);
    ASSERT_NEAR(ValueCcpBasis(swap, m).netPv_, r.netPv_, 1.e-8);
}

TEST(CcpBasisTest, TestScriptRejectsOtherTermsAndTampering) {
    auto swap = Irregular();
    const auto source = Dal::NewCcpBasisScript(swap);
    auto events = source->EventTexts();
    events.back() = "NET PAYS 42";
    const Dal::Script::ScriptProductData_ altered(source->Name(), source->Dates(), events);
    ASSERT_THROW((void)PreparedCcpBasisScript_(swap, altered), Exception_);
    swap.periods_.back().payment_ = TODAY.AddDays(551);
    ASSERT_THROW((void)PreparedCcpBasisScript_(swap, *source), Exception_);
    swap = Irregular();
    swap.notional_ *= 2.;
    ASSERT_THROW((void)PreparedCcpBasisScript_(swap, *source), Exception_);
}

TEST(CcpBasisTest, TestBadSchedulesAndAmounts) {
    const auto reject = [](const CcpBasisSwap_& swap) {
        ASSERT_THROW((void)ValueCcpBasis(swap, SplitMarket(INPUTS)), Exception_);
        ASSERT_THROW((void)Dal::NewCcpBasisScript(swap), Exception_);
    };
    auto swap = Irregular();
    swap.notional_ = 0.;
    reject(swap);
    swap = Irregular();
    swap.fixedBasis_ = DayBasis_("ACT_365L");
    reject(swap);
    swap = Irregular();
    swap.periods_.front().payment_ = swap.periods_.back().payment_;
    reject(swap);
    swap = Irregular();
    swap.periods_.back().start_ = TODAY.AddDays(181);
    reject(swap);
    swap.periods_.clear();
    reject(swap);
    auto market = SplitMarket(INPUTS);
    market.receive_.fixedRate_ = std::numeric_limits<double>::max();
    ASSERT_THROW((void)ValueCcpBasis(Irregular(), market), Exception_);
    ASSERT_THROW((void)Replay(Irregular()).Value(market, true), Exception_);
}

TEST(CcpBasisTest, TestEqualAccrualsWithDifferentMaturitiesHaveDifferentScripts) {
    auto original = Swap(1);
    const auto source = Dal::NewCcpBasisScript(original);
    original.fixedBasis_ = original.fundingBasis_ = DayBasis_("ACT_360");
    original.periods_.front().end_ = TODAY.AddDays(360);
    ASSERT_THROW((void)PreparedCcpBasisScript_(original, *source), Exception_);
}
