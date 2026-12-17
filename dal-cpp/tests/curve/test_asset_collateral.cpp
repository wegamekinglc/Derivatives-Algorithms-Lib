#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/platform/platform.hpp>

#include <dal/curve/assetcollateral.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/script/assetcollateral.hpp>
#include <dal/storage/json.hpp>

using Dal::AAD::Number_;
using Dal::AssetCollateral_;
using Dal::Cell_;
using Dal::Script::AssetCollateralScript_;
using Dal::Script::PreparedAssetCollateralScript_;
using Dal::Script::ScriptProductData_;
using Dal::Script::ScriptValuationSettings_;
using Dal::Ccy_;
using Dal::Date_;
using Dal::Exception_;
using Dal::Handle_;
using Dal::String_;
using Dal::Tape::AssetCollateralCurve_;
using Dal::Tape::DiscountCurve_;
using Dal::Tape::DiscountPWC_;

namespace {
    const Date_ TODAY(2026, 11, 4), END(2027, 11, 4);
    const AssetCollateral_ TERMS(Ccy_("USD"), "CSA1", "UST", 1.05);

    template <class T_> Handle_<DiscountCurve_<T_>> Flat(const T_& rate, const String_& currency = "USD") {
        return Handle_<DiscountCurve_<T_>>(new DiscountPWC_<T_>("flat", currency, {TODAY}, {rate}));
    }

    ScriptValuationSettings_ Valuation(const Date_& date) {
        ScriptValuationSettings_ settings;
        settings.evaluationDate_ = date;
        return settings;
    }

    template <class T_> Handle_<T_> Reload(const T_& object) {
        return Dal::handle_cast<T_>(Dal::JSON::ReadString(Dal::JSON::WriteString(object), false));
    }
} // namespace

TEST(AssetCollateralTest, TestGearingAppliesOnlyToAssetCollateralRate) {
    for (const double gearing : {0., 1., 1.05}) {
        const AssetCollateral_ terms(Ccy_("USD"), "CSA1", "UST", gearing);
        const AssetCollateralCurve_<> curve("effective", terms, Flat(.03), Flat(.004));
        ASSERT_NEAR(1.e6 * curve(TODAY, END), 1.e6 * std::exp(-(.03 * gearing + .004)), 1.e-8);
        ASSERT_EQ(curve(TODAY, TODAY), 1.);
    }
}

TEST(AssetCollateralTest, TestArchivedAgreementPricesFixedAndDelayedPayments) {
    const AssetCollateralCurve_<> curve("effective", TERMS, Flat(.03), Flat(.004));
    const Handle_<ScriptProductData_> source(new ScriptProductData_("flows", {Cell_(TODAY.AddDays(90)), Cell_(END)},
                                                                   {"pay PAYS 600000 ON 2027-11-04", "pay PAYS 400000"}));
    const auto restored = Reload(AssetCollateralScript_("trade", TERMS, source));
    const auto discount = Reload(curve);
    ASSERT_TRUE(restored && discount);
    ASSERT_EQ(restored->terms_, TERMS);
    ASSERT_EQ(discount->Terms(), TERMS);
    const PreparedAssetCollateralScript_ prepared(*restored, *discount, Valuation(TODAY));
    for (const bool compiled : {false, true}) {
        ASSERT_NEAR(prepared.Price(compiled), 965122.734230, 1.e-6);
        ASSERT_NEAR(prepared.Price(curve, compiled), 1.e6 * std::exp(-.0355), 1.e-8);
    }
}

TEST(AssetCollateralTest, TestAnalyticRiskWithAndWithoutCollateral) {
    const Handle_<ScriptProductData_> source(new ScriptProductData_("payment", {Cell_(TODAY.AddDays(90))}, {"pay PAYS 1000000 ON 2027-11-04"}));
    for (double gearing : {0., 1., 1.05}) {
        const AssetCollateral_ terms(Ccy_("USD"), "CSA1", "UST", gearing);
        const AssetCollateralCurve_<> discount("base", terms, Flat(.03), Flat(.004));
        const PreparedAssetCollateralScript_ script(AssetCollateralScript_("trade", terms, source), discount, Valuation(TODAY));
        for (int mode = 0; mode < 3; ++mode) {
            Dal::AAD::RecordingScope_ recording;
            Number_ asset, direct, ratio;
            recording.RegisterInput(asset, .03);
            recording.RegisterInput(direct, .004);
            recording.RegisterInput(ratio, gearing);
            recording.StartRecording();
            const AssetCollateralCurve_<Number_> curve("risk", terms, Flat(asset), Flat(direct), ratio);
            Number_ pv = mode == 0 ? Number_(1.e6 * curve(TODAY, END)) : script.Price(curve, mode == 2);
            recording.FinishRecording();
            Dal::AAD::Adjoint(pv) = 1.;
            recording.Reverse();
            const double expected = 1.e6 * std::exp(-(.03 * gearing + .004));
            ASSERT_NEAR(Dal::AAD::Value(pv), expected, 1.e-8);
            ASSERT_NEAR(Dal::AAD::AdjointValue(asset), -gearing * expected, 1.e-8);
            ASSERT_NEAR(Dal::AAD::AdjointValue(direct), -expected, 1.e-8);
            ASSERT_NEAR(Dal::AAD::AdjointValue(ratio), -.03 * expected, 1.e-8);
        }
    }
}

