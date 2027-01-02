#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include <dal/curve/detail/swapgraph.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/operators.hpp>
#include <dal/protocol/optiontype.hpp>
#include <dal/time/daybasis.hpp>

#include "jitcurve.hpp"

namespace AAD = Dal::AAD;
namespace Jit = Dal::AAD::Jit;

namespace {
    struct AadEval_ {
        double value_;
        std::vector<double> grad_;
    };

    template <class Fn_> AadEval_ EvalWithAad(const std::vector<double>& x, Fn_ fn) {
        AAD::RecordingScope_ scope;
        std::vector<AAD::Number_> inputs(x.size());
        for (size_t i = 0; i < x.size(); ++i)
            scope.RegisterInput(inputs[i], x[i]);
        scope.StartRecording();
        AAD::Number_ out = fn(inputs);
        scope.FinishRecording();
        AAD::Adjoint(out) = 1.0;
        scope.Reverse();
        std::vector<double> grad(x.size());
        for (size_t i = 0; i < x.size(); ++i)
            grad[i] = AAD::Adjoint(inputs[i]);
        return {AAD::Value(out), std::move(grad)};
    }

    template <class T_> T_ MathOpsExpression(const std::vector<T_>& x) {
        using namespace Dal;
        const T_ a = x[0], b = x[1], c = x[2];
        const T_ s = sqrt(abs(a) + 0.5);
        const T_ n = NCDF(b) + 2.0 * NPDF(c) + 0.5 * erfc(b * 0.7);
        const T_ p = pow(abs(a) + 1.25, c * 0.4 + 1.1) + pow(a, 2.0) + pow(b, 1.0);
        return -a + s * n + p;
    }

    template <class T_> T_ BranchlessPayoff(const std::vector<T_>& x) {
        const auto cond1 = (x[0] > x[1]) && (x[2] >= 0.0);
        const auto cond2 = (x[0] <= 1.5) || (x[1] != 2.0);
        const auto cond3 = !(x[2] < -1.0);
        const auto eqMask = (x[0] == x[1]);
        const T_ branchA = Jit::Select(cond1, x[0] * x[2] + 1.0, x[1] * 2.0 - x[0]);
        const T_ branchB = Jit::Select(cond2 && cond3, branchA + x[2], branchA - x[1]);
        const T_ same = Jit::Select(eqMask, branchB, branchB);
        return Jit::Select(eqMask, same + x[0], same);
    }

    struct ReferenceBranchless_ {
        static std::pair<double, std::array<double, 3>> Eval(double x0, double x1, double x2) {
            const bool c1 = (x0 > x1) && (x2 >= 0.0);
            const bool c2 = (x0 <= 1.5) || (x1 != 2.0);
            const bool c3 = !(x2 < -1.0);
            const bool eq = (x0 == x1);
            AAD::RecordingScope_ scope;
            AAD::Number_ a, b, c;
            scope.RegisterInput(a, x0);
            scope.RegisterInput(b, x1);
            scope.RegisterInput(c, x2);
            scope.StartRecording();
            const AAD::Number_ branchA = c1 ? AAD::Number_(a * c + 1.0) : AAD::Number_(b * 2.0 - a);
            const AAD::Number_ branchB = (c2 && c3) ? AAD::Number_(branchA + c) : AAD::Number_(branchA - b);
            const AAD::Number_ out = eq ? AAD::Number_(branchB + a) : branchB;
            scope.FinishRecording();
            AAD::Adjoint(out) = 1.0;
            scope.Reverse();
            return {AAD::Value(out), {AAD::Adjoint(a), AAD::Adjoint(b), AAD::Adjoint(c)}};
        }
    };

    template <class T_> std::vector<T_> MultiOutputModel(const std::vector<T_>& a, const std::vector<T_>& v) {
        using namespace Dal;
        const T_ u = a[0] * exp(v[0]) + sqrt(a[1] + 1.0);
        const T_ w = log(a[2] + 2.0) * (a[3] + v[1]);
        const T_ y0 = u + w;
        const T_ y1 = u * w - a[0];
        const T_ y2 = NCDF(u - w);
        const T_ y3 = NPDF(v[0] + a[1]);
        const T_ y4 = pow(a[1] + 1.5, a[3] * 0.5 + 1.0) + erfc(a[2] * 0.3);
        const T_ y5 = abs(a[0] - a[2]) + y0 * 0.25;
        return {y0, y1, y2, y3, y4, y5};
    }

    template <class T_> class TestLogLinearCurve_ final : public Dal::CurveWithBase_<Dal::Tape::DiscountCurve_<T_>, Dal::DiscountCurve_> {
        Dal::Date_ anchor_;
        Dal::Vector_<> times_;
        Dal::Vector_<T_> logDf_;
        Dal::DayBasis_ basis_;

        [[nodiscard]] T_ LogDfAt(double t) const {
            if (t <= 0.0)
                return T_(0.0);
            for (size_t i = 1; i < times_.size(); ++i) {
                if (t <= times_[i] || i + 1 == times_.size()) {
                    const double w = (t - times_[i - 1]) / (times_[i] - times_[i - 1]);
                    return logDf_[i - 1] * (1.0 - w) + logDf_[i] * w;
                }
            }
            return logDf_.back();
        }

    public:
        TestLogLinearCurve_(const Dal::Date_& anchor,
                            const Dal::Vector_<Dal::Date_>& dates,
                            const Dal::Vector_<T_>& logDf,
                            const Dal::DayBasis_& basis)
            : Dal::CurveWithBase_<Dal::Tape::DiscountCurve_<T_>, Dal::DiscountCurve_>("test_log_linear", "USD", Dal::Handle_<Dal::DiscountCurve_>()),
              anchor_(anchor), logDf_(logDf), basis_(basis) {
            times_.reserve(dates.size());
            for (const auto& d : dates)
                times_.push_back(basis_(anchor_, d, nullptr));
        }

        T_ operator()(const Dal::Date_& from, const Dal::Date_& to) const override {
            using Dal::exp;
            const double t0 = basis_(anchor_, from, nullptr);
            const double t1 = basis_(anchor_, to, nullptr);
            return exp(LogDfAt(t1) - LogDfAt(t0));
        }

        void Write(Dal::Archive::Store_&) const override {}

        [[nodiscard]] std::unique_ptr<Dal::YCComponent_> Clone(const Dal::String_&, const Dal::YCComponent_::substitutions_t&) const override {
            return {};
        }
    };

    void AssertNearOrNan(double actual, double expected) {
        if (std::isnan(expected))
            ASSERT_TRUE(std::isnan(actual));
        else
            ASSERT_NEAR(actual, expected, std::max(1e-12, 1e-13 * std::abs(expected)));
    }

    void CheckPowZeroBaseLane(
        double b, double exponent, bool activeBase, bool activeExp, const Jit::Kernel_& kernel, const std::vector<Jit::Pack_>& space, size_t lane) {
        AAD::RecordingScope_ scope;
        AAD::Number_ ab(b), ae(exponent);
        if (activeBase)
            scope.RegisterInput(ab, b);
        if (activeExp)
            scope.RegisterInput(ae, exponent);
        scope.StartRecording();
        const AAD::Number_ y = Dal::pow(ab, ae);
        scope.FinishRecording();
        AAD::Adjoint(y) = 1.0;
        scope.Reverse();
        AssertNearOrNan(space[kernel.outputs_[0]][lane], AAD::Value(y));
        if (activeBase)
            AssertNearOrNan(space[kernel.primalPacks_][lane], AAD::Adjoint(ab));
        if (activeExp) {
            const size_t idx = activeBase ? 1U : 0U;
            AssertNearOrNan(space[kernel.primalPacks_ + idx][lane], AAD::Adjoint(ae));
        }
    }

    void CheckPowZeroBaseCase(double exponent, bool activeBase, bool activeExp) {
        Jit::RecordScope_ rec;
        const Jit::RecordNumber_ base = activeBase ? rec.MarkInput(2.0) : Jit::RecordNumber_(2.0);
        const Jit::RecordNumber_ expVal = activeExp ? rec.MarkInput(exponent) : Jit::RecordNumber_(exponent);
        rec.MarkOutput(Jit::pow(base, expVal));
        const auto kernel = rec.Compile();
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        if (activeBase)
            space[0] = {0.0, 2.0, 0.0, 3.0};
        if (activeExp)
            space[activeBase ? 1U : 0U].fill(exponent);
        kernel.Prepare(space.data());
        kernel.Forward(space.data());
        kernel.ClearAdjoints(space.data());
        kernel.ClearSeeds(space.data());
        space[kernel.outputSeeds_[0]].fill(1.0);
        kernel.Reverse(space.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            const double b = activeBase ? space[0][lane] : 2.0;
            ASSERT_NO_FATAL_FAILURE(CheckPowZeroBaseLane(b, exponent, activeBase, activeExp, kernel, space, lane));
        }
    }

    void CheckSpecialTails(Jit::Op_ op, const Jit::Pack_& inputs) {
        Jit::Graph_ g{1, 0};
        g.AddOutput(Jit::Unary(op, g.Input(0)).slot_);
        const auto kernel = Jit::Compile(g);
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        space[0] = inputs;
        kernel.Forward(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.outputSeeds_[0]].fill(1.0);
        kernel.Reverse(space.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            const auto ref = EvalWithAad({inputs[lane]}, [&](const auto& v) -> AAD::Number_ {
                if (op == Jit::Op_::NCDF)
                    return Dal::NCDF(v[0]);
                if (op == Jit::Op_::NPDF)
                    return Dal::NPDF(v[0]);
                if (op == Jit::Op_::ERFC)
                    return Dal::erfc(v[0]);
                return Dal::abs(v[0]);
            });
            const double valTol = std::max(1e-13, 1e-13 * std::abs(ref.value_));
            const double gradTol = std::max(1e-13, 1e-13 * std::abs(ref.grad_[0]));
            ASSERT_NEAR(space[kernel.outputs_[0]][lane], ref.value_, valTol) << lane;
            ASSERT_NEAR(space[kernel.primalPacks_][lane], ref.grad_[0], gradTol) << lane;
        }
    }

    std::vector<std::vector<double>> ExtractBatchedJacobian(const Jit::Kernel_& kernel, std::vector<Jit::Pack_>* space) {
        const size_t numOutputs = kernel.outputs_.size();
        const size_t numInputs = kernel.activeInputs_;
        std::vector<std::vector<double>> jac(numOutputs, std::vector<double>(numInputs, 0.0));
        for (size_t base = 0; base < numOutputs; base += 4) {
            kernel.ClearAdjoints(space->data());
            kernel.ClearSeeds(space->data());
            const size_t width = std::min<size_t>(4, numOutputs - base);
            for (size_t lane = 0; lane < width; ++lane)
                (*space)[kernel.outputSeeds_[base + lane]][lane] = 1.0;
            kernel.Reverse(space->data());
            for (size_t lane = 0; lane < width; ++lane)
                for (size_t i = 0; i < numInputs; ++i)
                    jac[base + lane][i] = (*space)[kernel.primalPacks_ + i][lane];
        }
        return jac;
    }

    void CheckJacobianMatchesAad(const Jit::Kernel_& kernel, const std::array<double, 4>& activeVals, const std::array<double, 2>& varyingVals) {
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (size_t i = 0; i < 4; ++i)
            space[i].fill(activeVals[i]);
        for (size_t j = 0; j < 2; ++j)
            space[4 + j].fill(varyingVals[j]);
        kernel.Prepare(space.data());
        kernel.Forward(space.data());
        const auto jac = ExtractBatchedJacobian(kernel, &space);

        for (size_t k = 0; k < kernel.outputs_.size(); ++k) {
            const auto ref = EvalWithAad({activeVals[0], activeVals[1], activeVals[2], activeVals[3]}, [&](const auto& a) {
                std::vector<AAD::Number_> v{AAD::Number_(varyingVals[0]), AAD::Number_(varyingVals[1])};
                return MultiOutputModel(a, v)[k];
            });
            ASSERT_NEAR(space[kernel.outputs_[k]][0], ref.value_, std::max(1e-13, 1e-13 * std::abs(ref.value_))) << k;
            for (size_t i = 0; i < 4; ++i)
                ASSERT_NEAR(jac[k][i], ref.grad_[i], std::max(1e-12, 1e-13 * std::abs(ref.grad_[i]))) << k << "," << i;
        }
    }

    std::vector<Jit::Pack_> MakeTwoNormalBatch(size_t packs) {
        std::vector<Jit::Pack_> normals(packs * 2);
        for (size_t p = 0; p < packs; ++p) {
            for (size_t l = 0; l < 4; ++l) {
                normals[p * 2][l] = -0.7 + 0.11 * static_cast<double>(p * 4 + l);
                normals[p * 2 + 1][l] = 0.5 - 0.09 * static_cast<double>(p * 4 + l);
            }
        }
        return normals;
    }

    void AccumulateSinglePackRef(const Jit::Kernel_& kernel,
                                 const std::vector<Jit::Pack_>& normals,
                                 const std::vector<Jit::Pack_>& fwdOut,
                                 std::array<Jit::Pack_, 3>* refAcc,
                                 std::array<Jit::Pack_, 2>* refGrad) {
        std::vector<Jit::Pack_> refSpace(kernel.workspacePacks_);
        refSpace[0].fill(1.5);
        refSpace[1].fill(0.4);
        kernel.Prepare(refSpace.data());
        refSpace[kernel.outputSeeds_[0]].fill(1.0);
        refSpace[kernel.outputSeeds_[1]].fill(0.5);
        refSpace[kernel.outputSeeds_[2]].fill(2.0);
        const size_t packs = normals.size() / 2;
        for (size_t p = 0; p < packs; ++p) {
            refSpace[2] = normals[p * 2];
            refSpace[3] = normals[p * 2 + 1];
            kernel.run_(refSpace.data());
            for (size_t k = 0; k < 3; ++k) {
                for (size_t l = 0; l < 4; ++l) {
                    ASSERT_DOUBLE_EQ(fwdOut[p * 3 + k][l], refSpace[kernel.outputs_[k]][l]) << p << "," << k << "," << l;
                    (*refAcc)[k][l] += refSpace[kernel.outputs_[k]][l];
                }
            }
            for (size_t i = 0; i < 2; ++i)
                for (size_t l = 0; l < 4; ++l)
                    (*refGrad)[i][l] += refSpace[kernel.primalPacks_ + i][l];
        }
    }

    void CheckBatchMatchesSinglePack(const Jit::Kernel_& kernel,
                                     const std::vector<Jit::Pack_>& normals,
                                     const std::vector<Jit::Pack_>& fwdOut,
                                     const std::array<Jit::Pack_, 3>& batchAcc,
                                     const std::vector<Jit::Pack_>& batchSpace) {
        std::array<Jit::Pack_, 3> refAcc{};
        std::array<Jit::Pack_, 2> refGrad{};
        for (auto& pack : refAcc)
            pack.fill(0.0);
        for (auto& pack : refGrad)
            pack.fill(0.0);
        ASSERT_NO_FATAL_FAILURE(AccumulateSinglePackRef(kernel, normals, fwdOut, &refAcc, &refGrad));
        for (size_t k = 0; k < 3; ++k)
            for (size_t l = 0; l < 4; ++l)
                ASSERT_NEAR(batchAcc[k][l], refAcc[k][l], 1e-12) << k << "," << l;
        for (size_t i = 0; i < 2; ++i)
            for (size_t l = 0; l < 4; ++l)
                ASSERT_NEAR(batchSpace[kernel.primalPacks_ + i][l], refGrad[i][l], 1e-12) << i << "," << l;
    }

    void VerifySwapJacobianAgainstAad(const Dal::CurveCalibrationSpec_& spec,
                                      const Dal::Tape::SwapGraph_& swapGraph,
                                      const Dal::Vector_<>& quotes,
                                      const Dal::Vector_<>& evalLogDf,
                                      const Jit::Kernel_& kernel,
                                      const std::vector<Jit::Pack_>& space,
                                      const std::vector<std::vector<double>>& jitJac) {
        const size_t nKnots = evalLogDf.size();
        const size_t nSwaps = quotes.size();
        AAD::RecordingScope_ scope;
        Dal::Vector_<AAD::Number_> aadLogDf(nKnots);
        for (size_t i = 0; i < nKnots; ++i)
            scope.RegisterInput(aadLogDf[i], evalLogDf[i]);
        scope.StartRecording();
        const TestLogLinearCurve_<AAD::Number_> aadCurve(spec.today_, spec.knotDates_, aadLogDf, spec.liborBasis_);
        auto aadResiduals = swapGraph.Evaluate(aadCurve, quotes);
        scope.FinishRecording();
        for (size_t row = 0; row < nSwaps; ++row) {
            ASSERT_NEAR(space[kernel.outputs_[row]][0], AAD::Value(aadResiduals[row]), 1e-13) << row;
            scope.ClearAdjoints();
            AAD::Adjoint(aadResiduals[row]) = 1.0;
            scope.Reverse();
            for (size_t j = 0; j < nKnots; ++j)
                ASSERT_NEAR(jitJac[row][j], AAD::Adjoint(aadLogDf[j]), 1e-12) << row << "," << j;
        }
    }

    template <class OptFn_> void CheckOptionTemplate(OptFn_ optFn, const Dal::OptionType_& type, const std::array<std::array<double, 3>, 4>& cases) {
        Jit::RecordScope_ rec;
        const auto fwd = rec.MarkInput(cases[0][0]);
        const auto vol = rec.MarkInput(cases[0][1]);
        const auto strike = rec.MarkInput(cases[0][2]);
        rec.MarkOutput(optFn(fwd, vol, strike, type));
        const auto kernel = rec.Compile();
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (size_t lane = 0; lane < 4; ++lane) {
            space[0][lane] = cases[lane][0];
            space[1][lane] = cases[lane][1];
            space[2][lane] = cases[lane][2];
        }
        kernel.Forward(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.outputSeeds_[0]].fill(1.0);
        kernel.Reverse(space.data());

        for (size_t lane = 0; lane < 4; ++lane) {
            const auto ref =
                EvalWithAad({cases[lane][0], cases[lane][1], cases[lane][2]}, [&](const auto& v) { return optFn(v[0], v[1], v[2], type); });
            ASSERT_NEAR(space[kernel.outputs_[0]][lane], ref.value_, std::max(1e-12, 1e-13 * std::abs(ref.value_))) << lane;
            for (size_t i = 0; i < 3; ++i)
                ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], ref.grad_[i], std::max(1e-12, 1e-13 * std::abs(ref.grad_[i]))) << lane << "," << i;
        }
    }
} // namespace

TEST(JitRecordTest, TestSharingPreservesOperandIdentityAndOrder) {
    Jit::RecordScope_ rec;
    rec.ShareOperations();
    const auto x = rec.MarkInput(2.0);
    const auto y = rec.MarkInput(2.0);
    const auto diff = x - y;
    ASSERT_EQ(rec.Materialize(diff), rec.Materialize(x - y));
    ASSERT_NE(rec.Materialize(diff), rec.Materialize(y - x));
    ASSERT_NE(rec.Materialize(diff), rec.Materialize(x + y));
    ASSERT_NE(rec.Materialize(Jit::Select(x > y, x, y)), rec.Materialize(Jit::Select(x > y, x, x)));
    if (!Jit::Available())
        return;
    rec.MarkOutput(diff + (x - y));
    const auto kernel = rec.Compile();
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    space[0].fill(5.0);
    space[1].fill(3.0);
    kernel.Forward(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.outputSeeds_[0]].fill(1.0);
    kernel.Reverse(space.data());
    ASSERT_DOUBLE_EQ(space[kernel.outputs_[0]][0], 4.0);
    ASSERT_DOUBLE_EQ(space[kernel.primalPacks_][0], 2.0);
    ASSERT_DOUBLE_EQ(space[kernel.primalPacks_ + 1][0], -2.0);
}

TEST(JitRecordTest, TestUnaryAndBinaryMathOpsMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::RecordScope_ rec;
    const std::vector<Jit::RecordNumber_> x{rec.MarkInput(1.5), rec.MarkInput(-0.4), rec.MarkInput(0.8)};
    rec.MarkOutput(MathOpsExpression(x));
    const auto kernel = rec.Compile();

    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    space[0] = {-2.25, -0.5, 0.75, 3.1};
    space[1] = {-3.5, -0.25, 0.0, 4.2};
    space[2] = {-1.8, 0.0, 0.9, 2.7};
    kernel.Forward(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.outputSeeds_[0]].fill(1.0);
    kernel.Reverse(space.data());

    for (size_t lane = 0; lane < 4; ++lane) {
        const auto ref = EvalWithAad({space[0][lane], space[1][lane], space[2][lane]}, [](const auto& v) { return MathOpsExpression(v); });
        ASSERT_NEAR(space[kernel.outputs_[0]][lane], ref.value_, std::max(1e-12, 1e-13 * std::abs(ref.value_))) << lane;
        for (size_t i = 0; i < 3; ++i)
            ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], ref.grad_[i], std::max(1e-12, 1e-13 * std::abs(ref.grad_[i]))) << lane << "," << i;
    }

    ASSERT_NO_FATAL_FAILURE(CheckSpecialTails(Jit::Op_::NCDF, {-9.0, -7.0, 0.0, 8.5}));
    ASSERT_NO_FATAL_FAILURE(CheckSpecialTails(Jit::Op_::NPDF, {-12.0, -10.0, 2.5, 11.5}));
    ASSERT_NO_FATAL_FAILURE(CheckSpecialTails(Jit::Op_::ERFC, {-6.5, -2.0, 3.0, 6.2}));
    ASSERT_NO_FATAL_FAILURE(CheckSpecialTails(Jit::Op_::ABS, {-3.5, -0.0, 0.0, 4.25}));

    ASSERT_NO_FATAL_FAILURE(CheckPowZeroBaseCase(1.0, true, false));
    ASSERT_NO_FATAL_FAILURE(CheckPowZeroBaseCase(3.0, true, true));
    ASSERT_NO_FATAL_FAILURE(CheckPowZeroBaseCase(0.5, true, true));
    ASSERT_NO_FATAL_FAILURE(CheckPowZeroBaseCase(-1.0, true, true));
}

TEST(JitRecordTest, TestCompareMaskAndSelectBranchless) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::RecordScope_ rec;
    const std::vector<Jit::RecordNumber_> x{rec.MarkInput(2.0), rec.MarkInput(1.0), rec.MarkInput(0.5)};
    rec.MarkOutput(BranchlessPayoff(x));
    const auto kernel = rec.Compile();

    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    // Each lane exercises a distinct combination of comparison predicates and Select branches.
    space[0] = {3.0, 1.0, 2.0, 0.5};
    space[1] = {1.0, 2.0, 2.0, 1.5};
    space[2] = {0.75, -0.5, -2.0, 0.0};
    kernel.Forward(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.outputSeeds_[0]].fill(1.0);
    kernel.Reverse(space.data());

    for (size_t lane = 0; lane < 4; ++lane) {
        const auto [refVal, refGrad] = ReferenceBranchless_::Eval(space[0][lane], space[1][lane], space[2][lane]);
        ASSERT_DOUBLE_EQ(space[kernel.outputs_[0]][lane], refVal) << lane;
        for (size_t i = 0; i < 3; ++i)
            ASSERT_DOUBLE_EQ(space[kernel.primalPacks_ + i][lane], refGrad[i]) << lane << "," << i;
    }
}

TEST(JitRecordTest, TestDecoupledForwardReverseAndBatchedJacobian) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::RecordScope_ rec;
    // Deliberately interleave MarkInput and MarkInputNoDiff to verify slot remapping.
    const auto a0 = rec.MarkInput(1.2);
    const auto v0 = rec.MarkInputNoDiff(0.3);
    const auto a1 = rec.MarkInput(0.8);
    const auto a2 = rec.MarkInput(1.5);
    const auto v1 = rec.MarkInputNoDiff(-0.4);
    const auto a3 = rec.MarkInput(0.6);
    const auto outs = MultiOutputModel(std::vector<Jit::RecordNumber_>{a0, a1, a2, a3}, std::vector<Jit::RecordNumber_>{v0, v1});
    for (const auto& y : outs)
        rec.MarkOutput(y);
    ASSERT_EQ(rec.ActiveInputCount(), 4U);
    ASSERT_EQ(rec.VaryingInputCount(), 2U);
    ASSERT_EQ(rec.OutputCount(), 6U);

    const auto kernel = rec.Compile();
    ASSERT_EQ(kernel.activeInputs_, 4U);
    ASSERT_EQ(kernel.outputs_.size(), 6U);
    ASSERT_EQ(kernel.outputSeeds_.size(), 6U);
    ASSERT_NO_FATAL_FAILURE(CheckJacobianMatchesAad(kernel, {1.2, 0.8, 1.5, 0.6}, {0.3, -0.4}));
    ASSERT_NO_FATAL_FAILURE(CheckJacobianMatchesAad(kernel, {0.4, 2.1, -0.7, 1.9}, {-0.6, 1.25}));
}

TEST(JitRecordTest, TestMultiOutputAliasingAndEdgeCases) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::RecordScope_ rec;
    const auto x0 = rec.MarkInput(2.0);
    const auto x1 = rec.MarkInput(3.0);
    const auto z0 = rec.MarkInputNoDiff(0.5);
    const auto y0 = x0 * x1 + z0;
    const auto y1 = y0 * 2.0 + x1;
    // Duplicate output (y0 twice), chained output (y0 -> y1), active input alias (x0), constant (7.25), passive (z0).
    rec.MarkOutput(y0);
    rec.MarkOutput(y0);
    rec.MarkOutput(y1);
    rec.MarkOutput(x0);
    rec.MarkOutput(Jit::RecordNumber_(7.25));
    rec.MarkOutput(z0);

    const auto kernel = rec.Compile();
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    space[0] = {2.0, 1.5, -1.0, 4.0};
    space[1] = {3.0, 2.5, 0.5, -2.0};
    space[2] = {0.5, -0.25, 1.0, 0.75};
    kernel.Prepare(space.data());
    kernel.Forward(space.data());
    kernel.ClearAdjoints(space.data());
    const std::array<double, 6> seeds{1.0, 2.0, 3.0, 5.0, 7.0, 11.0};
    for (size_t k = 0; k < 6; ++k)
        space[kernel.outputSeeds_[k]].fill(seeds[k]);
    kernel.Reverse(space.data());

    for (size_t lane = 0; lane < 4; ++lane) {
        const double a = space[0][lane], b = space[1][lane], z = space[2][lane];
        const double v0 = a * b + z;
        const double v1 = 2.0 * v0 + b;
        ASSERT_DOUBLE_EQ(space[kernel.outputs_[0]][lane], v0);
        ASSERT_DOUBLE_EQ(space[kernel.outputs_[1]][lane], v0);
        ASSERT_DOUBLE_EQ(space[kernel.outputs_[2]][lane], v1);
        ASSERT_DOUBLE_EQ(space[kernel.outputs_[3]][lane], a);
        ASSERT_DOUBLE_EQ(space[kernel.outputs_[4]][lane], 7.25);
        ASSERT_DOUBLE_EQ(space[kernel.outputs_[5]][lane], z);
        // Seed combination: (1 + 2 + 2*3) * d(y0) + 3 * d(x1) + 5 * d(x0)
        ASSERT_DOUBLE_EQ(space[kernel.primalPacks_][lane], 9.0 * b + 5.0);
        ASSERT_DOUBLE_EQ(space[kernel.primalPacks_ + 1][lane], 9.0 * a + 3.0);
    }

    // Calling run_ must match decoupled Forward + Reverse with the same seeds intact.
    kernel.run_(space.data());
    for (size_t lane = 0; lane < 4; ++lane) {
        const double a = space[0][lane], b = space[1][lane];
        ASSERT_DOUBLE_EQ(space[kernel.primalPacks_][lane], 9.0 * b + 5.0);
        ASSERT_DOUBLE_EQ(space[kernel.primalPacks_ + 1][lane], 9.0 * a + 3.0);
    }
}

