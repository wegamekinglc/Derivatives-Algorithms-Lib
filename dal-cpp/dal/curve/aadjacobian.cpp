#include <dal/platform/strict.hpp>

#include <algorithm>
#include <limits>

#include <dal/curve/aadjacobian.hpp>
#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/jointrate.hpp>
#include <dal/math/aad/detail/scalarsweep.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/bufferallocation.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace AAD {
        struct CurveJacobianAccess_ {
            static void CopyDenseRows(const Vector_<Number_>& inputs, size_t first, size_t count, Matrix_<>* result) {
                for (int column = 0; column < result->Cols(); ++column) {
                    // The last live channel bounds the contiguous prefix, including a partial batch.
                    const auto last = count - 1;
                    const double* values = &NativeOperations_::Channel(inputs[column], last, "NativeAAD.ReadAdjoint") - last;
                    for (size_t lane = 0; lane < count; ++lane)
                        (*result)(static_cast<int>(first + lane), column) = values[lane];
                }
            }
        };
    } // namespace AAD

    namespace {
        int RowWidth(const Vector_<int>& rowWidths, int row, int columns) {
            if (rowWidths.empty())
                return columns;
            const int result = rowWidths[row];
            REQUIRE(result >= 0 && result <= columns, "HarvestCurveJacobian: row width is outside the Jacobian column range");
            return result;
        }

        void HarvestScalarRow(const Vector_<AAD::Number_>& inputs, int row, int width, Matrix_<>& result, Vector_<double*>& slots) {
            // Repeated columns must all be read before a shared slot is cleared.
            if (row && !slots.empty()) {
                for (int column = 0; column < width; ++column)
                    result(row, column) = *slots[column];
                for (auto* slot : slots)
                    *slot = 0.;
                return;
            }
            for (int column = 0; column < width; ++column)
                result(row, column) = AAD::AdjointValue(inputs[column]);
            for (size_t column = 0; column < inputs.size(); ++column) {
                auto& slot = AAD::Adjoint(inputs[column]);
                slot = 0.;
                if (!slots.empty())
                    slots[column] = &slot;
            }
        }

        void ValidateVectorAxes(const Vector_<AAD::Number_>& inputs, const Vector_<AAD::Number_>& outputs, const Vector_<int>& widths) {
            for (int row = 0; row < static_cast<int>(outputs.size()); ++row) {
                RowWidth(widths, row, static_cast<int>(inputs.size()));
                static_cast<void>(AAD::NativeOperations_::ReadAdjoint(outputs[row]));
            }
            for (const auto& input : inputs)
                static_cast<void>(AAD::NativeOperations_::ReadAdjoint(input));
        }

        void CopyVectorRows(const Vector_<AAD::Number_>& inputs, const Vector_<int>& widths, size_t first, size_t count, Matrix_<>* result) {
            if (widths.empty())
                return AAD::CurveJacobianAccess_::CopyDenseRows(inputs, first, count, result);
            for (size_t lane = 0; lane < count; ++lane) {
                const int row = static_cast<int>(first + lane);
                const int columns = widths[row];
                for (int column = 0; column < columns; ++column)
                    (*result)(row, column) = AAD::NativeOperations_::ReadAdjoint(inputs[column], lane);
            }
        }

        Matrix_<> HarvestVectorRows(AAD::Tape_& tape, Vector_<AAD::Number_>& inputs, Vector_<AAD::Number_>& outputs, const Vector_<int>& widths) {
            REQUIRE(&tape == AAD::Tape(), "HarvestCurveJacobian: vector adjoints require the current tape");
            ValidateVectorAxes(inputs, outputs, widths);
            Matrix_<> result(static_cast<int>(outputs.size()), static_cast<int>(inputs.size()), 0.);
            for (size_t first = 0; first < outputs.size(); first += tape.numAdj_) {
                const size_t count = std::min(tape.numAdj_, outputs.size() - first);
                for (size_t lane = 0; lane < count; ++lane)
                    AAD::NativeOperations_::SetSeed(outputs[first + lane], 1., lane);
                AAD::PropagateToStart(tape);
                CopyVectorRows(inputs, widths, first, count, &result);
                // An output may alias a leaf, and several columns may name the same input.
                for (size_t lane = 0; lane < count; ++lane)
                    AAD::NativeOperations_::ClearSeeds(outputs[first + lane]);
                for (auto& input : inputs)
                    AAD::NativeOperations_::ClearSeeds(input);
            }
            return result;
        }
    } // namespace

    Matrix_<> RecordStagedResidualJacobian(const CurveDefinition_& definition,
                                           const CurveCalibrationStageRecord_& stage,
                                           const Vector_<Handle_<YCInstrument_>>& ordered,
                                           const CurveCalibrationStageRecord_* discount) {
        Vector_<> parameters;
        if (discount)
            parameters = discount->solution_;
        const size_t baseWidth = parameters.size();
        parameters.Append(stage.solution_);
        const auto jacobian = TapeResidualJacobian(parameters, [&](const Vector_<AAD::Number_>& active) {
            using ActiveCurve_ = Tape::DiscountCurve_<AAD::Number_>;
            Handle_<ActiveCurve_> base;
            if (discount) {
                const auto& spec = discount->spec_;
                const auto baseDefinition = MakeCurveDefinition(spec.curveName_, spec.ccy_, spec.parameterization_, spec.logDfScheme_,
                                                                spec.knotDates_, spec.today_, spec.liborBasis_);
                base = Handle_<ActiveCurve_>(BuildDiscountCurveUniqueT<AAD::Number_>(baseDefinition, {active.begin(), active.begin() + baseWidth}));
            }
            const auto curve = BuildDiscountCurveUniqueT<AAD::Number_, ActiveCurve_>(definition, {active.begin() + baseWidth, active.end()}, base);
            Tape::JointCurveBlock_<AAD::Number_> block;
            block.discountCurves[stage.spec_.targetCollateral_] = discount ? base.get() : curve.get();
            if (discount)
                block.forwardCurves[stage.spec_.targetTenor_] = curve.get();
            Vector_<AAD::Number_> residuals;
            residuals.reserve(ordered.size());
            for (const auto& instrument : ordered) {
                const auto rate = Tape::ProjectionRateAt<AAD::Number_>(*instrument);
                residuals.push_back((*rate)(block)-instrument->MarketRate());
            }
            return residuals;
        });
        return std::move(jacobian->j_);
    }

    Matrix_<>
    HarvestCurveJacobian(AAD::Tape_& tape, Vector_<AAD::Number_>& independents, Vector_<AAD::Number_>& residuals, const Vector_<int>& rowWidths) {
        REQUIRE(residuals.size() <= std::numeric_limits<int>::max() && independents.size() <= std::numeric_limits<int>::max(),
                "HarvestCurveJacobian: dimensions exceed the matrix index range");
        const int rows = static_cast<int>(residuals.size());
        const int columns = static_cast<int>(independents.size());
        REQUIRE(rowWidths.empty() || rowWidths.size() == residuals.size(), "HarvestCurveJacobian: row-width count must equal the residual count");

        if (tape.multi_)
            return HarvestVectorRows(tape, independents, residuals, rowWidths);
        Matrix_<> result(rows, columns, 0.0);
        // Callbacks can rebind inputs. Budgeted callers may have room only for the matrix.
        Vector_<double*> slots;
        if (rows > 1 && columns > 0 && !tape.HasReverseEventState() && &tape == AAD::Tape() &&
            !AAD::NativeOperations_::Capabilities().numberLifetimeDiagnosticsEnabled_ && !Detail::CurrentBufferBudget())
            slots.Resize(independents.size());
        for (int row = 0; row < rows; ++row) {
            const int width = RowWidth(rowWidths, row, columns);
            AAD::Adjoint(residuals[row]) = 1.0;
            // The first full sweep consumes any pre-existing intermediate seeds.
            if (row && !slots.empty())
                AAD::TapeDetail::PropagateSingleSeed(tape, residuals[row].Operand<0>());
            else
                AAD::PropagateToStart(tape);
            HarvestScalarRow(independents, row, width, result, slots);
        }
        return result;
    }
} // namespace Dal
