#include <algorithm>
#include <array>
#include <type_traits>
#include <utility>

#include <dal/math/pde/pdegrid.hpp>
#include <dal/math/pde/thetascheme.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/utilities/exceptions.hpp>
#include <dal/utilities/numerics.hpp>

namespace Dal::PDE {
    namespace {
        void RequireOneDimensionalGrid(const Vector_<CoordinateVector_>& xPoints) {
            REQUIRE(xPoints.size() == 1, "ThetaScheme_ supports exactly one spatial dimension");
        }

        void RequireIncreasingGrid(const Vector_<>& x) {
            REQUIRE(x.size() >= 3, "operator builder requires at least 3 strictly increasing locations");
            for (int i = 1; i < static_cast<int>(x.size()); ++i)
                REQUIRE(x[i - 1] < x[i], "operator builder requires at least 3 strictly increasing locations");
        }

        bool SameGrid(const CoordinateVector_& lhs, const CoordinateVector_& rhs) {
            return lhs.yLow_ == rhs.yLow_ && lhs.yHigh_ == rhs.yHigh_ && lhs.n_ == rhs.n_ && lhs.yToX_.get() == rhs.yToX_.get();
        }

        bool ScalarIndependent(const ScalarCoeff_& coeff) { return !coeff.XDependence().any(); }

        bool VectorIndependent(const VectorCoeff_& coeff) {
            for (const auto& dep : coeff.XDependence())
                if (dep.any())
                    return false;
            return true;
        }

        bool MatrixIndependent(const MatrixCoeff_& coeff) {
            const Matrix_<Coeff_::x_dep_t> dep = coeff.XDependence();
            for (int i = 0; i < dep.Rows(); ++i)
                for (int j = 0; j < dep.Cols(); ++j)
                    if (dep(i, j).any())
                        return false;
            return true;
        }

        struct CoefficientScratch_ {
            Vector_<> where_{0.0};
            Vector_<> muValue_;
            SquareMatrix_<> varValue_{1};
        };

        void SampleAt(const ScalarCoeff_& discounting,
                      const VectorCoeff_& advection,
                      const MatrixCoeff_& diffusion,
                      double x,
                      CoefficientScratch_* scratch,
                      double* r,
                      double* mu,
                      double* var) {
            scratch->where_[0] = x;
            scratch->muValue_.clear();
            discounting.Value(scratch->where_, r);
            advection.Value(scratch->where_, &scratch->muValue_);
            diffusion.Value(scratch->where_, &scratch->varValue_);
            REQUIRE(scratch->muValue_.size() == 1 && scratch->varValue_.Rows() == 1 && scratch->varValue_.Cols() == 1,
                    "advection/diffusion shape must match one spatial dimension");
            *mu = scratch->muValue_[0];
            *var = scratch->varValue_(0, 0);
        }

        void SampleCoefficients(const Vector_<>& x,
                                const ScalarCoeff_& discounting,
                                const VectorCoeff_& advection,
                                const MatrixCoeff_& diffusion,
                                Vector_<>* r,
                                Vector_<>* mu,
                                Vector_<>* var) {
            const int n = static_cast<int>(x.size());
            r->Resize(n);
            mu->Resize(n);
            var->Resize(n);

            double r0 = 0.0;
            double mu0 = 0.0;
            double var0 = 0.0;
            CoefficientScratch_ scratch;
            if (ScalarIndependent(discounting) && VectorIndependent(advection) && MatrixIndependent(diffusion)) {
                SampleAt(discounting, advection, diffusion, x[0], &scratch, &r0, &mu0, &var0);
                r->Fill(r0);
                mu->Fill(mu0);
                var->Fill(var0);
                return;
            }

            for (int i = 0; i < n; ++i)
                SampleAt(discounting, advection, diffusion, x[i], &scratch, &(*r)[i], &(*mu)[i], &(*var)[i]);
        }