TEST(JitRecordTest, TestForwardBatchAndMultiOutputRunBatch) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::RecordScope_ rec;
    const auto x0 = rec.MarkInput(1.5);
    const auto x1 = rec.MarkInput(0.4);
    const auto z0 = rec.MarkInputNoDiff(0.2);
    const auto z1 = rec.MarkInputNoDiff(-0.1);
    const auto out0 = x0 * Jit::exp(x1 * z0);
    const auto out1 = Jit::Select(z1 > 0.0, out0 + z1, x0 - z1);
    const auto out2 = Jit::NCDF(z0 + z1) * x1;
    rec.MarkOutput(out0);
    rec.MarkOutput(out1);
    rec.MarkOutput(out2);
    const auto kernel = rec.Compile();

    constexpr size_t PACKS = 8;
    auto normals = MakeTwoNormalBatch(PACKS);
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    space[0].fill(1.5);
    space[1].fill(0.4);
    kernel.Prepare(space.data());

    std::vector<Jit::Pack_> fwdOut(PACKS * 3);
    kernel.forwardBatch_(space.data(), normals.data(), 0, fwdOut.data());
    kernel.forwardBatch_(space.data(), normals.data(), PACKS, fwdOut.data());

    std::array<Jit::Pack_, 3> batchAcc{};
    for (auto& pack : batchAcc)
        pack.fill(0.0);
    kernel.ClearAdjoints(space.data());
    space[kernel.outputSeeds_[0]].fill(1.0);
    space[kernel.outputSeeds_[1]].fill(0.5);
    space[kernel.outputSeeds_[2]].fill(2.0);
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), PACKS, batchAcc.data()), 0U);
    ASSERT_NO_FATAL_FAILURE(CheckBatchMatchesSinglePack(kernel, normals, fwdOut, batchAcc, space));

    // Non-finite second output must fail batch guard at the exact offending pack index (1-based).
    normals[3 * 2 + 1][2] = std::numeric_limits<double>::quiet_NaN();
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), PACKS, batchAcc.data()), 4U);
    ASSERT_THROW(kernel.Validate(space.data(), 4), Jit::Unsupported_);
}

TEST(JitRecordTest, TestNestedRecordScopeAndLiveFpPreservation) {
    if (!Jit::Available())
        GTEST_SKIP();
    ASSERT_EQ(Jit::RecordScope_::Current(), nullptr);
    {
        Jit::RecordScope_ outer;
        ASSERT_EQ(Jit::RecordScope_::Current(), &outer);
        ASSERT_THROW((void)outer.BuildGraph(), Jit::Unsupported_);
        const auto ox = outer.MarkInput(2.0);
        {
            Jit::RecordScope_ inner;
            ASSERT_EQ(Jit::RecordScope_::Current(), &inner);
            const auto ix = inner.MarkInput(3.0);
            ASSERT_THROW((void)(ox + ix), Jit::Unsupported_);
            inner.MarkOutput(ix * ix);
            ASSERT_EQ(inner.BuildGraph().OutputCount(), 1U);
        }
        ASSERT_EQ(Jit::RecordScope_::Current(), &outer);
        outer.MarkOutput(Jit::NCDF(ox) + Jit::erfc(ox) + Jit::pow(ox, 1.5));
        const auto kernel = outer.Compile();

        double live0 = 1.125, live1 = -2.375, live2 = 3.625, live3 = -4.875;
        double live4 = 5.0625, live5 = -6.1875, live6 = 7.3125, live7 = -8.4375;
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        space[0] = {-9.0, 0.0, 2.0, 9.0};
        kernel.Forward(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.outputSeeds_[0]].fill(1.0);
        kernel.Reverse(space.data());
        Jit::Pack_ out{};
        kernel.forwardBatch_(space.data(), nullptr, 1, &out);

        ASSERT_DOUBLE_EQ(live0, 1.125);
        ASSERT_DOUBLE_EQ(live1, -2.375);
        ASSERT_DOUBLE_EQ(live2, 3.625);
        ASSERT_DOUBLE_EQ(live3, -4.875);
        ASSERT_DOUBLE_EQ(live4, 5.0625);
        ASSERT_DOUBLE_EQ(live5, -6.1875);
        ASSERT_DOUBLE_EQ(live6, 7.3125);
        ASSERT_DOUBLE_EQ(live7, -8.4375);
    }
    ASSERT_EQ(Jit::RecordScope_::Current(), nullptr);
    Jit::RecordNumber_ dangling;
    {
        Jit::RecordScope_ temp;
        dangling = temp.MarkInput(1.0);
    }
    ASSERT_THROW((void)(dangling + 1.0), Jit::Unsupported_);
}

TEST(JitRecordTest, TestRecordsRealDalBlackAndBachelierTemplates) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::array<std::array<double, 3>, 4> blackCases{{{100.0, 0.20, 95.0}, {100.0, 0.35, 110.0}, {85.0, 0.15, 85.0}, {120.0, 0.50, 90.0}}};
    const std::array<std::array<double, 3>, 4> bachelierCases{
        {{0.03, 0.008, 0.025}, {0.03, 0.012, 0.02}, {0.025, 0.005, 0.022}, {0.04, 0.010, 0.035}}};
    const auto blackFn = [](const auto& f, const auto& v, const auto& k, const Dal::OptionType_& t) {
        return Dal::Distribution::BlackOpt(f, v, k, t);
    };
    const auto bachelierFn = [](const auto& f, const auto& v, const auto& k, const Dal::OptionType_& t) {
        return Dal::Distribution::BachelierOpt(f, v, k, t);
    };
    for (const auto typeVal : {Dal::OptionType_::Value_::CALL, Dal::OptionType_::Value_::PUT, Dal::OptionType_::Value_::STRADDLE}) {
        const Dal::OptionType_ type(typeVal);
        ASSERT_NO_FATAL_FAILURE(CheckOptionTemplate(blackFn, type, blackCases));
        ASSERT_NO_FATAL_FAILURE(CheckOptionTemplate(bachelierFn, type, bachelierCases));
    }
}

TEST(JitRecordTest, TestRecordsRealDalSwapGraphCalibrationJacobian) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto spec = Dal::JitCases::SwapCurve();
    Dal::Vector_<Dal::Handle_<Dal::YCInstrument_::Rate_>> rates;
    Dal::Vector_<> quotes;
    for (const auto& inst : spec.instruments_) {
        rates.push_back(inst->Precompute(Dal::Handle_<Dal::YieldCurve_>()));
        quotes.push_back(inst->MarketRate());
    }
    const auto swapGraph = Dal::Tape::SwapGraph_::Build(rates, spec.targetCollateral_);
    const size_t nKnots = spec.knotDates_.size();
    const size_t nSwaps = quotes.size();
    ASSERT_EQ(swapGraph.outputs_.size(), nSwaps);

    Dal::Vector_<> logDfInit(nKnots);
    for (size_t i = 0; i < nKnots; ++i)
        logDfInit[i] = -0.025 * static_cast<double>(i);

    Jit::RecordScope_ rec;
    Dal::Vector_<Jit::RecordNumber_> recLogDf;
    recLogDf.reserve(nKnots);
    for (size_t i = 0; i < nKnots; ++i)
        recLogDf.push_back(rec.MarkInput(logDfInit[i]));
    const TestLogLinearCurve_<Jit::RecordNumber_> recCurve(spec.today_, spec.knotDates_, recLogDf, spec.liborBasis_);
    const auto recResiduals = swapGraph.Evaluate(recCurve, quotes);
    for (const auto& r : recResiduals)
        rec.MarkOutput(r);
    const auto kernel = rec.Compile();

    // Evaluate at a DIFFERENT curve state than recorded to prove graph reuse across solver iterations.
    Dal::Vector_<> evalLogDf(nKnots);
    for (size_t i = 0; i < nKnots; ++i)
        evalLogDf[i] = -0.032 * static_cast<double>(i) - 0.0004 * static_cast<double>(i * i);

    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    for (size_t i = 0; i < nKnots; ++i)
        space[i].fill(evalLogDf[i]);
    kernel.Forward(space.data());
    const auto jitJac = ExtractBatchedJacobian(kernel, &space);
    ASSERT_NO_FATAL_FAILURE(VerifySwapJacobianAgainstAad(spec, swapGraph, quotes, evalLogDf, kernel, space, jitJac));
}

TEST(JitRecordTest, TestReverseStubsPreserveLiveAdjointRegistersAndSpills) {
    if (!Jit::Available())
        GTEST_SKIP();
    static constexpr size_t COUNT = 16;
    const auto evalExpr = [](const auto& x) {
        using namespace Dal;
        using Scalar_ = std::decay_t<decltype(x[0])>;
        const Scalar_ base = x[0];
        const Scalar_ expo = x[1];
        std::vector<Scalar_> terms;
        terms.reserve(COUNT);
        for (size_t i = 0; i < COUNT; ++i) {
            const double c = 0.1 * static_cast<double>(i + 1);
            terms.emplace_back(base * (1.0 + c) + expo * (0.5 - 0.02 * static_cast<double>(i)));
        }
        Scalar_ acc = pow(base, expo) + NCDF(terms[0]) + erfc(terms[1]);
        for (size_t i = 2; i < COUNT; ++i)
            acc = acc + terms[i] * NCDF(terms[i] * 0.25) + erfc(terms[i] * 0.15);
        return acc;
    };

    Jit::RecordScope_ rec;
    const std::vector<Jit::RecordNumber_> rx{rec.MarkInput(1.5), rec.MarkInput(2.5)};
    rec.MarkOutput(evalExpr(rx));
    const auto kernel = rec.Compile();

    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    // Lane 0 triggers cold POW(0, 3) fallback while 16 reverse adjoints are live in ymm3..ymm15 + spill slots.
    space[0] = {0.0, 1.2, 2.3, 0.7};
    space[1] = {3.0, 1.5, 2.2, 0.8};
    kernel.Forward(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.outputSeeds_[0]].fill(1.0);
    kernel.Reverse(space.data());

    for (size_t lane = 0; lane < 4; ++lane) {
        const auto ref = EvalWithAad({space[0][lane], space[1][lane]}, [&](const auto& v) { return evalExpr(v); });
        ASSERT_NEAR(space[kernel.outputs_[0]][lane], ref.value_, std::max(1e-12, 1e-13 * std::abs(ref.value_))) << lane;
        for (size_t i = 0; i < 2; ++i)
            ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], ref.grad_[i], std::max(1e-11, 1e-12 * std::abs(ref.grad_[i]))) << lane << "," << i;
    }
}

TEST(JitRecordTest, TestCacheDistinguishesMultiOutputGraphs) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::Graph_ g1{2, 0};
    const auto a1 = g1.Input(0) + g1.Input(1);
    const auto b1 = g1.Input(0) * g1.Input(1);
    const auto c1 = g1.Input(0) - g1.Input(1);
    g1.AddOutput(a1.slot_);
    g1.AddOutput(b1.slot_);

    Jit::Graph_ g2 = g1;
    g2.outputs_[1] = c1.slot_;

    Jit::Graph_ g3 = g1;
    g3.outputs_.clear();
    g3.root_ = a1.slot_;

    const auto k1 = Jit::Compile(g1);
    const auto k2 = Jit::Compile(g2);
    const auto k3 = Jit::Compile(g3);
    ASSERT_NE(k1.forward_, k2.forward_);
    ASSERT_NE(k1.forward_, k3.forward_);
    ASSERT_TRUE(Jit::Compile(g1).cacheHit_);
    ASSERT_TRUE(Jit::Compile(g2).cacheHit_);
    ASSERT_EQ(k1.outputs_.size(), 2U);
    ASSERT_EQ(k2.outputs_.size(), 2U);
    ASSERT_EQ(k3.outputs_.size(), 1U);
}

namespace {
    void CheckCompiledSwapCalibration(Dal::CurveParameterization_ parameterization, Dal::LogDfScheme_ scheme) {
        SCOPED_TRACE(std::string(parameterization.String()) + "/" + scheme.String());
        auto spec = Dal::JitCases::SwapCurve();
        spec.parameterization_ = parameterization;
        spec.logDfScheme_ = scheme;
        if (parameterization == Dal::CurveParameterization_::Value_::ZERO_RATE ||
            parameterization == Dal::CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD)
            spec.knotDates_.erase(spec.knotDates_.begin());
        const auto run = [&](const char* engine) {
            const AAD::EngineScope_ select(engine);
            return Dal::JitCases::Calibrate(spec);
        };
        const auto reference = run("AADET");
        const auto sweepsBefore = AAD::SweepStatistics();
        const auto graphBefore = Dal::Tape::SwapGraphStatistics();
        const auto actual = run("JIT");
        const auto sweepsAfter = AAD::SweepStatistics();
        const auto graphAfter = Dal::Tape::SwapGraphStatistics();
        ASSERT_GT(sweepsAfter.jit_, sweepsBefore.jit_);
        ASSERT_EQ(sweepsAfter.aadet_, sweepsBefore.aadet_);
        ASSERT_EQ(graphAfter.builds_ - graphBefore.builds_, 1U);
        ASSERT_GT(graphAfter.evaluations_ - graphBefore.evaluations_, 1U);
        ASSERT_EQ(actual.size(), reference.size());
        for (size_t i = 0; i < actual.size(); ++i)
            ASSERT_NEAR(actual[i], reference[i], 1e-11) << i;
    }
} // namespace

TEST(JitRecordTest, TestCompiledSwapGraphCalibratesAllCurveParameterizations) {
    if (!Jit::Available())
        GTEST_SKIP();
    using Param_ = Dal::CurveParameterization_::Value_;
    using Scheme_ = Dal::LogDfScheme_::Value_;
    CheckCompiledSwapCalibration(Param_::LOG_DISCOUNT, Scheme_::LOG_LINEAR);
    CheckCompiledSwapCalibration(Param_::LOG_DISCOUNT, Scheme_::LOG_CUBIC_NATURAL);
    CheckCompiledSwapCalibration(Param_::LOG_DISCOUNT, Scheme_::MIXED);
    CheckCompiledSwapCalibration(Param_::ZERO_RATE, Scheme_::LOG_LINEAR);
    CheckCompiledSwapCalibration(Param_::ZERO_RATE, Scheme_::LOG_CUBIC_NATURAL);
    CheckCompiledSwapCalibration(Param_::PIECEWISE_CONSTANT_FWD, Scheme_::LOG_LINEAR);
    CheckCompiledSwapCalibration(Param_::PIECEWISE_LINEAR_FWD, Scheme_::LOG_LINEAR);
}

namespace {
    Jit::LoopBody_ BuildGbmBarrierStepBody() {
        // Invariants: [0]=drift, [1]=vol, [2]=barrier
        // Carries:    [3]=logSpot, [4]=sumSpot, [5]=alive
        // Params:     [6]=dt, [7]=sqrtDt
        // Normals:    [8]=z
        Jit::Graph_ b{6, 3};
        const auto drift = b.Input(0);
        const auto vol = b.Input(1);
        const auto barrier = b.Input(2);
        const auto logSpot = b.Input(3);
        const auto sumSpot = b.Input(4);
        const auto alive = b.Input(5);
        const auto dt = b.Input(6);
        const auto sqrtDt = b.Input(7);
        const auto z = b.Input(8);
        const auto nextLog = logSpot + drift * dt + vol * sqrtDt * z;
        const auto spot = Jit::Exp(nextLog);
        b.guards_.spots_.push_back(spot.slot_);
        const auto nextSum = sumSpot + spot;
        const auto deg = Jit::Min(b.Literal(1.0), Jit::Max(b.Literal(0.0), (spot - barrier + 0.5) / 1.0));
        b.guards_.degrees_.push_back(deg.slot_);
        const auto nextAlive = (b.Literal(1.0) - deg) * alive;
        b.AddOutput(nextLog.slot_);
        b.AddOutput(nextSum.slot_);
        b.AddOutput(nextAlive.slot_);
        return {3, 3, 2, 1, std::move(b)};
    }

    std::vector<double> MakeStepSchedule(size_t steps) {
        std::vector<double> params(steps * 2);
        for (size_t t = 0; t < steps; ++t) {
            const double dt = (t % 5 == 4) ? (3.0 / 365.0) : (1.0 / 365.0);
            params[2 * t] = dt;
            params[2 * t + 1] = std::sqrt(dt);
        }
        return params;
    }

    AadEval_ EvalGbmBarrierLoopAad(const std::vector<double>& x, const std::vector<double>& z, size_t steps) {
        const auto params = MakeStepSchedule(steps);
        return EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) {
            const auto spot0 = in[0], vol = in[1], rate = in[2], barrier = in[3];
            const auto drift = rate - 0.5 * vol * vol;
            AAD::Number_ logSpot = Dal::log(spot0);
            AAD::Number_ sumSpot(0.0);
            AAD::Number_ alive(1.0);
            for (size_t t = 0; t < steps; ++t) {
                logSpot = logSpot + drift * params[2 * t] + vol * params[2 * t + 1] * z[t];
                const auto spot = Dal::exp(logSpot);
                sumSpot = sumSpot + spot;
                const auto deg = Dal::min(AAD::Number_(1.0), Dal::max(AAD::Number_(0.0), (spot - barrier + 0.5) / 1.0));
                alive = (1.0 - deg) * alive;
            }
            return alive * (sumSpot / static_cast<double>(steps));
        });
    }
    void FillSyntheticLoopNormals(size_t steps, std::vector<Jit::Pack_>* normals, std::array<std::vector<double>, 4>* laneZ) {
        normals->resize(steps);
        for (size_t lane = 0; lane < 4; ++lane)
            (*laneZ)[lane].resize(steps);
        for (size_t t = 0; t < steps; ++t) {
            for (size_t lane = 0; lane < 4; ++lane) {
                const double val = 0.03 * std::sin(0.17 * static_cast<double>(t + 1) + 1.3 * static_cast<double>(lane));
                (*normals)[t][lane] = val;
                (*laneZ)[lane][t] = val;
            }
        }
    }

    void CheckLoopLaneMatchesAad(const std::vector<double>& x,
                                 const std::vector<double>& z,
                                 size_t steps,
                                 double actualVal,
                                 const Jit::Pack_* adjoints,
                                 size_t lane) {
        const auto ref = EvalGbmBarrierLoopAad(x, z, steps);
        ASSERT_NEAR(actualVal, ref.value_, 1e-10) << lane;
        for (size_t i = 0; i < x.size(); ++i)
            ASSERT_NEAR(adjoints[i][lane], ref.grad_[i], std::max(1e-10, 1e-10 * std::abs(ref.grad_[i]))) << lane << "/" << i;
    }

    AadEval_ EvalChainedLoopAad(const std::vector<double>& x,
                                const std::vector<double>& sched,
                                const std::vector<double>& z,
                                size_t half,
                                bool second) {
        return EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) {
            const auto d = in[2] - 0.5 * in[1] * in[1];
            AAD::Number_ ls = Dal::log(in[0]), sum(0.0), alive(1.0), bonus(0.0);
            for (size_t seg = 0; seg < 2; ++seg) {
                for (size_t t = 0; t < half; ++t) {
                    ls = ls + d * sched[2 * t] + in[1] * sched[2 * t + 1] * z[seg * half + t];
                    const auto s = Dal::exp(ls);
                    sum = sum + s;
                    const auto deg = Dal::min(AAD::Number_(1.0), Dal::max(AAD::Number_(0.0), (s - in[3] + 0.5) / 1.0));
                    alive = (1.0 - deg) * alive;
                }
                if (seg == 0)
                    bonus = alive * Dal::exp(ls) * 0.1;
            }
            return second ? AAD::Number_(Dal::exp(ls) * alive) : AAD::Number_(bonus + alive * (sum / static_cast<double>(2 * half)));
        });
    }

    void CheckMultiOutputRowMatchesAad(const Jit::Kernel_& kernel,
                                       std::vector<Jit::Pack_>* space,
                                       size_t row,
                                       const AadEval_& ref) {
        kernel.ClearAdjoints(space->data());
        kernel.ClearSeeds(space->data());
        (*space)[kernel.outputSeeds_[row]].fill(1.0);
        kernel.Reverse(space->data());
        ASSERT_NEAR((*space)[kernel.outputs_[row]][0], ref.value_, 1e-10);
        for (size_t i = 0; i < ref.grad_.size(); ++i)
            ASSERT_NEAR((*space)[kernel.primalPacks_ + i][0], ref.grad_[i], std::max(1e-10, 1e-10 * std::abs(ref.grad_[i]))) << row << "/" << i;
    }
} // namespace

TEST(JitRecordTest, TestLoopBlockLongPathMatchesAadetAndStaysCompact) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 1000;
    Jit::Graph_ g{4, STEPS};
    const auto spot0 = g.Input(0), vol = g.Input(1), rate = g.Input(2), barrier = g.Input(3);
    const auto drift = rate - vol * vol * 0.5;
    const auto initLog = Jit::Log(spot0);
    const size_t bodyId = Jit::AddLoopBody(&g, BuildGbmBarrierStepBody());
    const auto out = Jit::AddLoop(&g, {bodyId, STEPS, 0, {drift.slot_, vol.slot_, barrier.slot_},
                                       {initLog.slot_, g.Literal(0.0).slot_, g.Literal(1.0).slot_}, MakeStepSchedule(STEPS), {}});
    const auto payoff = out[2] * (out[1] / static_cast<double>(STEPS));
    g.root_ = payoff.slot_;

    const auto kernel = Jit::Compile(g);
    ASSERT_TRUE(Jit::Compile(g).cacheHit_);
    // Executable code + 16KB schedule stays compact instead of 200KB+ unrolled machine code.
    ASSERT_LT(kernel.codeBytes_, 28000U);

    const std::vector<double> x{100.0, 0.22, 0.04, 150.0};
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    for (size_t i = 0; i < 4; ++i)
        space[i].fill(x[i]);
    std::vector<Jit::Pack_> normals;
    std::array<std::vector<double>, 4> laneZ;
    FillSyntheticLoopNormals(STEPS, &normals, &laneZ);

    kernel.Prepare(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.primalPacks_ + 4].fill(1.0);
    Jit::Pack_ payoffAcc{};
    payoffAcc.fill(0.0);
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), 1, &payoffAcc), 0U);
    for (size_t lane = 0; lane < 4; ++lane)
        ASSERT_NO_FATAL_FAILURE(CheckLoopLaneMatchesAad(x, laneZ[lane], STEPS, payoffAcc[lane], space.data() + kernel.primalPacks_, lane));
}

static void CheckChainedLoopJacobian(size_t half, bool checkpoint) {
    const size_t steps = 2 * half;
    Jit::Graph_ g{4, steps};
    g.checkpoint_ = checkpoint;
    const auto spot0 = g.Input(0), vol = g.Input(1), rate = g.Input(2), barrier = g.Input(3);
    const auto drift = rate - vol * vol * 0.5;
    const auto initLog = Jit::Log(spot0);
    const size_t bodyId = Jit::AddLoopBody(&g, BuildGbmBarrierStepBody());
    ASSERT_EQ(Jit::AddLoopBody(&g, BuildGbmBarrierStepBody()), bodyId);
    const auto sched = MakeStepSchedule(half);
    const auto mid = Jit::AddLoop(
        &g, {bodyId, half, 0, {drift.slot_, vol.slot_, barrier.slot_}, {initLog.slot_, g.Literal(0.0).slot_, g.Literal(1.0).slot_}, sched, {}});
    const auto midBonus = mid[2] * Jit::Exp(mid[0]) * 0.1;
    const auto end =
        Jit::AddLoop(&g, {bodyId, half, half, {drift.slot_, vol.slot_, barrier.slot_}, {mid[0].slot_, mid[1].slot_, mid[2].slot_}, sched, {}});
    const auto y0 = midBonus + end[2] * (end[1] / static_cast<double>(steps));
    const auto y1 = Jit::Exp(end[0]) * end[2];
    g.AddOutput(y0.slot_);
    g.AddOutput(y1.slot_);

    const auto kernel = Jit::Compile(g);
    const std::vector<double> x{100.0, 0.2, 0.03, 140.0};
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    for (size_t i = 0; i < 4; ++i)
        space[i].fill(x[i]);
    std::vector<double> z(steps);
    for (size_t t = 0; t < steps; ++t) {
        z[t] = 0.05 * std::cos(0.31 * static_cast<double>(t + 1));
        space[4 + t].fill(z[t]);
    }
    kernel.Prepare(space.data());
    kernel.Forward(space.data());
    for (size_t row = 0; row < 2; ++row)
        ASSERT_NO_FATAL_FAILURE(CheckMultiOutputRowMatchesAad(kernel, &space, row, EvalChainedLoopAad(x, sched, z, half, row == 1)));
}

TEST(JitRecordTest, TestLoopBlockChainedCallsAndMultiOutputJacobian) {
    if (!Jit::Available())
        GTEST_SKIP();
    ASSERT_NO_FATAL_FAILURE(CheckChainedLoopJacobian(30, false));
    ASSERT_NO_FATAL_FAILURE(CheckChainedLoopJacobian(101, true));
}

TEST(JitRecordTest, TestLoopBlockGuardsTriggerExactFailureReason) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 40;
    Jit::Graph_ g{4, STEPS};
    const auto spot0 = g.Input(0), vol = g.Input(1), rate = g.Input(2), barrier = g.Input(3);
    const auto drift = rate - vol * vol * 0.5;
    const size_t bodyId = Jit::AddLoopBody(&g, BuildGbmBarrierStepBody());
    const auto out = Jit::AddLoop(&g, {bodyId, STEPS, 0, {drift.slot_, vol.slot_, barrier.slot_},
                                       {Jit::Log(spot0).slot_, g.Literal(0.0).slot_, g.Literal(1.0).slot_}, MakeStepSchedule(STEPS), {}});
    g.root_ = (out[2] * out[1]).slot_;
    const auto kernel = Jit::Compile(g);

    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    // Place barrier at 1.5 - 0.5 * EPSILON with spot = 1.0 (log(1) = 0, exp(0) = 1 exact) so deg lands in (0, EPSILON).
    space[0].fill(1.0);
    space[1].fill(0.0);
    space[2].fill(0.0);
    space[3].fill(1.5 - 0.5 * Dal::EPSILON);
    std::vector<Jit::Pack_> normals(STEPS);
    for (auto& n : normals)
        n.fill(0.0);
    kernel.Prepare(space.data());
    space[kernel.primalPacks_ + 4].fill(1.0);
    Jit::Pack_ acc{};
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), 1, &acc), 1U);
    try {
        kernel.Validate(space.data(), 4);
        FAIL() << "Expected loop degree guard failure";
    } catch (const Jit::Unsupported_& err) {
        ASSERT_STREQ(err.reason_, "Branch near smoothing boundary");
    }

    // Trigger NaN spot guard on step 20.
    space[3].fill(150.0);
    normals[20][2] = std::numeric_limits<double>::quiet_NaN();
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), 1, &acc), 1U);
    try {
        kernel.Validate(space.data(), 4);
        FAIL() << "Expected loop spot guard failure";
    } catch (const Jit::Unsupported_& err) {
        ASSERT_STREQ(err.reason_, "Non-finite model path");
    }
}

namespace {
    bool ContainsEvexPrefix(const std::uint8_t* code, size_t size) {
        return code && std::find(code, code + size, std::uint8_t{0x62}) != code + size;
    }

    Jit::Graph_ BuildAllOpsAvx512Graph() {
        Jit::Graph_ g{4, 10};
        const auto x0 = g.Input(0), x1 = g.Input(1), x2 = g.Input(2), x3 = g.Input(3);
        const auto z0 = g.Input(4), z1 = g.Input(5);
        const auto p = g.Param();
        const size_t tid = Jit::AddTable2D(&g, {0, 2, 2, {0.0, 2.0}, {0.0, 1.0}});
        const auto lu = Jit::Lookup2D(x0 + z0 * 0.1, g.Literal(0.5), tid);
        const auto a = Jit::Exp(x0 * 0.1 + z0) + Jit::Log(Jit::Abs(x1) + 1.5) + Jit::Sqrt(x2 * x2 + 1.0);
        const auto b = Jit::Pow(Jit::Abs(x0) + 1.2, x3 * 0.5 + 1.1) + Jit::Ncdf(z0) + Jit::Npdf(z1) + Jit::Erfc(z0 * 0.5);
        const auto c1 = Jit::CmpLt(a, b);
        const auto c2 = Jit::CmpGe(z0, z1);
        const auto m = Jit::MaskOr(Jit::MaskAnd(c1, Jit::MaskNot(c2)), Jit::CmpEq(x0, x1));
        const auto sel = Jit::Select(m, Jit::Max(a, b), Jit::Min(a, -b) / (x2 + 2.0));
        const size_t bodyId = Jit::AddLoopBody(&g, BuildGbmBarrierStepBody());
        const auto loopOut =
            Jit::AddLoop(&g, {bodyId, 8, 2, {(x2 - x1 * x1 * 0.5).slot_, x1.slot_, x3.slot_},
                              {Jit::Log(x0).slot_, g.Literal(0.0).slot_, g.Literal(1.0).slot_}, MakeStepSchedule(8), {}});
        g.AddOutput((sel + loopOut[2] * loopOut[1] + p * lu).slot_);
        g.AddOutput((b - a).slot_);
        g.guards_.spots_.push_back(sel.slot_);
        g.guards_.denominators_.push_back((x2 + 2.0).slot_);
        return g;
    }

