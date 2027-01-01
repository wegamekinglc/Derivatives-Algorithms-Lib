#pragma once

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <utility>

#include <dal/platform/platform.hpp>

#include <dal/math/aad/aad.hpp>
#include <dal/math/operators.hpp>
#include <dal/math/vectors.hpp>
#include <dal/platform/consts.hpp>
#include <dal/time/date.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    struct HazardPillar_ {
        Date_ through_;
        double hazard_;
    };

    void ValidateHazardPillars(const Date_& valuationDate, const Vector_<HazardPillar_>& pillars);

    namespace Tape {
        template <class T_> class SurvivalCurve_ {
            Date_ valuationDate_;
            Vector_<Date_> pillarDates_;
            Vector_<double> pillarTimes_;
            Vector_<T_> hazards_;

            static T_ ExpNeg(const T_& value) {
                if constexpr (std::is_same_v<T_, double>)
                    return std::exp(-value);
                else
                    return Dal::exp(-value);
            }

            void Validate() const {
                REQUIRE(valuationDate_.IsValid(), "InvalidSurvivalCurve: invalid valuation date");
                REQUIRE(!pillarDates_.empty() && pillarDates_.size() == hazards_.size(),
                        "InvalidSurvivalCurve: pillar dates and hazards must be non-empty and match in size");
                Date_ previous = valuationDate_;
                for (size_t i = 0; i < pillarDates_.size(); ++i) {
                    const double h = AAD::Value(hazards_[i]);
                    REQUIRE(pillarDates_[i].IsValid() && pillarDates_[i] > previous && std::isfinite(h) && h >= 0.0,
                            "InvalidSurvivalCurve: pillar dates must increase and hazards must be finite and non-negative");
                    previous = pillarDates_[i];
                }
            }

            void BuildTimes() {
                pillarTimes_.Resize(pillarDates_.size());
                for (size_t i = 0; i < pillarDates_.size(); ++i)
                    pillarTimes_[i] = (pillarDates_[i] - valuationDate_) / DAYS_PER_YEAR;
            }

        public:
            SurvivalCurve_(const Date_& valuationDate, Vector_<Date_> pillarDates, Vector_<T_> hazards)
                : valuationDate_(valuationDate), pillarDates_(std::move(pillarDates)), hazards_(std::move(hazards)) {
                Validate();
                BuildTimes();
            }

            SurvivalCurve_(const Date_& valuationDate, const Vector_<HazardPillar_>& pillars) : valuationDate_(valuationDate) {
                ValidateHazardPillars(valuationDate, pillars);
                pillarDates_.reserve(pillars.size());
                hazards_.reserve(pillars.size());
                for (const auto& pillar : pillars) {
                    pillarDates_.push_back(pillar.through_);
                    hazards_.push_back(T_(pillar.hazard_));
                }
                BuildTimes();
            }

            [[nodiscard]] static SurvivalCurve_ Flat(const Date_& valuationDate, const T_& hazardRate, int anchorDays = 365) {
                REQUIRE(anchorDays > 0, "InvalidSurvivalCurve: anchorDays must be positive");
                return SurvivalCurve_(valuationDate, Vector_<Date_>{valuationDate.AddDays(anchorDays)}, Vector_<T_>{hazardRate});
            }

            [[nodiscard]] const Date_& ValuationDate() const { return valuationDate_; }
            [[nodiscard]] const Vector_<Date_>& PillarDates() const { return pillarDates_; }
            [[nodiscard]] const Vector_<double>& PillarTimes() const { return pillarTimes_; }
            [[nodiscard]] const Vector_<T_>& Hazards() const { return hazards_; }

            [[nodiscard]] Vector_<HazardPillar_> Pillars() const {
                Vector_<HazardPillar_> result;
                result.reserve(pillarDates_.size());
                for (size_t i = 0; i < pillarDates_.size(); ++i)
                    result.push_back({pillarDates_[i], AAD::Value(hazards_[i])});
                return result;
            }

            [[nodiscard]] T_ CumulativeHazard(double yearFraction) const {
                REQUIRE(std::isfinite(yearFraction) && yearFraction >= 0.0, "InvalidSurvivalCurve: year fraction must be finite and non-negative");
                if (yearFraction == 0.0)
                    return T_(0.0);
                T_ total(0.0);
                double previous = 0.0;
                for (size_t i = 0; i < pillarTimes_.size(); ++i) {
                    const double stop = std::min(yearFraction, pillarTimes_[i]);
                    if (stop > previous)
                        total += hazards_[i] * (stop - previous);
                    previous = stop;
                    if (yearFraction <= pillarTimes_[i])
                        return total;
                }
                total += hazards_.back() * (yearFraction - previous);
                return total;
            }

            [[nodiscard]] T_ CumulativeHazard(const Date_& date) const {
                REQUIRE(date.IsValid() && date >= valuationDate_, "InvalidSurvivalCurve: date precedes valuation date");
                return CumulativeHazard((date - valuationDate_) / DAYS_PER_YEAR);
            }

            [[nodiscard]] T_ Survival(double yearFraction) const { return ExpNeg(CumulativeHazard(yearFraction)); }
            [[nodiscard]] T_ Survival(const Date_& date) const { return ExpNeg(CumulativeHazard(date)); }

            [[nodiscard]] T_ DefaultProbability(double fromYears, double toYears) const {
                REQUIRE(std::isfinite(fromYears) && std::isfinite(toYears) && fromYears >= 0.0 && toYears >= fromYears,
                        "InvalidSurvivalCurve: invalid default interval");
                return Survival(fromYears) - Survival(toYears);
            }

            [[nodiscard]] T_ DefaultProbability(const Date_& from, const Date_& to) const {
                REQUIRE(from.IsValid() && to.IsValid() && from >= valuationDate_ && to >= from,
                        "InvalidSurvivalCurve: invalid default date interval");
                return Survival(from) - Survival(to);
            }

            [[nodiscard]] T_ HazardRate(double yearFraction) const {
                REQUIRE(std::isfinite(yearFraction) && yearFraction >= 0.0, "InvalidSurvivalCurve: year fraction must be finite and non-negative");
                for (size_t i = 0; i < pillarTimes_.size(); ++i)
                    if (yearFraction <= pillarTimes_[i])
                        return hazards_[i];
                return hazards_.back();
            }

            [[nodiscard]] T_ HazardRate(const Date_& date) const {
                REQUIRE(date.IsValid() && date >= valuationDate_, "InvalidSurvivalCurve: date precedes valuation date");
                return HazardRate((date - valuationDate_) / DAYS_PER_YEAR);
            }
        };
    } // namespace Tape

    using SurvivalCurve_ = Tape::SurvivalCurve_<double>;
} // namespace Dal
