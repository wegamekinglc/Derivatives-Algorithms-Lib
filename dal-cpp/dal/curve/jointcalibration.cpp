#include <algorithm>
#include <cmath>
#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/curvejacobian.hpp>
#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/jointcalibration.hpp>
#include <dal/curve/jointcalibration_internal.hpp>
#include <dal/curve/jointrate.hpp>
#include <dal/curve/piecewiseconstant.hpp>
#include <dal/curve/piecewiselinear.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/curve/ycctx.hpp>
#include <dal/curve/ycimp.hpp>
#include <dal/curve/ycinstrument.hpp>
#include <dal/curve/ycpwlf.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/matrix/banded.hpp>
#include <dal/math/optimization/underdetermined.hpp>
#include <dal/math/optimization/underdeterminedutils.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/time/datetime.hpp>
#include <dal/utilities/dictionary.hpp>
#include <dal/utilities/numerics.hpp>
#include <memory>
#include <utility>
#include <vector>

namespace Dal {

    namespace {
        using JointCalibrationInternal::CurveSlot_;

        template <class T_> Vector_<T_> SliceParameters(const Vector_<T_>& parameters, const CurveSlot_& slot) {
            return JointCalibrationInternal::SliceParameters(parameters, slot);
        }

        JointCalibrationInternal::CurveCollectionSpec_ InternalSpec(const JointMultiCurveCalibrationSpec_& spec) {
            JointCalibrationInternal::CurveCollectionSpec_ result;
            result.today_ = spec.today_;
            result.ccy_ = spec.ccy_;
            result.liborBasis_ = spec.liborBasis_;
            result.curves_ = &spec.curves_;
            result.context_ = "Joint multi-curve calibration";
            result.declarationLabel_ = "Declaration";
            return result;
        }

        std::vector<CurveSlot_> ValidateAndBuildSlots(const JointMultiCurveCalibrationSpec_& spec) {
            REQUIRE(std::isfinite(spec.tolerance_) && std::isfinite(spec.fitTolerance_) && spec.tolerance_ > 0.0 && spec.fitTolerance_ > 0.0,
                    "Joint multi-curve calibration tolerances must be positive and finite");
            REQUIRE(spec.maxEvaluations_ > 0 && spec.maxRestarts_ > 0, "Joint multi-curve calibration iteration caps must be positive");
            return JointCalibrationInternal::ValidateAndBuildSlots(InternalSpec(spec));
        }

        Vector_<>
        BuildGuessSlice(const JointMultiCurveCalibrationSpec_& spec, const JointCurveDeclaration_& decl, const CurveDefinition_& definition) {
            return Dal::BuildGuessSlice(decl, definition, spec.initialGuess_, String_("Joint curve declaration ") + decl.curveName_);
        }

        bool JointSpecEligibleForAnalyticJacobian(const JointMultiCurveCalibrationSpec_* spec, const std::vector<CurveSlot_>* slots) {
            REQUIRE(spec && slots, "JointSpecEligibleForAnalyticJacobian: null spec/slots");
            const auto reason = JointCalibrationInternal::AnalyticIneligibilityReason(InternalSpec(*spec), *slots);
            if (!reason.empty()) {
                const String_ message = reason + "; falling back to bumped";
                NOTICE(message);
            }
            return reason.empty();
        }

        class JointResidualFunction_ : public Underdetermined::Function_ {
            const JointMultiCurveCalibrationSpec_* spec_;
            const std::vector<CurveSlot_>* slots_;
            CurveJacobianMode_ jacobianMode_;
            bool quoteRiskRequested_;
            int* evaluationCount_;
            AnalyticEligibility_ analyticEligibility_ = AnalyticEligibility_::Value_::UNKNOWN;
            std::optional<CompiledResidualKernel_> compiledKernel_;

            [[nodiscard]] std::unique_ptr<Underdetermined::Jacobian_> AnalyticJacobian(const Vector_<>& x, const Vector_<>& /*f*/) const;