    Jit::Graph_ BuildWideLiveGraph(size_t width) {
        Jit::Graph_ g{2, 2};
        const auto x = g.Input(0), y = g.Input(1), z0 = g.Input(2), z1 = g.Input(3);
        std::vector<Jit::Scalar_> live;
        live.reserve(width);
        for (size_t k = 0; k < width; ++k) {
            const double c = 0.1 + 0.05 * static_cast<double>(k);
            // Non-active temporaries depending on normals stay in forward registers without reverse-pinning.
            live.push_back((z0 + c) * (z1 + 0.3 * c) + z0 * z0);
        }
        auto acc = x * y;
        for (size_t k = 0; k < width; ++k)
            acc = acc + live[k] * (1.0 + 0.01 * static_cast<double>(k));
        g.root_ = acc.slot_;
        return g;
    }

    void CheckPack512GuardReason(const Jit::Kernel_& k, const std::vector<Jit::Pack512_>& space, const char* expected) {
        try {
            k.Validate(space.data(), 8);
            FAIL() << "Expected guard failure: " << expected;
        } catch (const Jit::Unsupported_& err) {
            ASSERT_STREQ(err.reason_, expected);
        }
    }
} // namespace

TEST(JitRecordTest, TestAvx512CodegenCoversAllOpcodesAndEliminatesRegisterSpills) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto gAll = BuildAllOpsAvx512Graph();
    const auto k2 = Jit::Compile(gAll, Jit::Isa_::AVX2, true);
    const auto k512 = Jit::Compile(gAll, Jit::Isa_::AVX512, false);
    ASSERT_EQ(k2.isa_, Jit::Isa_::AVX2);
    ASSERT_EQ(k2.lanes_, 4U);
    ASSERT_EQ(k512.isa_, Jit::Isa_::AVX512);
    ASSERT_EQ(k512.lanes_, 8U);
    ASSERT_GT(k512.codeBytes_, 0U);
    ASSERT_TRUE(ContainsEvexPrefix(k512.codeBegin_, k512.codeBytes_));
    ASSERT_NE(k512.runBatch512_, nullptr);
    ASSERT_NE(k512.forwardBatch512_, nullptr);
    ASSERT_NE(k512.forwardBatchSum512_, nullptr);
    ASSERT_EQ(k512.passiveParams_, 1U);
    ASSERT_EQ(k512.runBatch_, nullptr);
    ASSERT_FALSE(k512.cacheHit_);
    ASSERT_TRUE(Jit::Compile(gAll, Jit::Isa_::AVX512, false).cacheHit_);
    ASSERT_TRUE(Jit::Compile(gAll, Jit::Isa_::AVX2, true).cacheHit_);

    // 18 simultaneously live non-pinned temporaries spill on 16-YMM AVX2 (10 fwd regs) but fit with 0 spills on 32-ZMM AVX-512 (26 fwd regs).
    const auto gWide = BuildWideLiveGraph(18);
    const auto w2 = Jit::Compile(gWide, Jit::Isa_::AVX2, true);
    const auto w512 = Jit::Compile(gWide, Jit::Isa_::AVX512, false);
    ASSERT_GT(w2.forwardSpills_, 0U);
    ASSERT_EQ(w512.forwardSpills_, 0U);
    ASSERT_LT(w512.workspacePacks_, w2.workspacePacks_);
}

TEST(JitRecordTest, TestAvx512RuntimeDispatchValidateAndParity) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::Graph_ g{2, 1};
    const auto x = g.Input(0), y = g.Input(1), z = g.Input(2);
    const auto num = Jit::Exp(x * z) + Jit::Ncdf(y + z);
    const auto out = num / y;
    g.root_ = out.slot_;
    g.guards_.spots_.push_back(num.slot_);
    g.guards_.denominators_.push_back(y.slot_);
    const auto wide = Jit::CompileWide(g);
    ASSERT_EQ(wide.isa_, Jit::ActiveIsa());
    ASSERT_EQ(wide.lanes_, wide.isa_ == Jit::Isa_::AVX512 ? 8U : 4U);
    const auto fwdWide = Jit::CompileForwardWide(g);
    ASSERT_EQ(fwdWide.isa_, Jit::ActiveIsa());
    ASSERT_EQ(fwdWide.lanes_, fwdWide.isa_ == Jit::Isa_::AVX512 ? 8U : 4U);
    ASSERT_EQ(fwdWide.run_, nullptr);
    ASSERT_EQ(fwdWide.run512_, nullptr);

    // Validate(const Pack512_*, 8) works portably on all CPUs and enforces exact lane & check priority.
    const auto k512 = Jit::Compile(g, Jit::Isa_::AVX512, false);
    std::vector<Jit::Pack512_> space(k512.workspacePacks_);
    for (auto& pack : space)
        pack.fill(1.0);
    ASSERT_NO_THROW(k512.Validate(space.data(), 8));
    space[k512.guards_->denominators_.front()][6] = 0.0;
    CheckPack512GuardReason(k512, space, "Invalid division");
    space[k512.guards_->spots_.front()][5] = std::numeric_limits<double>::quiet_NaN();
    CheckPack512GuardReason(k512, space, "Non-finite model path");

    if (!Jit::Avx512Available()) {
        ASSERT_THROW((void)Jit::Compile(g, Jit::Isa_::AVX512, true), Jit::Unsupported_);
        return;
    }
    for (size_t l = 0; l < 8; ++l) {
        space[0][l] = 0.3 + 0.1 * static_cast<double>(l);
        space[1][l] = 1.2 + 0.05 * static_cast<double>(l);
        space[2][l] = -0.6 + 0.2 * static_cast<double>(l);
    }
    k512.Prepare(space.data());
    k512.ClearAdjoints(space.data());
    space[k512.primalPacks_ + 2].fill(1.0);
    k512.Run(space.data());
    for (size_t l = 0; l < 8; ++l) {
        const auto ref = EvalWithAad({space[0][l], space[1][l]}, [&](const std::vector<AAD::Number_>& in) -> AAD::Number_ {
            return (Dal::exp(in[0] * space[2][l]) + Dal::NCDF(in[1] + space[2][l])) / in[1];
        });
        ASSERT_NEAR(space[k512.payoff_][l], ref.value_, 1e-12);
        ASSERT_NEAR(space[k512.primalPacks_][l], ref.grad_[0], 1e-12);
        ASSERT_NEAR(space[k512.primalPacks_ + 1][l], ref.grad_[1], 1e-12);
    }
}

TEST(JitRecordTest, TestPassiveParamsShareKernelAndHoistMarketDivToPrepare) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto makeGraph = [] {
        Jit::Graph_ g{2, 1};
        const auto x = g.Input(0), y = g.Input(1), z = g.Input(2);
        const auto strike = g.Param();
        const auto width = g.Param();
        const auto scale = g.Param();
        const auto spot = x * Jit::Exp(y * z);
        const auto deg = Jit::Min(g.Literal(1.0), Jit::Max(g.Literal(0.0), (spot - strike + g.Literal(0.5) * width) / width));
        g.AddOutput((scale * deg * Jit::Max(spot - strike, g.Literal(0.0))).slot_);
        g.AddOutput(scale.slot_);
        return g;
    };
    const auto k1 = Jit::Compile(makeGraph());
    const auto k2 = Jit::Compile(makeGraph());
    ASSERT_TRUE(k2.cacheHit_);
    ASSERT_EQ(k1.passiveParams_, 3U);

    const std::array<std::vector<double>, 3> bindings{{{95.0, 2.0, 1.5}, {105.0, 0.5, 3.0}, {112.5, 1.25, 0.75}}};
    std::vector<Jit::Pack_> space(k1.workspacePacks_);
    space[0] = {100.0, 102.0, 98.0, 110.0};
    space[1] = {0.2, 0.25, 0.15, 0.3};
    space[2] = {0.4, -0.3, 0.8, 0.1};
    for (const auto& params : bindings) {
        k1.BindPassiveParams(space.data(), params);
        k1.Prepare(space.data());
        k1.ClearAdjoints(space.data());
        space[k1.outputSeeds_[0]].fill(1.0);
        space[k1.outputSeeds_[1]].fill(0.5);
        k1.run_(space.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            const double x = space[0][lane], y = space[1][lane], z = space[2][lane];
            const auto ref = EvalWithAad({x, y}, [&](const std::vector<AAD::Number_>& in) -> AAD::Number_ {
                const auto s = in[0] * Dal::exp(in[1] * z);
                const auto d = Dal::min(AAD::Number_(1.0), Dal::max(AAD::Number_(0.0), (s - params[0] + 0.5 * params[1]) / params[1]));
                return params[2] * d * Dal::max(s - params[0], AAD::Number_(0.0));
            });
            ASSERT_NEAR(space[k1.outputs_[0]][lane], ref.value_, 1e-12);
            ASSERT_DOUBLE_EQ(space[k1.outputs_[1]][lane], params[2]);
            ASSERT_NEAR(space[k1.primalPacks_][lane], ref.grad_[0], 1e-12);
            ASSERT_NEAR(space[k1.primalPacks_ + 1][lane], ref.grad_[1], 1e-12);
        }
    }
}

TEST(JitRecordTest, TestForwardPreservesRequestedOutputRoundingAcrossCacheLookups) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::Graph_ g{1, 0};
    g.AddOutput(g.Input(0).slot_);
    g.AddOutput((g.Input(0) / 10.0).slot_);
    const auto fast = Jit::CompileForward(g);
    g.preserveOutputRounding_ = true;
    const auto exact = Jit::CompileForward(g);
    ASSERT_NE(exact.forward_, fast.forward_);
    std::vector<Jit::Pack_> space(exact.workspacePacks_);
    space[0].fill(3.0);
    exact.Prepare(space.data());
    exact.Forward(space.data());
    ASSERT_EQ(space[exact.outputs_[1]][0], 3.0 / 10.0);
}

TEST(JitRecordTest, TestReversePreservesComparisonRounding) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::Graph_ g{1, 0};
    const auto x = g.Input(0);
    g.root_ = Jit::Select(Jit::CmpGt(x / 10.0, g.Literal(0.3)), x * 2.0, x).slot_;
    const auto kernel = Jit::Compile(g);
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    for (double value : {3.0, std::nextafter(3.0, 4.0)}) {
        space[0].fill(value);
        kernel.Prepare(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.outputSeeds_[0]].fill(1.0);
        kernel.Run(space.data());
        const double slope = value / 10.0 > 0.3 ? 2.0 : 1.0;
        ASSERT_EQ(space[kernel.payoff_][0], slope * value);
        ASSERT_EQ(space[kernel.primalPacks_][0], slope);
    }
}

TEST(JitRecordTest, TestNestedAbsPreservesZeroAdjoint) {
    if (!Jit::Available())
        GTEST_SKIP();
    for (bool nested : {false, true}) {
        Jit::Graph_ g{1, 0};
        const auto x = g.Input(0);
        g.root_ = (nested ? Jit::Abs(Jit::Abs(x)) : Jit::Abs(-x)).slot_;
        const auto kernel = Jit::Compile(g);
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (double value : {0.0, -0.0, -1.0, 1.0}) {
            space[0].fill(value);
            kernel.Prepare(space.data());
            kernel.ClearAdjoints(space.data());
            space[kernel.outputSeeds_[0]].fill(1.0);
            kernel.Run(space.data());
            ASSERT_EQ(space[kernel.payoff_][0], std::abs(value));
            ASSERT_EQ(space[kernel.primalPacks_][0], value < 0.0 ? -1.0 : 1.0);
        }
    }
}

TEST(JitRecordTest, TestNegativeIntegerPowerPreservesSubnormalResult) {
    if (!Jit::Available())
        GTEST_SKIP();
    for (int n : {2, 3, 4}) {
        const double value = std::pow(10.0, 310.0 / n);
        Jit::Graph_ g{1, 0};
        g.root_ = (Jit::Pow(g.Input(0), g.Literal(-n)) * 1.e300).slot_;
        for (const auto& kernel : {Jit::CompileForward(g), Jit::Compile(g)}) {
            std::vector<Jit::Pack_> space(kernel.workspacePacks_);
            space[0].fill(value);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            ASSERT_NEAR(space[kernel.payoff_][0], std::pow(value, -n) * 1.e300, 1.e-22);
        }
    }
}

TEST(JitRecordTest, TestCompileForwardSharedLoopComparisonRounding) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::Graph_ g{2, 0};
    Jit::Graph_ body{6, 0};
    const auto invariant = body.Input(0), step = body.Input(1);
    body.AddOutput((invariant / 10.0).slot_);
    body.AddOutput((step * 0.1 + 0.0 - 10.0).slot_);
    body.AddOutput(invariant.slot_);
    body.AddOutput(step.slot_);
    const size_t id = Jit::AddLoopBody(&g, {1, 4, 0, 0, std::move(body), 1});
    const auto zero = g.Literal(0.0), one = g.Literal(1.0);
    const auto run = [&](Jit::Scalar_ inv, Jit::Scalar_ input) {
        return Jit::AddLoop(&g, {id, 2, 0, {inv.slot_}, std::vector<size_t>(4, zero.slot_), {}, {}, {zero.slot_, input.slot_}});
    };
    // The first call computes the compared values inside the body. The second imports them from the caller.
    const auto first = run(g.Input(0), g.Input(1));
    const auto second = run(g.Input(0) / 10.0, g.Input(1) * 0.1 - 10.0);
    for (const auto value : {first[0], second[2]})
        g.AddOutput(Jit::Select(Jit::CmpEq(value, g.Literal(0.3)), one, zero).slot_);
    for (const auto value : {first[1], second[3]})
        g.AddOutput(Jit::Select(Jit::CmpEq(value, zero), one, zero).slot_);

    const auto kernel = Jit::CompileForward(g);
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    space[0].fill(3.0);
    space[1].fill(100.0);
    kernel.Prepare(space.data());
    kernel.Forward(space.data());
    for (size_t k = 0; k < 4; ++k)
        ASSERT_EQ(space[kernel.outputs_[k]][0], 1.0) << k;
}

TEST(JitRecordTest, TestCompileForwardOmitsReverseAndUsesConstantLoopWorkspace) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 200;
    Jit::Graph_ g{4, STEPS};
    const auto spot0 = g.Input(0), vol = g.Input(1), rate = g.Input(2), barrier = g.Input(3);
    const auto drift = rate - vol * vol * 0.5;
    const size_t bodyId = Jit::AddLoopBody(&g, BuildGbmBarrierStepBody());
    const auto out = Jit::AddLoop(&g, {bodyId, STEPS, 0, {drift.slot_, vol.slot_, barrier.slot_},
                                       {Jit::Log(spot0).slot_, g.Literal(0.0).slot_, g.Literal(1.0).slot_}, MakeStepSchedule(STEPS), {}});
    g.root_ = (out[2] * (out[1] / static_cast<double>(STEPS))).slot_;

    const auto full = Jit::Compile(g);
    const auto fwd = Jit::CompileForward(g);
    ASSERT_TRUE(Jit::CompileForward(g).cacheHit_);
    ASSERT_EQ(fwd.run_, nullptr);
    ASSERT_EQ(fwd.reverse_, nullptr);
    ASSERT_EQ(fwd.runBatch_, nullptr);
    ASSERT_NE(fwd.forwardBatchSum_, nullptr);
    ASSERT_LT(fwd.codeBytes_, full.codeBytes_);
    ASSERT_LT(fwd.workspacePacks_ * 4U, full.workspacePacks_);

    const std::vector<double> x{100.0, 0.22, 0.04, 150.0};
    std::vector<Jit::Pack_> fullSpace(full.workspacePacks_);
    std::vector<Jit::Pack_> fwdSpace(fwd.workspacePacks_);
    for (size_t i = 0; i < 4; ++i) {
        fullSpace[i].fill(x[i]);
        fwdSpace[i].fill(x[i]);
    }
    std::vector<Jit::Pack_> normals;
    std::array<std::vector<double>, 4> laneZ;
    FillSyntheticLoopNormals(STEPS, &normals, &laneZ);

    full.Prepare(fullSpace.data());
    full.ClearAdjoints(fullSpace.data());
    fullSpace[full.primalPacks_ + 4].fill(1.0);
    Jit::Pack_ fullAcc{};
    fullAcc.fill(0.0);
    ASSERT_EQ(full.runBatch_(fullSpace.data(), normals.data(), 1, &fullAcc), 0U);

    fwd.Prepare(fwdSpace.data());
    Jit::Pack_ fwdAcc{};
    fwdAcc.fill(0.0);
    ASSERT_EQ(fwd.forwardBatchSum_(fwdSpace.data(), normals.data(), 1, &fwdAcc), 0U);
    for (size_t lane = 0; lane < 4; ++lane)
        ASSERT_NEAR(fwdAcc[lane], fullAcc[lane], 1e-12) << lane;

    // Verify forwardBatchSum_ reports loop guard failure cleanly.
    normals[40][1] = std::numeric_limits<double>::quiet_NaN();
    ASSERT_EQ(fwd.forwardBatchSum_(fwdSpace.data(), normals.data(), 1, &fwdAcc), 1U);
}

namespace {
    template <class T_> T_ EvalSecondOrderStressExpr(const std::vector<T_>& x, const T_& z) {
        const T_ a = x[0] * x[1] + Dal::exp(0.2 * x[2] + 0.1 * z);
        const T_ b = Dal::log(x[0] + 2.0) + Dal::sqrt(x[1] * x[1] + 1.0);
        const T_ c = Dal::pow(x[0], 2.0) + Dal::pow(x[1] + 1.5, x[2] * 0.5);
        const T_ d = Dal::NCDF(0.3 * x[0] - 0.2 * x[1]) + Dal::NPDF(0.4 * x[2] + 0.1 * z) + Dal::erfc(0.2 * x[1] + 0.1);
        const T_ e = Dal::max(a / (b + 1.0), x[2] * 0.5) + Dal::min(x[0] + 1.0, x[1] + 2.0) + Dal::abs(x[0] - 0.5);
        return c + d + e;
    }

    Jit::Graph_ BuildSecondOrderStressGraph(const std::vector<double>& x) {
        Jit::RecordScope_ scope;
        std::vector<Jit::RecordNumber_> rx;
        rx.reserve(x.size());
        for (const double v : x)
            rx.push_back(scope.MarkInput(v));
        const auto rz = scope.MarkInputNoDiff(0.0);
        scope.MarkOutput(EvalSecondOrderStressExpr(rx, rz));
        return scope.BuildGraph();
    }

    void RunTangentKernelSinglePack(const Jit::Kernel_& kernel,
                                    const std::vector<double>& x,
                                    const std::vector<Jit::Pack_>& normals,
                                    std::vector<Jit::Pack_>* space,
                                    std::vector<Jit::Pack_>* gradOut,
                                    std::vector<std::vector<Jit::Pack_>>* hessOut) {
        space->assign(kernel.workspacePacks_, Jit::Pack_{});
        for (size_t i = 0; i < x.size(); ++i)
            (*space)[i].fill(x[i]);
        for (size_t k = 0; k < normals.size(); ++k)
            (*space)[x.size() + k] = normals[k];
        kernel.Prepare(space->data());
        kernel.Forward(space->data());
        kernel.Validate(space->data(), 4);

        const size_t nAct = x.size();
        const size_t nDirs = kernel.outputs_.size() - 1;
        gradOut->resize(nAct);
        kernel.ClearAdjoints(space->data());
        kernel.ClearSeeds(space->data());
        (*space)[kernel.outputSeeds_[0]].fill(1.0);
        kernel.Reverse(space->data());
        for (size_t i = 0; i < nAct; ++i)
            (*gradOut)[i] = (*space)[kernel.primalPacks_ + i];

        hessOut->assign(nDirs, std::vector<Jit::Pack_>(nAct));
        for (size_t d = 0; d < nDirs; ++d) {
            kernel.ClearAdjoints(space->data());
            kernel.ClearSeeds(space->data());
            (*space)[kernel.outputSeeds_[1 + d]].fill(1.0);
            kernel.Reverse(space->data());
            for (size_t i = 0; i < nAct; ++i)
                (*hessOut)[d][i] = (*space)[kernel.primalPacks_ + i];
        }
    }

    template <class F_>
    void CheckTangentAgainstAadFd(const std::vector<double>& x,
                                  const std::vector<size_t>& dirs,
                                  double actualVal,
                                  const std::vector<double>& actualGrad,
                                  const std::vector<std::vector<double>>& actualHess,
                                  const F_& evalAad,
                                  double tol) {
        const auto ref = evalAad(x);
        ASSERT_NEAR(actualVal, ref.value_, tol);
        for (size_t i = 0; i < x.size(); ++i)
            ASSERT_NEAR(actualGrad[i], ref.grad_[i], tol) << "i=" << i;
        constexpr double H = 1e-6;
        for (size_t d = 0; d < dirs.size(); ++d) {
            auto xp = x, xm = x;
            xp[dirs[d]] += H;
            xm[dirs[d]] -= H;
            const auto gp = evalAad(xp).grad_;
            const auto gm = evalAad(xm).grad_;
            for (size_t i = 0; i < x.size(); ++i) {
                const double fd = (gp[i] - gm[i]) / (2.0 * H);
                ASSERT_NEAR(actualHess[d][i], fd, std::max(tol, 1e-5 * std::abs(fd))) << "d=" << d << " i=" << i;
            }
        }
    }
} // namespace

TEST(JitRecordTest, TestBuildTangentGraphFlatOpsMatchesFiniteDiffHessian) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::vector<double> x{1.3, 0.7, 0.9};
    const std::vector<size_t> dirs{0, 1, 2};
    const auto tanGraph = Jit::BuildTangentGraph(BuildSecondOrderStressGraph(x), dirs);
    const auto kernel = Jit::Compile(tanGraph);

    std::vector<Jit::Pack_> normals(1);
    const std::array<double, 4> zVals{-0.4, 0.1, 0.35, 0.8};
    for (size_t l = 0; l < 4; ++l)
        normals[0][l] = zVals[l];

    std::vector<Jit::Pack_> space, grad;
    std::vector<std::vector<Jit::Pack_>> hess;
    RunTangentKernelSinglePack(kernel, x, normals, &space, &grad, &hess);

    for (size_t l = 0; l < 4; ++l) {
        std::vector<double> gLane(x.size());
        std::vector<std::vector<double>> hLane(dirs.size(), std::vector<double>(x.size()));
        for (size_t i = 0; i < x.size(); ++i) {
            gLane[i] = grad[i][l];
            for (size_t d = 0; d < dirs.size(); ++d)
                hLane[d][i] = hess[d][i][l];
        }
        const auto evalAad = [&](const std::vector<double>& pt) {
            return EvalWithAad(pt, [&](const std::vector<AAD::Number_>& in) { return EvalSecondOrderStressExpr(in, AAD::Number_(zVals[l])); });
        };
        ASSERT_NO_FATAL_FAILURE(CheckTangentAgainstAadFd(x, dirs, space[kernel.outputs_[0]][l], gLane, hLane, evalAad, 1e-6));
    }
}

TEST(JitRecordTest, TestBuildTangentGraphLoopBlockMatchesFiniteDiffHessian) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 120;
    Jit::Graph_ g{4, STEPS};
    const auto spot0 = g.Input(0), vol = g.Input(1), rate = g.Input(2), barrier = g.Input(3);
    const auto drift = rate - vol * vol * 0.5;
    const size_t bodyId = Jit::AddLoopBody(&g, BuildGbmBarrierStepBody());
    const auto out = Jit::AddLoop(&g, {bodyId, STEPS, 0, {drift.slot_, vol.slot_, barrier.slot_},
                                       {Jit::Log(spot0).slot_, g.Literal(0.0).slot_, g.Literal(1.0).slot_}, MakeStepSchedule(STEPS), {}});
    g.root_ = (out[2] * (out[1] / static_cast<double>(STEPS))).slot_;

    const std::vector<size_t> dirs{0, 1};
    const auto tanGraph = Jit::BuildTangentGraph(g, dirs);
    const auto kernel = Jit::Compile(tanGraph);
    const std::vector<double> x{100.0, 0.22, 0.04, 150.0};
    std::vector<Jit::Pack_> normals;
    std::array<std::vector<double>, 4> laneZ;
    FillSyntheticLoopNormals(STEPS, &normals, &laneZ);

    std::vector<Jit::Pack_> space, grad;
    std::vector<std::vector<Jit::Pack_>> hess;
    RunTangentKernelSinglePack(kernel, x, normals, &space, &grad, &hess);

    for (size_t l = 0; l < 4; ++l) {
        std::vector<double> gLane(x.size());
        std::vector<std::vector<double>> hLane(dirs.size(), std::vector<double>(x.size()));
        for (size_t i = 0; i < x.size(); ++i) {
            gLane[i] = grad[i][l];
            for (size_t d = 0; d < dirs.size(); ++d)
                hLane[d][i] = hess[d][i][l];
        }
        const auto evalAad = [&](const std::vector<double>& pt) { return EvalGbmBarrierLoopAad(pt, laneZ[l], STEPS); };
        ASSERT_NO_FATAL_FAILURE(CheckTangentAgainstAadFd(x, dirs, space[kernel.outputs_[0]][l], gLane, hLane, evalAad, 1e-5));
    }
}

namespace {
    template <class T_> T_ EvalFmaStressExpr(const std::vector<T_>& x, const std::vector<T_>& z) {
        // Exercises forward FMA forms (a*b+c, c+a*b, a*b-c, c-a*b, a*a+c, a*b+a) and
        // reverse FMA accumulation across MUL, EXP, DIV (dual + reciprocal), NCDF, NPDF, ERFC
        // with 16 active inputs (> 13 scratch registers) to cover both register and memory adjoints.
        T_ acc = x[0] * x[1] + x[2];
        for (size_t i = 0; i < 14; ++i)
            acc = acc + x[i] * x[i + 1] - x[i + 2] * z[i % z.size()];
        const T_ sq = x[0] * x[0] + x[3];
        const T_ aliased = x[4] * x[5] + x[4];
        const T_ sub1 = x[6] * x[7] - x[8];
        const T_ sub2 = x[9] - x[10] * x[11];
        const T_ expTerm = Dal::exp(0.1 * x[0] + 0.05 * z[0]) + Dal::exp(0.1 * x[0] - 0.03 * z[1]);
        const T_ denom = x[12] * x[12] + 1.5;
        const T_ divDual = (x[13] + 2.0) / denom + (x[14] + 1.0) / denom;
        const T_ recip = T_(1.0) / (x[15] * x[15] + 2.0) + T_(1.0) / (x[15] * x[15] + 3.0);
        const T_ spec = Dal::NCDF(0.2 * x[1] + 0.1 * z[2]) + Dal::NPDF(0.2 * x[1] - 0.1 * z[3]) + Dal::erfc(0.15 * x[2] + 0.05 * z[0]);
        return acc + sq + aliased + sub1 + sub2 + expTerm + divDual + recip + spec;
    }
    Jit::Graph_ BuildFmaStressGraph(const std::vector<double>& x, size_t nNorm) {
        Jit::RecordScope_ scope;
        std::vector<Jit::RecordNumber_> rx, rz;
        rx.reserve(x.size());
        rz.reserve(nNorm);
        for (const double v : x)
            rx.push_back(scope.MarkInput(v));
        for (size_t i = 0; i < nNorm; ++i)
            rz.push_back(scope.MarkInputNoDiff(0.0));
        scope.MarkOutput(EvalFmaStressExpr(rx, rz));
        return scope.BuildGraph();
    }

    void FillFmaStressNormals(size_t nNorm, std::vector<Jit::Pack_>* normals, std::array<std::vector<double>, 4>* laneZ) {
        normals->assign(nNorm, Jit::Pack_{});
        for (size_t lane = 0; lane < 4; ++lane) {
            (*laneZ)[lane].resize(nNorm);
            for (size_t k = 0; k < nNorm; ++k) {
                const double val = 0.15 * std::sin(0.7 * static_cast<double>(k + 1) + 1.1 * static_cast<double>(lane));
                (*normals)[k][lane] = val;
                (*laneZ)[lane][k] = val;
            }
        }
    }

