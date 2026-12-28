#include <dal/platform/platform.hpp>

#include <algorithm>
#include <utility>

#include <dal/math/matrix/physicalrowerrorinternal.hpp>
#include <dal/math/pde/sampledthetastep.hpp>

namespace Dal::PDE {
    SampledThetaStepPullback_& SampledThetaStepPullback_::operator=(const SampledThetaStepPullback_& source) {
        if (this != &source) {
            SampledThetaStepPullback_ captured(source);
            *this = std::move(captured);
        }
        return *this;
    }

    namespace {
        using SampledThetaDetail::Product;
        using SampledThetaDetail::Quotient;
        using SampledThetaDetail::Sum;
        constexpr const char* ASSEMBLY_RANGE = "Sampled theta-step assembly loses numerical range";
        constexpr const char* RISK_RANGE = "Sampled theta-step adjoint contraction loses numerical range";

        template <class Values_> void RequireFinite(const Values_& values, const char* message) {
            for (double value : values)
                REQUIRE(std::isfinite(value), message);
        }

        void RequireUnitInterval(double value, const char* message) { REQUIRE(std::isfinite(value) && value >= 0.0 && value <= 1.0, message); }

        void ValidateGrid(const Vector_<>& x) {
            REQUIRE(x.size() >= 3, "Sampled theta-step grid requires at least three locations");
            REQUIRE(x.size() <= static_cast<size_t>(std::numeric_limits<int>::max()), "Sampled theta-step grid exceeds supported matrix dimensions");
            RequireFinite(x, "Sampled theta-step grid locations must be finite");
            for (size_t row = 1; row < x.size(); ++row)
                REQUIRE(x[row] > x[row - 1], "Sampled theta-step grid locations must be strictly increasing");
        }

        void ValidateCoefficients(const SampledThetaStepInputs_& inputs) {
            const size_t rows = inputs.x_.size() - 2;
            REQUIRE(inputs.rates_.size() == rows && inputs.drifts_.size() == rows && inputs.variances_.size() == rows,
                    "Sampled theta-step coefficients require one entry per interior location");
            RequireFinite(inputs.rates_, "Sampled theta-step rates must be finite");
            RequireFinite(inputs.drifts_, "Sampled theta-step drifts must be finite");
            RequireFinite(inputs.variances_, "Sampled theta-step variances must be finite");
            for (double variance : inputs.variances_)
                REQUIRE(variance >= 0.0, "Sampled theta-step variances must be nonnegative");
        }

        void ValidateValues(const SampledThetaStepInputs_& inputs) {
            REQUIRE(static_cast<size_t>(inputs.oldValues_.Rows()) == inputs.x_.size() && inputs.oldValues_.Cols() > 0,
                    "Sampled theta-step old values require grid-size rows and positive layers");
            RequireFinite(inputs.oldValues_, "Sampled theta-step old values must be finite");
            if (inputs.externalBoundaries_[0] || inputs.externalBoundaries_[1] || !inputs.externalValues_.Empty()) {
                REQUIRE(inputs.externalValues_.Rows() == 2 && inputs.externalValues_.Cols() == inputs.oldValues_.Cols(),
                        "Sampled theta-step external values require two rows and the old-value layer count");
            }
            RequireFinite(inputs.externalValues_, "Sampled theta-step external values must be finite");
        }

        void ValidatePolicy(const SampledThetaStepInputs_& inputs, const LinearSolveAccuracyPolicy_& policy, double tolerance) {
            REQUIRE(std::isfinite(inputs.dt_) && inputs.dt_ > 0.0, "Sampled theta-step dt must be finite and positive");
            RequireUnitInterval(inputs.theta_, "Sampled theta-step theta must be finite and in [0,1]");
            RequireUnitInterval(policy.forwardBackwardErrorLimit_, "Sampled theta-step forward backward-error limit must be finite and in [0,1]");
            RequireUnitInterval(policy.transposeBackwardErrorLimit_, "Sampled theta-step transpose backward-error limit must be finite and in [0,1]");
            REQUIRE(std::isfinite(tolerance) && tolerance > 0.0 && tolerance < 1.0,
                    "Sampled theta-step relative pivot tolerance must be finite and strictly between zero and one");
        }