        public:
            JointResidualFunction_(const JointMultiCurveCalibrationSpec_& spec,
                                   const std::vector<CurveSlot_>& slots,
                                   const Vector_<>& guess,
                                   CurveJacobianMode_ jacobianMode,
                                   bool quoteRiskRequested,
                                   int* evaluationCount)
                : spec_(&spec), slots_(&slots), jacobianMode_(jacobianMode), quoteRiskRequested_(quoteRiskRequested),
                  evaluationCount_(evaluationCount) {
                REQUIRE(evaluationCount_, "JointResidualFunction_: null evaluation count");
                if (jacobianMode_ == CurveJacobianMode_::Value_::ANALYTIC) {
                    analyticEligibility_ = JointSpecEligibleForAnalyticJacobian(spec_, slots_) ? AnalyticEligibility_::Value_::ELIGIBLE
                                                                                               : AnalyticEligibility_::Value_::INELIGIBLE;
                    if (analyticEligibility_ == AnalyticEligibility_::Value_::ELIGIBLE) {
                        compiledKernel_ = CompiledResidualKernel_::TryCompile(guess, [&](const Vector_<AAD::Jit::RecordNumber_>& parameters) {
                            const auto storage =
                                JointCalibrationInternal::BuildTypedCurveBlock<AAD::Jit::RecordNumber_>(InternalSpec(*spec_), *slots_, parameters);
                            return ComputeTemplatedResiduals(storage.block_);
                        });
                    }
                }
            }

            Handle_<CurveBlock_> BuildCurvesFromX(const Vector_<>& x) const {
                return JointCalibrationInternal::BuildCurveBlock(InternalSpec(*spec_), *slots_, x);
            }

            String_ JacobianModeUsed() const {
                return jacobianMode_ == CurveJacobianMode_::Value_::ANALYTIC && analyticEligibility_ == AnalyticEligibility_::Value_::ELIGIBLE
                           ? "ANALYTIC"
                           : "BUMPED";
            }

            [[nodiscard]] Vector_<> F(const Vector_<>& x) const override {
                ++*evaluationCount_;
                Vector_<> residuals;
                if (compiledKernel_ && compiledKernel_->TryEvalResiduals(x, &residuals))
                    return residuals;
                const Handle_<CurveBlock_> yc = BuildCurvesFromX(x);
                int totalResiduals = 0;
                for (const auto& slot : *slots_)
                    totalResiduals += slot.nInstruments_;
                residuals.Resize(totalResiduals);
                JointCalibrationInternal::AppendDoubleResiduals(*slots_, *yc, &residuals);
                return residuals;
            }

            // Returns AAD-tape Jacobian when ANALYTIC + eligible; nullptr otherwise (solver dense-bumps).
            [[nodiscard]] std::unique_ptr<Underdetermined::Jacobian_> Gradient(const Vector_<>& x, const Vector_<>& f) const override {
                if (jacobianMode_ != CurveJacobianMode_::Value_::ANALYTIC)
                    return nullptr;
                if (analyticEligibility_ == AnalyticEligibility_::Value_::ELIGIBLE)
                    return AnalyticJacobian(x, f);
                return nullptr;
            }

            void Gradient(const Vector_<>& parameters, const Vector_<>& residuals, Matrix_<>* jacobian) const override {
                const auto scheme = quoteRiskRequested_ ? FdScheme_::Value_::CENTRAL : FdScheme_::Value_::FORWARD;
                FiniteDifferenceGradient(*this, scheme, 1.0e-6, parameters, residuals, [&](const Vector_<>& bumped) { return F(bumped); }, jacobian);
            }

            template <class T_> [[nodiscard]] Vector_<T_> ComputeTemplatedResiduals(const Tape::JointCurveBlock_<T_>& block) const {
                int totalResiduals = 0;
                for (const auto& slot : *slots_)
                    totalResiduals += slot.nInstruments_;
                Vector_<T_> residuals(totalResiduals);
                JointCalibrationInternal::AppendTemplatedResiduals(*slots_, block, &residuals);
                return residuals;
            }
        };

        std::unique_ptr<Underdetermined::Jacobian_> JointResidualFunction_::AnalyticJacobian(const Vector_<>& x, const Vector_<>& /*f*/) const {
            if (compiledKernel_)
                if (auto compiled = compiledKernel_->TryEvalJacobian(x))
                    return compiled;
            return TapeResidualJacobian(x, [&](const Vector_<Dal::AAD::Number_>& parameters) {
                const auto storage = JointCalibrationInternal::BuildTypedCurveBlock<Dal::AAD::Number_>(InternalSpec(*spec_), *slots_, parameters);
                return ComputeTemplatedResiduals(storage.block_);
            });
        }