    void VerifyFmaStressLane(size_t lane,
                             const std::vector<double>& x,
                             const std::vector<double>& z,
                             double actualValue,
                             const Jit::Pack_* adjoints) {
        const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) {
            std::vector<AAD::Number_> zn;
            zn.reserve(z.size());
            for (const double v : z)
                zn.emplace_back(v);
            return EvalFmaStressExpr(in, zn);
        });
        ASSERT_NEAR(actualValue, ref.value_, 1e-11) << lane;
        for (size_t i = 0; i < x.size(); ++i)
            ASSERT_NEAR(adjoints[i][lane], ref.grad_[i], std::max(1e-11, 1e-11 * std::abs(ref.grad_[i])))
                << "lane=" << lane << " i=" << i;
    }
} // namespace

TEST(JitRecordTest, TestForwardAndReverseFmaFusionMatchesAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t N_ACT = 16;
    constexpr size_t N_NORM = 4;
    std::vector<double> x(N_ACT);
    for (size_t i = 0; i < N_ACT; ++i)
        x[i] = 0.4 + 0.11 * static_cast<double>(i);

    const auto kernel = Jit::Compile(BuildFmaStressGraph(x, N_NORM));
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    for (size_t i = 0; i < N_ACT; ++i)
        space[i].fill(x[i]);
    std::vector<Jit::Pack_> normals;
    std::array<std::vector<double>, 4> laneZ;
    FillFmaStressNormals(N_NORM, &normals, &laneZ);

    kernel.Prepare(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.primalPacks_ + N_ACT].fill(1.0);
    Jit::Pack_ acc{};
    acc.fill(0.0);
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), 1, &acc), 0U);

    for (size_t lane = 0; lane < 4; ++lane)
        ASSERT_NO_FATAL_FAILURE(VerifyFmaStressLane(lane, x, laneZ[lane], acc[lane], space.data() + kernel.primalPacks_));
}

namespace {
    AadEval_ EvalStepInputLoopAad(const std::vector<double>& inputs, const std::vector<double>& z, size_t steps) {
        return EvalWithAad(inputs, [&](const std::vector<AAD::Number_>& x) {
            const AAD::Number_ scale = x[0] * x[1] + 0.25;
            AAD::Number_ state = x[0];
            for (size_t k = 0; k < steps; ++k) {
                const size_t i0 = 2 + (k % 3);
                const size_t i1 = 2 + ((k + 1) % 3);
                const AAD::Number_ a = x[i0];
                const AAD::Number_ b = (k % 4 == 0) ? x[i0] : x[i1];
                const double w = 0.1 * static_cast<double>(k + 1);
                state = state + (a + w * (b - a)) * scale * (0.05 + 0.02 * z[k]);
            }
            return state * state + scale;
        });
    }

    AadEval_ EvalLookup2DAad(const std::vector<double>& xs,
                             const std::vector<double>& ts,
                             const std::vector<double>& tableVals,
                             double xVal,
                             double tVal) {
        const size_t rows = xs.size();
        const size_t cols = ts.size();
        std::vector<double> all;
        all.reserve(1 + tableVals.size());
        all.push_back(xVal);
        all.insert(all.end(), tableVals.begin(), tableVals.end());
        return EvalWithAad(all, [&](const std::vector<AAD::Number_>& in) -> AAD::Number_ {
            const auto timeVal = [&](size_t r) -> AAD::Number_ {
                if (cols == 1 || tVal <= ts.front())
                    return in[1 + r * cols];
                if (tVal >= ts.back())
                    return in[1 + r * cols + cols - 1];
                const auto up = std::upper_bound(ts.begin(), ts.end(), tVal);
                const size_t hi = static_cast<size_t>(up - ts.begin());
                const double wt = (tVal - ts[hi - 1]) / (ts[hi] - ts[hi - 1]);
                return (1.0 - wt) * in[1 + r * cols + hi - 1] + wt * in[1 + r * cols + hi];
            };
            if (rows == 1 || xVal <= xs.front())
                return timeVal(0);
            if (xVal >= xs.back())
                return timeVal(rows - 1);
            const auto up = std::upper_bound(xs.begin(), xs.end(), xVal);
            const size_t hi = static_cast<size_t>(up - xs.begin());
            const AAD::Number_ wx = (in[0] - xs[hi - 1]) / (xs[hi] - xs[hi - 1]);
            return (1.0 - wx) * timeVal(hi - 1) + wx * timeVal(hi);
        });
    }
} // namespace

static void CheckLoopStepInputs(size_t steps, bool checkpoint) {
    Jit::Graph_ g{5, steps};
    g.checkpoint_ = checkpoint;
    const auto x0 = g.Input(0), x1 = g.Input(1);
    const auto scale = x0 * x1 + 0.25;

    // Body: 0 invariants, 3 stepInputs (a, b, c), 1 carry (state), 1 stepParam (w), 1 stepNormal (z).
    Jit::Graph_ bg{4, 2};
    const auto a = bg.Input(0), b = bg.Input(1), c = bg.Input(2), st = bg.Input(3);
    const auto w = bg.Input(4), z = bg.Input(5);
    const auto next = st + (a + w * (b - a)) * c * (0.05 + 0.02 * z);
    bg.AddOutput(next.slot_);
    const size_t bodyId = Jit::AddLoopBody(&g, {0, 1, 1, 1, std::move(bg), 3});

    std::vector<double> params;
    std::vector<size_t> stepInputs;
    for (size_t k = 0; k < steps; ++k) {
        params.push_back(0.1 * static_cast<double>(k + 1));
        const size_t i0 = 2 + (k % 3);
        const size_t i1 = 2 + ((k + 1) % 3);
        stepInputs.push_back(i0);
        stepInputs.push_back((k % 4 == 0) ? i0 : i1);
        stepInputs.push_back(scale.slot_);
    }
    const auto out = Jit::AddLoop(&g, {bodyId, steps, 0, {}, {x0.slot_}, std::move(params), {}, std::move(stepInputs)});
    g.root_ = (out[0] * out[0] + scale).slot_;

    const auto kernel = Jit::Compile(g);
    ASSERT_TRUE(Jit::Compile(g).cacheHit_);
    const std::vector<double> inputs{1.3, 0.7, 0.22, 0.31, 0.17};
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    for (size_t i = 0; i < inputs.size(); ++i)
        space[i].fill(inputs[i]);
    std::vector<Jit::Pack_> normals;
    std::array<std::vector<double>, 4> laneZ;
    FillSyntheticLoopNormals(steps, &normals, &laneZ);

    kernel.Prepare(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.primalPacks_ + inputs.size()].fill(1.0);
    Jit::Pack_ acc{};
    acc.fill(0.0);
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), 1, &acc), 0U);
    for (size_t lane = 0; lane < 4; ++lane) {
        const auto ref = EvalStepInputLoopAad(inputs, laneZ[lane], steps);
        ASSERT_NEAR(acc[lane], ref.value_, 1e-12);
        for (size_t i = 0; i < inputs.size(); ++i)
            ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], ref.grad_[i], 1e-11) << "lane=" << lane << " i=" << i;
    }
}

TEST(JitRecordTest, TestLoopBlockStepInputsMatchesAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    ASSERT_NO_FATAL_FAILURE(CheckLoopStepInputs(12, false));
    ASSERT_NO_FATAL_FAILURE(CheckLoopStepInputs(69, true));
}

namespace {
    void VerifyLookup2DProbe(const std::vector<double>& xs,
                             const std::vector<double>& ts,
                             const std::vector<double>& tableVals,
                             const std::array<double, 4>& xProbes,
                             double tVal) {
        const size_t rows = xs.size();
        const size_t cols = ts.size();
        Jit::Graph_ g{1 + rows * cols, 0};
        const size_t tid = Jit::AddTable2D(&g, {1, rows, cols, xs, ts});
        g.root_ = Jit::Lookup2D(g.Input(0), g.Literal(tVal), tid).slot_;
        const auto kernel = Jit::Compile(g);
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (size_t lane = 0; lane < 4; ++lane)
            space[0][lane] = xProbes[lane];
        for (size_t i = 0; i < tableVals.size(); ++i)
            space[1 + i].fill(tableVals[i]);
        kernel.Prepare(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.primalPacks_ + 1 + rows * cols].fill(1.0);
        kernel.run_(space.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            const auto ref = EvalLookup2DAad(xs, ts, tableVals, xProbes[lane], tVal);
            ASSERT_NEAR(space[kernel.payoff_][lane], ref.value_, 1e-13) << "t=" << tVal << " lane=" << lane;
            for (size_t i = 0; i < ref.grad_.size(); ++i)
                ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], ref.grad_[i], 1e-13) << "t=" << tVal << " lane=" << lane << " i=" << i;
        }
    }

    void VerifyLookup2DGrid(const std::vector<double>& xs, const std::vector<double>& ts, const std::vector<double>& tableVals) {
        // Cover all regimes across 2 four-lane batches: left/right extrap, boundary knots, interior knots, and interior points.
        const std::array<std::array<double, 4>, 2> xBatches{{
            {xs.front() - 0.2, xs.front(), xs[2], xs[3] + 0.35 * (xs[4] - xs[3])},
            {xs[1] + 0.1 * (xs[2] - xs[1]), xs[3], xs.back(), xs.back() + 0.25},
        }};
        const std::array<double, 4> tProbes{-0.1, 0.0, 0.65, 3.0};
        for (const auto& xProbes : xBatches)
            for (const double tVal : tProbes)
                ASSERT_NO_FATAL_FAILURE(VerifyLookup2DProbe(xs, ts, tableVals, xProbes, tVal));
    }
} // namespace

TEST(JitRecordTest, TestLookup2DForwardAndReverseMatchesPiecewiseLinear) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::vector<double> nonUniformXs{-0.7, -0.1, 0.25, 0.9, 1.4};
    const std::vector<double> uniformXs{0.0, 0.5, 1.0, 1.5, 2.0};
    const std::vector<double> ts{0.0, 0.3, 1.0, 2.5};
    const size_t rows = nonUniformXs.size();
    const size_t cols = ts.size();
    std::vector<double> tableVals(rows * cols);
    for (size_t r = 0; r < rows; ++r)
        for (size_t c = 0; c < cols; ++c)
            tableVals[r * cols + c] = 0.15 + 0.03 * static_cast<double>(r) + 0.015 * static_cast<double>(c) + 0.004 * static_cast<double>(r * c);

    ASSERT_NO_FATAL_FAILURE(VerifyLookup2DGrid(nonUniformXs, ts, tableVals));
    ASSERT_NO_FATAL_FAILURE(VerifyLookup2DGrid(uniformXs, ts, tableVals));
}

namespace {
    std::vector<double> MakeSampleLookup2DValues(size_t rows, size_t cols) {
        std::vector<double> vals(rows * cols);
        for (size_t r = 0; r < rows; ++r)
            for (size_t c = 0; c < cols; ++c)
                vals[r * cols + c] = 0.18 + 0.025 * static_cast<double>(r) + 0.012 * static_cast<double>(c) + 0.003 * static_cast<double>(r * c);
        return vals;
    }

    void CheckRecordedLookup2DProbes(const Jit::Kernel_& kernel,
                                     const std::vector<double>& xs,
                                     const std::vector<double>& ts,
                                     const std::vector<double>& vals,
                                     const std::array<double, 4>& probes,
                                     double tVal) {
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (size_t lane = 0; lane < 4; ++lane)
            space[0][lane] = probes[lane];
        for (size_t i = 0; i < vals.size(); ++i)
            space[1 + i].fill(vals[i]);
        kernel.Prepare(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.primalPacks_ + 1 + vals.size()].fill(1.0);
        kernel.run_(space.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            const auto ref = EvalLookup2DAad(xs, ts, vals, probes[lane], tVal);
            ASSERT_NEAR(space[kernel.payoff_][lane], ref.value_, 1e-13);
            for (size_t i = 0; i < ref.grad_.size(); ++i)
                ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], ref.grad_[i], 1e-13);
        }
    }
} // namespace

TEST(JitRecordTest, TestRecordScopeLookup2DMatchesPiecewiseLinearAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::vector<double> xs{-0.6, -0.1, 0.25, 0.85, 1.35};
    const std::vector<double> ts{0.0, 0.4, 1.0, 2.0};
    const auto vals = MakeSampleLookup2DValues(xs.size(), ts.size());

    Jit::RecordScope_ rec;
    const auto x = rec.MarkInput(0.1);
    std::vector<Jit::RecordNumber_> grid;
    grid.reserve(vals.size());
    for (const double v : vals)
        grid.push_back(rec.MarkInput(v));
    size_t baseSlot = 0;
    ASSERT_TRUE(rec.TryContiguousActiveBase(grid.size(), [&](size_t i) -> const Jit::RecordNumber_& { return grid[i]; }, &baseSlot));
    ASSERT_EQ(baseSlot, 1U);
    rec.MarkOutput(rec.RecordLookup2D(x, 0.7, baseSlot, xs.size(), ts.size(), xs, ts, 0.25));
    const auto graph = rec.BuildGraph();
    ASSERT_EQ(graph.tables_.size(), 1U);
    ASSERT_LE(graph.nodes_.size(), 3U);

    const auto kernel = Jit::Compile(graph);
    ASSERT_NO_FATAL_FAILURE(CheckRecordedLookup2DProbes(kernel, xs, ts, vals, {-0.8, -0.1, 0.55, 1.6}, 0.7));
}

namespace {
    std::vector<double> MakeMonotonicGrid(size_t n, double lo, double hi, bool uniform) {
        std::vector<double> grid(n);
        if (n == 1) {
            grid[0] = 0.5 * (lo + hi);
            return grid;
        }
        for (size_t i = 0; i < n; ++i) {
            const double u = static_cast<double>(i) / static_cast<double>(n - 1);
            const double s = uniform ? u : (0.65 * u + 0.35 * u * u);
            grid[i] = lo + (hi - lo) * s;
        }
        return grid;
    }

    void RunLookup2DWithSeeds(const std::vector<double>& xs,
                              const std::vector<double>& ts,
                              const std::vector<double>& vals,
                              const std::array<double, 4>& xProbes,
                              const std::array<double, 4>& seeds,
                              double tVal) {
        Jit::Graph_ g{1 + vals.size(), 0};
        const size_t tid = Jit::AddTable2D(&g, {1, xs.size(), ts.size(), xs, ts});
        g.root_ = Jit::Lookup2D(g.Input(0), g.Literal(tVal), tid).slot_;
        const auto kernel = Jit::Compile(g);
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (size_t lane = 0; lane < 4; ++lane)
            space[0][lane] = xProbes[lane];
        for (size_t i = 0; i < vals.size(); ++i)
            space[1 + i].fill(vals[i]);
        kernel.Prepare(space.data());
        kernel.ClearAdjoints(space.data());
        for (size_t lane = 0; lane < 4; ++lane)
            space[kernel.primalPacks_ + 1 + vals.size()][lane] = seeds[lane];
        kernel.run_(space.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            if (!std::isfinite(xProbes[lane])) {
                ASSERT_TRUE(std::isnan(space[kernel.payoff_][lane]));
                for (size_t i = 0; i < 1 + vals.size(); ++i)
                    ASSERT_DOUBLE_EQ(space[kernel.primalPacks_ + i][lane], 0.0);
                continue;
            }
            const auto ref = EvalLookup2DAad(xs, ts, vals, xProbes[lane], tVal);
            ASSERT_NEAR(space[kernel.payoff_][lane], ref.value_, 1e-13);
            for (size_t i = 0; i < ref.grad_.size(); ++i)
                ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], seeds[lane] * ref.grad_[i], 1e-13);
        }
    }

    AAD::Number_ EvalLookup2DRowNumber(const std::vector<AAD::Number_>& in, const std::vector<double>& ts, size_t r, double tv) {
        const size_t cols = ts.size();
        if (cols == 1 || tv <= ts.front())
            return in[1 + r * cols];
        if (tv >= ts.back())
            return in[1 + r * cols + (cols - 1)];
        size_t j = 0;
        while (j + 2 < cols && ts[j + 1] <= tv)
            ++j;
        const double wt = (tv - ts[j]) / (ts[j + 1] - ts[j]);
        return in[1 + r * cols + j] * (1.0 - wt) + in[1 + r * cols + j + 1] * wt;
    }

    AAD::Number_ EvalLookup2DStepNumber(const std::vector<AAD::Number_>& in,
                                        const std::vector<double>& xs,
                                        const std::vector<double>& ts,
                                        const AAD::Number_& x,
                                        double tv) {
        const double xv = Dal::AAD::Value(x);
        if (xv <= xs.front())
            return EvalLookup2DRowNumber(in, ts, 0, tv);
        if (xv >= xs.back())
            return EvalLookup2DRowNumber(in, ts, xs.size() - 1, tv);
        size_t r = 0;
        while (r + 2 < xs.size() && xs[r + 1] <= xv)
            ++r;
        const AAD::Number_ wx = (x - xs[r]) / (xs[r + 1] - xs[r]);
        return EvalLookup2DRowNumber(in, ts, r, tv) * (1.0 - wx) + EvalLookup2DRowNumber(in, ts, r + 1, tv) * wx;
    }

    void VerifyDynamicTimeLoopLookup(const std::vector<double>& xs, const std::vector<double>& ts) {
        const auto vals = MakeSampleLookup2DValues(xs.size(), ts.size());
        const std::vector<double> tSched{-0.1, 0.0, 0.45, 1.35, 3.0};
        Jit::LoopBody_ lb;
        lb.carries_ = 1;
        lb.stepParams_ = 1;
        lb.body_ = Jit::Graph_{1, 1};
        const size_t tid = Jit::AddTable2D(&lb.body_, {1, xs.size(), ts.size(), xs, ts});
        const auto curX = lb.body_.Input(0);
        const auto stepT = lb.body_.Input(1);
        lb.body_.AddOutput((curX + 0.25 * Jit::Lookup2D(curX, stepT, tid)).slot_);

        Jit::Graph_ g{1 + vals.size(), 0};
        const size_t bid = Jit::AddLoopBody(&g, std::move(lb));
        const auto out = Jit::AddLoop(&g, {bid, tSched.size(), 0, {}, {g.Input(0).slot_}, tSched, {}});
        g.root_ = out[0].slot_;
        const auto kernel = Jit::Compile(g);
        const std::array<double, 4> xInit{xs.front() - 0.15, xs[1], xs[xs.size() / 2] + 0.03, xs.back() + 0.15};
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (size_t lane = 0; lane < 4; ++lane)
            space[0][lane] = xInit[lane];
        for (size_t i = 0; i < vals.size(); ++i)
            space[1 + i].fill(vals[i]);
        kernel.Prepare(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.primalPacks_ + 1 + vals.size()].fill(1.0);
        kernel.run_(space.data());

        for (size_t lane = 0; lane < 4; ++lane) {
            std::vector<double> inVals(1 + vals.size());
            inVals[0] = xInit[lane];
            std::copy(vals.begin(), vals.end(), inVals.begin() + 1);
            const auto ref = EvalWithAad(inVals, [&](const std::vector<AAD::Number_>& in) -> AAD::Number_ {
                AAD::Number_ cur = in[0];
                for (const double tv : tSched)
                    cur = cur + 0.25 * EvalLookup2DStepNumber(in, xs, ts, cur, tv);
                return cur;
            });
            ASSERT_NEAR(space[kernel.payoff_][lane], ref.value_, 1e-12);
            for (size_t i = 0; i < ref.grad_.size(); ++i)
                ASSERT_NEAR(space[kernel.primalPacks_ + i][lane], ref.grad_[i], 1e-12);
        }
    }

    void CheckAvx512Lookup2DLanes(const Jit::Kernel_& k512,
                                  const std::vector<Jit::Pack512_>& space,
                                  const std::vector<double>& xs,
                                  const std::vector<double>& ts,
                                  const std::vector<double>& vals,
                                  const std::array<double, 8>& xIn,
                                  const std::array<double, 8>& seeds,
                                  double tVal) {
        for (size_t l = 0; l < 8; ++l) {
            if (!std::isfinite(xIn[l])) {
                ASSERT_TRUE(std::isnan(space[k512.payoff_][l]));
                for (size_t i = 0; i < 1 + vals.size(); ++i)
                    ASSERT_DOUBLE_EQ(space[k512.primalPacks_ + i][l], 0.0);
                continue;
            }
            const auto ref = EvalLookup2DAad(xs, ts, vals, xIn[l] * 1.05 + 0.02, tVal);
            ASSERT_NEAR(space[k512.payoff_][l], ref.value_, 1e-12);
            ASSERT_NEAR(space[k512.primalPacks_][l], seeds[l] * 1.05 * ref.grad_[0], 1e-12);
            for (size_t i = 1; i < ref.grad_.size(); ++i)
                ASSERT_NEAR(space[k512.primalPacks_ + i][l], seeds[l] * ref.grad_[i], 1e-12);
        }
    }

    void VerifyAvx512Lookup2DEightLane(const std::vector<double>& xs, const std::vector<double>& ts, double tVal) {
        const auto vals = MakeSampleLookup2DValues(xs.size(), ts.size());
        Jit::Graph_ g{1 + vals.size(), 0};
        const size_t tid = Jit::AddTable2D(&g, {1, xs.size(), ts.size(), xs, ts});
        g.root_ = Jit::Lookup2D(g.Input(0) * 1.05 + 0.02, g.Literal(tVal), tid).slot_;
        const auto k512 = Jit::Compile(g, Jit::Isa_::AVX512, false);
        ASSERT_EQ(k512.lanes_, 8U);
        ASSERT_TRUE(ContainsEvexPrefix(k512.codeBegin_, k512.codeBytes_));
        ASSERT_EQ(k512.forwardSpills_, 0U);
        ASSERT_EQ(k512.reverseSpills_, 0U);
        if (!Jit::Avx512Available())
            return;
        const double qnan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        const std::array<double, 8> xIn{xs.front() - 0.3, xs.front(), xs[xs.size() / 2], xs[xs.size() - 2] + 0.01,
                                        xs.back() + 0.3,  qnan,       -inf,              inf};
        const std::array<double, 8> seeds{1.0, 0.0, 1.5, -0.75, 0.5, 1.0, 1.0, 1.0};
        std::vector<Jit::Pack512_> space(k512.workspacePacks_);
        for (size_t l = 0; l < 8; ++l)
            space[0][l] = xIn[l];
        for (size_t i = 0; i < vals.size(); ++i)
            space[1 + i].fill(vals[i]);
        k512.Prepare(space.data());
        k512.ClearAdjoints(space.data());
        for (size_t l = 0; l < 8; ++l)
            space[k512.primalPacks_ + 1 + vals.size()][l] = seeds[l];
        k512.Run(space.data());
        ASSERT_NO_FATAL_FAILURE(CheckAvx512Lookup2DLanes(k512, space, xs, ts, vals, xIn, seeds, tVal));
    }
} // namespace

TEST(JitRecordTest, TestLookup2DEdgeShapesNonFiniteAndZeroAdjointFastPaths) {
    if (!Jit::Available())
        GTEST_SKIP();
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const std::vector<double> ts{0.0, 0.4, 1.0, 2.0};
    // 1. rows == 1 (sameCol & diffCol, finite + non-finite)
    const auto row1Vals = MakeSampleLookup2DValues(1, ts.size());
    for (const double tv : {0.0, 0.65})
        ASSERT_NO_FATAL_FAILURE(RunLookup2DWithSeeds({0.5}, ts, row1Vals, {qnan, -inf, inf, 0.5}, {1.0, 1.0, 1.0, 1.0}, tv));

    // 2. cols == 1 with non-finite + partial-zero + all-zero adjoint seeds
    const std::vector<double> xs{-0.6, -0.1, 0.35, 1.2};
    const auto col1Vals = MakeSampleLookup2DValues(xs.size(), 1);
    ASSERT_NO_FATAL_FAILURE(RunLookup2DWithSeeds(xs, {0.5}, col1Vals, {qnan, -inf, inf, 0.2}, {1.0, 1.0, 1.0, 1.0}, 0.5));
    ASSERT_NO_FATAL_FAILURE(RunLookup2DWithSeeds(xs, {0.5}, col1Vals, {-0.8, -0.1, 0.2, 1.5}, {0.0, 1.5, 0.0, -0.7}, 0.5));
    ASSERT_NO_FATAL_FAILURE(RunLookup2DWithSeeds(xs, {0.5}, col1Vals, {-0.8, -0.1, 0.2, 1.5}, {0.0, 0.0, 0.0, 0.0}, 0.5));

    // 3. Intermediate active x (exercises !accumulate && address < Scratch_::REGISTERS in ReverseLookup2D)
    const auto vals = MakeSampleLookup2DValues(xs.size(), ts.size());
    Jit::Graph_ g{1 + vals.size(), 0};
    const size_t tid = Jit::AddTable2D(&g, {1, xs.size(), ts.size(), xs, ts});
    const auto shiftedX = g.Input(0) * 1.1 + 0.05;
    g.root_ = Jit::Lookup2D(shiftedX, g.Literal(0.65), tid).slot_;
    const auto kernel = Jit::Compile(g);
    const std::array<double, 4> xIn{-0.8, 0.0, 0.45, 1.5};
    std::vector<Jit::Pack_> space(kernel.workspacePacks_);
    for (size_t l = 0; l < 4; ++l)
        space[0][l] = xIn[l];
    for (size_t i = 0; i < vals.size(); ++i)
        space[1 + i].fill(vals[i]);
    kernel.Prepare(space.data());
    kernel.ClearAdjoints(space.data());
    space[kernel.primalPacks_ + 1 + vals.size()].fill(1.0);
    kernel.run_(space.data());
    for (size_t l = 0; l < 4; ++l) {
        const auto ref = EvalLookup2DAad(xs, ts, vals, xIn[l] * 1.1 + 0.05, 0.65);
        ASSERT_NEAR(space[kernel.payoff_][l], ref.value_, 1e-13);
        ASSERT_NEAR(space[kernel.primalPacks_][l], 1.1 * ref.grad_[0], 1e-13);
    }
}

TEST(JitRecordTest, TestLookup2DLargeGridsAndDynamicTimeInLoopBlock) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::vector<double> ts{0.0, 0.5, 1.2, 2.0};
    const auto unif24 = MakeMonotonicGrid(24, -1.0, 1.0, true);
    const auto nonUnif24 = MakeMonotonicGrid(24, -1.0, 1.0, false);
    const auto nonUnif72 = MakeMonotonicGrid(72, -1.5, 1.5, false);
    for (const auto& xs : {unif24, nonUnif24, nonUnif72}) {
        const auto vals = MakeSampleLookup2DValues(xs.size(), ts.size());
        const std::array<double, 4> probes{xs.front() - 0.1, xs[xs.size() / 3], xs[xs.size() / 2] + 0.013, xs.back() + 0.1};
        ASSERT_NO_FATAL_FAILURE(RunLookup2DWithSeeds(xs, ts, vals, probes, {1.0, 0.0, -0.5, 1.2}, 0.85));
        ASSERT_NO_FATAL_FAILURE(RunLookup2DWithSeeds(xs, ts, vals, probes, {1.0, 1.0, 1.0, 1.0}, 0.0));
    }
    ASSERT_NO_FATAL_FAILURE(VerifyDynamicTimeLoopLookup(MakeMonotonicGrid(16, -0.8, 0.8, true), ts));
    ASSERT_NO_FATAL_FAILURE(VerifyDynamicTimeLoopLookup(MakeMonotonicGrid(20, -0.8, 0.8, false), ts));
}

TEST(JitRecordTest, TestLookup2DAvx512CodegenAndEightLaneParity) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::vector<double> ts{0.0, 0.4, 1.2, 2.0};
    ASSERT_NO_FATAL_FAILURE(VerifyAvx512Lookup2DEightLane(MakeMonotonicGrid(24, -1.0, 1.0, true), ts, 0.8));
    ASSERT_NO_FATAL_FAILURE(VerifyAvx512Lookup2DEightLane(MakeMonotonicGrid(24, -1.0, 1.0, false), ts, 0.8));
    ASSERT_NO_FATAL_FAILURE(VerifyAvx512Lookup2DEightLane(MakeMonotonicGrid(72, -1.0, 1.0, false), ts, 0.0));
}

namespace {
    void VerifyAvx512EightRowJacobian(const Jit::Kernel_& wide) {
        std::vector<Jit::Pack512_> space(wide.workspacePacks_);
        for (size_t i = 0; i < 8; ++i)
            space[i].fill(0.5 + 0.1 * static_cast<double>(i));
        wide.Prepare(space.data());
        wide.Forward(space.data());
        wide.ClearSeeds(space.data());
        for (size_t row = 0; row < 8; ++row)
            space[wide.outputSeeds_[row]][row] = 1.0;
        wide.ClearAdjoints(space.data());
        wide.Reverse(space.data());
        for (size_t row = 0; row < 8; ++row) {
            const double a = 0.5 + 0.1 * static_cast<double>(row);
            const double b = 0.5 + 0.1 * static_cast<double>((row + 1) % 8);
            ASSERT_NEAR(space[wide.primalPacks_ + row][row], b * std::exp(a * b) + a, 1e-12);
            ASSERT_NEAR(space[wide.primalPacks_ + ((row + 1) % 8)][row], a * std::exp(a * b) - 1.0, 1e-12);
        }
    }
} // namespace

