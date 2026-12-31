#include <dal/platform/platform.hpp>

#include <cmath>

#include <dal/curve/survival.hpp>

namespace Dal {
    void ValidateHazardPillars(const Date_& valuationDate, const Vector_<HazardPillar_>& pillars) {
        REQUIRE(valuationDate.IsValid(), "Invalid valuation date");
        REQUIRE(!pillars.empty(), "Expected at least one hazard pillar");
        Date_ previous = valuationDate;
        for (const auto& pillar : pillars) {
            REQUIRE(pillar.through_.IsValid() && pillar.through_ > previous && std::isfinite(pillar.hazard_) && pillar.hazard_ >= 0.0,
                    "Invalid hazard pillar");
            previous = pillar.through_;
        }
    }
} // namespace Dal
