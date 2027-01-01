#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>

#include <dal/risk/xva/creditweights.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
#include <dal/auto/MG_DefaultWeightMode_enum.inc>

    namespace Xva {
        namespace {
            void ValidatePartyProbs(const Vector_<>& probs, size_t numPaths, size_t numIntervals, const char* label) {
                REQUIRE(probs.size() == numPaths * numIntervals,
                        String_("InvalidPathwiseCreditWeights: ") + label + " size mismatch");
                for (size_t p = 0; p < numPaths; ++p) {
                    double sumProb = 0.0;
                    for (size_t k = 0; k < numIntervals; ++k) {
                        const double q = probs[p * numIntervals + k];
                        REQUIRE(std::isfinite(q) && q >= -1e-15 && q <= 1.0 + 1e-12,
                                String_("InvalidPathwiseCreditWeights: ") + label + " interval probability out of [0, 1]");
                        sumProb += q;
                    }
                    REQUIRE(sumProb <= 1.0 + 1e-9, String_("InvalidPathwiseCreditWeights: ") + label + " cumulative default probability exceeds 1");
                }
            }

            void ValidatePartyMarginal(const Vector_<>& probs,
                                       const SurvivalCurve_& target,
                                       const Vector_<Date_>& defaultGrid,
                                       double tolerance,
                                       const char* label) {
                const size_t nIntervals = defaultGrid.size() - 1;
                const size_t nPaths = probs.size() / nIntervals;
                for (size_t k = 0; k < nIntervals; ++k) {
                    double sum = 0.0;
                    for (size_t p = 0; p < nPaths; ++p)
                        sum += probs[p * nIntervals + k];
                    const double mean = sum / static_cast<double>(nPaths);
                    const double expected = target.DefaultProbability(defaultGrid[k], defaultGrid[k + 1]);
                    REQUIRE(std::abs(mean - expected) <= tolerance,
                            String_("MarginalSurvivalMismatch: ") + label + " pathwise default probabilities do not match target survival curve");
                }
            }
            double MeanNextSurvival(const Vector_<double>& surv, const Vector_<double>& rawScale, double dt, double c) {
                double sum = 0.0;
                for (size_t p = 0; p < surv.size(); ++p)
                    sum += surv[p] * std::exp(-c * rawScale[p] * dt);
                return sum / static_cast<double>(surv.size());
            }

            double SolveWwrMultiplier(const Vector_<double>& surv, const Vector_<double>& rawScale, double dt, double targetSNext) {
                const double sCurrMean = MeanNextSurvival(surv, rawScale, dt, 0.0);
                if (targetSNext >= sCurrMean - 1e-15 || dt <= 0.0)
                    return 0.0;
                double lo = 0.0;
                double hi = std::max(1e-4, -std::log(std::max(targetSNext / sCurrMean, 1e-12)) / dt);
                while (MeanNextSurvival(surv, rawScale, dt, hi) > targetSNext && hi < 1e6)
                    hi *= 2.0;
                for (int iter = 0; iter < 80; ++iter) {
                    const double mid = 0.5 * (lo + hi);
                    if (MeanNextSurvival(surv, rawScale, dt, mid) > targetSNext)
                        lo = mid;
                    else
                        hi = mid;
                }
                return 0.5 * (lo + hi);
            }

            void FillFactorScales(const GsrPathChunk_& chunk, size_t simIdx, const Vector_<>& beta, Vector_<double>* rawScale) {
                const size_t nFactors = beta.size();
                for (size_t p = 0; p < chunk.pathCount_; ++p) {
                    const double* state = chunk.State(p, simIdx);
                    double dot = 0.0;
                    for (size_t f = 0; f < nFactors; ++f)
                        dot += beta[f] * state[f];
                    (*rawScale)[p] = std::exp(std::clamp(dot, -20.0, 20.0));
                }
            }
        } // namespace

        void PathwiseCreditWeights_::Validate(size_t numPaths, size_t numIntervals) const {
            REQUIRE(numPaths > 0, "InvalidPathwiseCreditWeights: numPaths must be positive");
            if (!counterpartyIntervalProb_.empty())
                ValidatePartyProbs(counterpartyIntervalProb_, numPaths, numIntervals, "counterparty");
            if (!ownIntervalProb_.empty())
                ValidatePartyProbs(ownIntervalProb_, numPaths, numIntervals, "own");
        }

        void PathwiseCreditWeights_::ValidateMarginalSurvival(const std::optional<SurvivalCurve_>& counterpartyTarget,
                                                              const std::optional<SurvivalCurve_>& ownTarget,
                                                              const Vector_<Date_>& defaultGrid,
                                                              double tolerance) const {
            REQUIRE(defaultGrid.size() >= 2 && std::isfinite(tolerance) && tolerance >= 0.0,
                    "InvalidPathwiseCreditWeights: invalid defaultGrid or tolerance");
            if (!counterpartyIntervalProb_.empty() && counterpartyTarget.has_value())
                ValidatePartyMarginal(counterpartyIntervalProb_, *counterpartyTarget, defaultGrid, tolerance, "counterparty");
            if (!ownIntervalProb_.empty() && ownTarget.has_value())
                ValidatePartyMarginal(ownIntervalProb_, *ownTarget, defaultGrid, tolerance, "own");
        }

        Vector_<> BuildFactorCoupledWwrIntervalProbs(const GsrPathChunk_& chunk,
                                                     const GsrPathEngine_& engine,
                                                     const Vector_<Date_>& defaultGrid,
                                                     const SurvivalCurve_& targetSurvival,
                                                     const Vector_<>& factorLoadingsBeta) {
            const size_t nPaths = chunk.pathCount_;
            REQUIRE(defaultGrid.size() >= 2, "InvalidWwrInput: defaultGrid must contain at least 2 dates");
            REQUIRE(factorLoadingsBeta.size() == engine.NumFactors(), "InvalidWwrInput: beta size must match GSR factor count");
            const size_t nIntervals = defaultGrid.size() - 1;
            Vector_<> out(nPaths * nIntervals, 0.0);
            if (nPaths == 0)
                return out;

            Vector_<double> surv(nPaths, 1.0);
            Vector_<double> rawScale(nPaths, 1.0);
            for (size_t k = 0; k < nIntervals; ++k) {
                const double dt = (defaultGrid[k + 1] - defaultGrid[k]) / DAYS_PER_YEAR;
                const double targetSNext = targetSurvival.Survival(defaultGrid[k + 1]);
                FillFactorScales(chunk, engine.DateIndex(defaultGrid[k + 1]), factorLoadingsBeta, &rawScale);
                const double c = SolveWwrMultiplier(surv, rawScale, dt, targetSNext);
                for (size_t p = 0; p < nPaths; ++p) {
                    const double sNext = surv[p] * std::exp(-c * rawScale[p] * dt);
                    out[p * nIntervals + k] = std::max(0.0, surv[p] - sNext);
                    surv[p] = sNext;
                }
            }
            return out;
        }
    } // namespace Xva
} // namespace Dal