        Matrix_<> NativeJointJacobian(const Underdetermined::Function_& function, const Vector_<>& parameters, const Vector_<>& residuals) {
            Matrix_<> result;
            if (auto analytic = function.Gradient(parameters, residuals)) {
                result.Resize(analytic->Rows(), analytic->Columns());
                Vector_<> direction(analytic->Columns(), 0.0);
                for (int column = 0; column < analytic->Columns(); ++column) {
                    direction[column] = 1.0;
                    const auto values = analytic->MultiplyLeft(direction);
                    for (int row = 0; row < analytic->Rows(); ++row)
                        result(row, column) = values[row];
                    direction[column] = 0.0;
                }
            } else {
                function.Gradient(parameters, residuals, &result);
            }
            return result;
        }

        Matrix_<> JointInitialDirections(const Underdetermined::Function_& function, const Vector_<>& guess, const Sparse::TriDiagonal_& weights) {
            const auto jacobian = NativeJointJacobian(function, guess, function.F(guess));
            const auto decomposition = weights.DecomposeSymmetric();
            Matrix_<> directions(jacobian.Cols(), jacobian.Rows());
            for (int quote = 0; quote < jacobian.Rows(); ++quote) {
                Vector_<> row(jacobian.Cols());
                for (int parameter = 0; parameter < jacobian.Cols(); ++parameter)
                    row[parameter] = jacobian(quote, parameter);
                Vector_<> direction;
                decomposition->Solve(row, &direction);
                for (int parameter = 0; parameter < jacobian.Cols(); ++parameter)
                    directions(parameter, quote) = direction[parameter];
            }
            return directions;
        }

        class JointInitialChart_ : public Underdetermined::Function_ {
            const JointResidualFunction_& native_;
            const Vector_<>& origin_;
            const Matrix_<>& directions_;

        public:
            JointInitialChart_(const JointResidualFunction_& native, const Vector_<>& origin, const Matrix_<>& directions)
                : native_(native), origin_(origin), directions_(directions) {}

            Vector_<> Parameters(const Vector_<>& coordinates) const {
                Vector_<> result;
                Matrix::Multiply(directions_, coordinates, &result);
                for (int index = 0; index < static_cast<int>(result.size()); ++index)
                    result[index] += origin_[index];
                return result;
            }

            Vector_<> F(const Vector_<>& coordinates) const override { return native_.F(Parameters(coordinates)); }

            std::unique_ptr<Underdetermined::Jacobian_> Gradient(const Vector_<>& coordinates, const Vector_<>& residuals) const override {
                const auto nativeJacobian = NativeJointJacobian(native_, Parameters(coordinates), residuals);
                Matrix_<> chartJacobian;
                Matrix::Multiply(nativeJacobian, directions_, &chartJacobian);
                return std::make_unique<XCurveJacobian_>(std::move(chartJacobian));
            }
        };

        Vector_<> RunJointInitialChartSolver(const JointMultiCurveCalibrationSpec_& spec,
                                             const JointResidualFunction_& function,
                                             const Vector_<>& guess,
                                             const Vector_<>& tolerance,
                                             const Sparse::TriDiagonal_& weights,
                                             Matrix_<>* inverse,
                                             Matrix_<>* forward) {
            const auto directions = JointInitialDirections(function, guess, weights);
            const JointInitialChart_ chart(function, guess, directions);
            Sparse::TriDiagonal_ chartWeights(directions.Cols());
            for (int index = 0; index < directions.Cols(); ++index)
                chartWeights.Add(index, index, 1.0);
            Matrix_<> chartInverse;
            const auto coordinates = RunCurveSolver(chart, Vector_<>(directions.Cols(), 0.0), tolerance, true, spec.fitTolerance_, chartWeights,
                                                    spec.maxEvaluations_, spec.maxRestarts_, &chartInverse);
            const auto solved = chart.Parameters(coordinates);
            // The solver clears the chart inverse when it fails the mapping verification;
            // the composed full inverse must fail closed the same way instead of multiplying.
            if (chartInverse.Empty())
                inverse->Clear();
            else
                Matrix::Multiply(directions, chartInverse, inverse);
            if (forward && function.JacobianModeUsed() == "ANALYTIC")
                *forward = NativeJointJacobian(function, solved, function.F(solved));
            return solved;
        }