        std::array<double, 9>
        ProbeSamples(const Vector_<>& x, const ScalarCoeff_& discounting, const VectorCoeff_& advection, const MatrixCoeff_& diffusion) {
            const int n = static_cast<int>(x.size());
            const int probes[3] = {0, n / 2, n - 1};
            std::array<double, 9> samples{};
            CoefficientScratch_ scratch;
            for (int i = 0; i < 3; ++i)
                SampleAt(discounting, advection, diffusion, x[probes[i]], &scratch, &samples[3 * i], &samples[3 * i + 1], &samples[3 * i + 2]);
            return samples;
        }

        Vector_<> ExtractProbes(const Vector_<>& r, const Vector_<>& mu, const Vector_<>& var) {
            const int n = static_cast<int>(r.size());
            const int probes[3] = {0, n / 2, n - 1};
            Vector_<> samples(9);
            for (int i = 0; i < 3; ++i) {
                samples[3 * i] = r[probes[i]];
                samples[3 * i + 1] = mu[probes[i]];
                samples[3 * i + 2] = var[probes[i]];
            }
            return samples;
        }

        void FactorTridiagonal(const Vector_<>& below,
                               const Vector_<>& diag,
                               const Vector_<>& above,
                               Vector_<>* betaInv,
                               Vector_<>* lowerFactor,
                               Vector_<>* upperFactor) {
            const int n = static_cast<int>(diag.size());
            betaInv->Resize(n);
            lowerFactor->Resize(n - 1);
            upperFactor->Resize(n - 1);
            double gamma = 0.0;
            for (int j = 0; j < n; ++j) {
                const double beta = diag[j] - gamma;
                REQUIRE(!IsZero(beta), "Tri-diagonal decomposition failed");
                const double inv = 1.0 / beta;
                (*betaInv)[j] = inv;
                if (j > 0)
                    (*lowerFactor)[j - 1] = below[j - 1] * inv;
                if (j + 1 < n) {
                    const double up = above[j] * inv;
                    (*upperFactor)[j] = up;
                    gamma = up * below[j];
                }
            }
        }

        void BuildOperators(const Vector_<>& x,
                            const Vector_<>& r,
                            const Vector_<>& mu,
                            const Vector_<>& var,
                            double dt,
                            double theta,
                            Vector_<>* expLower,
                            Vector_<>* expDiag,
                            Vector_<>* expUpper,
                            Vector_<>* impBetaInv,
                            Vector_<>* impLowerFactor,
                            Vector_<>* impUpperFactor) {
            const int n = static_cast<int>(x.size());
            expLower->Resize(n);
            expDiag->Resize(n);
            expUpper->Resize(n);
            (*expLower)[0] = (*expUpper)[0] = (*expLower)[n - 1] = (*expUpper)[n - 1] = 0.0;
            (*expDiag)[0] = (*expDiag)[n - 1] = 1.0;

            Vector_<> impBelow, impDiag, impAbove;
            if (theta > 0.0) {
                impBelow.Resize(n - 1);
                impDiag.Resize(n);
                impAbove.Resize(n - 1);
                impBelow.Fill(0.0);
                impAbove.Fill(0.0);
                impDiag[0] = impDiag[n - 1] = 1.0;
            }
            const double expMult = dt * (1.0 - theta);
            const double impMult = dt * theta;
            for (int i = 1; i < n - 1; ++i) {
                const double dxl = x[i] - x[i - 1];
                const double dxu = x[i + 1] - x[i];
                const double dxm = dxl + dxu;
                const double g0 = mu[i] * (-dxu / (dxl * dxm)) + 0.5 * var[i] * (2.0 / (dxl * dxm));
                const double g1 = mu[i] * ((dxu - dxl) / (dxl * dxu)) + 0.5 * var[i] * (-2.0 / (dxl * dxu)) - r[i];
                const double g2 = mu[i] * (dxl / (dxu * dxm)) + 0.5 * var[i] * (2.0 / (dxu * dxm));
                (*expLower)[i] = expMult * g0;
                (*expDiag)[i] = 1.0 + expMult * g1;
                (*expUpper)[i] = expMult * g2;
                if (theta > 0.0) {
                    impBelow[i - 1] = -impMult * g0;
                    impDiag[i] = 1.0 - impMult * g1;
                    impAbove[i] = -impMult * g2;
                }
            }
            if (theta > 0.0)
                FactorTridiagonal(impBelow, impDiag, impAbove, impBetaInv, impLowerFactor, impUpperFactor);
        }