TEST(JitRecordTest, TestRecordScopeCompileWideAndAvx512TangentJacobianCodegen) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::RecordScope_ rec;
    std::vector<Jit::RecordNumber_> x;
    for (size_t i = 0; i < 8; ++i)
        x.push_back(rec.MarkInput(0.5 + 0.1 * static_cast<double>(i)));
    for (size_t i = 0; i < 8; ++i) {
        const auto& a = x[i];
        const auto& b = x[(i + 1) % 8];
        rec.MarkOutput(Dal::exp(a * b) + a * a * 0.5 - b);
    }
    const auto wide = rec.CompileWide();
    ASSERT_EQ(wide.isa_, Jit::ActiveIsa());
    ASSERT_EQ(wide.lanes_, wide.isa_ == Jit::Isa_::AVX512 ? 8U : 4U);
    ASSERT_EQ(wide.outputs_.size(), 8U);

    // Second-order tangent graph compiled for AVX-512 emits valid EVEX code with reduced spills.
    Jit::Graph_ primal{4, 2};
    const auto s = primal.Input(0), v = primal.Input(1), r = primal.Input(2), k = primal.Input(3);
    const auto z0 = primal.Input(4), z1 = primal.Input(5);
    const auto spot = s * Jit::Exp((r - 0.5 * v * v) + v * z0);
    const auto spot2 = spot * Jit::Exp((r - 0.5 * v * v) + v * z1);
    const auto payoff = Jit::Max(0.5 * (spot + spot2) - k, primal.Literal(0.0));
    primal.root_ = (Jit::Exp(-r) * payoff).slot_;
    const auto tanGraph = Jit::BuildTangentGraph(primal, {0, 1, 2, 3});
    const auto k2 = Jit::Compile(tanGraph, Jit::Isa_::AVX2, true);
    const auto k512 = Jit::Compile(tanGraph, Jit::Isa_::AVX512, false);
    ASSERT_EQ(k512.isa_, Jit::Isa_::AVX512);
    ASSERT_EQ(k512.lanes_, 8U);
    ASSERT_TRUE(ContainsEvexPrefix(k512.codeBegin_, k512.codeBytes_));
    ASSERT_NE(k512.forward512_, nullptr);
    ASSERT_NE(k512.reverse512_, nullptr);
    ASSERT_LE(k512.forwardSpills_ + k512.reverseSpills_, k2.forwardSpills_ + k2.reverseSpills_);

    if (Jit::Avx512Available())
        ASSERT_NO_FATAL_FAILURE(VerifyAvx512EightRowJacobian(wide));
}

namespace {
    Jit::Graph_ BuildForwardSpillPressureGraph() {
        Jit::Graph_ g{2, 4};
        const auto x = g.Input(0), y = g.Input(1);
        const auto z0 = g.Input(2), z1 = g.Input(3), z2 = g.Input(4), z3 = g.Input(5);
        std::vector<Jit::Scalar_> cold;
        for (size_t k = 0; k < 12; ++k) {
            const double c = 0.05 * static_cast<double>(k + 1);
            cold.push_back((z0 + c) * (z1 + 0.2 * c) + (z2 - 0.1 * c) * z3);
        }
        auto hot = z0 * 0.5 + z1 * 0.3 + z2 * 0.2;
        for (size_t r = 0; r < 16; ++r) {
            const auto a = hot * 0.7 + z0 * 0.15 + 0.1;
            const auto b = hot * 0.4 + z1 * 0.25 + 0.2;
            const auto c = a * b + z2 * 0.1;
            hot = (a + b + c) * 0.25 + z3 * 0.05;
        }
        auto acc = x * y + hot;
        for (size_t k = 0; k < cold.size(); ++k)
            acc = acc + cold[k] * (0.1 + 0.01 * static_cast<double>(k));
        g.root_ = acc.slot_;
        return g;
    }

    Jit::Graph_ BuildReverseSpillPressureGraph() {
        Jit::Graph_ g{4, 4};
        const auto x0 = g.Input(0), x1 = g.Input(1), x2 = g.Input(2), x3 = g.Input(3);
        const auto z0 = g.Input(4), z1 = g.Input(5), z2 = g.Input(6), z3 = g.Input(7);
        std::vector<Jit::Scalar_> cold;
        for (size_t k = 0; k < 16; ++k) {
            const double c = 0.04 * static_cast<double>(k + 1);
            cold.push_back((x0 + c * z0) * (x1 + c * z1) + (x2 * c + z2));
        }
        auto hot = x0 * z0 + x1 * z1 + x2 * z2 + x3 * z3;
        for (size_t r = 0; r < 16; ++r) {
            const auto a = hot * x0 + z0 * 0.1;
            const auto b = hot * x1 + z1 * 0.1;
            const auto c = a * b + x2 * z2;
            hot = (a + b + c) * 0.3 + x3 * 0.05;
        }
        auto acc = hot;
        for (size_t k = 0; k < cold.size(); ++k)
            acc = acc + cold[k] * (0.1 + 0.01 * static_cast<double>(k));
        g.root_ = acc.slot_;
        return g;
    }

    AAD::Number_ EvalReverseSpillAad(const std::vector<AAD::Number_>& in, const std::array<double, 4>& z) {
        std::vector<AAD::Number_> cold;
        for (size_t k = 0; k < 16; ++k) {
            const double c = 0.04 * static_cast<double>(k + 1);
            cold.push_back((in[0] + c * z[0]) * (in[1] + c * z[1]) + (in[2] * c + z[2]));
        }
        AAD::Number_ hot = in[0] * z[0] + in[1] * z[1] + in[2] * z[2] + in[3] * z[3];
        for (size_t r = 0; r < 16; ++r) {
            const AAD::Number_ a = hot * in[0] + z[0] * 0.1;
            const AAD::Number_ b = hot * in[1] + z[1] * 0.1;
            const AAD::Number_ c = a * b + in[2] * z[2];
            hot = (a + b + c) * 0.3 + in[3] * 0.05;
        }
        AAD::Number_ acc = hot;
        for (size_t k = 0; k < cold.size(); ++k)
            acc = acc + cold[k] * (0.1 + 0.01 * static_cast<double>(k));
        return acc;
    }

    Jit::Graph_ BuildDualPackExpLogGraph(size_t steps) {
        Jit::Graph_ g{3, steps};
        const auto x0 = g.Input(0), x1 = g.Input(1), x2 = g.Input(2);
        auto st = x0 + 1.0;
        for (size_t t = 0; t < steps; ++t) {
            const auto z = g.Input(3 + t);
            const auto e = Jit::Exp(st * 0.12 + x1 * z);
            g.guards_.spots_.push_back(e.slot_);
            st = Jit::Log(e + 0.5) + x2 * 0.04;
        }
        const auto denom = st + 1.5;
        g.guards_.denominators_.push_back(denom.slot_);
        g.root_ = (st * st / denom).slot_;
        return g;
    }

    AAD::Number_ EvalDualPackExpLogAad(const std::vector<AAD::Number_>& in, const std::vector<double>& z) {
        AAD::Number_ st = in[0] + 1.0;
        for (const double zv : z)
            st = Dal::log(Dal::exp(st * 0.12 + in[1] * zv) + 0.5) + in[2] * 0.04;
        return st * st / (st + 1.5);
    }

    void FillDualTestNormals(size_t nPacks, size_t steps, std::vector<Jit::Pack_>* normals) {
        normals->assign(nPacks * steps, Jit::Pack_{});
        for (size_t p = 0; p < nPacks; ++p)
            for (size_t t = 0; t < steps; ++t)
                for (size_t l = 0; l < 4; ++l)
                    (*normals)[p * steps + t][l] = 0.08 * std::sin(0.41 * static_cast<double>(p * 5 + t * 3 + l + 1));
    }

    void CheckDualBatchMatchesAad(const Jit::Kernel_& kFull,
                                  const Jit::Kernel_& kFwd,
                                  const std::vector<double>& x,
                                  size_t steps,
                                  size_t nPacks) {
        std::vector<Jit::Pack_> normals;
        FillDualTestNormals(nPacks, steps, &normals);
        std::vector<Jit::Pack_> space(kFull.workspacePacks_);
        std::vector<Jit::Pack_> fSpace(kFwd.workspacePacks_);
        for (size_t i = 0; i < x.size(); ++i) {
            space[i].fill(x[i]);
            fSpace[i].fill(x[i]);
        }
        kFull.Prepare(space.data());
        kFull.ClearAdjoints(space.data());
        space[kFull.primalPacks_ + x.size()].fill(1.0);
        Jit::Pack_ acc{};
        acc.fill(0.0);
        ASSERT_EQ(kFull.runBatch_(space.data(), normals.data(), nPacks, &acc), 0U);

        kFwd.Prepare(fSpace.data());
        Jit::Pack_ fAcc{};
        fAcc.fill(0.0);
        ASSERT_EQ(kFwd.forwardBatchSum_(fSpace.data(), normals.data(), nPacks, &fAcc), 0U);

        double refVal = 0.0;
        std::vector<double> refGrad(x.size(), 0.0);
        for (size_t p = 0; p < nPacks; ++p) {
            for (size_t l = 0; l < 4; ++l) {
                std::vector<double> z(steps);
                for (size_t t = 0; t < steps; ++t)
                    z[t] = normals[p * steps + t][l];
                const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) { return EvalDualPackExpLogAad(in, z); });
                refVal += ref.value_;
                for (size_t i = 0; i < x.size(); ++i)
                    refGrad[i] += ref.grad_[i];
            }
        }
        const double actualVal = acc[0] + acc[1] + acc[2] + acc[3];
        const double actualFwd = fAcc[0] + fAcc[1] + fAcc[2] + fAcc[3];
        ASSERT_NEAR(actualVal, refVal, 1e-10) << "nPacks=" << nPacks;
        ASSERT_NEAR(actualFwd, refVal, 1e-10) << "nPacks=" << nPacks;
        for (size_t i = 0; i < x.size(); ++i) {
            const auto& gPack = space[kFull.primalPacks_ + i];
            const double actualG = gPack[0] + gPack[1] + gPack[2] + gPack[3];
            ASSERT_NEAR(actualG, refGrad[i], 1e-10) << "nPacks=" << nPacks << " i=" << i;
        }
    }

    void CheckDualPackGuardFailure(const Jit::Kernel_& kernel, const std::vector<double>& x, size_t steps, size_t failPack) {
        std::vector<Jit::Pack_> normals;
        FillDualTestNormals(6, steps, &normals);
        normals[failPack * steps + 2][1] = std::numeric_limits<double>::quiet_NaN();
        std::vector<Jit::Pack_> space(kernel.workspacePacks_);
        for (size_t i = 0; i < x.size(); ++i)
            space[i].fill(x[i]);
        kernel.Prepare(space.data());
        kernel.ClearAdjoints(space.data());
        space[kernel.primalPacks_ + x.size()].fill(1.0);
        Jit::Pack_ acc{};
        acc.fill(0.0);
        ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), 6, &acc), failPack + 1);
        try {
            kernel.Validate(space.data(), 4);
            FAIL() << "Expected guard failure on pack " << failPack;
        } catch (const Jit::Unsupported_& err) {
            ASSERT_STREQ(err.reason_, "Non-finite model path");
        }
    }

    size_t CountEvexBroadcast512(const std::uint8_t* code, size_t size) {
        size_t count = 0;
        for (size_t i = 0; code && i + 3 < size; ++i)
            if (code[i] == 0x62 && (code[i + 2] & 0x84) == 0x84 && (code[i + 3] & 0x70) == 0x50)
                ++count;
        return count;
    }

    Jit::Graph_ BuildRedundantActivePathGraph(bool shared) {
        Jit::Graph_ g{2, 1};
        const auto x = g.Input(0), y = g.Input(1), z = g.Input(2);
        const auto makeU = [&] { return Jit::Exp(x * z + y); };
        const auto u0 = makeU();
        const auto u1 = shared ? u0 : makeU();
        const auto u2 = shared ? u0 : makeU();
        const auto u3 = shared ? u0 : makeU();
        g.root_ = (u0 * u1 + u2 / (u3 + 1.0) + Jit::Max(u1, g.Literal(0.5)) + (shared ? u0 : makeU())).slot_;
        return g;
    }

    Jit::Graph_ BuildRepeatedLookup2DGraph(const std::vector<double>& xs, const std::vector<double>& ts, bool duplicate) {
        const size_t nVals = xs.size() * ts.size();
        Jit::Graph_ g{1 + nVals, 1};
        const size_t tid = Jit::AddTable2D(&g, {1, xs.size(), ts.size(), xs, ts});
        const auto arg = g.Input(0) + g.Input(1 + nVals) * 0.2;
        const auto lu1 = Jit::Lookup2D(arg, g.Literal(0.65), tid);
        const auto lu2 = duplicate ? Jit::Lookup2D(g.Input(0) + g.Input(1 + nVals) * 0.2, g.Literal(0.65), tid) : lu1;
        g.root_ = (lu1 + lu2).slot_;
        return g;
    }

    Jit::Graph_ BuildPowSimplifyGraph(bool dynamicExp) {
        Jit::Graph_ g{2, 1};
        const auto x = g.Input(0), y = g.Input(1), z = g.Input(2);
        const auto a = Jit::Exp(x * 0.1 + z * 0.05) + 0.5;
        const auto powTerm = [&](double p) {
            return dynamicExp ? Jit::Pow(a, y * 0.0 + p) : Jit::Pow(a, g.Literal(p));
        };
        const auto pTerms = powTerm(0.5) + powTerm(1.0) + powTerm(2.0) + powTerm(3.0) + powTerm(4.0) +
                            powTerm(-0.5) + powTerm(-1.0) + powTerm(-2.0) + Jit::Pow(Jit::Abs(x) + 1.0, g.Literal(0.0));
        const auto algTerms = (g.Literal(0.0) - x) + (g.Literal(-1.0) * y) + (y * g.Literal(-1.0)) +
                              (-(-x)) + Jit::Abs(Jit::Abs(x - 1.0)) + Jit::Abs(-(y - 0.5));
        g.root_ = (pTerms + algTerms).slot_;
        return g;
    }

    void VerifyPowSimplifyLane(size_t lane, double x, double y, double z, double actualVal, const Jit::Pack_* adjoints) {
        const auto ref = EvalWithAad({x, y}, [&](const std::vector<AAD::Number_>& in) -> AAD::Number_ {
            const auto a = Dal::exp(in[0] * 0.1 + z * 0.05) + 0.5;
            const auto pTerms = Dal::pow(a, 0.5) + Dal::pow(a, 1.0) + Dal::pow(a, 2.0) + Dal::pow(a, 3.0) + Dal::pow(a, 4.0) +
                                Dal::pow(a, -0.5) + Dal::pow(a, -1.0) + Dal::pow(a, -2.0) + AAD::Number_(1.0);
            const auto algTerms = (0.0 - in[0]) + (-1.0 * in[1]) + (in[1] * -1.0) + (-(-in[0])) +
                                  Dal::abs(Dal::abs(in[0] - 1.0)) + Dal::abs(-(in[1] - 0.5));
            return pTerms + algTerms;
        });
        ASSERT_NEAR(actualVal, ref.value_, 1e-10) << lane;
        ASSERT_NEAR(adjoints[0][lane], ref.grad_[0], 1e-10) << lane;
        ASSERT_NEAR(adjoints[1][lane], ref.grad_[1], 1e-10) << lane;
    }

    void VerifyAvx512BroadcastEightLaneParity(const Jit::Kernel_& k512) {
        std::vector<Jit::Pack512_> space(k512.workspacePacks_);
        const std::vector<double> params{1.75};
        for (size_t l = 0; l < 8; ++l) {
            space[0][l] = 0.4 + 0.15 * static_cast<double>(l);
            space[1][l] = -0.5 + 0.2 * static_cast<double>(l);
            space[2][l] = -0.8 + 0.25 * static_cast<double>(l);
        }
        k512.BindPassiveParams(space.data(), params);
        k512.Prepare(space.data());
        k512.ClearAdjoints(space.data());
        space[k512.primalPacks_ + 2].fill(1.0);
        k512.Run(space.data());
        for (size_t l = 0; l < 8; ++l) {
            const double z = space[2][l];
            const auto ref = EvalWithAad({space[0][l], space[1][l]}, [&](const std::vector<AAD::Number_>& in) -> AAD::Number_ {
                const auto u = params[0] * 2.0 + 1.0;
                const auto a = in[0] * 1.5 - (-params[0] + u) + in[1] * z;
                return Dal::max(a, AAD::Number_(0.0)) + Dal::abs(-in[0]) + (-in[1]) * 0.25;
            });
            ASSERT_NEAR(space[k512.payoff_][l], ref.value_, 1e-12) << l;
            ASSERT_NEAR(space[k512.primalPacks_][l], ref.grad_[0], 1e-12) << l;
            ASSERT_NEAR(space[k512.primalPacks_ + 1][l], ref.grad_[1], 1e-12) << l;
        }
    }
} // namespace

TEST(JitRecordTest, TestLinearScanRegAllocReducesSpillsAndMatchesAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto gFwd = BuildForwardSpillPressureGraph();
    const auto kf2 = Jit::CompileForward(gFwd);
    const auto kf512 = Jit::Compile(gFwd, Jit::Isa_::AVX512, false);
    // Offline linear-scan evicts only the cold long-lived slots instead of spilling all hot intermediates.
    ASSERT_LE(kf2.forwardSpills_, 14U);
    ASSERT_EQ(kf512.forwardSpills_, 0U);

    const auto gRev = BuildReverseSpillPressureGraph();
    const auto kr2 = Jit::Compile(gRev);
    const auto kr512 = Jit::Compile(gRev, Jit::Isa_::AVX512, false);
    ASSERT_EQ(kr512.reverseSpills_, 0U);

    std::vector<Jit::Pack_> space(kr2.workspacePacks_);
    const std::vector<double> x{0.6, 0.9, 1.1, 0.7};
    for (size_t i = 0; i < 4; ++i)
        space[i].fill(x[i]);
    for (size_t k = 0; k < 4; ++k)
        space[4 + k] = {0.1 * static_cast<double>(k + 1), -0.2 + 0.05 * static_cast<double>(k), 0.35, -0.15};
    kr2.Prepare(space.data());
    kr2.ClearAdjoints(space.data());
    space[kr2.primalPacks_ + 4].fill(1.0);
    kr2.run_(space.data());
    for (size_t l = 0; l < 4; ++l) {
        const std::array<double, 4> z{space[4][l], space[5][l], space[6][l], space[7][l]};
        const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) { return EvalReverseSpillAad(in, z); });
        ASSERT_NEAR(space[kr2.payoff_][l], ref.value_, 1e-11) << l;
        for (size_t i = 0; i < 4; ++i)
            ASSERT_NEAR(space[kr2.primalPacks_ + i][l], ref.grad_[i], 1e-11) << l << "/" << i;
    }
}

TEST(JitRecordTest, TestDualPackIlpBatchAndMathStubsMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 6;
    const auto g = BuildDualPackExpLogGraph(STEPS);
    const auto kFull = Jit::Compile(g);
    const auto kFwd = Jit::CompileForward(g);
    const auto k512 = Jit::Compile(g, Jit::Isa_::AVX512, false);
    ASSERT_TRUE(ContainsEvexPrefix(k512.codeBegin_, k512.codeBytes_));

    const std::vector<double> x{0.8, 0.4, 0.6};
    for (const size_t nPacks : {1U, 2U, 5U, 6U, 7U})
        ASSERT_NO_FATAL_FAILURE(CheckDualBatchMatchesAad(kFull, kFwd, x, STEPS, nPacks));

    // Verify exact failing pack index and Validate reason for both Pack A (even) and Pack B (odd) inside the dual loop.
    ASSERT_NO_FATAL_FAILURE(CheckDualPackGuardFailure(kFull, x, STEPS, 2));
    ASSERT_NO_FATAL_FAILURE(CheckDualPackGuardFailure(kFull, x, STEPS, 3));

    // Exercise cold slow fallback inside EmitExp2 and EmitLog2 (|x| > 700 on Pack B lane while Pack A stays fast).
    Jit::Graph_ gCold{1, 1};
    const auto e0 = Jit::Exp(gCold.Input(0) + gCold.Input(1));
    const auto e1 = Jit::Exp(gCold.Input(0) * 0.5 + gCold.Input(1));
    const auto l0 = Jit::Log(Jit::Exp(gCold.Input(0) * 0.25 + gCold.Input(1) * 0.001) + 1.0);
    gCold.root_ = (e0 + e1 + l0).slot_;
    const auto kCold = Jit::CompileForward(gCold);
    std::vector<Jit::Pack_> cSpace(kCold.workspacePacks_);
    cSpace[0].fill(1.0);
    std::vector<Jit::Pack_> cNorm(2);
    cNorm[0] = {0.2, -0.3, 0.5, 0.1};
    cNorm[1] = {0.2, -800.0, 0.5, -900.0};
    kCold.Prepare(cSpace.data());
    Jit::Pack_ cAcc{};
    cAcc.fill(0.0);
    ASSERT_EQ(kCold.forwardBatchSum_(cSpace.data(), cNorm.data(), 2, &cAcc), 0U);
    for (size_t l = 0; l < 4; ++l) {
        const auto evalOne = [](double z) { return std::exp(1.0 + z) + std::exp(0.5 + z) + std::log(std::exp(0.25 + 0.001 * z) + 1.0); };
        ASSERT_NEAR(cAcc[l], evalOne(cNorm[0][l]) + evalOne(cNorm[1][l]), 1e-12) << l;
    }
}

TEST(JitRecordTest, TestActivePathCseForwardCseLookup2DCseAndParamDedup) {
    if (!Jit::Available())
        GTEST_SKIP();
    // 1. Path-varying Active CSE collapses redundant active subgraphs to identical code and exact AAD parity.
    const auto kRed = Jit::Compile(BuildRedundantActivePathGraph(false));
    const auto kShr = Jit::Compile(BuildRedundantActivePathGraph(true));
    ASSERT_EQ(kRed.codeBytes_, kShr.codeBytes_);
    ASSERT_EQ(kRed.workspacePacks_, kShr.workspacePacks_);
    std::vector<Jit::Pack_> space(kRed.workspacePacks_);
    space[0] = {0.5, 0.8, 1.1, -0.3};
    space[1] = {0.2, -0.4, 0.7, 0.9};
    space[2] = {-0.6, 0.1, 0.5, 1.2};
    kRed.Prepare(space.data());
    kRed.ClearAdjoints(space.data());
    space[kRed.primalPacks_ + 2].fill(1.0);
    kRed.run_(space.data());
    for (size_t l = 0; l < 4; ++l) {
        const auto ref = EvalWithAad({space[0][l], space[1][l]}, [&](const std::vector<AAD::Number_>& in) -> AAD::Number_ {
            const auto u = Dal::exp(in[0] * space[2][l] + in[1]);
            return u * u + u / (u + 1.0) + Dal::max(u, AAD::Number_(0.5)) + u;
        });
        ASSERT_NEAR(space[kRed.payoff_][l], ref.value_, 1e-11) << l;
        ASSERT_NEAR(space[kRed.primalPacks_][l], ref.grad_[0], 1e-11) << l;
        ASSERT_NEAR(space[kRed.primalPacks_ + 1][l], ref.grad_[1], 1e-11) << l;
    }

    // 2. Forward-only compilation also deduplicates market-only active expressions.
    Jit::Graph_ mRed{2, 0}, mShr{2, 0};
    mRed.root_ = ((mRed.Input(0) * mRed.Input(1)) + (mRed.Input(0) * mRed.Input(1)) + (mRed.Input(0) * mRed.Input(1))).slot_;
    const auto mt = mShr.Input(0) * mShr.Input(1);
    mShr.root_ = (mt + mt + mt).slot_;
    ASSERT_EQ(Jit::CompileForward(mRed).codeBytes_, Jit::CompileForward(mShr).codeBytes_);

    // 3. Lookup2D CSE deduplicates identical path-varying table lookups.
    const std::vector<double> xs{-0.6, -0.1, 0.35, 1.2};
    const std::vector<double> ts{0.0, 0.4, 1.0, 2.0};
    const auto kLuDup = Jit::Compile(BuildRepeatedLookup2DGraph(xs, ts, true));
    const auto kLuShr = Jit::Compile(BuildRepeatedLookup2DGraph(xs, ts, false));
    ASSERT_EQ(kLuDup.codeBytes_, kLuShr.codeBytes_);

    // 4. Duplicate Op_::PARAM nodes for the same passive parameter index deduplicate cleanly.
    Jit::Graph_ pDup{1, 1}, pShr{1, 1};
    const auto p0 = pDup.Param();
    const auto p0Copy = pDup.Push({Jit::Op_::PARAM, 0, Jit::NO_OPERAND, 0.0});
    pDup.root_ = (p0 * pDup.Input(0) + p0Copy * pDup.Input(1)).slot_;
    const auto q0 = pShr.Param();
    pShr.root_ = (q0 * pShr.Input(0) + q0 * pShr.Input(1)).slot_;
    ASSERT_EQ(Jit::Compile(pDup).codeBytes_, Jit::Compile(pShr).codeBytes_);
}

TEST(JitRecordTest, TestPowAndAlgebraicSimplificationsMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto kSimp = Jit::Compile(BuildPowSimplifyGraph(false));
    const auto kDyn = Jit::Compile(BuildPowSimplifyGraph(true));
    // Replacing 8 constant-exponent Pow calls with sqrt/mul/div reduces code size significantly.
    ASSERT_LT(kSimp.codeBytes_, kDyn.codeBytes_);

    std::vector<Jit::Pack_> space(kSimp.workspacePacks_);
    space[0] = {0.3, 1.4, -0.6, 2.1};
    space[1] = {0.2, 0.9, -0.4, 1.3};
    space[2] = {-0.7, 0.25, 0.8, -0.15};
    kSimp.Prepare(space.data());
    kSimp.ClearAdjoints(space.data());
    space[kSimp.primalPacks_ + 2].fill(1.0);
    kSimp.run_(space.data());
    for (size_t l = 0; l < 4; ++l)
        ASSERT_NO_FATAL_FAILURE(
            VerifyPowSimplifyLane(l, space[0][l], space[1][l], space[2][l], space[kSimp.payoff_][l], space.data() + kSimp.primalPacks_));

    // Forward-only pow(x, 0.0) simplifies directly to constant 1.0 even for unbounded active x.
    Jit::Graph_ gZero{1, 0};
    gZero.root_ = Jit::Pow(gZero.Input(0), gZero.Literal(0.0)).slot_;
    const auto kFwdZero = Jit::CompileForward(gZero);
    std::vector<Jit::Pack_> zSpace(kFwdZero.workspacePacks_);
    zSpace[0] = {0.0, -3.5, 2.0, 10.0};
    kFwdZero.Prepare(zSpace.data());
    kFwdZero.Forward(zSpace.data());
    for (size_t l = 0; l < 4; ++l)
        ASSERT_DOUBLE_EQ(zSpace[kFwdZero.payoff_][l], 1.0);
}

TEST(JitRecordTest, TestAvx512EmbeddedBroadcastCodegenAndParity) {
    if (!Jit::Available())
        GTEST_SKIP();
    Jit::Graph_ g{2, 1};
    const auto x = g.Input(0), y = g.Input(1), z = g.Input(2);
    const auto p = g.Param();
    const auto u = p * 2.0 + 1.0;
    const auto a = x * 1.5 - (-p + u) + y * z;
    g.root_ = (Jit::Max(a, g.Literal(0.0)) + Jit::Abs(-x) + (-y) * 0.25).slot_;
    const auto k512 = Jit::Compile(g, Jit::Isa_::AVX512, false);
    ASSERT_GE(CountEvexBroadcast512(k512.codeBegin_, k512.codeBytes_), 4U);

    // LoopBlock with stepParams also emits EVEX {1to8} broadcasts directly from r14.
    Jit::Graph_ gl{4, 8};
    const auto s0 = gl.Input(0), v = gl.Input(1), r = gl.Input(2), b = gl.Input(3);
    const size_t bodyId = Jit::AddLoopBody(&gl, BuildGbmBarrierStepBody());
    const auto lo = Jit::AddLoop(&gl, {bodyId, 8, 0, {(r - v * v * 0.5).slot_, v.slot_, b.slot_},
                                       {Jit::Log(s0).slot_, gl.Literal(0.0).slot_, gl.Literal(1.0).slot_}, MakeStepSchedule(8), {}});
    gl.root_ = (lo[2] * lo[1]).slot_;
    const auto kl512 = Jit::Compile(gl, Jit::Isa_::AVX512, false);
    ASSERT_GE(CountEvexBroadcast512(kl512.codeBegin_, kl512.codeBytes_), 4U);

    if (Jit::Avx512Available())
        ASSERT_NO_FATAL_FAILURE(VerifyAvx512BroadcastEightLaneParity(k512));
}

