#include <gtest/gtest.h>

#include <cmath>

#include <dal/model/factory.hpp>

using namespace Dal;

namespace {
    auto Path(const Handle_<ModelData_>& data, const Vector_<String_>& names, double shock) {
        auto model = CreateModel<double>(data);
        const Vector_<> times{0., 182. / 365., 1.};
        Vector_<AAD::SampleDef_> definitions(times.size());
        for (auto& definition : definitions)
            definition.indexNames_ = names;
        model->Allocate(times, definitions);
        model->Init(times, definitions);
        const auto copy = model->Clone();
        AAD::Scenario_<> result;
        AAD::AllocatePath(definitions, result);
        AAD::InitializePath(result);
        copy->GeneratePath(Vector_<>(copy->SimDim(), shock), &result);
        return result;
    }
} // namespace

TEST(HybridFxTest, TestTwoForeignSharesAndDomesticShareUseNamedFactorsAndOwnCarry) {
    const Handle_<HybridBSEquityData_> a(new HybridBSEquityData_("a", "EQ[A]", "EUR", "W2", 100., 0.2, 0.01));
    const Handle_<HybridBSEquityData_> b(new HybridBSEquityData_("b", "EQ[B]", "EUR", "W1", 80., 0.3, 0.02));
    HybridSettings_ settings;
    settings.domesticCurrency_ = "USD";
    settings.components_ = {
        Handle_<HybridComponentData_>(new HybridFxBasketData_("euro", "USD", "EUR", "W3", 1.2, 0.1, 0.03, {a, b})),
        Handle_<HybridComponentData_>(new HybridDeterministicRateData_("cash", "USD", 0.05)),
        Handle_<HybridComponentData_>(new HybridBSEquityData_("us", "EQ[C]", "USD", "W4", 70., 0.15, 0.01))};
    settings.correlation_ = AssembleHybridCorrelation("corr", settings.components_, {{"W1", "W3", -0.2}, {"W3", "W2", 0.5}});
    const Handle_<ModelData_> market(new HybridModelData_("basket", settings));
    const auto path = Path(market, {"EQ[B]", "FX[EUR/USD]", "EQ[C]", "EQ[A]"}, 0.0);
    ASSERT_DOUBLE_EQ(path[0].observations_[1], 1.2);
    ASSERT_DOUBLE_EQ(path[0].observations_[3], 100.);
    const auto& end = path[2].observations_;
    ASSERT_NEAR(end[0], 80. * std::exp(0.03 - 0.02 + 0.2 * 0.1 * 0.3 - 0.045), 1e-12);
    ASSERT_NEAR(end[1], 1.2 * std::exp(0.05 - 0.03 - 0.005), 1e-12);
    ASSERT_NEAR(end[2], 70. * std::exp(0.05 - 0.01 - 0.5 * 0.15 * 0.15), 1e-12);
    ASSERT_NEAR(end[3], 100. * std::exp(0.03 - 0.01 - 0.5 * 0.1 * 0.2 - 0.02), 1e-12);
}

TEST(HybridFxTest, TestStochasticDomesticCarryCancelsUnderDiscounting) {
    const Date_ today(2026, 9, 28);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, today.AddDays(730)}, {0., -0.1}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.03}, {today}, {1.}));
    HybridSettings_ settings;
    settings.domesticCurrency_ = "USD";
    settings.components_ = {Handle_<HybridComponentData_>(new HybridGSRRateData_("rate", {"USD"}, curve, vol)),
                            Handle_<HybridComponentData_>(new HybridFxBasketData_("fx", "USD", "JPY", "FX", 0.007, 0., -0.01))};
    settings.correlation_ = AssembleHybridCorrelation("corr", settings.components_, {{"USD", "FX", 0.3}});
    const Handle_<ModelData_> market(new HybridModelData_("stochastic", settings));
    for (double shock : {-0.7, 0.5}) {
        const auto path = Path(market, {"FX[JPY/USD]"}, shock);
        ASSERT_NEAR(path[2].observations_[0] / path[2].numeraire_, 0.007 * std::exp(0.01), 1e-14);
    }
}

TEST(HybridFxTest, TestRejectInconsistentCurrencySpotAndFactor) {
    const Handle_<HybridBSEquityData_> wrong(new HybridBSEquityData_("us", "EQ[C]", "USD", "W4", 70., 0.15, 0.01));
    ASSERT_THROW(HybridFxBasketData_("fx", "USD", "EUR", "FX", 1.2, 0.1, 0.03, {wrong}), Exception_);
    ASSERT_THROW(HybridFxBasketData_("fx", "USD", "USD", "FX", 1.2, 0.1, 0.03), Exception_);
    ASSERT_THROW(HybridFxBasketData_("fx", "USD", "EUR", "", 1.2, 0.1, 0.03), Exception_);
    ASSERT_THROW(HybridFxBasketData_("fx", "USD", "EUR", "FX", 0., 0.1, 0.03), Exception_);
    ASSERT_THROW(HybridFxBasketData_("fx", "USD", "EUR", "FX", 1.2, -0.1, 0.03), Exception_);
}