        void RequireErrors(const Vector_<>& errors, double limit, const char* message) {
            for (double error : errors)
                REQUIRE(error <= limit, message);
        }

        bool SafeRange(double value) noexcept {
            const double mag = std::abs(value);
            return mag == 0.0 || (mag >= 0x1p-450 && mag <= 0x1p450);
        }

        template <class Values_> bool AllSafeRange(const Values_& values) noexcept {
            for (double value : values)
                if (!SafeRange(value))
                    return false;
            return true;
        }
        bool AllSafeTriple(double a, double b, double c) noexcept { return SafeRange(a) && SafeRange(b) && SafeRange(c); }

        bool TryFastGeneratorRow(int row,
                                 const SampledThetaStepInputs_& inputs,
                                 Matrix_<>* dx,
                                 Matrix_<>* dxx,
                                 Matrix_<>* generator) noexcept {
            const double* x = inputs.x_.data();
            const double left = x[row + 1] - x[row];
            const double right = x[row + 2] - x[row + 1];
            const double width = left + right;
            if (!AllSafeTriple(left, right, width))
                return false;
            const double invLW = 1.0 / (left * width), invRW = 1.0 / (right * width), invLR = 1.0 / (left * right);
            const double dx0 = -right * invLW, dx1 = (right - left) * invLR, dx2 = left * invRW;
            const double dxx0 = 2.0 * invLW, dxx1 = -2.0 * invLR, dxx2 = 2.0 * invRW;
            if (!AllSafeTriple(dx0, dx1, dx2) || !AllSafeTriple(dxx0, dxx1, dxx2))
                return false;
            const double drift = inputs.drifts_[row], halfVar = 0.5 * inputs.variances_[row];
            const double g0 = drift * dx0 + halfVar * dxx0;
            const double g1 = drift * dx1 + halfVar * dxx1 - inputs.rates_[row];
            const double g2 = drift * dx2 + halfVar * dxx2;
            if (!AllSafeTriple(g0, g1, g2))
                return false;
            (*dx)(row, 0) = dx0;
            (*dx)(row, 1) = dx1;
            (*dx)(row, 2) = dx2;
            (*dxx)(row, 0) = dxx0;
            (*dxx)(row, 1) = dxx1;
            (*dxx)(row, 2) = dxx2;
            (*generator)(row, 0) = g0;
            (*generator)(row, 1) = g1;
            (*generator)(row, 2) = g2;
            return true;
        }

        void CheckedGeneratorRow(int row, const SampledThetaStepInputs_& inputs, Matrix_<>* dx, Matrix_<>* dxx, Matrix_<>* generator) {
            const double* x = inputs.x_.data();
            const double l = Sum(x[row + 1], -x[row], ASSEMBLY_RANGE);
            const double r = Sum(x[row + 2], -x[row + 1], ASSEMBLY_RANGE);
            const double w = Sum(l, r, ASSEMBLY_RANGE);
            const double leftWidth = Product(l, w, ASSEMBLY_RANGE);
            const double rightWidth = Product(r, w, ASSEMBLY_RANGE);
            const double leftRight = Product(l, r, ASSEMBLY_RANGE);
            (*dx)(row, 0) = Quotient(-r, leftWidth, ASSEMBLY_RANGE);
            (*dx)(row, 1) = Quotient(Sum(r, -l, ASSEMBLY_RANGE), leftRight, ASSEMBLY_RANGE);
            (*dx)(row, 2) = Quotient(l, rightWidth, ASSEMBLY_RANGE);
            (*dxx)(row, 0) = Quotient(2.0, leftWidth, ASSEMBLY_RANGE);
            (*dxx)(row, 1) = Quotient(-2.0, leftRight, ASSEMBLY_RANGE);
            (*dxx)(row, 2) = Quotient(2.0, rightWidth, ASSEMBLY_RANGE);
            const double halfVariance = Product(0.5, inputs.variances_[row], ASSEMBLY_RANGE);
            for (int local = 0; local < 3; ++local)
                (*generator)(row, local) = Sum(Product(inputs.drifts_[row], (*dx)(row, local), ASSEMBLY_RANGE),
                                               Product(halfVariance, (*dxx)(row, local), ASSEMBLY_RANGE), ASSEMBLY_RANGE);
            (*generator)(row, 1) = Sum((*generator)(row, 1), -inputs.rates_[row], ASSEMBLY_RANGE);
        }

