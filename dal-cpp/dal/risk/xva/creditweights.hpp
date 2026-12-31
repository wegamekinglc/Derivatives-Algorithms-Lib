#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <type_traits>

#include <dal/curve/survival.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/operators.hpp>
#include <dal/math/vectors.hpp>
#include <dal/platform/consts.hpp>
#include <dal/platform/platform.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/time/date.hpp>
#include <dal/utilities/exceptions.hpp>

/*IF--------------------------------------------------------------------------
enumeration DefaultWeightMode
    Default probability weighting model for bilateral CVA and DVA
switchable
alternative Unilateral
alternative BilateralFirstToDefault
-IF-------------------------------------------------------------------------*/

namespace Dal {
#include <dal/auto/MG_DefaultWeightMode_enum.hpp>

    namespace Xva {
        struct PathwiseCreditWeights_ {
            // Flat layout: [path * nIntervals + interval], where nIntervals = defaultGrid.size() - 1.
            // Entry (p, k) is P(tau in (t_k, t_{k+1}] | path p) before multiplying by LGD = (1 - recovery).
            Vector_<> counterpartyIntervalProb_;
            Vector_<> ownIntervalProb_;

            void Validate(size_t numPaths, size_t numIntervals) const;

            void ValidateMarginalSurvival(const std::optional<SurvivalCurve_>& counterpartyTarget,
                                          const std::optional<SurvivalCurve_>& ownTarget,
                                          const Vector_<Date_>& defaultGrid,
                                          double tolerance = 1e-6) const;
        };

        namespace CreditWeightsDetail {
            inline void AppendInteriorPillars(const Vector_<Date_>& pillars, const Date_& a, const Date_& b, Vector_<Date_>* knots) {
                for (const auto& d : pillars)
                    if (a < d && d < b)
                        knots->push_back(d);
            }

            inline Vector_<Date_> CollectSubIntervalKnots(const Date_& a,
                                                          const Date_& b,
                                                          const Vector_<Date_>& partyPillars,
                                                          const Vector_<Date_>& otherPillars) {
                Vector_<Date_> knots{a, b};
                AppendInteriorPillars(partyPillars, a, b, &knots);
                AppendInteriorPillars(otherPillars, a, b, &knots);
                std::sort(knots.begin(), knots.end());
                knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
                return knots;
            }

            template <class T_>
            T_ SubIntervalFirstToDefaultProb(const Tape::SurvivalCurve_<T_>& party,
                                             const Tape::SurvivalCurve_<T_>& otherParty,
                                             const Date_& u0,
                                             const Date_& u1) {
                const double dt = (u1 - u0) / DAYS_PER_YEAR;
                const T_ hParty = party.HazardRate(u1);
                const T_ hOther = otherParty.HazardRate(u1);
                const T_ hSum = hParty + hOther;
                const T_ s0 = party.Survival(u0) * otherParty.Survival(u0);
                const T_ smallLimit = s0 * hParty * dt * (T_(1.0) - T_(0.5 * dt) * hSum);
                if constexpr (std::is_same_v<T_, AAD::Jit::RecordNumber_>) {
                    const T_ s1 = party.Survival(u1) * otherParty.Survival(u1);
                    const T_ safeDenom = AAD::Jit::Select(hSum > 1e-12, hSum, T_(1.0));
                    const T_ exactProb = (hParty / safeDenom) * (s0 - s1);
                    return AAD::Jit::Select(hSum > 1e-12, exactProb, smallLimit);
                } else {
                    if (AAD::Value(hSum) > 1e-12) {
                        const T_ s1 = party.Survival(u1) * otherParty.Survival(u1);
                        return (hParty / hSum) * (s0 - s1);
                    }
                    return smallLimit;
                }
            }

            template <class T_>
            Vector_<T_> ComputeUnilateralProbs(const Tape::SurvivalCurve_<T_>& party, const Vector_<Date_>& defaultGrid) {
                const size_t m = defaultGrid.size();
                Vector_<T_> probs;
                probs.reserve(m - 1);
                for (size_t k = 1; k < m; ++k)
                    probs.push_back(party.DefaultProbability(defaultGrid[k - 1], defaultGrid[k]));
                return probs;
            }

            template <class T_>
            Vector_<T_> ComputeBilateralFtdProbs(const Tape::SurvivalCurve_<T_>& party,
                                                 const Tape::SurvivalCurve_<T_>& otherParty,
                                                 const Vector_<Date_>& defaultGrid) {
                REQUIRE(party.ValuationDate() == otherParty.ValuationDate(),
                        "InvalidDefaultWeightMode: party and otherParty survival curve valuation dates differ");
                const size_t m = defaultGrid.size();
                Vector_<T_> probs;
                probs.reserve(m - 1);
                for (size_t k = 1; k < m; ++k) {
                    const auto knots =
                        CollectSubIntervalKnots(defaultGrid[k - 1], defaultGrid[k], party.PillarDates(), otherParty.PillarDates());
                    T_ intervalProb(0.0);
                    for (size_t s = 1; s < knots.size(); ++s)
                        intervalProb += SubIntervalFirstToDefaultProb(party, otherParty, knots[s - 1], knots[s]);
                    probs.push_back(intervalProb);
                }
                return probs;
            }
        } // namespace CreditWeightsDetail

        // Computes exact piecewise-constant interval default probabilities (before LGD) for one party:
        // - Unilateral: S_party(t_{k-1}) - S_party(t_k)
        // - BilateralFirstToDefault: integral_{t_{k-1}}^{t_k} lambda_party(u) * S_party(u) * S_other(u) du,
        //   evaluated analytically across the union of both curves' hazard pillar dates.
        template <class T_>
        [[nodiscard]] Vector_<T_> ComputeIntervalDefaultProbabilities(const Tape::SurvivalCurve_<T_>& party,
                                                                      const Tape::SurvivalCurve_<T_>* otherParty,
                                                                      const Vector_<Date_>& defaultGrid,
                                                                      DefaultWeightMode_ mode) {
            REQUIRE(mode != DefaultWeightMode_::Value_::_NOT_SET, "InvalidDefaultWeightMode: mode must be set");
            if (defaultGrid.size() < 2)
                return {};
            if (mode == DefaultWeightMode_::Value_::Unilateral || otherParty == nullptr)
                return CreditWeightsDetail::ComputeUnilateralProbs(party, defaultGrid);
            return CreditWeightsDetail::ComputeBilateralFtdProbs(party, *otherParty, defaultGrid);
        }

        // Builds calibrated factor-coupled WWR pathwise default probabilities for one chunk / full path set:
        //   lambda_{p, k} = lambda_base(k) * exp(beta^T X_p(t_k) - alpha_k),
        // where alpha_k is calibrated per interval so mean_p P(tau in (t_{k-1}, t_k] | path p) == S_target(t_{k-1}) - S_target(t_k).
        [[nodiscard]] Vector_<> BuildFactorCoupledWwrIntervalProbs(const GsrPathChunk_& chunk,
                                                                   const GsrPathEngine_& engine,
                                                                   const Vector_<Date_>& defaultGrid,
                                                                   const SurvivalCurve_& targetSurvival,
                                                                   const Vector_<>& factorLoadingsBeta);
    } // namespace Xva
} // namespace Dal