        void AppendResultRanges(const JointMultiCurveCalibrationSpec_& spec,
                                const std::vector<CurveSlot_>& slots,
                                JointMultiCurveCalibrationResult_* result) {
            for (const auto& slot : slots) {
                result->parameterRanges_.push_back({slot.curveIndex_, slot.paramOffset_, slot.nParams_});
                result->residualRanges_.push_back({slot.curveIndex_, slot.residualOffset_, slot.nInstruments_});
                const auto& original = spec.curves_[slot.curveIndex_].instruments_;
                Vector_<bool> used(original.size(), false);
                for (const auto& instrument : slot.instruments_) {
                    int ordinal = 0;
                    while (ordinal < static_cast<int>(original.size()) && (used[ordinal] || original[ordinal] != instrument))
                        ++ordinal;
                    REQUIRE(ordinal < static_cast<int>(original.size()), "Joint residual instrument is missing from its declaration");
                    used[ordinal] = true;
                    result->residualInstrumentOrdinals_.push_back(ordinal);
                }
            }
        }

        [[noreturn]] void ThrowNonConvergence(int evaluationCount, const Vector_<>& residuals) {
            THROW("Joint multi-curve calibration failed to converge: " + NonConvergenceStats(residuals, evaluationCount));
        }

        // ---- CalibrateJointMultiCurve assembly helpers ----

        Vector_<> BuildInitialGuess(const JointMultiCurveCalibrationSpec_& spec, const std::vector<CurveSlot_>& slots, int totalParams) {
            Vector_<> g(totalParams);
            int off = 0;
            for (const auto& s : slots) {
                const Vector_<> sl = BuildGuessSlice(spec, spec.curves_[s.curveIndex_], s.definition_);
                for (int j = 0; j < s.nParams_; ++j)
                    g[off + j] = sl[j];
                off += s.nParams_;
            }
            return g;
        }

        std::pair<std::map<CollateralType_, Handle_<DiscountCurve_>>, std::map<PeriodLength_, Handle_<DiscountCurve_>>>
        BuildSolvedCurves(const JointMultiCurveCalibrationSpec_& spec, const std::vector<CurveSlot_>& slots, const Vector_<>& solved) {
            JointCalibrationInternal::CurveMaps_ maps = JointCalibrationInternal::BuildCurveMaps(InternalSpec(spec), slots, solved);
            return {std::move(maps.discountCurves_), std::move(maps.forwardCurves_)};
        }

        JointMultiCurveCalibrationResult_ AssembleResult(const JointMultiCurveCalibrationSpec_& spec,
                                                         const std::vector<CurveSlot_>& slots,
                                                         const CurveBlock_& solvedBlock,
                                                         std::map<CollateralType_, Handle_<DiscountCurve_>>& discountCurves,
                                                         std::map<PeriodLength_, Handle_<DiscountCurve_>>& forwardCurves,
                                                         int totalResiduals,
                                                         int evalCount,
                                                         Matrix_<>&& fwdJac) {
            JointMultiCurveCalibrationResult_ result;
            const bool usedApprox = spec.solveMode_ == CurveSolveMode_::Value_::APPROXIMATE;
            Vector_<> jointResiduals;
            jointResiduals.reserve(totalResiduals);
            for (const auto& s : slots) {
                const JointCurveCalibrationDiagnostics_ diag =
                    JointCalibrationInternal::BuildCurveDiagnostics(spec.curves_[s.curveIndex_], s, solvedBlock, usedApprox);
                for (const double r : diag.residuals_)
                    jointResiduals.push_back(r);
                result.diagnostics_.push_back(diag);
            }
            const ResidualStats_ stats = ResidualStats(jointResiduals);
            result.discountCurves_ = std::move(discountCurves);
            result.forwardCurves_ = std::move(forwardCurves);
            result.jointMaxAbsResidual_ = stats.maxAbsResidual_;
            result.jointRmsResidual_ = stats.rmsResidual_;
            result.solverEvaluations_ = evalCount;
            result.jacobianAtSolution_ = std::move(fwdJac);
            return result;
        }
        CurveSolveOutput_ SolveJointSystem(const JointMultiCurveCalibrationSpec_& spec,
                                           const JointMultiCurveCalibrationOptions_& options,
                                           JointResidualFunction_& func,
                                           const Vector_<>& guess,
                                           const Vector_<>& tol,
                                           const Sparse::TriDiagonal_& weights,
                                           bool exactMode,
                                           bool initialChart) {
            if (!initialChart)
                return RunCurveCalibration(func, guess, tol, exactMode, options.computeEffJacobianInverse_, options.computeJacobianAtSolution_,
                                           spec.fitTolerance_, weights, spec.maxEvaluations_, spec.maxRestarts_);
            CurveSolveOutput_ solve;
            solve.parameters_ = RunJointInitialChartSolver(spec, func, guess, tol, weights, &solve.effJacobianInverse_,
                                                           options.computeJacobianAtSolution_ ? &solve.forwardJacobian_ : nullptr);
            solve.hasEffJacobianInverse_ = true;
            return solve;
        }