        void FillFastRhsInterior(int n, int cols, double em, const Matrix_<>& generator, const Matrix_<>& oldValues, Matrix_<>* rhs) noexcept {
            for (int row = 1; row < n - 1; ++row) {
                const double* g = &generator(row - 1, 0);
                const double e0 = em * g[0], e1 = 1.0 + em * g[1], e2 = em * g[2];
                const double* prev = &oldValues(row - 1, 0);
                const double* curr = &oldValues(row, 0);
                const double* next = &oldValues(row + 1, 0);
                double* out = &(*rhs)(row, 0);
                for (int layer = 0; layer < cols; ++layer)
                    out[layer] = e0 * prev[layer] + e1 * curr[layer] + e2 * next[layer];
            }
        }

        void AccumulateAdjointsFastRow(int row,
                                       int cols,
                                       double dt,
                                       double theta,
                                       double em,
                                       const Matrix_<>& generator,
                                       const Matrix_<>& dxMat,
                                       const Matrix_<>& dxxMat,
                                       const Matrix_<>& oldValues,
                                       const Matrix_<>& solution,
                                       const Matrix_<>& lambda,
                                       SampledThetaStepAdjoints_* risk,
                                       double* dtAcc,
                                       double* thetaAcc) noexcept {
            const int cr = row - 1;
            const double oneMinusTheta = 1.0 - theta;
            const double* g = &generator(cr, 0);
            const double* dx = &dxMat(cr, 0);
            const double* dxx = &dxxMat(cr, 0);
            const double e0 = em * g[0], e1 = 1.0 + em * g[1], e2 = em * g[2];
            const double* lam = &lambda(row, 0);
            const double* oP = &oldValues(row - 1, 0);
            const double* oC = &oldValues(row, 0);
            const double* oN = &oldValues(row + 1, 0);
            const double* sP = &solution(row - 1, 0);
            const double* sC = &solution(row, 0);
            const double* sN = &solution(row + 1, 0);
            double* rP = &risk->oldValues_(row - 1, 0);
            double* rC = &risk->oldValues_(row, 0);
            double* rN = &risk->oldValues_(row + 1, 0);
            double dDrift = 0.0, dVar = 0.0, dRate = 0.0;
            for (int layer = 0; layer < cols; ++layer) {
                const double l = lam[layer];
                if (l == 0.0)
                    continue;
                rP[layer] += l * e0;
                rC[layer] += l * e1;
                rN[layer] += l * e2;
                const double pc0 = l * (theta * sP[layer] + oneMinusTheta * oP[layer]);
                const double pc1 = l * (theta * sC[layer] + oneMinusTheta * oC[layer]);
                const double pc2 = l * (theta * sN[layer] + oneMinusTheta * oN[layer]);
                const double gr0 = dt * pc0, gr1 = dt * pc1, gr2 = dt * pc2;
                dDrift += gr0 * dx[0] + gr1 * dx[1] + gr2 * dx[2];
                dVar += 0.5 * (gr0 * dxx[0] + gr1 * dxx[1] + gr2 * dxx[2]);
                dRate -= gr1;
                *dtAcc += pc0 * g[0] + pc1 * g[1] + pc2 * g[2];
                *thetaAcc += dt * l * (g[0] * (sP[layer] - oP[layer]) + g[1] * (sC[layer] - oC[layer]) + g[2] * (sN[layer] - oN[layer]));
            }
            risk->drifts_[cr] += dDrift;
            risk->variances_[cr] += dVar;
            risk->rates_[cr] += dRate;
        }

