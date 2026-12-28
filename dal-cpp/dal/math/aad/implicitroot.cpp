#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/implicitroot.hpp>
#include <dal/math/aad/linearsolveaccuracyinternal.hpp>
#include <dal/math/aad/linearsolveinternal.hpp>
#include <dal/math/specialfunctions.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::AAD {
    namespace {
        ImplicitRootLinearization_ CaptureRoot(Tape_* tape,
                                               const ImplicitRootEquation_& equation,
                                               const Vector_<>& candidate,
                                               const Vector_<Number_>& inputs,
                                               const ImplicitRootAccuracyPolicy_& policy,
                                               double tolerance) {
            const NativeInputSlots_ slots(tape);
            return ImplicitRootLinearization_(equation, candidate, Snapshot(slots, inputs), policy, tolerance);
        }

        class ImplicitRootPayload_ {
            Vector_<Number_> inputs_;
            ImplicitRootLinearization_ root_;
            Matrix_<Number_> outputs_;
            SolveAccuracyEvent_ event_;

            void ReverseChannel(size_t channel, SolveAccuracyReport_* report) {
                const auto seeds = CollectSeeds(outputs_, channel);
                if (!std::all_of(seeds.begin(), seeds.end(), [](double value) { return value == 0.0; })) {
                    const auto contributions = root_.Reverse(seeds);
                    CopySolveAccuracyErrors(contributions.transposeBackwardErrors_, report, channel);
                    for (size_t input = 0; input < inputs_.size(); ++input)
                        AddContribution(&inputs_[input], contributions.inputs_(static_cast<int>(input), 0), channel);
                }
                ClearOutputs(&outputs_, channel);
            }

        public:
            ImplicitRootPayload_(const NativeInputSlots_& slots,
                                 const Vector_<Number_>& inputs,
                                 const ImplicitRootLinearization_& captured,
                                 const SolveAccuracyEvent_& event)
                : inputs_(inputs), root_(captured), outputs_(static_cast<int>(root_.Parameters().size()), 1), event_(event) {
                for (const auto& input : inputs_)
                    NativeRecordedOperation_::ValidateInput(slots, input);
            }

            [[nodiscard]] Vector_<Number_> MakeOutputs() {
                Vector_<Number_> result(root_.Parameters().size());
                for (size_t row = 0; row < result.size(); ++row) {
                    result[row] = root_.Parameters()[row];
                    outputs_(static_cast<int>(row), 0) = result[row];
                }
                return result;
            }

            [[nodiscard]] ImplicitRootDiagnostics_ Diagnostics() const {
                return {root_.Residuals(), root_.Policy(), root_.ReciprocalJacobianConditionInfinity()};
            }

            void ReverseWithScratch(bool multi, size_t width, EventBufferAccount_* account) {
                auto* report = PrepareSolveAccuracyReport(event_, 1, multi, width);
                ScratchMeasurement_ measurement(account);
                Detail::OwnedBufferScope_ scratch(account);
                for (size_t channel = 0; channel < (multi ? width : 1); ++channel)
                    ReverseChannel(channel, report);
            }
        };
    } // namespace

    CheckedImplicitRootResult_ ImplicitRootWithAccuracy(RecordingScope_* recording,
                                                        const ImplicitRootEquation_& equation,
                                                        const Vector_<>& candidate,
                                                        const Vector_<Number_>& inputs,
                                                        const ImplicitRootAccuracyPolicy_& policy,
                                                        double tolerance) {
        return WithRecordingFailure(recording, [&](Tape_* tape) {
            const Vector_<Number_> bindings(inputs);
            const auto captured = CaptureRoot(tape, equation, candidate, bindings, policy, tolerance);
            const auto identity = NativeRecordedOperation_::AccuracyRecording(recording, false);
            const auto token = NewSolveAccuracyEvent(identity.recording_);
            auto event = NativeRecordedOperation_::MakeEvent<LinearSolveEvent_<ImplicitRootPayload_, true>>(tape, tape, bindings, captured, token);
            auto diagnostics = event->Diagnostics();
            auto parameters = PublishSolve(recording, tape, std::move(event));
            return CheckedImplicitRootResult_{std::move(parameters), std::move(diagnostics), token};
        });
    }

    namespace {
        constexpr double NEG_TWO_OVER_SQRT_PI = -1.12837916709551257390;

        bool EvalGraphCompare(Jit::Op_ op, double l, double r) {
            switch (op) {
            case Jit::Op_::CMP_LT:
                return l < r;
            case Jit::Op_::CMP_LE:
                return l <= r;
            case Jit::Op_::CMP_GT:
                return l > r;
            case Jit::Op_::CMP_GE:
                return l >= r;
            case Jit::Op_::CMP_EQ:
                return l == r;
            case Jit::Op_::CMP_NE:
                return l != r;
            default:
                THROW("CompiledImplicitRootEquation: unsupported comparison op");
            }
        }

        bool EvalGraphMask(const Jit::Node_& n, const std::vector<double>& v, const std::vector<bool>& m) {
            if (n.op_ == Jit::Op_::MASK_AND)
                return m[n.left_] && m[n.right_];
            if (n.op_ == Jit::Op_::MASK_OR)
                return m[n.left_] || m[n.right_];
            if (n.op_ == Jit::Op_::MASK_NOT)
                return !m[n.left_];
            return EvalGraphCompare(n.op_, v[n.left_], v[n.right_]);
        }

        double EvalGraphSpecialUnary(Jit::Op_ op, double x) {
            switch (op) {
            case Jit::Op_::LOG:
                return std::log(x);
            case Jit::Op_::NCDF:
                return Dal::NCDF(x);
            case Jit::Op_::NPDF:
                return Dal::NPDF(x);
            case Jit::Op_::ERFC:
                return std::erfc(x);
            default:
                THROW("CompiledImplicitRootEquation: unsupported unary op");
            }
        }

        double EvalGraphUnary(Jit::Op_ op, double x) {
            switch (op) {
            case Jit::Op_::NEG:
                return -x;
            case Jit::Op_::SQRT:
                return std::sqrt(x);
            case Jit::Op_::ABS:
                return std::abs(x);
            case Jit::Op_::EXP:
                return std::exp(x);
            default:
                return EvalGraphSpecialUnary(op, x);
            }
        }

        double EvalGraphNonlinearBinary(Jit::Op_ op, double l, double r) {
            switch (op) {
            case Jit::Op_::POW:
                return std::pow(l, r);
            case Jit::Op_::MAX:
                return r > l ? r : l;
            case Jit::Op_::MIN:
                return r < l ? r : l;
            default:
                THROW("CompiledImplicitRootEquation: unsupported binary op");
            }
        }

        double EvalGraphBinary(Jit::Op_ op, double l, double r) {
            switch (op) {
            case Jit::Op_::ADD:
                return l + r;
            case Jit::Op_::SUB:
                return l - r;
            case Jit::Op_::MUL:
                return l * r;
            case Jit::Op_::DIV:
                return l / r;
            default:
                return EvalGraphNonlinearBinary(op, l, r);
            }
        }

        bool IsGraphMaskOp(Jit::Op_ op) {
            return op >= Jit::Op_::CMP_LT && op <= Jit::Op_::MASK_NOT;
        }

        bool IsGraphUnaryOp(Jit::Op_ op) {
            return op == Jit::Op_::NEG || op == Jit::Op_::SQRT || op == Jit::Op_::ABS || op == Jit::Op_::EXP || op == Jit::Op_::LOG ||
                   op == Jit::Op_::NCDF || op == Jit::Op_::NPDF || op == Jit::Op_::ERFC;
        }

        void EvalGraphForward(const Jit::Graph_& g, std::vector<double>* v, std::vector<bool>* m) {
            const size_t first = g.Inputs();
            for (size_t i = first; i < g.Slots(); ++i) {
                const auto& n = g.nodes_[i - first];
                if (n.op_ == Jit::Op_::CONSTANT)
                    (*v)[i] = n.literal_;
                else if (IsGraphMaskOp(n.op_))
                    (*m)[i] = EvalGraphMask(n, *v, *m);
                else if (n.op_ == Jit::Op_::SELECT)
                    (*v)[i] = (*m)[n.left_] ? (*v)[n.right_] : (*v)[n.third_];
                else if (IsGraphUnaryOp(n.op_))
                    (*v)[i] = EvalGraphUnary(n.op_, (*v)[n.left_]);
                else
                    (*v)[i] = EvalGraphBinary(n.op_, (*v)[n.left_], (*v)[n.right_]);
            }
        }

        double SpecialUnaryDerivative(Jit::Op_ op, double x, double y) {
            switch (op) {
            case Jit::Op_::LOG:
                return 1.0 / x;
            case Jit::Op_::NCDF:
                return Dal::NPDF(x);
            case Jit::Op_::NPDF:
                return -x * y;
            case Jit::Op_::ERFC:
                return NEG_TWO_OVER_SQRT_PI * std::exp(-x * x);
            default:
                return 0.0;
            }
        }

        double UnaryDerivative(Jit::Op_ op, double x, double y) {
            switch (op) {
            case Jit::Op_::NEG:
                return -1.0;
            case Jit::Op_::SQRT:
                return 0.5 / y;
            case Jit::Op_::ABS:
                return x < 0.0 ? -1.0 : 1.0;
            case Jit::Op_::EXP:
                return y;
            default:
                return SpecialUnaryDerivative(op, x, y);
            }
        }

        void ReverseGraphNonlinearBinary(const Jit::Node_& n, double bar, const std::vector<double>& v, double y, std::vector<double>* adj) {
            const double l = v[n.left_], r = v[n.right_];
            if (n.op_ == Jit::Op_::POW) {
                (*adj)[n.left_] += bar * r * y / l;
                (*adj)[n.right_] += bar * y * std::log(l);
            } else if (n.op_ == Jit::Op_::MAX) {
                (*adj)[r > l ? n.right_ : n.left_] += bar;
            } else if (n.op_ == Jit::Op_::MIN) {
                (*adj)[r < l ? n.right_ : n.left_] += bar;
            }
        }

        void ReverseGraphBinary(const Jit::Node_& n, double bar, const std::vector<double>& v, double y, std::vector<double>* adj) {
            const double l = v[n.left_], r = v[n.right_];
            switch (n.op_) {
            case Jit::Op_::ADD:
                (*adj)[n.left_] += bar;
                (*adj)[n.right_] += bar;
                break;
            case Jit::Op_::SUB:
                (*adj)[n.left_] += bar;
                (*adj)[n.right_] -= bar;
                break;
            case Jit::Op_::MUL:
                (*adj)[n.left_] += bar * r;
                (*adj)[n.right_] += bar * l;
                break;
            case Jit::Op_::DIV:
                (*adj)[n.left_] += bar / r;
                (*adj)[n.right_] -= bar * y / r;
                break;
            default:
                ReverseGraphNonlinearBinary(n, bar, v, y, adj);
                break;
            }
        }

        void ReverseGraphRow(const Jit::Graph_& g,
                             size_t outSlot,
                             const std::vector<double>& v,
                             const std::vector<bool>& m,
                             std::vector<double>* adj) {
            std::fill(adj->begin(), adj->end(), 0.0);
            (*adj)[outSlot] = 1.0;
            const size_t first = g.Inputs();
            for (size_t i = g.Slots(); i-- > first;) {
                const double bar = (*adj)[i];
                if (bar == 0.0)
                    continue;
                const auto& n = g.nodes_[i - first];
                if (n.op_ == Jit::Op_::CONSTANT || IsGraphMaskOp(n.op_))
                    continue;
                if (n.op_ == Jit::Op_::SELECT)
                    (*adj)[m[n.left_] ? n.right_ : n.third_] += bar;
                else if (IsGraphUnaryOp(n.op_))
                    (*adj)[n.left_] += bar * UnaryDerivative(n.op_, v[n.left_], v[i]);
                else
                    ReverseGraphBinary(n, bar, v, v[i], adj);
            }
        }
        template <class PackT_>
        void CopyJitJacobianBlock(const Jit::Kernel_& k,
                                  const std::vector<PackT_>& space,
                                  size_t base,
                                  size_t lanes,
                                  size_t parameterCount,
                                  size_t inputCount,
                                  ImplicitRootEvaluation_* ev) {
            for (size_t lane = 0; lane < lanes; ++lane) {
                const int row = static_cast<int>(base + lane);
                for (size_t col = 0; col < parameterCount; ++col)
                    ev->parameterJacobian_(row, static_cast<int>(col)) = space[k.primalPacks_ + col][lane];
                for (size_t col = 0; col < inputCount; ++col)
                    ev->inputJacobian_(row, static_cast<int>(col)) = space[k.primalPacks_ + parameterCount + col][lane];
            }
        }

        template <class PackT_>
        ImplicitRootEvaluation_ EvaluateJitTyped(const Jit::Kernel_& k,
                                                 size_t parameterCount,
                                                 size_t inputCount,
                                                 const Vector_<>& parameters,
                                                 const Vector_<>& inputs) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const int n = static_cast<int>(parameterCount);
            const int m = static_cast<int>(inputCount);
            std::vector<PackT_> space(k.workspacePacks_);
            for (size_t i = 0; i < parameterCount; ++i)
                space[i].fill(parameters[i]);
            for (size_t j = 0; j < inputCount; ++j)
                space[parameterCount + j].fill(inputs[j]);
            k.Prepare(space.data());
            k.Forward(space.data());
            k.Validate(space.data(), 1);

            ImplicitRootEvaluation_ ev{Vector_<>(parameterCount), SquareMatrix_<>(n, 0.0), Matrix_<>(n, m, 0.0)};
            for (size_t row = 0; row < parameterCount; ++row)
                ev.residuals_[row] = space[k.outputs_[row]][0];
            for (size_t base = 0; base < parameterCount; base += LANES) {
                const size_t lanes = std::min(LANES, parameterCount - base);
                k.ClearAdjoints(space.data());
                k.ClearSeeds(space.data());
                for (size_t lane = 0; lane < lanes; ++lane)
                    space[k.outputSeeds_[base + lane]][lane] = 1.0;
                k.Reverse(space.data());
                CopyJitJacobianBlock(k, space, base, lanes, parameterCount, inputCount, &ev);
            }
            return ev;
        }
    } // namespace

    CompiledImplicitRootEquation_::CompiledImplicitRootEquation_(const Vector_<>& sampleParameters,
                                                                 const Vector_<>& sampleInputs,
                                                                 JitResidualFn_ jitFn,
                                                                 AadResidualFn_ aadFn)
        : parameterCount_(sampleParameters.size()), inputCount_(sampleInputs.size()), aadFn_(std::move(aadFn)) {
        REQUIRE(parameterCount_ > 0, "CompiledImplicitRootEquation: requires at least one parameter");
        REQUIRE(jitFn && aadFn_, "CompiledImplicitRootEquation: residual callbacks must be non-empty");
        try {
            Jit::RecordScope_ scope;
            Vector_<Jit::RecordNumber_> theta(parameterCount_);
            Vector_<Jit::RecordNumber_> in(inputCount_);
            for (size_t i = 0; i < parameterCount_; ++i)
                theta[i] = scope.MarkInput(sampleParameters[i]);
            for (size_t j = 0; j < inputCount_; ++j)
                in[j] = scope.MarkInput(sampleInputs[j]);
            const auto residuals = jitFn(theta, in);
            REQUIRE(residuals.size() == parameterCount_, "CompiledImplicitRootEquation: residual count must match parameter count");
            for (size_t i = 0; i < parameterCount_; ++i)
                scope.MarkOutput(residuals[i]);
            graph_ = scope.BuildGraph();
            if (Jit::Available())
                kernel_ = Jit::CompileWide(*graph_);
            else
                fallbackReason_ = "Native JIT unavailable";
        } catch (const Jit::Unsupported_& unsupported) {
            graph_.reset();
            kernel_.reset();
            fallbackReason_ = unsupported.reason_;
        }
    }

    ImplicitRootEvaluation_ CompiledImplicitRootEquation_::EvaluateJit(const Vector_<>& parameters, const Vector_<>& inputs) const {
        if (kernel_->lanes_ == 8)
            return EvaluateJitTyped<Jit::Pack512_>(*kernel_, parameterCount_, inputCount_, parameters, inputs);
        return EvaluateJitTyped<Jit::Pack_>(*kernel_, parameterCount_, inputCount_, parameters, inputs);
    }

    ImplicitRootEvaluation_ CompiledImplicitRootEquation_::EvaluateGraphScalar(const Vector_<>& parameters, const Vector_<>& inputs) const {
        const auto& g = *graph_;
        const int n = static_cast<int>(parameterCount_);
        const int m = static_cast<int>(inputCount_);
        std::vector<double> values(g.Slots(), 0.0);
        std::vector<bool> masks(g.Slots(), false);
        for (size_t i = 0; i < parameterCount_; ++i)
            values[i] = parameters[i];
        for (size_t j = 0; j < inputCount_; ++j)
            values[parameterCount_ + j] = inputs[j];
        EvalGraphForward(g, &values, &masks);
        ImplicitRootEvaluation_ ev{Vector_<>(parameterCount_), SquareMatrix_<>(n, 0.0), Matrix_<>(n, m, 0.0)};
        std::vector<double> adj(g.Slots(), 0.0);
        for (size_t row = 0; row < parameterCount_; ++row) {
            const size_t outSlot = g.OutputAt(row);
            ev.residuals_[row] = values[outSlot];
            ReverseGraphRow(g, outSlot, values, masks, &adj);
            for (size_t col = 0; col < parameterCount_; ++col)
                ev.parameterJacobian_(static_cast<int>(row), static_cast<int>(col)) = adj[col];
            for (size_t col = 0; col < inputCount_; ++col)
                ev.inputJacobian_(static_cast<int>(row), static_cast<int>(col)) = adj[parameterCount_ + col];
        }
        return ev;
    }

    ImplicitRootEvaluation_ CompiledImplicitRootEquation_::EvaluateAad(const Vector_<>& parameters, const Vector_<>& inputs) const {
        const int n = static_cast<int>(parameterCount_);
        const int m = static_cast<int>(inputCount_);
        RecordingScope_ scope;
        scope.EnablePassiveConstants();
        Vector_<Number_> aTheta(parameterCount_), aInputs(inputCount_);
        for (size_t i = 0; i < parameterCount_; ++i)
            scope.RegisterInput(aTheta[i], parameters[i]);
        for (size_t j = 0; j < inputCount_; ++j)
            scope.RegisterInput(aInputs[j], inputs[j]);
        scope.StartRecording();
        auto residuals = aadFn_(aTheta, aInputs);
        REQUIRE(residuals.size() == parameterCount_, "CompiledImplicitRootEquation: residual count must match parameter count");
        scope.FinishRecording();

        ImplicitRootEvaluation_ ev{Vector_<>(parameterCount_), SquareMatrix_<>(n, 0.0), Matrix_<>(n, m, 0.0)};
        for (size_t row = 0; row < parameterCount_; ++row) {
            ev.residuals_[row] = Value(residuals[row]);
            scope.ClearAdjoints();
            NativeOperations_::SetSeed(residuals[row], 1.0);
            scope.Reverse();
            for (size_t col = 0; col < parameterCount_; ++col)
                ev.parameterJacobian_(static_cast<int>(row), static_cast<int>(col)) = NativeOperations_::ReadAdjoint(aTheta[col]);
            for (size_t col = 0; col < inputCount_; ++col)
                ev.inputJacobian_(static_cast<int>(row), static_cast<int>(col)) = NativeOperations_::ReadAdjoint(aInputs[col]);
        }
        return ev;
    }

    ImplicitRootEvaluation_ CompiledImplicitRootEquation_::EvaluateFallback(const Vector_<>& parameters, const Vector_<>& inputs) const {
        if (HasCallerRecording() && graph_.has_value())
            return EvaluateGraphScalar(parameters, inputs);
        return EvaluateAad(parameters, inputs);
    }

    ImplicitRootEvaluation_ CompiledImplicitRootEquation_::Evaluate(const Vector_<>& parameters, const Vector_<>& inputs) const {
        REQUIRE(parameters.size() == parameterCount_ && inputs.size() == inputCount_,
                "CompiledImplicitRootEquation: parameter or input count mismatch");
        if (kernel_.has_value() && CaptureEngine().jit_) {
            try {
                return EvaluateJit(parameters, inputs);
            } catch (const Jit::Unsupported_&) {
            }
        }
        return EvaluateFallback(parameters, inputs);
    }
} // namespace Dal::AAD