        String_ ResolveInverseAvailability(const JointMultiCurveCalibrationSpec_& spec,
                                           const JointMultiCurveCalibrationOptions_& options,
                                           const Matrix_<>& effInverse) {
            if (!options.computeEffJacobianInverse_)
                return "not_requested";
            if (spec.solveMode_ != CurveSolveMode_::Value_::EXACT)
                return "not_available_for_mode";
            return effInverse.Empty() ? "not_available_for_mapping" : "available";
        }
    } // namespace

    JointMultiCurveCalibrationResult_ CalibrateJointMultiCurve(const JointMultiCurveCalibrationSpec_& spec) {
        return CalibrateJointMultiCurve(spec, JointMultiCurveCalibrationOptions_());
    }

    JointMultiCurveCalibrationResult_ CalibrateJointMultiCurve(const JointMultiCurveCalibrationSpec_& spec,
                                                               const JointMultiCurveCalibrationOptions_& options) {
        RecordCurveCalibrationInvocation();
        const std::vector<CurveSlot_> slots = ValidateAndBuildSlots(spec);

        int totalParams = 0, totalResiduals = 0;
        for (const auto& slot : slots) {
            totalParams += slot.nParams_;
            totalResiduals += slot.nInstruments_;
        }

        const Vector_<> guess = BuildInitialGuess(spec, slots, totalParams);

        const Vector_<> tol(totalResiduals, spec.tolerance_);
        std::unique_ptr<Sparse::TriDiagonal_> weights = JointCalibrationInternal::BuildJointSmoothing(slots);
        int evaluationCount = 0;
        const bool exactMode = spec.solveMode_ == CurveSolveMode_::Value_::EXACT;
        JointResidualFunction_ func(spec, slots, guess, options.jacobianMode_, options.computeEffJacobianInverse_ && exactMode, &evaluationCount);
        const bool initialChart = options.computeEffJacobianInverse_ && exactMode && totalParams > totalResiduals;
        CurveSolveOutput_ solve = SolveJointSystem(spec, options, func, guess, tol, *weights, exactMode, initialChart);

        const Vector_<> finalResiduals = func.F(solve.parameters_);
        const bool converged = ResidualsWithinBar(finalResiduals, 10.0 * spec.fitTolerance_);

        auto [discountCurves, forwardCurves] = BuildSolvedCurves(spec, slots, solve.parameters_);
        const CurveBlock_ solvedBlock("joint", spec.ccy_, discountCurves, forwardCurves, spec.liborBasis_);

        JointMultiCurveCalibrationResult_ result = AssembleResult(spec, slots, solvedBlock, discountCurves, forwardCurves, totalResiduals,
                                                                  evaluationCount, std::move(solve.forwardJacobian_));
        if (!converged)
            ThrowNonConvergence(evaluationCount, finalResiduals);
        result.converged_ = true;
        result.effJacobianInverse_ = std::move(solve.effJacobianInverse_);
        result.effJacobianInverseAvailability_ = ResolveInverseAvailability(spec, options, result.effJacobianInverse_);
        result.jacobianModeUsed_ = func.JacobianModeUsed();
        result.effJacobianInverseMapping_ = initialChart ? "initial_jacobian_chart" : "local_weighted";
        result.solverEvaluations_ = evaluationCount;
        AppendResultRanges(spec, slots, &result);
        return result;
    }

} // namespace Dal