        void AccumulateAdjointsFastSingleLayer(int n,
                                               int cols,
                                               int layer,
                                               double dt,
                                               double theta,
                                               double em,
                                               const Matrix_<>& generator,
                                               const Matrix_<>& dxMat,
                                               const Matrix_<>& dxxMat,
                                               const Matrix_<>& oldValues,
                                               const Matrix_<>& solution,
                                               const Matrix_<>& lambda,
                                               SampledThetaStepAdjoints_* risk,
                                               double* dtAcc,
                                               double* thetaAcc) noexcept {
            const double oneMinusTheta = 1.0 - theta;
            const double* oldBase = oldValues.Data() + layer;
            const double* solBase = solution.Data() + layer;
            const double* lamBase = lambda.Data() + layer;
            double* riskBase = risk->oldValues_.Data() + layer;
            double dtSum = *dtAcc, thetaSum = *thetaAcc;
            for (int row = 1; row < n - 1; ++row) {
                const double l = lamBase[row * cols];
                if (l == 0.0)
                    continue;
                const int cr = row - 1;
                const double* g = &generator(cr, 0);
                const double* dx = &dxMat(cr, 0);
                const double* dxx = &dxxMat(cr, 0);
                riskBase[(row - 1) * cols] += l * (em * g[0]);
                riskBase[row * cols] += l * (1.0 + em * g[1]);
                riskBase[(row + 1) * cols] += l * (em * g[2]);
                const double oP = oldBase[(row - 1) * cols], oC = oldBase[row * cols], oN = oldBase[(row + 1) * cols];
                const double sP = solBase[(row - 1) * cols], sC = solBase[row * cols], sN = solBase[(row + 1) * cols];
                const double pc0 = l * (theta * sP + oneMinusTheta * oP);
                const double pc1 = l * (theta * sC + oneMinusTheta * oC);
                const double pc2 = l * (theta * sN + oneMinusTheta * oN);
                const double gr0 = dt * pc0, gr1 = dt * pc1, gr2 = dt * pc2;
                risk->drifts_[cr] += gr0 * dx[0] + gr1 * dx[1] + gr2 * dx[2];
                risk->variances_[cr] += 0.5 * (gr0 * dxx[0] + gr1 * dxx[1] + gr2 * dxx[2]);
                risk->rates_[cr] -= gr1;
                dtSum += pc0 * g[0] + pc1 * g[1] + pc2 * g[2];
                thetaSum += dt * l * (g[0] * (sP - oP) + g[1] * (sC - oC) + g[2] * (sN - oN));
            }
            *dtAcc = dtSum;
            *thetaAcc = thetaSum;
        }

        int SingleActiveLayer(int n, int cols, const Matrix_<>& values) noexcept {
            int active = -1;
            for (int c = 0; c < cols; ++c) {
                bool nonzero = false;
                for (int row = 0; row < n; ++row)
                    if (values(row, c) != 0.0) {
                        nonzero = true;
                        break;
                    }
                if (!nonzero)
                    continue;
                if (active >= 0)
                    return -2;
                active = c;
            }
            return active;
        }

        void AccumulateBoundaryAdjointsFast(
            int n, int cols, const std::array<bool, 2>& extBounds, const Matrix_<>& lambda, SampledThetaStepAdjoints_* risk) noexcept {
            for (int layer = 0; layer < cols; ++layer) {
                for (int side = 0; side < 2; ++side) {
                    const int row = side == 0 ? 0 : n - 1;
                    if (extBounds[side])
                        risk->externalValues_(side, layer) = lambda(row, layer);
                    else
                        risk->oldValues_(row, layer) += lambda(row, layer);
                }
            }
        }

        bool CanRunFastAdjoints(double dt,
                                double theta,
                                double em,
                                bool safeGenerator,
                                const Matrix_<>& lambda,
                                const Matrix_<>& oldValues,
                                const Matrix_<>& solution,
                                const Matrix_<>& dx,
                                const Matrix_<>& dxx) noexcept {
            if (!safeGenerator || !AllSafeTriple(dt, theta, 1.0 - theta) || !SafeRange(em))
                return false;
            return AllSafeRange(lambda) && AllSafeRange(oldValues) && AllSafeRange(solution) && AllSafeRange(dx) && AllSafeRange(dxx);
        }
    } // namespace