namespace {
    Jit::Graph_ BuildLicmLoopGraph(size_t steps, bool coupleToStepParam) {
        Jit::Graph_ g{4, steps};
        const auto s0 = g.Input(0), r = g.Input(1), vol = g.Input(2), k = g.Input(3);
        Jit::LoopBody_ lb;
        lb.invariants_ = 3;
        lb.carries_ = 2;
        lb.stepParams_ = 1;
        lb.stepNormals_ = 1;
        lb.body_ = Jit::Graph_{5, 2};
        auto& b = lb.body_;
        const auto bR = b.Input(0), bVol = b.Input(1), bScale = b.Input(2);
        const auto cS = b.Input(3), cAcc = b.Input(4), dt = b.Input(5), z = b.Input(6);
        const auto baseDrift = (bR - b.Literal(0.5) * bVol * bVol) * bScale;
        const auto drift = coupleToStepParam ? (baseDrift + dt * b.Literal(1e-12)) : baseDrift;
        const auto invFactor = Jit::Exp(drift) * Jit::Sqrt(bVol * bVol + b.Literal(0.01));
        const auto sNext = cS * Jit::Exp(drift * dt + bVol * Jit::Sqrt(dt) * z) + invFactor * b.Literal(1e-5);
        const auto accNext = cAcc + sNext * dt;
        b.outputs_ = {sNext.slot_, accNext.slot_};
        const size_t bid = Jit::AddLoopBody(&g, std::move(lb));
        Jit::LoopCall_ call;
        call.bodyId_ = bid;
        call.steps_ = steps;
        call.invariants_ = {r.slot_, vol.slot_, k.slot_};
        call.initCarries_ = {s0.slot_, g.Literal(0.0).slot_};
        call.stepParams_.assign(steps, 1.0 / static_cast<double>(steps));
        const auto outs = Jit::AddLoop(&g, std::move(call));
        g.root_ = Jit::Max(outs[1] - k, g.Literal(0.0)).slot_;
        return g;
    }

    AadEval_ EvalLicmLoopAad(const std::vector<double>& in, const std::vector<double>& zs, size_t steps) {
        const double dt = 1.0 / static_cast<double>(steps);
        return EvalWithAad(in, [&](const std::vector<AAD::Number_>& x) -> AAD::Number_ {
            const auto drift = (x[1] - 0.5 * x[2] * x[2]) * x[3];
            const auto invFactor = Dal::exp(drift) * Dal::sqrt(x[2] * x[2] + 0.01);
            AAD::Number_ s = x[0];
            AAD::Number_ acc = 0.0;
            for (size_t i = 0; i < steps; ++i) {
                s = s * Dal::exp(drift * dt + x[2] * std::sqrt(dt) * zs[i]) + invFactor * 1e-5;
                acc = acc + s * dt;
            }
            return Dal::max(acc - x[3], AAD::Number_(0.0));
        });
    }

    Jit::Graph_ BuildDualLoopParityGraph(size_t steps, size_t extraCarries, bool addSpotGuard) {
        Jit::Graph_ g{4, steps};
        const auto s0 = g.Input(0), r = g.Input(1), vol = g.Input(2), k = g.Input(3);
        const auto drift = r - g.Literal(0.5) * vol * vol;
        const size_t carries = 2 + extraCarries;
        Jit::LoopBody_ lb;
        lb.invariants_ = 2;
        lb.carries_ = carries;
        lb.stepParams_ = 2;
        lb.stepNormals_ = 1;
        lb.body_ = Jit::Graph_{2 + carries, 3};
        auto& b = lb.body_;
        const auto bDrift = b.Input(0), bVol = b.Input(1);
        const auto cS = b.Input(2), cAcc = b.Input(3);
        const auto dt = b.Input(2 + carries), sqDt = b.Input(3 + carries), z = b.Input(4 + carries);
        const auto sNext = cS * Jit::Exp(bDrift * dt + bVol * sqDt * z);
        if (addSpotGuard)
            b.guards_.spots_.push_back(sNext.slot_);
        const auto accNext = cAcc + sNext * dt;
        b.outputs_.push_back(sNext.slot_);
        b.outputs_.push_back(accNext.slot_);
        for (size_t e = 0; e < extraCarries; ++e)
            b.outputs_.push_back((b.Input(4 + e) + sNext * b.Literal(1e-4 * static_cast<double>(e + 1))).slot_);
        const size_t bid = Jit::AddLoopBody(&g, std::move(lb));
        Jit::LoopCall_ call;
        call.bodyId_ = bid;
        call.steps_ = steps;
        call.invariants_ = {drift.slot_, vol.slot_};
        call.initCarries_.assign(carries, g.Literal(0.0).slot_);
        call.initCarries_[0] = s0.slot_;
        const double stepDt = 1.0 / static_cast<double>(steps);
        const double stepSq = std::sqrt(stepDt);
        for (size_t i = 0; i < steps; ++i) {
            call.stepParams_.push_back(stepDt);
            call.stepParams_.push_back(stepSq);
        }
        const auto outs = Jit::AddLoop(&g, std::move(call));
        auto sum = outs[1];
        for (size_t e = 0; e < extraCarries; ++e)
            sum = sum + outs[2 + e];
        g.root_ = Jit::Max(sum - k, g.Literal(0.0)).slot_;
        return g;
    }

    AadEval_ EvalDualLoopParityAad(const std::vector<double>& in, const std::vector<double>& zs, size_t steps, size_t extraCarries) {
        const double dt = 1.0 / static_cast<double>(steps);
        const double sq = std::sqrt(dt);
        return EvalWithAad(in, [&](const std::vector<AAD::Number_>& x) -> AAD::Number_ {
            const auto drift = x[1] - 0.5 * x[2] * x[2];
            AAD::Number_ s = x[0], acc = 0.0;
            std::vector<AAD::Number_> extra(extraCarries, AAD::Number_(0.0));
            for (size_t i = 0; i < steps; ++i) {
                s = s * Dal::exp(drift * dt + x[2] * sq * zs[i]);
                acc = acc + s * dt;
                for (size_t e = 0; e < extraCarries; ++e)
                    extra[e] = extra[e] + s * (1e-4 * static_cast<double>(e + 1));
            }
            AAD::Number_ sum = acc;
            for (const auto& e : extra)
                sum = sum + e;
            return Dal::max(sum - x[3], AAD::Number_(0.0));
        });
    }

    std::vector<Jit::Pack_> MakeSyntheticLoopBatch(size_t nPacks, size_t steps, double scale, double freq) {
        std::vector<Jit::Pack_> normals(nPacks * steps);
        for (size_t p = 0; p < nPacks; ++p)
            for (size_t s = 0; s < steps; ++s)
                for (size_t l = 0; l < 4; ++l)
                    normals[p * steps + s][l] = scale * std::sin(freq * static_cast<double>(p * 11 + s * 3 + l + 1));
        return normals;
    }

    template <class EvalFn_>
    void AccumulateBatchRef(const std::vector<Jit::Pack_>& normals,
                            size_t nPacks,
                            size_t steps,
                            size_t nIn,
                            const EvalFn_& evalFn,
                            double* refVal,
                            std::vector<double>* refGrad) {
        *refVal = 0.0;
        refGrad->assign(nIn, 0.0);
        for (size_t p = 0; p < nPacks; ++p) {
            for (size_t l = 0; l < 4; ++l) {
                std::vector<double> zs(steps);
                for (size_t s = 0; s < steps; ++s)
                    zs[s] = normals[p * steps + s][l];
                const auto ref = evalFn(zs);
                *refVal += ref.value_;
                for (size_t i = 0; i < nIn; ++i)
                    (*refGrad)[i] += ref.grad_[i];
            }
        }
    }

    void VerifyOneDualLoopCount(const Jit::Kernel_& kAad,
                                const Jit::Kernel_& kFwd,
                                const std::vector<double>& in,
                                size_t steps,
                                size_t extraCarries,
                                size_t nPacks) {
        const auto normals = MakeSyntheticLoopBatch(nPacks, steps, 0.55, 0.29);
        double refVal = 0.0;
        std::vector<double> refGrad;
        AccumulateBatchRef(
            normals, nPacks, steps, in.size(), [&](const std::vector<double>& zs) { return EvalDualLoopParityAad(in, zs, steps, extraCarries); },
            &refVal, &refGrad);

        std::vector<Jit::Pack_> spAad(kAad.workspacePacks_);
        for (size_t i = 0; i < in.size(); ++i)
            spAad[i].fill(in[i]);
        kAad.Prepare(spAad.data());
        kAad.ClearAdjoints(spAad.data());
        spAad[kAad.primalPacks_ + in.size()].fill(1.0);
        Jit::Pack_ accAad{};
        accAad.fill(0.0);
        ASSERT_EQ(kAad.runBatch_(spAad.data(), normals.data(), nPacks, &accAad), 0U);
        const double valAad = accAad[0] + accAad[1] + accAad[2] + accAad[3];
        ASSERT_NEAR(valAad, refVal, std::max(1e-8, 1e-10 * std::abs(refVal))) << "nPacks=" << nPacks;
        for (size_t i = 0; i < in.size(); ++i) {
            const auto& gPack = spAad[kAad.primalPacks_ + i];
            const double gSum = gPack[0] + gPack[1] + gPack[2] + gPack[3];
            ASSERT_NEAR(gSum, refGrad[i], std::max(1e-8, 1e-9 * std::abs(refGrad[i]))) << "nPacks=" << nPacks << " i=" << i;
        }

        std::vector<Jit::Pack_> spFwd(kFwd.workspacePacks_);
        for (size_t i = 0; i < in.size(); ++i)
            spFwd[i].fill(in[i]);
        kFwd.Prepare(spFwd.data());
        Jit::Pack_ accFwd{};
        accFwd.fill(0.0);
        ASSERT_EQ(kFwd.forwardBatchSum_(spFwd.data(), normals.data(), nPacks, &accFwd), 0U);
        const double valFwd = accFwd[0] + accFwd[1] + accFwd[2] + accFwd[3];
        ASSERT_NEAR(valFwd, refVal, std::max(1e-8, 1e-10 * std::abs(refVal))) << "fwd nPacks=" << nPacks;
    }

    void VerifyDualLoopBatchCounts(const Jit::Kernel_& kAad,
                                   const Jit::Kernel_& kFwd,
                                   const std::vector<double>& in,
                                   size_t steps,
                                   size_t extraCarries) {
        for (const size_t nPacks : {size_t{1}, size_t{2}, size_t{3}, size_t{5}, size_t{6}})
            ASSERT_NO_FATAL_FAILURE(VerifyOneDualLoopCount(kAad, kFwd, in, steps, extraCarries, nPacks));
    }

    void VerifyDualLoopGuardFailure(
        const Jit::Kernel_& kAad, const Jit::Kernel_& kFwd, const std::vector<double>& in, size_t steps, size_t badPack) {
        std::vector<Jit::Pack_> normals(6 * steps);
        for (auto& n : normals)
            n.fill(0.1);
        normals[badPack * steps + 11][2] = 1e6;
        std::vector<Jit::Pack_> sp(kAad.workspacePacks_);
        for (size_t i = 0; i < in.size(); ++i)
            sp[i].fill(in[i]);
        kAad.Prepare(sp.data());
        kAad.ClearAdjoints(sp.data());
        sp[kAad.primalPacks_ + in.size()].fill(1.0);
        Jit::Pack_ acc{};
        acc.fill(0.0);
        ASSERT_EQ(kAad.runBatch_(sp.data(), normals.data(), 6, &acc), badPack + 1) << "badPack=" << badPack;
        ASSERT_THROW(kAad.Validate(sp.data(), 4), Jit::Unsupported_);

        std::vector<Jit::Pack_> spFwd(kFwd.workspacePacks_);
        for (size_t i = 0; i < in.size(); ++i)
            spFwd[i].fill(in[i]);
        kFwd.Prepare(spFwd.data());
        acc.fill(0.0);
        ASSERT_EQ(kFwd.forwardBatchSum_(spFwd.data(), normals.data(), 6, &acc), badPack + 1) << "fwd badPack=" << badPack;
        ASSERT_THROW(kFwd.Validate(spFwd.data(), 4), Jit::Unsupported_);
    }
} // namespace

TEST(JitRecordTest, TestLoopBlockAutomaticLicmHoistsInvariantSubgraphAndMatchesAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 32;
    const auto kHoisted = Jit::Compile(BuildLicmLoopGraph(STEPS, false));
    const auto kCoupled = Jit::Compile(BuildLicmLoopGraph(STEPS, true));
    // Hoisting the invariant Exp+Sqrt subgraph out of the loop shrinks per-step loop workspace significantly.
    ASSERT_LT(kHoisted.workspacePacks_, kCoupled.workspacePacks_);

    const std::vector<double> in{100.0, 0.03, 0.25, 92.0};
    const auto normals = MakeSyntheticLoopBatch(3, STEPS, 0.5, 0.23);
    std::vector<Jit::Pack_> space(kHoisted.workspacePacks_);
    for (size_t i = 0; i < in.size(); ++i)
        space[i].fill(in[i]);
    kHoisted.Prepare(space.data());
    kHoisted.ClearAdjoints(space.data());
    space[kHoisted.primalPacks_ + in.size()].fill(1.0);
    Jit::Pack_ acc{};
    acc.fill(0.0);
    ASSERT_EQ(kHoisted.runBatch_(space.data(), normals.data(), 3, &acc), 0U);

    double refVal = 0.0;
    std::vector<double> refGrad;
    AccumulateBatchRef(
        normals, 3, STEPS, in.size(), [&](const std::vector<double>& zs) { return EvalLicmLoopAad(in, zs, STEPS); }, &refVal, &refGrad);
    ASSERT_NEAR(acc[0] + acc[1] + acc[2] + acc[3], refVal, 1e-8);
    for (size_t i = 0; i < in.size(); ++i) {
        const auto& gp = space[kHoisted.primalPacks_ + i];
        ASSERT_NEAR(gp[0] + gp[1] + gp[2] + gp[3], refGrad[i], std::max(1e-8, 1e-9 * std::abs(refGrad[i]))) << i;
    }
}

TEST(JitRecordTest, TestLoopBlockDualPackIlpParityOddTailGuardsAndAvx512) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 24;
    const std::vector<double> in{100.0, 0.03, 0.24, 94.0};

    // Direct forward carries (carries=2 <= 4) + guarded spot inside Dual-Pack LoopBlock.
    const auto gCompact = BuildDualLoopParityGraph(STEPS, 0, true);
    const auto kAad = Jit::Compile(gCompact);
    const auto kFwd = Jit::CompileForward(gCompact);
    ASSERT_NO_FATAL_FAILURE(VerifyDualLoopBatchCounts(kAad, kFwd, in, STEPS, 0));

    // Non-direct forward carries (carries=5 > 4) exercises fallback carry-buffer copy path.
    const auto gWide = BuildDualLoopParityGraph(STEPS, 3, false);
    ASSERT_NO_FATAL_FAILURE(VerifyDualLoopBatchCounts(Jit::Compile(gWide), Jit::CompileForward(gWide), in, STEPS, 3));

    // Guard failure inside Dual-Pack LoopBlock on both Pack A (even pack index 2) and Pack B (odd pack index 3).
    ASSERT_NO_FATAL_FAILURE(VerifyDualLoopGuardFailure(kAad, kFwd, in, STEPS, 2));
    ASSERT_NO_FATAL_FAILURE(VerifyDualLoopGuardFailure(kAad, kFwd, in, STEPS, 3));

    // AVX-512 Dual-Pack LoopBlock codegen emits clean EVEX instructions.
    const auto k512Aad = Jit::Compile(gCompact, Jit::Isa_::AVX512, false);
    ASSERT_GT(k512Aad.codeBytes_, 0U);
    ASSERT_GE(CountEvexBroadcast512(k512Aad.codeBegin_, k512Aad.codeBytes_), 2U);
}

namespace {
    bool ContainsEvexOpcode(const std::uint8_t* code, size_t size, std::uint8_t opcode) {
        for (size_t i = 0; code && i + 4 < size; ++i)
            if (code[i] == 0x62 && (code[i + 1] & 0x03) == 0x02 && code[i + 4] == opcode)
                return true;
        return false;
    }

    std::vector<double> MakeGridValues(const std::vector<double>& xs, const std::vector<double>& ts) {
        std::vector<double> vals(xs.size() * ts.size());
        const double invScale = 1.0 / std::max(1.0, std::abs(xs.back() - xs.front()));
        for (size_t r = 0; r < xs.size(); ++r) {
            const double u = (xs[r] - xs.front()) * invScale;
            for (size_t c = 0; c < ts.size(); ++c)
                vals[r * ts.size() + c] = 0.3 + 0.25 * u + 0.15 * u * u + 0.1 * ts[c];
        }
        return vals;
    }

    void CheckLookup2DRegimeParity(const std::vector<double>& xs,
                                   const std::vector<double>& ts,
                                   const std::array<double, 4>& probes,
                                   double tVal) {
        const auto vals = MakeGridValues(xs, ts);
        ASSERT_NO_FATAL_FAILURE(VerifyLookup2DProbe(xs, ts, vals, probes, tVal));
    }
} // namespace

TEST(JitRecordTest, TestVectorizedLookup2DAllRegimesAndAvx512GatherScatter) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::vector<double> ts{0.0, 0.5, 1.5};

    // 1. Exact uniform grid hitting exact interior knots, +/-1e-13 near-knot boundaries, and clamps.
    std::vector<double> u15(15);
    for (size_t i = 0; i < 15; ++i)
        u15[i] = 50.0 + (130.0 * static_cast<double>(i)) / 14.0;
    ASSERT_NO_FATAL_FAILURE(CheckLookup2DRegimeParity(u15, ts, {u15[0] - 5.0, u15[3], u15[7] - 1e-13, u15[14] + 5.0}, 0.25));
    ASSERT_NO_FATAL_FAILURE(CheckLookup2DRegimeParity(u15, ts, {u15[3] + 1e-13, u15[10], u15[14], u15[0]}, 0.5));

    // 2. Near-uniform grid (within 1e-11, outside 1e-13 strict tolerance -> EmitFindLowerUniformVec path).
    auto nearU = u15;
    nearU[5] += 1e-12;
    ASSERT_NO_FATAL_FAILURE(CheckLookup2DRegimeParity(nearU, ts, {nearU[0], nearU[5], nearU[5] - 1e-13, nearU[14]}, 0.8));

    // 3. Non-uniform medium (rows=15 <= 24 -> ScanVec) and large (rows=40 > 24 -> Binary) grids.
    std::vector<double> nu15(15), nu40(40);
    for (size_t i = 0; i < 15; ++i) {
        const double u = static_cast<double>(i) / 14.0;
        nu15[i] = -1.0 + 2.0 * (0.5 * u + 0.5 * u * u);
    }
    for (size_t i = 0; i < 40; ++i) {
        const double u = static_cast<double>(i) / 39.0;
        nu40[i] = -2.0 + 4.0 * (0.45 * u + 0.55 * u * u);
    }
    ASSERT_NO_FATAL_FAILURE(CheckLookup2DRegimeParity(nu15, ts, {-1.5, nu15[4], 0.15, 1.5}, 0.75));
    ASSERT_NO_FATAL_FAILURE(CheckLookup2DRegimeParity(nu40, ts, {-2.5, nu40[12], 0.37, 2.5}, 0.75));

    // 4. Two-row aligned fast path and AVX-512 EVEX vgatherdpd (0x92) / vscatterdpd (0xA2) codegen.
    ASSERT_NO_FATAL_FAILURE(CheckLookup2DRegimeParity({-0.5, 0.5}, ts, {-1.0, -0.1, 0.4, 1.2}, 0.9));
    Jit::Graph_ g512{1 + u15.size() * ts.size(), 1};
    const size_t tid = Jit::AddTable2D(&g512, {1, u15.size(), ts.size(), u15, ts});
    g512.root_ = Jit::Lookup2D(g512.Input(0) + g512.Input(1 + u15.size() * ts.size()), g512.Literal(0.25), tid).slot_;
    const auto k512 = Jit::Compile(g512, Jit::Isa_::AVX512, false);
    ASSERT_TRUE(ContainsEvexOpcode(k512.codeBegin_, k512.codeBytes_, 0x92));
    ASSERT_TRUE(ContainsEvexOpcode(k512.codeBegin_, k512.codeBytes_, 0xA2));
}

namespace {
    Jit::Graph_ BuildStepInputAndLookupLoopForTangent(size_t steps) {
        const std::vector<double> xs{-1.0, 0.0, 1.0};
        const std::vector<double> ts{0.0, 1.0};
        // Active inputs: 0=x0, 1=scale, 2..7 = 3x2 Lookup2D knots.
        Jit::Graph_ g{8, steps};
        const auto x0 = g.Input(0), scale = g.Input(1);
        const Jit::Table2D_ tbl{2U, 3U, 2U, xs, ts};
        Jit::Graph_ bg{3, 2};
        const size_t bTid = Jit::AddTable2D(&bg, tbl);
        const auto bScale = bg.Input(0), bCoeff = bg.Input(1), bState = bg.Input(2);
        const auto bT = bg.Input(3), bZ = bg.Input(4);
        const auto lu = Jit::Lookup2D(bState, bT, bTid);
        const auto next = bState * (bg.Literal(1.0) + bCoeff * bg.Literal(0.05)) + lu * bScale * (bg.Literal(0.08) + bg.Literal(0.03) * bZ);
        bg.AddOutput(next.slot_);
        const size_t bodyId = Jit::AddLoopBody(&g, {1U, 1U, 1U, 1U, std::move(bg), 1U});
        std::vector<double> stepT;
        std::vector<size_t> stepIns;
        for (size_t s = 0; s < steps; ++s) {
            stepT.push_back(static_cast<double>(s) / static_cast<double>(steps));
            stepIns.push_back((scale * scale * g.Literal(1.0 + 0.1 * static_cast<double>(s)) + x0 * g.Literal(0.2)).slot_);
        }
        const auto outs = Jit::AddLoop(&g, {bodyId, steps, 0U, {scale.slot_}, {x0.slot_}, std::move(stepT), {}, std::move(stepIns)});
        g.root_ = (outs[0] * outs[0]).slot_;
        return g;
    }

    double EvalStepLookupPrimal(const Jit::Kernel_& k, const std::vector<double>& in, const std::vector<double>& zs) {
        std::vector<Jit::Pack_> sp(k.workspacePacks_);
        for (size_t i = 0; i < in.size(); ++i)
            sp[i].fill(in[i]);
        for (size_t s = 0; s < zs.size(); ++s)
            sp[in.size() + s].fill(zs[s]);
        k.Prepare(sp.data());
        k.Forward(sp.data());
        return sp[k.payoff_][0];
    }
} // namespace

TEST(JitRecordTest, TestBuildTangentGraphLoopStepInputsAndLookup2DMatchesFiniteDiffHessian) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 8;
    const auto primal = BuildStepInputAndLookupLoopForTangent(STEPS);
    const std::vector<size_t> cols{0U, 1U, 4U, 5U};
    const auto tanGraph = Jit::BuildTangentGraph(primal, cols);
    const auto kPrimal = Jit::CompileForward(primal);
    const auto kTan = Jit::Compile(tanGraph);

    const std::vector<double> in{0.18, 0.75, 0.9, 1.0, 1.15, 1.25, 1.35, 1.5};
    std::vector<double> zs(STEPS);
    for (size_t s = 0; s < STEPS; ++s)
        zs[s] = 0.4 * std::sin(0.5 * static_cast<double>(s + 1));

    std::vector<Jit::Pack_> sp(kTan.workspacePacks_);
    for (size_t i = 0; i < in.size(); ++i)
        sp[i].fill(in[i]);
    for (size_t s = 0; s < STEPS; ++s)
        sp[in.size() + s].fill(zs[s]);
    kTan.Prepare(sp.data());
    kTan.Forward(sp.data());

    const double h = 1e-5;
    for (size_t d = 0; d < cols.size(); ++d) {
        const size_t col = cols[d];
        kTan.ClearAdjoints(sp.data());
        kTan.ClearSeeds(sp.data());
        sp[kTan.outputSeeds_[1 + d]].fill(1.0);
        kTan.Reverse(sp.data());
        const double jitDiag = sp[kTan.primalPacks_ + col][0];

        auto inP = in, inM = in;
        inP[col] += h;
        inM[col] -= h;
        const double f0 = EvalStepLookupPrimal(kPrimal, in, zs);
        const double fP = EvalStepLookupPrimal(kPrimal, inP, zs);
        const double fM = EvalStepLookupPrimal(kPrimal, inM, zs);
        const double fdDiag = (fP - 2.0 * f0 + fM) / (h * h);
        ASSERT_NEAR(jitDiag, fdDiag, std::max(1e-5, 1e-4 * std::abs(fdDiag))) << "col=" << col;
    }
}

namespace {
    struct ScopedKernelCacheRestore_ {
        Jit::CacheStats_ saved_;
        ScopedKernelCacheRestore_() : saved_(Jit::KernelCacheStats()) {}
        ~ScopedKernelCacheRestore_() {
            Jit::ConfigureKernelCache(saved_.maxEntries_, saved_.maxCodeBytes_);
            Jit::ClearKernelCache(false);
        }
    };

    Jit::Graph_ BuildSizedCacheGraph(size_t depth, double tag) {
        Jit::Graph_ g{2, 1};
        const auto x = g.Input(0), y = g.Input(1), z = g.Input(2);
        auto acc = x * tag + y * z;
        for (size_t i = 0; i < depth; ++i)
            acc = Jit::Exp(acc * 0.05 + y * (0.01 * static_cast<double>(i + 1))) + acc * 0.5;
        g.root_ = acc.slot_;
        return g;
    }
} // namespace

TEST(JitRecordTest, TestKernelCacheGovernanceByteBudgetStatsAndReset) {
    if (!Jit::Available())
        GTEST_SKIP();
    const ScopedKernelCacheRestore_ restore;
    Jit::ConfigureKernelCache(64U, 16U * 1024U * 1024U);
    Jit::ClearKernelCache(true);

    const auto empty = Jit::KernelCacheStats();
    ASSERT_EQ(empty.entries_, 0U);
    ASSERT_EQ(empty.codeBytes_, 0U);
    ASSERT_EQ(empty.hits_, 0U);
    ASSERT_EQ(empty.misses_, 0U);
    ASSERT_EQ(empty.evictions_, 0U);

    const auto g1 = BuildSizedCacheGraph(1, 1.1);
    const auto g2 = BuildSizedCacheGraph(1, 2.2);
    const auto k1 = Jit::Compile(g1);
    const auto k2 = Jit::Compile(g2);
    ASSERT_FALSE(k1.cacheHit_);
    ASSERT_FALSE(k2.cacheHit_);
    ASSERT_TRUE(Jit::Compile(g1).cacheHit_); // Promote g1 to MRU; g2 becomes LRU.

    const auto mid = Jit::KernelCacheStats();
    ASSERT_EQ(mid.entries_, 2U);
    ASSERT_EQ(mid.codeBytes_, k1.codeBytes_ + k2.codeBytes_);
    ASSERT_EQ(mid.hits_, 1U);
    ASSERT_EQ(mid.misses_, 2U);
    ASSERT_EQ(mid.evictions_, 0U);

    // Tight byte budget evicts LRU (g2) while keeping MRU (g1).
    Jit::ConfigureKernelCache(64U, k1.codeBytes_ + k2.codeBytes_ - 1U);
    const auto trimmed = Jit::KernelCacheStats();
    ASSERT_EQ(trimmed.entries_, 1U);
    ASSERT_EQ(trimmed.codeBytes_, k1.codeBytes_);
    ASSERT_EQ(trimmed.evictions_, 1U);
    ASSERT_TRUE(Jit::Compile(g1).cacheHit_);

    // An oversized kernel compiles and runs uncached without thrashing existing cached entries.
    const auto gBig = BuildSizedCacheGraph(18, 3.3);
    const auto kBig = Jit::Compile(gBig);
    ASSERT_FALSE(kBig.cacheHit_);
    ASSERT_GT(kBig.codeBytes_, Jit::KernelCacheStats().maxCodeBytes_);
    ASSERT_EQ(Jit::KernelCacheStats().entries_, 1U);
    ASSERT_TRUE(Jit::Compile(g1).cacheHit_);

    // Zero capacity disables caching cleanly without failing compilation.
    Jit::ConfigureKernelCache(0U, 0U);
    ASSERT_EQ(Jit::KernelCacheStats().entries_, 0U);
    ASSERT_EQ(Jit::KernelCacheStats().codeBytes_, 0U);
    ASSERT_FALSE(Jit::Compile(g1).cacheHit_);
    ASSERT_EQ(Jit::KernelCacheStats().entries_, 0U);
}

