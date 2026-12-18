#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>
#include <vector>

#include <dal-public/src/pricingmethods.hpp>

namespace Dal {
    template <class Request_> struct PricingEngine_ {
        String_ id_;
        int priority_;
        std::function<PricingMethod_(const Request_&)> inspect_;
        std::function<MethodValue_(const Request_&)> price_;
    };

    struct PricingCandidate_ {
        String_ id_;
        int priority_;
        PricingMethod_ candidate_;
    };

    template <class Request_> class PricingRegistry_ {
        std::vector<PricingEngine_<Request_>> engines_;

        static PricingMethod_ InspectOne(const PricingEngine_<Request_>& engine, const Request_& request) {
            REQUIRE(request.riskOrder_ >= 0, "Negative risk order");
            auto method = engine.inspect_(request);
            REQUIRE(!method.method_.empty() && !method.engine_.empty() && method.maxRiskOrder_ >= 0, "Invalid pricing descriptor for " + engine.id_);
            if (method.reason_.empty() && request.riskOrder_ > method.maxRiskOrder_)
                method.reason_ = "Risk order exceeds engine limit for " + engine.id_;
            if (method.reason_.empty() && !request.method_.empty() && request.method_ != method.method_)
                method.reason_ = "Method excluded by request for " + engine.id_;
            return method;
        }

        static MethodValue_ Run(const PricingEngine_<Request_>& engine, const PricingMethod_& method, const Request_& request) {
            auto value = engine.price_(request);
            REQUIRE(value.method_ == method.method_ && value.engine_ == method.engine_ && value.riskOrder_ == request.riskOrder_,
                    "Pricing result does not match selection for " + engine.id_);
            REQUIRE(std::isfinite(value.price_), "Nonfinite price from " + engine.id_);
            for (const auto& risk : value.risks_)
                REQUIRE(std::isfinite(risk.second), "Nonfinite risk " + risk.first + " from " + engine.id_);
            return value;
        }

        template <class Action_> auto FirstEligible(const Request_& request, const Action_& action) const {
            String_ reasons;
            for (const auto& engine : engines_) {
                auto method = InspectOne(engine, request);
                if (method.reason_.empty())
                    return action(engine, method);
                reasons += " [" + engine.id_ + "] " + method.reason_;
            }
            THROW("No eligible registered pricing engine" + reasons);
        }

    public:
        class Plan_ {
            friend class PricingRegistry_;
            PricingEngine_<Request_> engine_;
            PricingMethod_ method_;
            int order_;

            Plan_(const PricingEngine_<Request_>& engine, const PricingMethod_& method, int order)
                : engine_(engine), method_(method), order_(order) {}

        public:
            [[nodiscard]] const String_& Id() const { return engine_.id_; }
            [[nodiscard]] const PricingMethod_& Method() const { return method_; }

            [[nodiscard]] MethodValue_ Value(const Request_& request) const {
                REQUIRE(request.riskOrder_ == order_, "Risk order differs from the selected plan");
                const auto checked = InspectOne(engine_, request);
                REQUIRE(checked.reason_.empty(), checked.reason_);
                REQUIRE(checked.method_ == method_.method_ && checked.engine_ == method_.engine_, "Selected pricing engine changed on replay");
                return Run(engine_, method_, request);
            }
        };

        void Register(PricingEngine_<Request_> engine) {
            REQUIRE(!engine.id_.empty() && engine.inspect_ && engine.price_, "Expected a pricing engine ID, inspector and pricer");
            for (const auto& existing : engines_)
                REQUIRE(existing.id_ != engine.id_, "Duplicate pricing engine ID " + engine.id_);
            const auto pos = std::find_if(engines_.begin(), engines_.end(), [&](const auto& row) { return row.priority_ < engine.priority_; });
            engines_.insert(pos, std::move(engine));
        }

        [[nodiscard]] Vector_<PricingCandidate_> Inspect(const Request_& request) const {
            Vector_<PricingCandidate_> entries;
            for (const auto& engine : engines_)
                entries.push_back({engine.id_, engine.priority_, InspectOne(engine, request)});
            return entries;
        }

        [[nodiscard]] Plan_ Select(const Request_& request) const {
            return FirstEligible(request, [&](const auto& engine, const auto& method) { return Plan_(engine, method, request.riskOrder_); });
        }

        [[nodiscard]] MethodValue_ Value(const Request_& request) const {
            return FirstEligible(request, [&](const auto& engine, const auto& method) { return Run(engine, method, request); });
        }
    };

    [[nodiscard]] PricingRegistry_<PricingRequest_> MakePricingRegistry();
} // namespace Dal