    SampledThetaStepPullback_::SampledThetaStepPullback_(const SampledThetaStepInputs_& inputs,
                                                         const LinearSolveAccuracyPolicy_& policy,
                                                         double relativePivotTolerance)
        : policy_(policy), dt_(inputs.dt_), theta_(inputs.theta_), implicitMultiplier_(0.0), explicitMultiplier_(0.0),
          externalBoundaries_(inputs.externalBoundaries_) {
        ValidateGrid(inputs.x_);
        ValidateCoefficients(inputs);
        ValidateValues(inputs);
        ValidatePolicy(inputs, policy, relativePivotTolerance);
        implicitMultiplier_ = Product(dt_, theta_, ASSEMBLY_RANGE);
        explicitMultiplier_ = Product(dt_, 1.0 - theta_, ASSEMBLY_RANGE);
        oldValues_ = inputs.oldValues_;
        BuildGenerator(inputs);
        auto rhs = BuildRhs(inputs);
        if (theta_ == 0.0) {
            solution_ = std::move(rhs);
            forwardBackwardErrors_ = Vector_<>(oldValues_.Cols(), 0.0);
        } else {
            BuildFactors(relativePivotTolerance);
            solution_ = factors_.Solve(rhs, false);
            forwardBackwardErrors_ = BackwardErrors(false, rhs, solution_);
        }
        RequireErrors(forwardBackwardErrors_, policy_.forwardBackwardErrorLimit_, "Sampled theta-step forward backward error exceeds its limit");
    }

    void SampledThetaStepPullback_::BuildGenerator(const SampledThetaStepInputs_& inputs) {
        const int rows = inputs.x_.size() - 2;
        dx_ = Matrix_<>(rows, 3);
        dxx_ = Matrix_<>(rows, 3);
        generator_ = Matrix_<>(rows, 3);
        const bool fast = AllSafeRange(inputs.x_) && AllSafeRange(inputs.rates_) && AllSafeRange(inputs.drifts_) && AllSafeRange(inputs.variances_);
        bool allSafe = fast;
        for (int row = 0; row < rows; ++row) {
            if (!fast || !TryFastGeneratorRow(row, inputs, &dx_, &dxx_, &generator_)) {
                allSafe = false;
                CheckedGeneratorRow(row, inputs, &dx_, &dxx_, &generator_);
            }
        }
        safeGenerator_ = allSafe;
    }

    double SampledThetaStepPullback_::ImplicitEntry(int row, int column) const {
        const double identity = row == column ? 1.0 : 0.0;
        if (row == 0 || row == oldValues_.Rows() - 1)
            return identity;
        return Sum(identity, -Product(implicitMultiplier_, generator_(row - 1, column - row + 1), ASSEMBLY_RANGE), ASSEMBLY_RANGE);
    }

    double SampledThetaStepPullback_::ExplicitEntry(int row, int local) const {
        return Sum(local == 1 ? 1.0 : 0.0, Product(explicitMultiplier_, generator_(row - 1, local), ASSEMBLY_RANGE), ASSEMBLY_RANGE);
    }

    void SampledThetaStepPullback_::BuildFactors(double tolerance) {
        const int n = oldValues_.Rows();
        Vector_<> lower(n - 1), diagonal(n), upper(n - 1);
        diagonal[0] = 1.0;
        diagonal[n - 1] = 1.0;
        upper[0] = 0.0;
        lower[n - 2] = 0.0;
        const bool fast = SafeRange(implicitMultiplier_) && safeGenerator_;
        if (fast) {
            const double imp = implicitMultiplier_;
            for (int row = 1; row < n - 1; ++row) {
                const double* g = &generator_(row - 1, 0);
                lower[row - 1] = -imp * g[0];
                diagonal[row] = 1.0 - imp * g[1];
                upper[row] = -imp * g[2];
            }
        } else {
            for (int row = 1; row < n - 1; ++row) {
                lower[row - 1] = ImplicitEntry(row, row - 1);
                diagonal[row] = ImplicitEntry(row, row);
                upper[row] = ImplicitEntry(row, row + 1);
            }
        }
        factors_ = SampledThetaDetail::TridiagonalFactors_(std::move(lower), std::move(diagonal), std::move(upper), tolerance);
    }

