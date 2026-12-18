#include <dal-public/src/pricingregistry.hpp>

namespace Dal {
    namespace {
        PricingEngine_<PricingRequest_> BuiltIn(const String_& name, int priority) {
            auto inspect = [name](const PricingRequest_& request) {
                for (const auto& candidate : InspectPricingMethods(request))
                    if (candidate.method_ == name)
                        return candidate;
                THROW("Missing built-in pricing method " + name);
            };
            auto price = [name](PricingRequest_ request) {
                request.method_ = name;
                return ValueByPricingMethod(request);
            };
            return {name, priority, inspect, price};
        }
    } // namespace

    PricingRegistry_<PricingRequest_> MakePricingRegistry() {
        PricingRegistry_<PricingRequest_> registry;
        registry.Register(BuiltIn("Analytic", 30));
        registry.Register(BuiltIn("PDE", 20));
        registry.Register(BuiltIn("MonteCarlo", 10));
        return registry;
    }
} // namespace Dal