TEST(AssetCollateralTest, TestOutstandingPaymentFollowsSettlementDate) {
    const AssetCollateralCurve_<> curve("base", TERMS, Flat(.03), Flat(.004));
    const Handle_<ScriptProductData_> source(new ScriptProductData_("payment", {Cell_(TODAY.AddDays(-1))}, {"pay PAYS 100 ON 2027-11-04"}));
    const AssetCollateralScript_ trade("trade", TERMS, source);
    for (const bool compiled : {false, true}) {
        ASSERT_NEAR(PreparedAssetCollateralScript_(trade, curve, Valuation(TODAY)).Price(compiled), 100. * std::exp(-.0355), 1.e-10);
        ASSERT_DOUBLE_EQ(PreparedAssetCollateralScript_(trade, curve, Valuation(END)).Price(compiled), 100.);
        ASSERT_DOUBLE_EQ(PreparedAssetCollateralScript_(trade, curve, Valuation(END.AddDays(1))).Price(compiled), 0.);
    }
}

TEST(AssetCollateralTest, TestCashLimitAndPiecewiseRepricing) {
    const Date_ knot = TODAY.AddDays(100);
    const Handle_<DiscountCurve_<double>> asset(new DiscountPWC_<double>("asset", "USD", {TODAY, knot}, {-.01, .04}));
    const AssetCollateralCurve_<> cash("cash", {Ccy_("USD"), "CSA1", "UST", 1.}, asset, Flat(0.));
    ASSERT_NEAR(cash(TODAY, END), (*asset)(TODAY, END), 1.e-14);
    const AssetCollateralCurve_<> curve("effective", TERMS, asset, Flat(-.002));
    const double expected = std::exp(-1.05 * (-.01 * 100. + .04 * 265.) / 365. + .002);
    ASSERT_NEAR(curve(TODAY, END), expected, 1.e-14);
    ASSERT_NEAR(curve(TODAY, knot) * curve(knot, END), expected, 1.e-14);
    ASSERT_NEAR(curve(END, TODAY), 1. / expected, 1.e-14);
    const Handle_<ScriptProductData_> source(new ScriptProductData_("payment", {Cell_(knot)}, {"pay PAYS 100 ON 2027-11-04"}));
    const AssetCollateralCurve_<> initial("base", TERMS, Flat(.03), Flat(.004));
    const PreparedAssetCollateralScript_ script(AssetCollateralScript_("trade", TERMS, source), initial, Valuation(TODAY));
    for (const bool compiled : {false, true}) {
        ASSERT_NEAR(script.Price(curve, compiled), 100. * expected, 1.e-10);
        ASSERT_NEAR(script.Price(compiled), 100. * std::exp(-.0355), 1.e-10);
    }
}