    namespace {
        void FillBoundaryRhs(int n,
                             int cols,
                             const std::array<bool, 2>& extBounds,
                             const Matrix_<>& oldValues,
                             const Matrix_<>& extValues,
                             Matrix_<>* rhs) noexcept {
            for (int layer = 0; layer < cols; ++layer) {
                (*rhs)(0, layer) = extBounds[0] ? extValues(0, layer) : oldValues(0, layer);
                (*rhs)(n - 1, layer) = extBounds[1] ? extValues(1, layer) : oldValues(n - 1, layer);
            }
        }
    } // namespace

    Matrix_<> SampledThetaStepPullback_::BuildRhs(const SampledThetaStepInputs_& inputs) const {
        const int n = oldValues_.Rows(), cols = oldValues_.Cols();
        Matrix_<> rhs(n, cols);
        FillBoundaryRhs(n, cols, externalBoundaries_, oldValues_, inputs.externalValues_, &rhs);
        if (SafeRange(explicitMultiplier_) && safeGenerator_ && AllSafeRange(oldValues_)) {
            FillFastRhsInterior(n, cols, explicitMultiplier_, generator_, oldValues_, &rhs);
            return rhs;
        }
        for (int row = 1; row < n - 1; ++row) {
            const double e0 = ExplicitEntry(row, 0), e1 = ExplicitEntry(row, 1), e2 = ExplicitEntry(row, 2);
            for (int layer = 0; layer < cols; ++layer) {
                const double t0 = Product(e0, oldValues_(row - 1, layer), ASSEMBLY_RANGE);
                const double t1 = Product(e1, oldValues_(row, layer), ASSEMBLY_RANGE);
                const double t2 = Product(e2, oldValues_(row + 1, layer), ASSEMBLY_RANGE);
                rhs(row, layer) = Sum(Sum(t0, t1, ASSEMBLY_RANGE), t2, ASSEMBLY_RANGE);
            }
        }
        return rhs;
    }

    namespace {
        FORCE_INLINE double FastCompensatedRowError(double rhs, int count, const double* coeffs, const double* vals) {
            Dal::Detail::CompensatedSum_ residual;
            residual.Add(-rhs);
            double denominator = std::abs(rhs);
            for (int i = 0; i < count; ++i) {
                const double product = coeffs[i] * vals[i];
                const double roundoff = std::fma(coeffs[i], vals[i], -product);
                residual.Add(product);
                residual.Add(roundoff);
                denominator += std::abs(product);
            }
            if (denominator == 0.0)
                return 0.0;
            if (denominator >= 0x1p-400 && denominator <= 0x1p400)
                return std::min(1.0, std::abs(residual.Value()) / denominator);
            return LinearSolveDetail::PhysicalRowBackwardError(
                rhs, count, [&](int i) { return LinearSolveDetail::ScaledProduct_(coeffs[i], vals[i]); });
        }

        void AccumulateRowBackwardErrors(int row,
                                         int n,
                                         int cols,
                                         bool allSafe,
                                         int activeLayer,
                                         const double* coeffs,
                                         const Matrix_<>& rhs,
                                         const Matrix_<>& solution,
                                         Vector_<>* errors) {
            const int begin = std::max(0, row - 1);
            const int count = std::min(n, row + 2) - begin;
            const double* rhsRow = &rhs(row, 0);
            const int first = activeLayer >= 0 ? activeLayer : 0;
            const int end = activeLayer >= 0 ? activeLayer + 1 : cols;
            for (int layer = first; layer < end; ++layer) {
                double vals[3];
                for (int entry = 0; entry < count; ++entry)
                    vals[entry] = solution(begin + entry, layer);
                const double err = allSafe ? FastCompensatedRowError(rhsRow[layer], count, coeffs, vals)
                                           : LinearSolveDetail::PhysicalRowBackwardErrorFast(rhsRow[layer], count, coeffs, vals);
                (*errors)[layer] = std::max((*errors)[layer], err);
            }
        }

        double FastImplicitAt(int r, int c, int n, double imp, const Matrix_<>& generator) noexcept {
            if (r == 0 || r == n - 1)
                return r == c ? 1.0 : 0.0;
            return (r == c ? 1.0 : 0.0) - imp * generator(r - 1, c - r + 1);
        }