        void RequireShape(const Cube_<>& values, int n) {
            REQUIRE(values.SizeI() == 1 && values.SizeJ() == 1 && values.SizeK() == n, "value layer must have shape (1, 1, n)");
        }

        void EnsureTargetLayer(Vector_<std::shared_ptr<Cube_<>>>* vals, size_t layer, int n) {
            std::shared_ptr<Cube_<>>& target = (*vals)[layer];
            if (!target || target->SizeI() != 1 || target->SizeJ() != 1 || target->SizeK() != n)
                target = std::make_shared<Cube_<>>(1, 1, n);
        }

        void TargetBoundaries(const Vector_<std::shared_ptr<Cube_<>>>& oldVals,
                              const Vector_<std::shared_ptr<Cube_<>>>& newVals,
                              size_t layer,
                              int n,
                              double* left,
                              double* right) {
            const std::shared_ptr<Cube_<>>& target = newVals[layer];
            if (target && target->SizeI() == 1 && target->SizeJ() == 1 && target->SizeK() == n) {
                *left = (*target)(0, 0, 0);
                *right = (*target)(0, 0, n - 1);
                return;
            }
            *left = (*oldVals[layer])(0, 0, 0);
            *right = (*oldVals[layer])(0, 0, n - 1);
        }

        void SolveTridiagonalInPlace(
            int n, const double* betaInv, const double* lowerFactor, const double* upperFactor, double* dst) noexcept {
            dst[0] *= betaInv[0];
            for (int j = 1; j < n; ++j)
                dst[j] = dst[j] * betaInv[j] - lowerFactor[j - 1] * dst[j - 1];
            for (int j = n - 1; j > 0; --j)
                dst[j - 1] -= upperFactor[j - 1] * dst[j];
        }

        void StepSingleLayer(int n,
                             double theta,
                             const Vector_<>& expLower,
                             const Vector_<>& expDiag,
                             const Vector_<>& expUpper,
                             const Vector_<>& impBetaInv,
                             const Vector_<>& impLowerFactor,
                             const Vector_<>& impUpperFactor,
                             const Cube_<>& srcCube,
                             double leftBoundary,
                             double rightBoundary,
                             Cube_<>* target,
                             Vector_<>* aliasScratch) {
            const double* src = srcCube.SliceBegin(0, 0);
            double* dst = target->SliceBegin(0, 0);
            if (&srcCube == target) {
                aliasScratch->Resize(n);
                std::copy(src, src + n, aliasScratch->begin());
                src = aliasScratch->data();
            }
            const double* eL = expLower.data();
            const double* eD = expDiag.data();
            const double* eU = expUpper.data();
            dst[0] = leftBoundary;
            for (int i = 1; i < n - 1; ++i)
                dst[i] = eD[i] * src[i] + eU[i] * src[i + 1] + eL[i] * src[i - 1];
            dst[n - 1] = rightBoundary;
            if (theta > 0.0)
                SolveTridiagonalInPlace(n, impBetaInv.data(), impLowerFactor.data(), impUpperFactor.data(), dst);
        }
    } // namespace

    ThetaScheme_::ThetaScheme_(double theta) : theta_(theta) { REQUIRE(theta >= 0.0 && theta <= 1.0, "theta must be in [0, 1]"); }

