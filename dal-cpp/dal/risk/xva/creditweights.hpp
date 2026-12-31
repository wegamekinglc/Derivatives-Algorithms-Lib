#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <type_traits>

#include <dal/curve/survival.hpp>
#include <dal/math/aad/aad.hpp>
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
            const size_t m = defaultGrid.size();
            if (m < 2)
                return {};
            if (mode == DefaultWeightMode_::Value_::Unilateral || otherParty == nullptr) {
                Vector_<T_> probs;
                probs.reserve(m - 1);
                for (size_t k = 1; k < m; ++k)
                    probs.push_back(party.DefaultProbability(defaultGrid[k - 1], defaultGrid[k]));
                return probs;
            }

            REQUIRE(party.ValuationDate() == otherParty->ValuationDate(),
                    "InvalidDefaultWeightMode: party and otherParty survival curve valuation dates differ");
            const Date_ valDate = party.ValuationDate();

            Vector_<T_> probs;
            probs.reserve(m - 1);
            for (size_t k = 1; k < m; ++k) {
                const Date_ a = defaultGrid[k - 1];
                const Date_ b = defaultGrid[k];
                Vector_<Date_> knots{a, b};
                for (const auto& d : party.PillarDates())
                    if (a < d && d < b)
                        knots.push_back(d);
                for (const auto& d : otherParty->PillarDates())
                    if (a < d && d < b)
                        knots.push_back(d);
                std::sort(knots.begin(), knots.end());
                knots.erase(std::unique(knots.begin(), knots.end()), knots.end());

                T_ intervalProb(0.0);
                for (size_t s = 1; s < knots.size(); ++s) {
                    const Date_ u0 = knots[s - 1];
                    const Date_ u1 = knots[s];
                    const double dt = (u1 - u0) / DAYS_PER_YEAR;
                    // On (u0, u1], both hazard rates are constant and equal to their value at u1.
                    const T_ hParty = party.HazardRate(u1);
                    const T_ hOther = otherParty->HazardRate(u1);
                    const T_ hSum = hParty + hOther;
                    const T_ s0 = party.Survival(u0) * otherParty->Survival(u0);
                    const double hSumVal = AAD::Value(hSum);
                    if (hSumVal > 1e-12) {
                        const T_ s1 = party.Survival(u1) * otherParty->Survival(u1);
                        intervalProb += (hParty / hSum) * (s0 - s1);
                    } else {
                        // Small-hazard limit: int hParty * exp(-hSum * u) du = hParty * dt * (1 - 0.5 * hSum * dt).
                        intervalProb += s0 * hParty * dt * (T_(1.0) - T_(0.5 * dt) * hSum);
                    }
                }
                probs.push_back(intervalProb);
            }
            return probs;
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