        int ActiveBackwardLayer(int n, int cols, const Matrix_<>& rhs, const Matrix_<>& solution) noexcept {
            const int rActive = SingleActiveLayer(n, cols, rhs);
            const int sActive = SingleActiveLayer(n, cols, solution);
            if (rActive == sActive)
                return rActive;
            if (rActive == -1)
                return sActive;
            return sActive == -1 ? rActive : -2;
        }

        void FillFastInteriorCoeffs(int row, int n, bool transpose, double imp, const Matrix_<>& generator, double* coeffs) noexcept {
            if (!transpose) {
                const double* g = &generator(row - 1, 0);
                coeffs[0] = -imp * g[0];
                coeffs[1] = 1.0 - imp * g[1];
                coeffs[2] = -imp * g[2];
                return;
            }
            coeffs[0] = row > 1 ? -imp * generator(row - 2, 2) : 0.0;
            coeffs[1] = 1.0 - imp * generator(row - 1, 1);
            coeffs[2] = row < n - 2 ? -imp * generator(row, 0) : 0.0;
        }
        template <class F_>
        void FillRowCoeffs(
            int row, int n, bool transpose, bool fastImp, double imp, const Matrix_<>& generator, const F_& implicitEntry, double* coeffs) {
            if (fastImp && row > 0 && row < n - 1) {
                FillFastInteriorCoeffs(row, n, transpose, imp, generator, coeffs);
                return;
            }
            const int begin = std::max(0, row - 1);
            const int count = std::min(n, row + 2) - begin;
            for (int entry = 0; entry < count; ++entry) {
                const int r = transpose ? begin + entry : row;
                const int c = transpose ? row : begin + entry;
                coeffs[entry] = fastImp ? FastImplicitAt(r, c, n, imp, generator) : implicitEntry(r, c);
            }
        }
    } // namespace

    Vector_<> SampledThetaStepPullback_::BackwardErrors(bool transpose, const Matrix_<>& rhs, const Matrix_<>& solution) const {
        const int n = oldValues_.Rows(), cols = rhs.Cols();
        Vector_<> errors(cols, 0.0);
        const int activeLayer = ActiveBackwardLayer(n, cols, rhs, solution);
        if (activeLayer == -1)
            return errors;
        const bool fastImp = SafeRange(implicitMultiplier_) && safeGenerator_;
        const bool allSafe = fastImp && AllSafeRange(rhs) && AllSafeRange(solution);
        const auto slowEntry = [this](int r, int c) { return ImplicitEntry(r, c); };
        for (int row = 0; row < n; ++row) {
            double coeffs[3];
            FillRowCoeffs(row, n, transpose, fastImp, implicitMultiplier_, generator_, slowEntry, coeffs);
            AccumulateRowBackwardErrors(row, n, cols, allSafe, activeLayer, coeffs, rhs, solution, &errors);
        }
        return errors;
    }

    void SampledThetaStepPullback_::AccumulateInterior(int row, int layer, double lambda, SampledThetaStepAdjoints_* risk) const {
        const int coefficientRow = row - 1;
        for (int local = 0; local < 3; ++local) {
            const int column = row + local - 1;
            const double old = oldValues_(column, layer);
            const double next = solution_(column, layer);
            const double mixture = Sum(Product(theta_, next, RISK_RANGE), Product(1.0 - theta_, old, RISK_RANGE), RISK_RANGE);
            const double pointContribution = Product(lambda, mixture, RISK_RANGE);
            const double gradient = Product(dt_, pointContribution, RISK_RANGE);
            risk->oldValues_(column, layer) =
                Sum(risk->oldValues_(column, layer), Product(lambda, ExplicitEntry(row, local), RISK_RANGE), RISK_RANGE);
            risk->drifts_[coefficientRow] = Sum(risk->drifts_[coefficientRow], Product(gradient, dx_(coefficientRow, local), RISK_RANGE), RISK_RANGE);
            risk->variances_[coefficientRow] = Sum(risk->variances_[coefficientRow],
                                                   Product(gradient, Product(0.5, dxx_(coefficientRow, local), RISK_RANGE), RISK_RANGE), RISK_RANGE);
            if (local == 1)
                risk->rates_[coefficientRow] = Sum(risk->rates_[coefficientRow], -gradient, RISK_RANGE);
            const double generator = generator_(coefficientRow, local);
            risk->dt_ = Sum(risk->dt_, Product(pointContribution, generator, RISK_RANGE), RISK_RANGE);
            const double thetaContribution =
                Product(dt_, Product(lambda, Product(generator, Sum(next, -old, RISK_RANGE), RISK_RANGE), RISK_RANGE), RISK_RANGE);
            risk->theta_ = Sum(risk->theta_, thetaContribution, RISK_RANGE);
        }
    }