    void ThetaScheme_::Prepare(double dt,
                               const Vector_<CoordinateVector_>& xPoints,
                               const ScalarCoeff_& discounting,
                               const VectorCoeff_& advection,
                               const MatrixCoeff_& diffusion) {
        REQUIRE(dt > 0.0, "Prepare requires dt > 0");
        RequireOneDimensionalGrid(xPoints);

        auto points = xPoints[0];
        auto x = GridLocations(points);
        RequireIncreasingGrid(x);

        Vector_<> r, mu, var;
        SampleCoefficients(x, discounting, advection, diffusion, &r, &mu, &var);
        Vector_<> probeSamples = ExtractProbes(r, mu, var);

        Vector_<> expLower, expDiag, expUpper, impBetaInv, impLowerFactor, impUpperFactor;
        BuildOperators(x, r, mu, var, dt, theta_, &expLower, &expDiag, &expUpper, &impBetaInv, &impLowerFactor, &impUpperFactor);

        // Commit after all potentially throwing preparation steps have succeeded.
        static_assert(std::is_nothrow_swappable_v<CoordinateVector_>);
        std::swap(points_, points);
        x_.Swap(&x);
        probeSamples_.Swap(&probeSamples);
        expLower_.Swap(&expLower);
        expDiag_.Swap(&expDiag);
        expUpper_.Swap(&expUpper);
        impBetaInv_.Swap(&impBetaInv);
        impLowerFactor_.Swap(&impLowerFactor);
        impUpperFactor_.Swap(&impUpperFactor);
        discounting_ = &discounting;
        advection_ = &advection;
        diffusion_ = &diffusion;
        preparedDt_ = dt;
        if (theta_ > 0.0)
            ++decompositions_;
    }

    void ThetaScheme_::operator()(double dt,
                                  const Vector_<CoordinateVector_>& xPoints,
                                  const Vector_<std::shared_ptr<Cube_<>>>& oldVals,
                                  const ScalarCoeff_& discounting,
                                  const VectorCoeff_& advection,
                                  const MatrixCoeff_& diffusion,
                                  Vector_<std::shared_ptr<Cube_<>>>* newVals) const {
        REQUIRE(preparedDt_ > 0.0 && !expDiag_.empty(), "ThetaScheme_ must be Prepared before rolling");
        REQUIRE(dt == preparedDt_, "dt differs from the prepared dt - call Prepare again");
        RequireOneDimensionalGrid(xPoints);
        REQUIRE(SameGrid(xPoints[0], points_), "grid differs from the prepared grid - call Prepare again");
        REQUIRE(&discounting == discounting_ && &advection == advection_ && &diffusion == diffusion_,
                "coefficients differ from those prepared - call Prepare again");
        const auto samples = ProbeSamples(x_, discounting, advection, diffusion);
        REQUIRE(std::equal(samples.begin(), samples.end(), probeSamples_.begin(), probeSamples_.end()),
                "coefficient values differ from those prepared - call Prepare again");
        REQUIRE(!oldVals.empty(), "old_vals must contain at least one value layer");
        REQUIRE(newVals != nullptr, "new_vals must be non-null");

        const int n = static_cast<int>(x_.size());
        for (const auto& layer : oldVals) {
            REQUIRE(layer != nullptr, "old_vals layers must be non-null");
            RequireShape(*layer, n);
        }

        const bool vectorAlias = newVals == &oldVals;
        if (!vectorAlias && newVals->size() != oldVals.size())
            newVals->Resize(oldVals.size());

        Vector_<> aliasScratch;
        for (size_t layer = 0; layer < oldVals.size(); ++layer) {
            double leftBoundary = 0.0, rightBoundary = 0.0;
            TargetBoundaries(oldVals, *newVals, layer, n, &leftBoundary, &rightBoundary);
            EnsureTargetLayer(newVals, layer, n);
            StepSingleLayer(n, theta_, expLower_, expDiag_, expUpper_, impBetaInv_, impLowerFactor_, impUpperFactor_, *oldVals[layer], leftBoundary,
                            rightBoundary, (*newVals)[layer].get(), &aliasScratch);
        }
    }
} // namespace Dal::PDE