namespace {
    bool ContainsEvexMap3Opcode(const std::uint8_t* code, size_t size, std::uint8_t op) {
        if (!code || size < 5)
            return false;
        for (size_t i = 0; i + 4 < size; ++i)
            if (code[i] == 0x62U && (code[i + 1] & 0x03U) == 0x03U && code[i + 4] == op)
                return true;
        return false;
    }

    bool ContainsVexKortestb(const std::uint8_t* code, size_t size) {
        if (!code || size < 3)
            return false;
        for (size_t i = 0; i + 2 < size; ++i)
            if (code[i] == 0xC5U && code[i + 2] == 0x98U)
                return true;
        return false;
    }
} // namespace

TEST(JitRecordTest, TestAvx512MicroarchVfpclassKortestAndCompactStubs) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto gAll = BuildAllOpsAvx512Graph();
    const auto kAll = Jit::Compile(gAll, Jit::Isa_::AVX512, false);
    ASSERT_TRUE(ContainsEvexMap3Opcode(kAll.codeBegin_, kAll.codeBytes_, 0x66U));
    ASSERT_TRUE(ContainsVexKortestb(kAll.codeBegin_, kAll.codeBytes_));

    // Dual-pack loop with spots + degrees exercises EmitLoopDualStepGuards & EmitAvx512DegreeGuard.
    constexpr size_t STEPS = 16;
    Jit::Graph_ gLoop{4, STEPS};
    const auto spot0 = gLoop.Input(0), vol = gLoop.Input(1), rate = gLoop.Input(2), barrier = gLoop.Input(3);
    const auto drift = rate - vol * vol * 0.5;
    const size_t bodyId = Jit::AddLoopBody(&gLoop, BuildGbmBarrierStepBody());
    const auto out = Jit::AddLoop(&gLoop, {bodyId, STEPS, 0, {drift.slot_, vol.slot_, barrier.slot_},
                                           {Jit::Log(spot0).slot_, gLoop.Literal(0.0).slot_, gLoop.Literal(1.0).slot_}, MakeStepSchedule(STEPS), {}});
    gLoop.root_ = (out[2] * out[1]).slot_;
    const auto kLoopFull = Jit::Compile(gLoop, Jit::Isa_::AVX512, false);
    const auto kLoopFwd = Jit::Compile(gLoop, Jit::Isa_::AVX512, false);
    ASSERT_TRUE(ContainsEvexMap3Opcode(kLoopFull.codeBegin_, kLoopFull.codeBytes_, 0x66U));
    ASSERT_TRUE(ContainsVexKortestb(kLoopFull.codeBegin_, kLoopFull.codeBytes_));
    ASSERT_TRUE(kLoopFwd.cacheHit_);

    // Dual-pack straight-line graph exercises EmitExp2 / EmitLog2 / EmitDualGuardsAndPayoff on AVX-512.
    Jit::Graph_ gDual{3, 3};
    const auto x0 = gDual.Input(0), x1 = gDual.Input(1), x2 = gDual.Input(2);
    const auto z0 = gDual.Input(3), z1 = gDual.Input(4), z2 = gDual.Input(5);
    const auto e0 = Jit::Exp(x0 * z0 * 0.2);
    const auto e1 = Jit::Exp(x1 * z1 * 0.2);
    const auto l0 = Jit::Log(e0 + e1 + 1.0);
    const auto p0 = (l0 + Jit::Exp(x2 * z2 * 0.1)) / (x2 + 2.0);
    gDual.root_ = p0.slot_;
    gDual.guards_.spots_.push_back(e0.slot_);
    gDual.guards_.denominators_.push_back((x2 + 2.0).slot_);
    const auto kDual = Jit::Compile(gDual, Jit::Isa_::AVX512, false);
    ASSERT_TRUE(ContainsEvexMap3Opcode(kDual.codeBegin_, kDual.codeBytes_, 0x66U));
    ASSERT_TRUE(ContainsVexKortestb(kDual.codeBegin_, kDual.codeBytes_));
    ASSERT_GT(kDual.codeBytes_, 0U);
}

namespace {
    Jit::Graph_ BuildAlgebraicAndPowGraph() {
        Jit::Graph_ g{3, 1};
        const auto x = g.Input(0), y = g.Input(1), w = g.Input(2), z = g.Input(3);
        const auto a = x + z * 0.2;
        const auto b = y + 1.5;
        const auto negComb = (a + (-b)) + ((-a) + b * 1.1) + (a - (-b)) + ((-a) * (-b)) + ((-a) * 2.5) + ((-a) / (-b));
        const auto constChain = (a * 1.25) * 0.8 + Jit::Max(a, a) + Jit::Min(b, b);
        const auto p = a + 1.2;
        const auto pows = Jit::Pow(p, g.Literal(1.5)) + Jit::Pow(p, g.Literal(5.0)) * 0.01 + Jit::Pow(p, g.Literal(6.0)) * 0.002 +
                          Jit::Pow(p, g.Literal(8.0)) * 0.0005 + Jit::Pow(p, g.Literal(-3.0)) + Jit::Pow(p, g.Literal(-4.0));
        const auto sq = Jit::Sqrt(b + w * w);
        g.root_ = (negComb + constChain + pows + sq * (w + 1.0) + sq * a).slot_;
        return g;
    }

    AAD::Number_ EvalAlgebraicAndPowAad(const std::vector<AAD::Number_>& in, double z) {
        const AAD::Number_ a = in[0] + z * 0.2;
        const AAD::Number_ b = in[1] + 1.5;
        const AAD::Number_ negComb = (a + (-b)) + ((-a) + b * 1.1) + (a - (-b)) + ((-a) * (-b)) + ((-a) * 2.5) + ((-a) / (-b));
        const AAD::Number_ constChain = (a * 1.25) * 0.8 + Dal::max(a, a) + Dal::min(b, b);
        const AAD::Number_ p = a + 1.2;
        const AAD::Number_ pows = Dal::pow(p, 1.5) + Dal::pow(p, 5.0) * 0.01 + Dal::pow(p, 6.0) * 0.002 + Dal::pow(p, 8.0) * 0.0005 +
                                  Dal::pow(p, -3.0) + Dal::pow(p, -4.0);
        const AAD::Number_ sq = Dal::sqrt(b + in[2] * in[2]);
        return negComb + constChain + pows + sq * (in[2] + 1.0) + sq * a;
    }

    Jit::Graph_ BuildHoistedMarketDualGraph() {
        Jit::Graph_ g{4, 3};
        const auto x0 = g.Input(0), x1 = g.Input(1), x2 = g.Input(2), x3 = g.Input(3);
        const auto z0 = g.Input(4), z1 = g.Input(5), z2 = g.Input(6);
        const auto m0 = Jit::Exp(x0 * 0.1);
        const auto m1 = Jit::Log(x1 + 1.5);
        const auto m2 = m0 * m1 + Jit::Sqrt(x2 + 1.0);
        const auto m3 = m2 / (x3 + 2.0);
        const auto m4 = Jit::Exp(m3 * 0.25) - m0;
        const auto m5 = m1 * m4 + m2;
        const auto p0 = Jit::Exp(m0 * z0 * 0.2 + m1 * 0.1);
        const auto p1 = Jit::Exp(m2 * z1 * 0.15 - m3 * 0.1);
        const auto p2 = Jit::Exp(m4 * z2 * 0.1 + m5 * 0.05);
        g.root_ = (p0 * m2 + p1 * m4 + p2 * m5 + m3 * (p0 - p1)).slot_;
        return g;
    }

    AAD::Number_ EvalHoistedMarketDualAad(const std::vector<AAD::Number_>& in, const std::array<double, 3>& z) {
        const AAD::Number_ m0 = Dal::exp(in[0] * 0.1);
        const AAD::Number_ m1 = Dal::log(in[1] + 1.5);
        const AAD::Number_ m2 = m0 * m1 + Dal::sqrt(in[2] + 1.0);
        const AAD::Number_ m3 = m2 / (in[3] + 2.0);
        const AAD::Number_ m4 = Dal::exp(m3 * 0.25) - m0;
        const AAD::Number_ m5 = m1 * m4 + m2;
        const AAD::Number_ p0 = Dal::exp(m0 * z[0] * 0.2 + m1 * 0.1);
        const AAD::Number_ p1 = Dal::exp(m2 * z[1] * 0.15 - m3 * 0.1);
        const AAD::Number_ p2 = Dal::exp(m4 * z[2] * 0.1 + m5 * 0.05);
        return p0 * m2 + p1 * m4 + p2 * m5 + m3 * (p0 - p1);
    }

    Jit::Graph_ BuildLargeHoistedMultiGraph(size_t steps) {
        Jit::Graph_ g{4, steps};
        const auto x0 = g.Input(0), x1 = g.Input(1), x2 = g.Input(2), x3 = g.Input(3);
        const auto m0 = Jit::Exp(x0 * 0.05);
        const auto m1 = Jit::Sqrt(x1 + 1.2);
        const auto m2 = m0 * m1 + Jit::Log(x2 + 2.0);
        const auto m3 = m2 / (x3 + 1.5);
        const auto m4 = m3 * m0 - m1 * 0.2;
        auto acc0 = m2 + g.Input(4) * 0.05;
        auto acc1 = m4 - g.Input(4) * 0.03;
        for (size_t t = 0; t < steps; ++t) {
            const auto z = g.Input(4 + t);
            const auto step = Jit::Exp((m0 * 0.01) + (m1 * 0.02) * z);
            acc0 = acc0 * 0.96 + step * m3 + m4 * 0.02;
            acc1 = acc1 * 0.95 + (step - m2 * 0.1) * m1;
        }
        g.AddOutput(acc0.slot_);
        g.AddOutput(acc1.slot_);
        return g;
    }

    AAD::Number_ EvalLargeHoistedMultiAad(const std::vector<AAD::Number_>& in, const std::vector<double>& zs, size_t row) {
        const AAD::Number_ m0 = Dal::exp(in[0] * 0.05);
        const AAD::Number_ m1 = Dal::sqrt(in[1] + 1.2);
        const AAD::Number_ m2 = m0 * m1 + Dal::log(in[2] + 2.0);
        const AAD::Number_ m3 = m2 / (in[3] + 1.5);
        const AAD::Number_ m4 = m3 * m0 - m1 * 0.2;
        AAD::Number_ acc0 = m2 + zs[0] * 0.05;
        AAD::Number_ acc1 = m4 - zs[0] * 0.03;
        for (const double z : zs) {
            const AAD::Number_ step = Dal::exp((m0 * 0.01) + (m1 * 0.02) * z);
            acc0 = acc0 * 0.96 + step * m3 + m4 * 0.02;
            acc1 = acc1 * 0.95 + (step - m2 * 0.1) * m1;
        }
        return row == 0 ? acc0 : acc1;
    }

    void CheckHoistedDualBatchCount(const Jit::Kernel_& k, const std::vector<double>& x, size_t packs) {
        std::vector<Jit::Pack_> sp(k.workspacePacks_);
        for (size_t i = 0; i < x.size(); ++i)
            sp[i].fill(x[i]);
        std::vector<Jit::Pack_> normals(packs * 3);
        double refVal = 0.0;
        std::array<double, 4> refGrad{0.0, 0.0, 0.0, 0.0};
        for (size_t p = 0; p < packs; ++p) {
            for (size_t l = 0; l < 4; ++l) {
                const double base = 0.15 * static_cast<double>(p * 4 + l + 1);
                const std::array<double, 3> z{std::sin(base), std::cos(base * 1.3), std::sin(base * 0.7)};
                for (size_t d = 0; d < 3; ++d)
                    normals[p * 3 + d][l] = z[d];
                const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) { return EvalHoistedMarketDualAad(in, z); });
                refVal += ref.value_;
                for (size_t i = 0; i < 4; ++i)
                    refGrad[i] += ref.grad_[i];
            }
        }
        k.Prepare(sp.data());
        k.ClearAdjoints(sp.data());
        sp[k.outputSeeds_[0]].fill(1.0);
        Jit::Pack_ acc{};
        acc.fill(0.0);
        ASSERT_EQ(k.runBatch_(sp.data(), normals.data(), packs, &acc), 0U);
        const double gotVal = acc[0] + acc[1] + acc[2] + acc[3];
        ASSERT_NEAR(gotVal, refVal, std::max(1e-11, 1e-11 * std::abs(refVal))) << "packs=" << packs;
        for (size_t i = 0; i < 4; ++i) {
            const auto& gPack = sp[k.primalPacks_ + i];
            const double gotGrad = gPack[0] + gPack[1] + gPack[2] + gPack[3];
            ASSERT_NEAR(gotGrad, refGrad[i], std::max(1e-11, 1e-11 * std::abs(refGrad[i]))) << "packs=" << packs << " i=" << i;
        }
    }
} // namespace

TEST(JitRecordTest, TestAlgebraicSimplificationsAndPowChainsMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto g = BuildAlgebraicAndPowGraph();
    const auto k = Jit::Compile(g);
    ASSERT_GT(Jit::Compile(g, Jit::Isa_::AVX512, false).codeBytes_, 0U);

    const std::vector<double> x{0.9, 1.3, 0.7};
    const Jit::Pack_ zs{{-0.4, 0.1, 0.6, 1.2}};
    std::vector<Jit::Pack_> sp(k.workspacePacks_);
    for (size_t i = 0; i < x.size(); ++i)
        sp[i].fill(x[i]);
    sp[3] = zs;
    k.Prepare(sp.data());
    k.ClearAdjoints(sp.data());
    sp[k.outputSeeds_[0]].fill(1.0);
    k.Run(sp.data());
    for (size_t l = 0; l < 4; ++l) {
        const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) { return EvalAlgebraicAndPowAad(in, zs[l]); });
        ASSERT_NEAR(sp[k.payoff_][l], ref.value_, std::max(1e-11, 1e-11 * std::abs(ref.value_))) << l;
        for (size_t i = 0; i < x.size(); ++i)
            ASSERT_NEAR(sp[k.primalPacks_ + i][l], ref.grad_[i], std::max(1e-11, 1e-11 * std::abs(ref.grad_[i]))) << l << "/" << i;
    }
}

TEST(JitRecordTest, TestHoistedMarketReverseDualBatchAndStandaloneParity) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto g = BuildHoistedMarketDualGraph();
    const auto k = Jit::Compile(g);
    ASSERT_GT(Jit::Compile(g, Jit::Isa_::AVX512, false).codeBytes_, 0U);

    const std::vector<double> x{1.1, 0.8, 1.7, 0.6};
    for (const size_t packs : {0U, 1U, 2U, 3U, 5U})
        ASSERT_NO_FATAL_FAILURE(CheckHoistedDualBatchCount(k, x, packs));

    // Repeated standalone Forward + Reverse calls re-zero hoisted frontier market slots.
    std::vector<Jit::Pack_> sp(k.workspacePacks_);
    for (size_t i = 0; i < x.size(); ++i)
        sp[i].fill(x[i]);
    const std::array<double, 3> z{0.3, -0.5, 0.7};
    for (size_t d = 0; d < 3; ++d)
        sp[4 + d].fill(z[d]);
    const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) { return EvalHoistedMarketDualAad(in, z); });
    k.Prepare(sp.data());
    k.Forward(sp.data());
    ASSERT_NEAR(sp[k.payoff_][0], ref.value_, 1e-12);
    for (int rep = 0; rep < 2; ++rep) {
        k.ClearAdjoints(sp.data());
        sp[k.outputSeeds_[0]].fill(1.0);
        k.Reverse(sp.data());
        for (size_t i = 0; i < 4; ++i)
            ASSERT_NEAR(sp[k.primalPacks_ + i][0], ref.grad_[i], std::max(1e-11, 1e-11 * std::abs(ref.grad_[i]))) << rep << "/" << i;
    }
}

TEST(JitRecordTest, TestLargeHoistedMultiOutputSharedSubroutineParity) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 28;
    const auto g = BuildLargeHoistedMultiGraph(STEPS);
    const auto k = Jit::Compile(g);
    ASSERT_GT(Jit::Compile(g, Jit::Isa_::AVX512, false).codeBytes_, 0U);

    const std::vector<double> x{0.9, 1.4, 0.7, 1.2};
    std::vector<double> zs(STEPS);
    std::vector<Jit::Pack_> sp(k.workspacePacks_);
    for (size_t i = 0; i < x.size(); ++i)
        sp[i].fill(x[i]);
    for (size_t t = 0; t < STEPS; ++t) {
        zs[t] = 0.25 * std::cos(0.41 * static_cast<double>(t + 1));
        sp[4 + t].fill(zs[t]);
    }
    k.Prepare(sp.data());
    k.Forward(sp.data());
    for (size_t row = 0; row < 2; ++row) {
        const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) { return EvalLargeHoistedMultiAad(in, zs, row); });
        ASSERT_NEAR(sp[k.outputs_[row]][0], ref.value_, std::max(1e-10, 1e-10 * std::abs(ref.value_))) << row;
        k.ClearAdjoints(sp.data());
        k.ClearSeeds(sp.data());
        sp[k.outputSeeds_[row]].fill(1.0);
        k.Reverse(sp.data());
        for (size_t i = 0; i < x.size(); ++i)
            ASSERT_NEAR(sp[k.primalPacks_ + i][0], ref.grad_[i], std::max(1e-10, 1e-10 * std::abs(ref.grad_[i]))) << row << "/" << i;
    }
}

TEST(JitRecordTest, TestRuntimeLoopStepParamsShareCompiledKernelAndMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 120;
    const auto makeGraph = [&](const std::vector<double>& schedule) {
        Jit::Graph_ g{4, STEPS};
        g.runtimeStepParams_ = true;
        const auto spot0 = g.Input(0), vol = g.Input(1), rate = g.Input(2), barrier = g.Input(3);
        const auto drift = rate - vol * vol * 0.5;
        const size_t bodyId = Jit::AddLoopBody(&g, BuildGbmBarrierStepBody());
        const auto out = Jit::AddLoop(&g, {bodyId, STEPS, 0, {drift.slot_, vol.slot_, barrier.slot_},
                                           {Jit::Log(spot0).slot_, g.Literal(0.0).slot_, g.Literal(1.0).slot_}, schedule, {}});
        g.root_ = (out[2] * (out[1] / static_cast<double>(STEPS))).slot_;
        return g;
    };

    const auto schedA = MakeStepSchedule(STEPS);
    std::vector<double> schedB(STEPS * 2);
    for (size_t s = 0; s < STEPS; ++s) {
        const double dt = (0.6 + 0.008 * static_cast<double>(s % 11)) / static_cast<double>(STEPS);
        schedB[2 * s] = dt;
        schedB[2 * s + 1] = std::sqrt(dt);
    }

    Jit::ClearKernelCache(true);
    const auto gA = makeGraph(schedA);
    const auto gB = makeGraph(schedB);
    const auto kA = Jit::Compile(gA);
    const auto kB = Jit::Compile(gB);
    ASSERT_FALSE(kA.cacheHit_);
    ASSERT_TRUE(kB.cacheHit_);
    ASSERT_EQ(kA.loopStepParamCount_, STEPS * 2);
    ASSERT_GT(Jit::Compile(gA, Jit::Isa_::AVX512, false).codeBytes_, 0U);

    const std::vector<double> x{100.0, 0.22, 0.04, 150.0};
    for (const auto* sched : std::array<const std::vector<double>*, 2>{&schedA, &schedB}) {
        for (const size_t packs : {size_t{1}, size_t{2}, size_t{3}}) {
            std::vector<Jit::Pack_> sp(kA.workspacePacks_);
            for (size_t i = 0; i < x.size(); ++i)
                sp[i].fill(x[i]);
            kA.BindLoopStepParams(sp.data(), *sched);
            kA.Prepare(sp.data());
            kA.ClearAdjoints(sp.data());
            sp[kA.outputSeeds_[0]].fill(1.0);
            std::vector<Jit::Pack_> normals(packs * STEPS);
            double refVal = 0.0;
            std::array<double, 4> refGrad{0.0, 0.0, 0.0, 0.0};
            for (size_t p = 0; p < packs; ++p) {
                for (size_t l = 0; l < 4; ++l) {
                    std::vector<double> zs(STEPS);
                    for (size_t s = 0; s < STEPS; ++s) {
                        const double z = 0.25 * std::sin(0.31 * static_cast<double>(s + 1) + 0.9 * static_cast<double>(p * 4 + l));
                        normals[p * STEPS + s][l] = z;
                        zs[s] = z;
                    }
                    const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) {
                        const AAD::Number_ drift = in[2] - 0.5 * in[1] * in[1];
                        AAD::Number_ logS = Dal::log(in[0]), sumS = 0.0, alive = 1.0;
                        for (size_t s = 0; s < STEPS; ++s) {
                            logS = logS + drift * (*sched)[2 * s] + in[1] * (*sched)[2 * s + 1] * zs[s];
                            const AAD::Number_ spot = Dal::exp(logS);
                            sumS = sumS + spot;
                            const AAD::Number_ t = Dal::min(Dal::max((spot - in[3] + 1.0) * 0.5, AAD::Number_(0.0)), AAD::Number_(1.0));
                            alive = alive * (1.0 - t);
                        }
                        return alive * (sumS / static_cast<double>(STEPS));
                    });
                    refVal += ref.value_;
                    for (size_t i = 0; i < 4; ++i)
                        refGrad[i] += ref.grad_[i];
                }
            }
            Jit::Pack_ acc{};
            acc.fill(0.0);
            ASSERT_EQ(kA.RunBatch(sp.data(), normals.data(), packs, &acc), 0U);
            const double gotVal = acc[0] + acc[1] + acc[2] + acc[3];
            ASSERT_NEAR(gotVal, refVal, std::max(1e-9, 1e-10 * std::abs(refVal))) << "packs=" << packs;
            for (size_t i = 0; i < 4; ++i) {
                const auto& gPack = sp[kA.primalPacks_ + i];
                const double gotGrad = gPack[0] + gPack[1] + gPack[2] + gPack[3];
                ASSERT_NEAR(gotGrad, refGrad[i], std::max(1e-8, 1e-9 * std::abs(refGrad[i]))) << "packs=" << packs << " i=" << i;
            }
        }
    }
}

TEST(JitRecordTest, TestEntryProfilesReduceCodeSizeAndEmitRequestedEntries) {
    if (!Jit::Available())
        GTEST_SKIP();
    const auto g = BuildHoistedMarketDualGraph();
    const auto kAll = Jit::Compile(g, Jit::Isa_::AVX2, true, Jit::EntryProfile_::ALL);
    const auto kAad = Jit::Compile(g, Jit::Isa_::AVX2, true, Jit::EntryProfile_::AAD_BATCH);
    const auto kFwdAll = Jit::Compile(g, Jit::Isa_::AVX2, true, Jit::EntryProfile_::FORWARD_ALL);
    const auto kFwdBatch = Jit::Compile(g, Jit::Isa_::AVX2, true, Jit::EntryProfile_::FORWARD_BATCH);
    const auto kFwdSum = Jit::Compile(g, Jit::Isa_::AVX2, true, Jit::EntryProfile_::FORWARD_BATCH_SUM);

    ASSERT_LT(kAad.codeBytes_, kAll.codeBytes_);
    ASSERT_NE(kAad.runBatch_, nullptr);
    ASSERT_EQ(kAad.forwardBatch_, nullptr);
    ASSERT_EQ(kAad.forwardBatchSum_, nullptr);

    ASSERT_LT(kFwdBatch.codeBytes_, kFwdAll.codeBytes_);
    ASSERT_NE(kFwdBatch.forwardBatch_, nullptr);
    ASSERT_EQ(kFwdBatch.forwardBatchSum_, nullptr);
    ASSERT_EQ(kFwdBatch.runBatch_, nullptr);

    ASSERT_LT(kFwdSum.codeBytes_, kFwdAll.codeBytes_);
    ASSERT_NE(kFwdSum.forwardBatchSum_, nullptr);
    ASSERT_EQ(kFwdSum.forwardBatch_, nullptr);
    ASSERT_EQ(kFwdSum.runBatch_, nullptr);

    // Verify AVX-512 emission across specialized profiles too.
    const auto kAll512 = Jit::Compile(g, Jit::Isa_::AVX512, false, Jit::EntryProfile_::ALL);
    const auto kAad512 = Jit::Compile(g, Jit::Isa_::AVX512, false, Jit::EntryProfile_::AAD_BATCH);
    const auto kSum512 = Jit::Compile(g, Jit::Isa_::AVX512, false, Jit::EntryProfile_::FORWARD_BATCH_SUM);
    ASSERT_LT(kAad512.codeBytes_, kAll512.codeBytes_);
    ASSERT_GT(kSum512.codeBytes_, 0U);

    // Verify numerical parity for AAD_BATCH, FORWARD_BATCH, and FORWARD_BATCH_SUM.
    const std::vector<double> x{1.1, 0.8, 1.7, 0.6};
    ASSERT_NO_FATAL_FAILURE(CheckHoistedDualBatchCount(kAad, x, 3));

    std::vector<Jit::Pack_> spB(kFwdBatch.workspacePacks_), spS(kFwdSum.workspacePacks_);
    for (size_t i = 0; i < x.size(); ++i) {
        spB[i].fill(x[i]);
        spS[i].fill(x[i]);
    }
    kFwdBatch.Prepare(spB.data());
    kFwdSum.Prepare(spS.data());
    std::vector<Jit::Pack_> normals(3 * 3);
    for (size_t p = 0; p < 3; ++p)
        for (size_t l = 0; l < 4; ++l)
            for (size_t d = 0; d < 3; ++d)
                normals[p * 3 + d][l] = 0.15 * std::sin(0.5 * static_cast<double>(p * 12 + l * 3 + d + 1));
    std::vector<Jit::Pack_> outBuf(3);
    kFwdBatch.ForwardBatch(spB.data(), normals.data(), 3, outBuf.data());
    Jit::Pack_ sumAcc{};
    sumAcc.fill(0.0);
    ASSERT_EQ(kFwdSum.ForwardBatchSum(spS.data(), normals.data(), 3, &sumAcc), 0U);
    for (size_t l = 0; l < 4; ++l)
        ASSERT_NEAR(sumAcc[l], outBuf[0][l] + outBuf[1][l] + outBuf[2][l], 1e-12) << l;
}