TEST(AssetCollateralTest, TestRejectsInvalidTermsAndMarket) {
    const Ccy_ usd("USD");
    ASSERT_THROW(AssetCollateral_(Ccy_(), "CSA1", "UST", 1.), Exception_);
    ASSERT_THROW(AssetCollateral_(usd, "", "UST", 1.), Exception_);
    ASSERT_THROW(AssetCollateral_(usd, "CSA1", "ust", 1.), Exception_);
    ASSERT_THROW(AssetCollateral_(usd, "CSA1", "", 1.), Exception_);
    for (double bad : {-1., std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
        ASSERT_THROW(AssetCollateral_(usd, "CSA1", "UST", bad), Exception_);
    ASSERT_THROW(AssetCollateralCurve_<>("bad", TERMS, {}, Flat(.004)), Exception_);
    ASSERT_THROW(AssetCollateralCurve_<>("bad", TERMS, Flat(.03), {}), Exception_);
    ASSERT_THROW(AssetCollateralCurve_<>("bad", TERMS, Flat(.03, "EUR"), Flat(.004)), Exception_);
    ASSERT_THROW(AssetCollateralCurve_<>("bad", TERMS, Flat(.03), Flat(.004, "EUR")), Exception_);
    ASSERT_THROW(AssetCollateralCurve_<>("bad", TERMS, Flat(.03), Flat(.004), 1.), Exception_);
    const AssetCollateralCurve_<> curve("bad", TERMS, Flat(700.), Flat(100.));
    ASSERT_THROW(curve(TODAY, END), Exception_);
    ASSERT_THROW(curve(END, TODAY), Exception_);
    ASSERT_THROW(curve(Date_(), END), Exception_);
    ASSERT_THROW(AssetCollateralCurve_<>("bad", TERMS, Flat(1000.), Flat(.004))(TODAY, END), Exception_);
    ASSERT_THROW(AssetCollateralCurve_<>("bad", TERMS, Flat(.03), Flat(-1000.))(TODAY, END), Exception_);
}

TEST(AssetCollateralTest, TestRebindingRequiresExactContract) {
    const Handle_<ScriptProductData_> source(new ScriptProductData_("payment", {Cell_(END)}, {"pay PAYS 100"}));
    const AssetCollateralScript_ trade("trade", TERMS, source);
    const AssetCollateralCurve_<> curve("base", TERMS, Flat(.03), Flat(.004));
    const auto settings = Valuation(TODAY);
    const PreparedAssetCollateralScript_ script(trade, curve, settings);
    for (const AssetCollateral_& other : {AssetCollateral_(Ccy_("USD"), "CSA2", "UST", 1.05), AssetCollateral_(Ccy_("USD"), "CSA1", "BOND", 1.05),
                                         AssetCollateral_(Ccy_("USD"), "CSA1", "UST", 1.), AssetCollateral_(Ccy_("EUR"), "CSA1", "UST", 1.05)}) {
        const String_ currency = other.currency_.String();
        const AssetCollateralCurve_<> mismatch("base", other, Flat(.03, currency), Flat(.004, currency));
        ASSERT_THROW(PreparedAssetCollateralScript_(trade, mismatch, settings), Exception_);
        ASSERT_THROW((void)script.Price(mismatch, true), Exception_);
    }
    ASSERT_THROW(AssetCollateralScript_("trade", TERMS, {}), Exception_);
    ASSERT_THROW(PreparedAssetCollateralScript_(trade, curve, {}), Exception_);
    const Handle_<ScriptProductData_> spot(new ScriptProductData_("live", {Cell_(END)}, {"pay PAYS SPOT()"}));
    ASSERT_THROW(PreparedAssetCollateralScript_(AssetCollateralScript_("trade", TERMS, spot), curve, settings), Exception_);
}

TEST(AssetCollateralTest, TestCloneRetainsAgreementAndSubstitutesInputs) {
    const auto asset = Flat(.03), direct = Flat(.004);
    const AssetCollateralCurve_<> curve("base", TERMS, asset, direct);
    Dal::Vector_<const Dal::YCComponent_*> components;
    curve.Poll(&components);
    ASSERT_EQ(components.size(), 3);
    Dal::YCComponent_::substitutions_t changes;
    curve.Poll(&changes);
    ASSERT_EQ(changes.size(), 2);
    changes[asset.get()] = Dal::handle_cast<Dal::YCComponent_>(Flat(.01));
    const auto clone = curve.Clone("changed", changes);
    const auto& changed = dynamic_cast<const AssetCollateralCurve_<>&>(*clone);
    ASSERT_EQ(changed.Terms(), TERMS);
    ASSERT_NEAR(changed(TODAY, END), std::exp(-.0145), 1.e-14);
    ASSERT_NEAR(curve(TODAY, END), std::exp(-.0355), 1.e-14);
}

TEST(AssetCollateralTest, TestMultipleSettlementDatesUseTheirOwnDiscounts) {
    const AssetCollateralCurve_<> curve("base", TERMS, Flat(.03), Flat(.004));
    const Handle_<ScriptProductData_> source(new ScriptProductData_(
        "flows", {Cell_(TODAY.AddDays(30))}, {"pay PAYS 80 ON 2027-11-04 pay PAYS -20 ON 2027-05-04 pay PAYS 10 ON 2027-11-04"}));
    const PreparedAssetCollateralScript_ script(AssetCollateralScript_("trade", TERMS, source), curve, Valuation(TODAY));
    const double expected = 90. * std::exp(-.0355) - 20. * std::exp(-.0355 * 181. / 365.);
    for (const bool compiled : {false, true})
        ASSERT_NEAR(script.Price(compiled), expected, 1.e-10);
}
