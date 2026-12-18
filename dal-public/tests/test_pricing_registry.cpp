#include <gtest/gtest.h>
#include <limits>

#include <dal-public/src/models.hpp>
#include <dal-public/src/pricingregistry.hpp>

using namespace Dal;

namespace {
    PricingRequest_ European() {
        PricingRequest_ request;
        request.evaluationDate_ = Date_(2026, 9, 28);
        request.contract_ = EquityVanilla_{OptionType_("PUT"), 100.0, {Date_(2027, 9, 28)}};
        request.model_ = NewBSModelData("BS", 100.0, 0.2, 0.05, 0.0);
        return request;
    }
} // namespace

TEST(PricingRegistryTest, TestSelectInspectAndReplayWithoutChangingEngine) {
    auto registry = MakePricingRegistry();
    auto request = European();
    const auto original = registry.Select(request);
    int calls = 0;
    registry.Register({"desk", 100, [](const auto&) { return PricingMethod_{"Analytic", "Desk", 0, ""}; },
                       [&](const auto&) {
                           ++calls;
                           return MethodValue_{"Analytic", "Desk", 0, 7.0, {}};
                       }});
    const auto methods = registry.Inspect(request);
    ASSERT_EQ(methods.size(), 4u);
    ASSERT_EQ(methods.front().candidate_.engine_, "Desk");
    ASSERT_EQ(calls, 0);
    ASSERT_DOUBLE_EQ(registry.Value(request).price_, 7.0);
    request.model_ = NewBSModelData("shifted", 103.0, 0.22, 0.05, 0.0);
    ASSERT_DOUBLE_EQ(original.Value(request).price_, ValueByPricingMethod(request).price_);
    ASSERT_EQ(calls, 1);
    request.riskOrder_ = 1;
    ASSERT_FALSE(registry.Inspect(request).front().candidate_.reason_.empty());
    ASSERT_EQ(registry.Value(request).engine_, "Black");
    request.method_ = "PDE";
    ASSERT_EQ(registry.Select(request).Method().engine_, "EarlyExercisePDE");
    ASSERT_THROW((void)original.Value(request), Exception_);
}

TEST(PricingRegistryTest, TestCustomRequestStableOrderAndDecline) {
    struct Bond_ {
        String_ method_;
        int riskOrder_;
        double amount_, df_;
    };
    PricingRegistry_<Bond_> registry;
    const Bond_ bond{"", 0, 100.0, 0.98};
    ASSERT_THROW((void)registry.Value(bond), Exception_);
    auto analytic = [](const Bond_& req) { return MethodValue_{"Exact", "Bond", 0, req.amount_ * req.df_, {}}; };
    const PricingEngine_<Bond_> first{"first", 1, [](const Bond_&) { return PricingMethod_{"Exact", "Bond", 0, ""}; }, analytic};
    registry.Register(first);
    registry.Register({"second", 1, first.inspect_, analytic});
    registry.Register({"callable", 2, [](const Bond_&) { return PricingMethod_{"Tree", "Tree", 1, "No call dates"}; }, analytic});
    ASSERT_EQ(registry.Select(bond).Id(), "first");
    ASSERT_DOUBLE_EQ(registry.Value(bond).price_, 98.0);
    ASSERT_THROW(registry.Register(first), Exception_);
}

TEST(PricingRegistryTest, TestNoFallbackOnBadResultsOrExecutionFailure) {
    const auto request = European();
    auto registry = MakePricingRegistry();
    auto inspect = [](const PricingRequest_&) { return PricingMethod_{"Analytic", "Desk", 0, ""}; };
    ASSERT_THROW(registry.Register({"missing", 50, inspect, {}}), Exception_);
    ASSERT_THROW(registry.Register({"", 50, inspect, ValueByPricingMethod}), Exception_);
    MethodValue_ answer{"Analytic", "Other", 0, 5.0, {}};
    registry.Register({"desk", 50, inspect, [&](const PricingRequest_&) { return answer; }});
    ASSERT_THROW((void)registry.Value(request), Exception_);
    answer.engine_ = "Desk";
    answer.risks_["Delta"] = std::numeric_limits<double>::infinity();
    ASSERT_THROW((void)registry.Value(request), Exception_);
    registry.Register({"failed", 60, inspect, [](const PricingRequest_&) -> MethodValue_ { THROW("Numerical failure"); }});
    ASSERT_THROW((void)registry.Value(request), Exception_);
}

TEST(PricingRegistryTest, TestPlanOutlivesRegistryAndDetectsChangedEngineOrEligibility) {
    auto request = European();
    request.method_ = "MonteCarlo";
    const auto plan = MakePricingRegistry().Select(request);
    ASSERT_EQ(plan.Method().engine_, "BlackScholesMC");
    std::get<EquityVanilla_>(request.contract_).exerciseDates_.push_back(Date_(2028, 9, 28));
    ASSERT_THROW((void)plan.Value(request), Exception_);
    request.method_.clear();
    const auto pde = MakePricingRegistry().Select(request);
    ASSERT_EQ(pde.Method().engine_, "EarlyExercisePDE");
    request.pde_.maxWorkUnits_ = 1;
    ASSERT_THROW((void)pde.Value(request), Exception_);
    ASSERT_THROW((void)MakePricingRegistry().Value(request), Exception_);
}