TEST(JitRecordTest, TestLoopBlockMarketReverseHoistAndComparisonLicmParity) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t STEPS = 64;
    // Build a loop body with BOTH a hard comparison (CmpGt) AND invariant arithmetic (inv0 * inv1 + inv2)
    // plus a rich outer market prefix to exercise hoisted market reverse and comparison-safe LICM.
    Jit::Graph_ bg{6, 3}; // inv: drift, vol, barrier, scale; carries: logS, alive; params: dt, sqrtDt; norm: z
    const auto bDrift = bg.Input(0), bVol = bg.Input(1), bBar = bg.Input(2), bScale = bg.Input(3);
    const auto bLogS = bg.Input(4), bAlive = bg.Input(5);
    const auto bDt = bg.Input(6), bSqrtDt = bg.Input(7), bZ = bg.Input(8);
    const auto invAdj = (bScale * bScale + bg.Literal(0.5)) / (bScale + bg.Literal(1.2)); // hoistable invariant!
    const auto nextLogS = bLogS + bDrift * bDt + (bVol * bSqrtDt) * bZ;
    const auto spot = Jit::Exp(nextLogS);
    const auto hit = Jit::CmpGt(spot, bBar);
    const auto nextAlive = Jit::Select(hit, bg.Literal(0.0), bAlive * (bg.Literal(1.0) + invAdj * bg.Literal(0.001)));
    bg.AddOutput(nextLogS.slot_);
    bg.AddOutput(nextAlive.slot_);
    Jit::LoopBody_ lb{4, 2, 2, 1, std::move(bg)};

    Jit::Graph_ g{4, STEPS};
    const auto spot0 = g.Input(0), vol = g.Input(1), rate = g.Input(2), bar = g.Input(3);
    const auto drift = rate - vol * vol * 0.5;
    const auto logS0 = Jit::Log(spot0);
    const auto scaledBar = bar * Jit::Exp(rate * 0.1);
    const auto scale = Jit::Sqrt(vol * vol + 0.25) + rate * 0.3;
    const size_t bodyId = Jit::AddLoopBody(&g, std::move(lb));
    const auto sched = MakeStepSchedule(STEPS);
    const auto out = Jit::AddLoop(&g, {bodyId, STEPS, 0, {drift.slot_, vol.slot_, scaledBar.slot_, scale.slot_},
                                       {logS0.slot_, g.Literal(1.0).slot_}, sched, {}});
    g.root_ = (out[1] * Jit::Exp(out[0]) * Jit::Exp(-rate * 1.0)).slot_;

    const auto k = Jit::Compile(g);
    ASSERT_GT(Jit::Compile(g, Jit::Isa_::AVX512, false).codeBytes_, 0U);

    const std::vector<double> x{100.0, 0.22, 0.04, 155.0};
    const auto evalAad = [&](const std::vector<double>& pt, const std::vector<double>& zs) {
        return EvalWithAad(pt, [&](const std::vector<AAD::Number_>& in) {
            const AAD::Number_ dr = in[2] - 0.5 * in[1] * in[1];
            const AAD::Number_ sBar = in[3] * Dal::exp(in[2] * 0.1);
            const AAD::Number_ sc = Dal::sqrt(in[1] * in[1] + 0.25) + in[2] * 0.3;
            const AAD::Number_ invA = (sc * sc + 0.5) / (sc + 1.2);
            AAD::Number_ ls = Dal::log(in[0]), al = 1.0;
            for (size_t s = 0; s < STEPS; ++s) {
                ls = ls + dr * sched[2 * s] + in[1] * sched[2 * s + 1] * zs[s];
                const AAD::Number_ sp = Dal::exp(ls);
                al = (Value(sp) > Value(sBar)) ? AAD::Number_(0.0) : (al * (1.0 + invA * 0.001));
            }
            return al * Dal::exp(ls) * Dal::exp(-in[2]);
        });
    };

    for (const size_t packs : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, size_t{5}}) {
        std::vector<Jit::Pack_> sp(k.workspacePacks_);
        for (size_t i = 0; i < 4; ++i)
            sp[i].fill(x[i]);
        std::vector<Jit::Pack_> normals(packs * STEPS);
        double refVal = 0.0;
        std::array<double, 4> refGrad{0.0, 0.0, 0.0, 0.0};
        for (size_t p = 0; p < packs; ++p) {
            for (size_t l = 0; l < 4; ++l) {
                std::vector<double> zs(STEPS);
                for (size_t s = 0; s < STEPS; ++s) {
                    const double z = 0.2 * std::sin(0.29 * static_cast<double>(s + 1) + 0.8 * static_cast<double>(p * 4 + l));
                    normals[p * STEPS + s][l] = z;
                    zs[s] = z;
                }
                const auto ref = evalAad(x, zs);
                refVal += ref.value_;
                for (size_t i = 0; i < 4; ++i)
                    refGrad[i] += ref.grad_[i];
            }
        }
        k.Prepare(sp.data());
        k.ClearAdjoints(sp.data());
        sp[k.outputSeeds_[0]].fill(1.0);
        Jit::Pack_ acc{};
        acc.fill(0.0);
        ASSERT_EQ(k.RunBatch(sp.data(), normals.data(), packs, &acc), 0U);
        const double gotVal = acc[0] + acc[1] + acc[2] + acc[3];
        ASSERT_NEAR(gotVal, refVal, std::max(1e-9, 1e-10 * std::abs(refVal))) << "packs=" << packs;
        for (size_t i = 0; i < 4; ++i) {
            const double gotG = sp[k.primalPacks_ + i][0] + sp[k.primalPacks_ + i][1] + sp[k.primalPacks_ + i][2] + sp[k.primalPacks_ + i][3];
            ASSERT_NEAR(gotG, refGrad[i], std::max(1e-8, 1e-9 * std::abs(refGrad[i]))) << "packs=" << packs << " i=" << i;
        }
    }
}

TEST(JitRecordTest, TestLoopLookup2DScalarTableAndPreResolvedStepBracketsMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    const std::vector<double> ts{0.05, 0.25, 0.65, 1.3};
    const auto checkCase = [&](const std::vector<double>& xs, size_t steps, bool runtimeParams, bool checkpoint) {
        const size_t rows = xs.size(), cols = ts.size(), nVals = rows * cols;
        std::vector<double> vals(nVals);
        for (size_t r = 0; r < rows; ++r)
            for (size_t c = 0; c < cols; ++c)
                vals[r * cols + c] = 0.16 + 0.015 * static_cast<double>(r) + 0.02 * static_cast<double>(c) + 0.002 * static_cast<double>(r * c);

        const auto buildSchedule = [&](double phase) {
            std::vector<double> sched(steps);
            for (size_t s = 0; s < steps; ++s) {
                const double u = static_cast<double>(s) / static_cast<double>(steps);
                // Spans left-clamped (<0.05), exact knot (0.25), interior, and right-clamped (>1.3).
                sched[s] = -0.05 + 1.55 * u + phase * 0.03;
            }
            return sched;
        };
        const auto schedA = buildSchedule(0.0);
        const auto schedB = buildSchedule(1.0);

        const auto buildGraph = [&](const std::vector<double>& sched) {
            Jit::Graph_ g{1 + nVals, steps};
            g.runtimeStepParams_ = runtimeParams;
            g.checkpoint_ = checkpoint;
            const Jit::Table2D_ tbl{1U, rows, cols, xs, ts};
            Jit::Graph_ bg{1, 2}; // carry: x; stepParam: t; stepNormal: z
            const size_t bTid = Jit::AddTable2D(&bg, tbl);
            const auto bX = bg.Input(0), bT = bg.Input(1), bZ = bg.Input(2);
            const auto vol = Jit::Lookup2D(bX, bT, bTid);
            const auto nextX = bX + vol * (bg.Literal(0.02) + bg.Literal(0.06) * bZ);
            bg.AddOutput(nextX.slot_);
            const size_t bodyId = Jit::AddLoopBody(&g, {0, 1, 1, 1, std::move(bg)});
            const auto out = Jit::AddLoop(&g, {bodyId, steps, 0, {}, {g.Input(0).slot_}, sched, {}});
            g.root_ = out[0].slot_;
            return g;
        };

        const auto gA = buildGraph(schedA);
        const auto kA = Jit::Compile(gA);
        if (runtimeParams) {
            const auto gB = buildGraph(schedB);
            const auto kB = Jit::Compile(gB);
            ASSERT_TRUE(kB.cacheHit_);
        }
        const auto k512 = Jit::Compile(gA, Jit::Isa_::AVX512, false);
        ASSERT_GT(k512.codeBytes_, 0U);
        if (rows > 2) {
            ASSERT_TRUE(ContainsEvexOpcode(k512.codeBegin_, k512.codeBytes_, 0x92));
            ASSERT_TRUE(ContainsEvexOpcode(k512.codeBegin_, k512.codeBytes_, 0xA2));
        }

        const std::vector<const std::vector<double>*> schedules =
            runtimeParams ? std::vector<const std::vector<double>*>{&schedA, &schedB} : std::vector<const std::vector<double>*>{&schedA};
        for (const auto* sched : schedules) {
            std::vector<Jit::Pack_> sp(kA.workspacePacks_);
            const std::array<double, 4> x0s{xs.front() - 0.1, xs.front() + 0.15, xs.back() - 0.15, xs.back() + 0.1};
            for (size_t l = 0; l < 4; ++l)
                sp[0][l] = x0s[l];
            for (size_t i = 0; i < nVals; ++i)
                sp[1 + i].fill(vals[i]);
            if (runtimeParams)
                kA.BindLoopStepParams(sp.data(), *sched);
            kA.Prepare(sp.data());
            kA.ClearAdjoints(sp.data());
            sp[kA.outputSeeds_[0]].fill(1.0);
            std::vector<Jit::Pack_> normals(steps);
            std::array<std::vector<double>, 4> laneZ;
            for (size_t l = 0; l < 4; ++l) {
                laneZ[l].resize(steps);
                for (size_t s = 0; s < steps; ++s) {
                    const double z = 0.3 * std::cos(0.41 * static_cast<double>(s + 1) + 0.7 * static_cast<double>(l));
                    normals[s][l] = z;
                    laneZ[l][s] = z;
                }
            }
            Jit::Pack_ acc{};
            acc.fill(0.0);
            ASSERT_EQ(kA.RunBatch(sp.data(), normals.data(), 1, &acc), 0U);

            for (size_t l = 0; l < 4; ++l) {
                std::vector<double> pt;
                pt.reserve(1 + nVals);
                pt.push_back(x0s[l]);
                pt.insert(pt.end(), vals.begin(), vals.end());
                const auto ref = EvalWithAad(pt, [&](const std::vector<AAD::Number_>& in) {
                    AAD::Number_ x = in[0];
                    for (size_t s = 0; s < steps; ++s) {
                        const double tv = (*sched)[s];
                        AAD::Number_ vol(0.0);
                        if (rows == 1 || Value(x) <= xs.front()) {
                            vol = EvalLookup2DRowNumber(in, ts, 0, tv);
                        } else if (Value(x) >= xs.back()) {
                            vol = EvalLookup2DRowNumber(in, ts, rows - 1, tv);
                        } else {
                            size_t r = 0;
                            while (r + 2 < rows && xs[r + 1] <= Value(x))
                                ++r;
                            const AAD::Number_ wx = (x - xs[r]) / (xs[r + 1] - xs[r]);
                            vol = EvalLookup2DRowNumber(in, ts, r, tv) * (1.0 - wx) + EvalLookup2DRowNumber(in, ts, r + 1, tv) * wx;
                        }
                        x = x + vol * (0.02 + 0.06 * laneZ[l][s]);
                    }
                    return x;
                });
                ASSERT_NEAR(acc[l], ref.value_, 1e-11) << "rows=" << rows << " l=" << l;
                for (size_t i = 0; i < pt.size(); ++i)
                    ASSERT_NEAR(sp[kA.primalPacks_ + i][l], ref.grad_[i], std::max(1e-10, 1e-10 * std::abs(ref.grad_[i])))
                        << "rows=" << rows << " l=" << l << " i=" << i;
            }
        }
    };

    ASSERT_NO_FATAL_FAILURE(checkCase({0.0}, 16, false, false));
    ASSERT_NO_FATAL_FAILURE(checkCase({-0.5, 0.5}, 16, true, false));
    ASSERT_NO_FATAL_FAILURE(checkCase(MakeMonotonicGrid(15, -1.0, 1.0, true), 24, true, false));
    ASSERT_NO_FATAL_FAILURE(checkCase(MakeMonotonicGrid(30, -1.0, 1.0, false), 72, true, true));
}

TEST(JitRecordTest, TestRecordScopeRecordLoopMatchesAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t steps = 12;
    Jit::RecordScope_ scope;
    const auto kappa = scope.MarkInput(0.45);
    const auto sigma = scope.MarkInput(0.30);
    const auto x0 = scope.MarkInput(0.15);
    std::vector<Jit::RecordNumber_> normals;
    normals.reserve(steps);
    for (size_t s = 0; s < steps; ++s)
        normals.push_back(scope.MarkInputNoDiff(0.0));

    // Loop body: invariants={kappa, sigma}, carries={x, acc}, stepParams={dt, sqrtDt}, stepNormals={z}
    Jit::Graph_ bg{4, 3};
    const auto bKappa = bg.Input(0), bSigma = bg.Input(1), bX = bg.Input(2), bAcc = bg.Input(3);
    const auto bDt = bg.Input(4), bSqrtDt = bg.Input(5), bZ = bg.Input(6);
    const auto nextX = bX + bDt * bKappa * (bg.Literal(1.0) - bX) + bSigma * bSqrtDt * bZ;
    const auto nextAcc = bAcc + bDt * nextX * nextX;
    bg.AddOutput(nextX.slot_);
    bg.AddOutput(nextAcc.slot_);
    const size_t bodyId = scope.AddLoopBody({2U, 2U, 2U, 1U, std::move(bg), 0U});

    std::vector<double> stepParams;
    stepParams.reserve(2U * steps);
    for (size_t s = 0; s < steps; ++s) {
        const double dt = 0.05 + 0.004 * static_cast<double>(s);
        stepParams.push_back(dt);
        stepParams.push_back(std::sqrt(dt));
    }
    const auto outs = scope.RecordLoop(bodyId, steps, scope.VaryingIndexOf(normals[0]), {kappa, sigma}, {x0, Jit::RecordNumber_(0.0)},
                                       std::move(stepParams), {0.15, 0.0});
    scope.MarkOutput(outs[0] + 0.5 * outs[1]);
    const auto graph = scope.BuildGraph();
    ASSERT_EQ(graph.loopCalls_.size(), 1U);

    const auto kernel = Jit::Compile(graph);
    std::vector<Jit::Pack_> sp(kernel.workspacePacks_);
    const std::array<double, 4> kVals{0.35, 0.45, 0.55, 0.65};
    const std::array<double, 4> sVals{0.20, 0.30, 0.40, 0.25};
    const std::array<double, 4> xVals{0.10, 0.15, 0.25, -0.05};
    for (size_t l = 0; l < 4; ++l) {
        sp[0][l] = kVals[l];
        sp[1][l] = sVals[l];
        sp[2][l] = xVals[l];
    }
    std::array<std::vector<double>, 4> zDraws;
    for (size_t l = 0; l < 4; ++l) {
        zDraws[l].resize(steps);
        for (size_t s = 0; s < steps; ++s) {
            const double z = 0.7 * std::sin(0.37 * static_cast<double>(s + 1) + 0.9 * static_cast<double>(l));
            sp[3 + s][l] = z;
            zDraws[l][s] = z;
        }
    }
    kernel.Prepare(sp.data());
    kernel.Forward(sp.data());
    kernel.ClearAdjoints(sp.data());
    kernel.ClearSeeds(sp.data());
    sp[kernel.outputSeeds_[0]].fill(1.0);
    kernel.Reverse(sp.data());

    for (size_t l = 0; l < 4; ++l) {
        const auto ref = EvalWithAad({kVals[l], sVals[l], xVals[l]}, [&](const std::vector<AAD::Number_>& in) {
            AAD::Number_ x = in[2], acc(0.0);
            for (size_t s = 0; s < steps; ++s) {
                const double dt = 0.05 + 0.004 * static_cast<double>(s);
                x = x + dt * in[0] * (1.0 - x) + in[1] * std::sqrt(dt) * zDraws[l][s];
                acc = acc + dt * x * x;
            }
            return x + 0.5 * acc;
        });
        ASSERT_NEAR(sp[kernel.outputs_[0]][l], ref.value_, 1e-12) << l;
        for (size_t i = 0; i < 3; ++i)
            ASSERT_NEAR(sp[kernel.primalPacks_ + i][l], ref.grad_[i], 1e-12) << l << ":" << i;
    }
}

TEST(JitRecordTest, TestLoopCarrySwapAliasingAndResidentInputsMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t steps = 11; // Odd step count verifies carry swap order across single-pack, dual-pack, and forward-only loops.
    Jit::Graph_ g{3, steps};
    const auto rate = g.Input(0), a0 = g.Input(1), b0 = g.Input(2);

    // Body has EXP to enable dual-pack loop codegen and swaps carries: next_a = b * exp(dt * rate + 0.05 * z), next_b = a (aliased carry!)
    Jit::Graph_ bg{3, 2}; // inv: rate; carries: a, b; stepParam: dt; stepNormal: z
    const auto bRate = bg.Input(0), bA = bg.Input(1), bB = bg.Input(2), bDt = bg.Input(3), bZ = bg.Input(4);
    const auto nextA = bB * Jit::Exp(bDt * bRate + bg.Literal(0.05) * bZ);
    bg.AddOutput(nextA.slot_);
    bg.AddOutput(bA.slot_); // Directly references carry 0 while carry 0 is updated first!
    const size_t bodyId = Jit::AddLoopBody(&g, {1U, 2U, 1U, 1U, std::move(bg), 0U});

    std::vector<double> dts(steps);
    for (size_t s = 0; s < steps; ++s)
        dts[s] = 0.04 + 0.005 * static_cast<double>(s);
    const auto outs = Jit::AddLoop(&g, {bodyId, steps, 0U, {rate.slot_}, {a0.slot_, b0.slot_}, dts, {}});
    g.root_ = (outs[0] + 2.0 * outs[1]).slot_;

    const auto full = Jit::Compile(g);
    const auto fwd = Jit::CompileForward(g);
    const auto k512 = Jit::Compile(g, Jit::Isa_::AVX512, false);
    ASSERT_GT(k512.codeBytes_, 0U);

    // Run 2 packs (8 lanes) through RunBatch and ForwardBatch to exercise dual-pack loop execution too.
    std::vector<Jit::Pack_> spFull(full.workspacePacks_), spFwd(fwd.workspacePacks_);
    const std::array<double, 3> x{0.05, 1.25, 0.85};
    for (size_t i = 0; i < 3; ++i) {
        spFull[i].fill(x[i]);
        spFwd[i].fill(x[i]);
    }
    full.Prepare(spFull.data());
    full.ClearAdjoints(spFull.data());
    spFull[full.outputSeeds_[0]].fill(1.0);
    fwd.Prepare(spFwd.data());

    std::vector<Jit::Pack_> normals(2 * steps);
    for (size_t p = 0; p < 2; ++p)
        for (size_t s = 0; s < steps; ++s)
            for (size_t l = 0; l < 4; ++l)
                normals[p * steps + s][l] = 0.6 * std::cos(0.31 * static_cast<double>(s + 1) + 0.7 * static_cast<double>(p * 4 + l));

    Jit::Pack_ accFull{};
    accFull.fill(0.0);
    ASSERT_EQ(full.RunBatch(spFull.data(), normals.data(), 2, &accFull), 0U);
    std::vector<Jit::Pack_> fwdOut(2);
    fwd.ForwardBatch(spFwd.data(), normals.data(), 2, fwdOut.data());

    std::array<double, 3> refGrad{0.0, 0.0, 0.0};
    double refSum = 0.0;
    for (size_t p = 0; p < 2; ++p) {
        for (size_t l = 0; l < 4; ++l) {
            const auto ref = EvalWithAad({x[0], x[1], x[2]}, [&](const std::vector<AAD::Number_>& in) {
                AAD::Number_ a = in[1], b = in[2];
                for (size_t s = 0; s < steps; ++s) {
                    const AAD::Number_ nextA = b * Dal::exp(dts[s] * in[0] + 0.05 * normals[p * steps + s][l]);
                    const AAD::Number_ nextB = a;
                    a = nextA;
                    b = nextB;
                }
                return a + 2.0 * b;
            });
            ASSERT_NEAR(fwdOut[p][l], ref.value_, 1e-12) << p << ":" << l;
            refSum += ref.value_;
            for (size_t i = 0; i < 3; ++i)
                refGrad[i] += ref.grad_[i];
        }
    }
    const double jitSum = accFull[0] + accFull[1] + accFull[2] + accFull[3];
    ASSERT_NEAR(jitSum, refSum, 1e-11);
    for (size_t i = 0; i < 3; ++i) {
        const auto& gPack = spFull[full.primalPacks_ + i];
        const double jitG = gPack[0] + gPack[1] + gPack[2] + gPack[3];
        ASSERT_NEAR(jitG, refGrad[i], 1e-11) << i;
    }
}

TEST(JitRecordTest, TestLoopResidentCarriesWithAllGuardCategoriesMatchAad) {
    if (!Jit::Available())
        GTEST_SKIP();
    constexpr size_t steps = 8;
    Jit::Graph_ g{3, steps};
    const auto rate = g.Input(0), s0 = g.Input(1), denom = g.Input(2);

    Jit::Graph_ bg{3, 1}; // inv: rate, denom; carry: spot; stepNormal: z
    const auto bRate = bg.Input(0), bDenom = bg.Input(1), bSpot = bg.Input(2), bZ = bg.Input(3);
    const auto nextSpot = bSpot * Jit::Exp(bRate * bg.Literal(0.05) + bg.Literal(0.1) * bZ);
    const auto deg = Jit::Min(bg.Literal(1.0), Jit::Max(bg.Literal(0.0), (nextSpot - bg.Literal(100.0)) / bDenom));
    bg.guards_.spots_.push_back(nextSpot.slot_);
    bg.guards_.denominators_.push_back(bDenom.slot_);
    bg.guards_.degrees_.push_back(deg.slot_);
    bg.AddOutput(nextSpot.slot_);
    const size_t bodyId = Jit::AddLoopBody(&g, {2U, 1U, 0U, 1U, std::move(bg), 0U});

    const auto outs = Jit::AddLoop(&g, {bodyId, steps, 0U, {rate.slot_, denom.slot_}, {s0.slot_}, {}, {}});
    g.root_ = outs[0].slot_;
    const auto kernel = Jit::Compile(g);

    std::vector<Jit::Pack_> sp(kernel.workspacePacks_);
    sp[0].fill(0.04);
    sp[1].fill(100.0);
    sp[2].fill(10.0);
    kernel.Prepare(sp.data());
    kernel.ClearAdjoints(sp.data());
    sp[kernel.outputSeeds_[0]].fill(1.0);
    std::vector<Jit::Pack_> normals(steps);
    for (size_t s = 0; s < steps; ++s)
        normals[s] = {0.1, -0.2, 0.3, -0.1};
    Jit::Pack_ acc{};
    acc.fill(0.0);
    ASSERT_EQ(kernel.RunBatch(sp.data(), normals.data(), 1, &acc), 0U);
    for (size_t l = 0; l < 4; ++l) {
        const auto ref = EvalWithAad({0.04, 100.0, 10.0}, [&](const std::vector<AAD::Number_>& in) {
            AAD::Number_ spot = in[1];
            for (size_t s = 0; s < steps; ++s)
                spot = spot * Dal::exp(in[0] * 0.05 + 0.1 * normals[s][l]);
            return spot;
        });
        ASSERT_NEAR(acc[l], ref.value_, 1e-10) << l;
        ASSERT_NEAR(sp[kernel.primalPacks_ + 1][l], ref.grad_[1], 1e-10) << l;
    }

    // Trigger denominator guard (denom == 0) -> must fail with non-zero status.
    sp[2].fill(0.0);
    kernel.Prepare(sp.data());
    ASSERT_NE(kernel.RunBatch(sp.data(), normals.data(), 1, &acc), 0U);

    // Trigger degree guard (tiny positive degree in (0, EPSILON) -> unresolved fuzzy boundary).
    sp[1].fill(100.0);
    sp[2].fill(1e20);
    for (size_t s = 0; s < steps; ++s)
        normals[s].fill(0.5);
    kernel.Prepare(sp.data());
    ASSERT_NE(kernel.RunBatch(sp.data(), normals.data(), 1, &acc), 0U);
}

namespace {
    Jit::Graph_ BuildReversePinnedLoopGraph(size_t steps, bool checkpoint) {
        Jit::Graph_ g{6, steps};
        g.checkpoint_ = checkpoint;
        const auto r = g.Input(0), vol = g.Input(1), decay = g.Input(2);
        const auto a0 = g.Input(3), b0 = g.Input(4), c0 = g.Input(5);

        Jit::Graph_ bg{6, 1}; // inv: r, vol, decay; carries: a, b, c; stepNormal: z
        const auto bR = bg.Input(0), bVol = bg.Input(1), bDecay = bg.Input(2);
        const auto bA = bg.Input(3), bB = bg.Input(4), bC = bg.Input(5), bZ = bg.Input(6);
        const auto shock = Jit::Exp(bR * bg.Literal(0.01) + bVol * bZ * bg.Literal(0.05));
        const auto nextA = bB * shock;
        const auto nextB = bA;
        const auto nextC = bC * bDecay + nextA * bR + bB * bVol;
        bg.AddOutput(nextA.slot_);
        bg.AddOutput(nextB.slot_);
        bg.AddOutput(nextC.slot_);
        const size_t bodyId = Jit::AddLoopBody(&g, {3U, 3U, 0U, 1U, std::move(bg), 0U});
        const auto outs = Jit::AddLoop(&g, {bodyId, steps, 0U, {r.slot_, vol.slot_, decay.slot_}, {a0.slot_, b0.slot_, c0.slot_}, {}, {}});
        g.root_ = (outs[0] + outs[1] * 0.5 + outs[2] * 0.25).slot_;
        return g;
    }

    std::vector<Jit::Pack_> FillPinnedLoopNormals(size_t packs, size_t steps) {
        std::vector<Jit::Pack_> normals(packs * steps);
        for (size_t p = 0; p < packs; ++p)
            for (size_t s = 0; s < steps; ++s)
                for (size_t l = 0; l < 4; ++l)
                    normals[p * steps + s][l] = 0.4 * std::sin(0.23 * static_cast<double>(s + 1) + 0.9 * static_cast<double>(p * 4 + l));
        return normals;
    }

    AAD::Number_ EvalPinnedLoopLane(const std::vector<AAD::Number_>& in, const std::vector<Jit::Pack_>& normals, size_t pack, size_t lane, size_t steps) {
        AAD::Number_ a = in[3], b = in[4], c = in[5];
        for (size_t s = 0; s < steps; ++s) {
            const AAD::Number_ nextA = b * Dal::exp(in[0] * 0.01 + in[1] * normals[pack * steps + s][lane] * 0.05);
            const AAD::Number_ nextB = a;
            const AAD::Number_ nextC = c * in[2] + nextA * in[0] + b * in[1];
            a = nextA;
            b = nextB;
            c = nextC;
        }
        return a + 0.5 * b + 0.25 * c;
    }

    void AccumulatePinnedLoopRef(
        const std::vector<double>& x, const std::vector<Jit::Pack_>& normals, size_t packs, size_t steps, double* refSum, std::array<double, 6>* refGrad) {
        for (size_t p = 0; p < packs; ++p) {
            for (size_t l = 0; l < 4; ++l) {
                const auto ref = EvalWithAad(x, [&](const std::vector<AAD::Number_>& in) { return EvalPinnedLoopLane(in, normals, p, l, steps); });
                *refSum += ref.value_;
                for (size_t i = 0; i < 6; ++i)
                    (*refGrad)[i] += ref.grad_[i];
            }
        }
    }

    void CheckReversePinnedLoop(bool checkpoint) {
        constexpr size_t STEPS = 70;
        constexpr size_t PACKS = 2;
        const std::vector<double> x{0.03, 0.22, 0.995, 1.2, 0.9, 0.1};
        const auto kernel = Jit::Compile(BuildReversePinnedLoopGraph(STEPS, checkpoint));
        std::vector<Jit::Pack_> sp(kernel.workspacePacks_);
        for (size_t i = 0; i < x.size(); ++i)
            sp[i].fill(x[i]);
        kernel.Prepare(sp.data());
        kernel.ClearAdjoints(sp.data());
        sp[kernel.outputSeeds_[0]].fill(1.0);
        const auto normals = FillPinnedLoopNormals(PACKS, STEPS);
        Jit::Pack_ acc{};
        acc.fill(0.0);
        ASSERT_EQ(kernel.RunBatch(sp.data(), normals.data(), PACKS, &acc), 0U);
        std::array<double, 6> refGrad{};
        double refSum = 0.0;
        AccumulatePinnedLoopRef(x, normals, PACKS, STEPS, &refSum, &refGrad);
        ASSERT_NEAR(acc[0] + acc[1] + acc[2] + acc[3], refSum, 1e-10);
        for (size_t i = 0; i < 6; ++i) {
            const auto& gPack = sp[kernel.primalPacks_ + i];
            ASSERT_NEAR(gPack[0] + gPack[1] + gPack[2] + gPack[3], refGrad[i], 1e-9) << "checkpoint=" << checkpoint << " i=" << i;
        }
    }
} // namespace

TEST(JitRecordTest, TestLoopReversePinnedCarriesAndInvariantsCheckpointAndDual) {
    if (!Jit::Available())
        GTEST_SKIP();
    ASSERT_NO_FATAL_FAILURE(CheckReversePinnedLoop(false));
    ASSERT_NO_FATAL_FAILURE(CheckReversePinnedLoop(true));
}