    namespace {
        void AccumulateBoundaryChecked(
            int n, int layer, const std::array<bool, 2>& extBounds, const Matrix_<>& lambda, SampledThetaStepAdjoints_* risk) {
            for (int side = 0; side < 2; ++side) {
                const int row = side == 0 ? 0 : n - 1;
                if (extBounds[side])
                    risk->externalValues_(side, layer) = lambda(row, layer);
                else
                    risk->oldValues_(row, layer) = Sum(risk->oldValues_(row, layer), lambda(row, layer), RISK_RANGE);
            }
        }
    } // namespace

    void SampledThetaStepPullback_::AccumulateAdjoints(const Matrix_<>& lambda, SampledThetaStepAdjoints_* risk) const {
        const int n = lambda.Rows(), cols = lambda.Cols();
        if (CanRunFastAdjoints(dt_, theta_, explicitMultiplier_, safeGenerator_, lambda, oldValues_, solution_, dx_, dxx_)) {
            const int active = SingleActiveLayer(n, cols, lambda);
            if (active == -1)
                return;
            double dtAcc = risk->dt_, thetaAcc = risk->theta_;
            if (active >= 0) {
                AccumulateAdjointsFastSingleLayer(n, cols, active, dt_, theta_, explicitMultiplier_, generator_, dx_, dxx_, oldValues_, solution_,
                                                  lambda, risk, &dtAcc, &thetaAcc);
            } else {
                for (int row = 1; row < n - 1; ++row)
                    AccumulateAdjointsFastRow(row, cols, dt_, theta_, explicitMultiplier_, generator_, dx_, dxx_, oldValues_, solution_, lambda,
                                              risk, &dtAcc, &thetaAcc);
            }
            risk->dt_ = dtAcc;
            risk->theta_ = thetaAcc;
            AccumulateBoundaryAdjointsFast(n, cols, externalBoundaries_, lambda, risk);
            return;
        }
        for (int layer = 0; layer < cols; ++layer) {
            for (int row = 1; row < n - 1; ++row)
                if (lambda(row, layer) != 0.0)
                    AccumulateInterior(row, layer, lambda(row, layer), risk);
            AccumulateBoundaryChecked(n, layer, externalBoundaries_, lambda, risk);
        }
    }

    SampledThetaStepAdjoints_ SampledThetaStepPullback_::Reverse(const Matrix_<>& solutionSeeds) const {
        REQUIRE(solutionSeeds.Rows() == oldValues_.Rows() && solutionSeeds.Cols() == oldValues_.Cols(),
                "Sampled theta-step seed shape must match the solution");
        RequireFinite(solutionSeeds, "Sampled theta-step seed entries must be finite");
        const auto lambda = theta_ == 0.0 ? solutionSeeds : factors_.Solve(solutionSeeds, true);
        auto errors = BackwardErrors(true, solutionSeeds, lambda);
        RequireErrors(errors, policy_.transposeBackwardErrorLimit_, "Sampled theta-step transpose backward error exceeds its limit");
        const int n = oldValues_.Rows(), layers = oldValues_.Cols();
        SampledThetaStepAdjoints_ risk{
            Matrix_<>(n, layers), Matrix_<>(2, layers), Vector_<>(n - 2, 0.0), Vector_<>(n - 2, 0.0), Vector_<>(n - 2, 0.0), 0.0, 0.0,
            std::move(errors)};
        AccumulateAdjoints(lambda, &risk);
        return risk;
    }
} // namespace Dal::PDE
