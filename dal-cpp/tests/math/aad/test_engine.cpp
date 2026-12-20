#include <gtest/gtest.h>

#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/detail/swapgraph.hpp>
#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/aad/secondorder.hpp>
#include <dal/math/aad/sharedsecondorder.hpp>

#include "jitcurve.hpp"

namespace AAD = Dal::AAD;

TEST(AadEngineTest, TestCompactGraphPreservesOperandBoundsAndSignedConstants) {
    using namespace AAD::Jit;
    ASSERT_LE(sizeof(Node_), 16U);
    Graph_ graph{MAX_SLOTS - 2, 0};
    const auto last = graph.Input(MAX_SLOTS - 3);
    const auto sum = last + last;
    ASSERT_EQ(graph.nodes_.back().right_, last.slot_);
    ASSERT_EQ(Exp(sum).slot_, MAX_SLOTS - 1);
    ASSERT_THROW(Exp(sum), Unsupported_);
    ASSERT_THROW(Node_(Op_::ADD, MAX_SLOTS, 1), Unsupported_);
    Graph_ constants{};
    ASSERT_NE(constants.Literal(0.0).slot_, constants.Literal(-0.0).slot_);
    const auto strike = constants.Literal(125.0);
    constants.Literal(0.1);
    ASSERT_EQ(constants.Literal(125.0).slot_, strike.slot_);
    ASSERT_NE(constants.Literal(std::nextafter(125.0, 126.0)).slot_, strike.slot_);
}

TEST(AadEngineTest, TestJitRegistersAndPrimalReusePreserveReverseInputsAndGuards) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{2, 1};
    const auto x = graph.Input(0), y = graph.Input(1), noise = graph.Input(2);
    const auto guard = Log(x - 0.75);
    const auto offset = (x + y + noise) - x;
    const auto twice = offset + offset;
    const auto divisor = x + noise;
    const auto scaled = (twice * twice / divisor) / 100.0;
    graph.root_ = (Log(Exp(scaled)) + Max(x, y) + Min(x, y)).slot_;
    const auto plain = Compile(graph);
    graph.guards_.spots_.push_back(offset.slot_);
    graph.guards_.denominators_.push_back(divisor.slot_);
    graph.guards_.degrees_.push_back(guard.slot_);
    const auto checked = Compile(graph);
    ASSERT_FALSE(checked.cacheHit_);
    ASSERT_TRUE(Compile(graph).cacheHit_);
    ASSERT_GT(checked.codeBytes_, plain.codeBytes_);
    for (const auto* kernel : {&plain, &checked}) {
        std::vector<Pack_> space(kernel->workspacePacks_);
        auto* adjoints = space.data() + kernel->primalPacks_;
        adjoints[graph.Seed()].fill(1.0);
        space[0].fill(2.0);
        space[1].fill(3.0);
        kernel->Prepare(space.data());
        for (double n : {4.0, -1.0}) {
            space[2].fill(n);
            kernel->run_(space.data());
            const double a = 3.0 + n, b = 2.0 + n;
            for (size_t lane = 0; lane < 4; ++lane) {
                ASSERT_NEAR(space[kernel->payoff_][lane], 5.0 + 0.04 * a * a / b, 1e-14);
                ASSERT_NEAR(adjoints[0][lane], 1.0 - 0.04 * a * a / (b * b), 1e-14);
                ASSERT_NEAR(adjoints[1][lane], 1.0 + 0.08 * a / b, 1e-14);
                if (kernel == &checked) {
                    ASSERT_DOUBLE_EQ(space[kernel->guards_->spots_.at(0)][lane], a);
                    ASSERT_DOUBLE_EQ(space[kernel->guards_->denominators_.at(0)][lane], b);
                    ASSERT_DOUBLE_EQ(space[kernel->guards_->degrees_.at(0)][lane], std::log(1.25));
                }
            }
        }
    }
}

TEST(AadEngineTest, TestJitExpAndLogPreserveDistinctPathLanes) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{1, 1};
    const auto x = graph.Input(0), shock = graph.Input(1);
    graph.root_ = (Exp(x + shock) + Log(x - shock)).slot_;
    const auto kernel = Compile(graph);
    std::vector<Pack_> space(kernel.workspacePacks_);
    space[0].fill(2.0);
    const Pack_ shocks{-2.0, -1.0, 0.25, 1.5};
    space[1] = shocks;
    space[kernel.primalPacks_ + graph.Seed()].fill(1.0);
    kernel.Prepare(space.data());
    kernel.run_(space.data());
    for (size_t lane = 0; lane < shocks.size(); ++lane) {
        const double growth = std::exp(2.0 + shocks[lane]);
        const double divisor = 2.0 - shocks[lane];
        ASSERT_DOUBLE_EQ(space[kernel.payoff_][lane], growth + std::log(divisor)) << lane;
        ASSERT_DOUBLE_EQ(space[kernel.primalPacks_][lane], growth + 1.0 / divisor) << lane;
    }
}

TEST(AadEngineTest, TestJitAdditionChainHasBoundedWorkspace) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{1, 0};
    const auto x = graph.Input(0);
    auto state = x;
    for (size_t i = 1; i < 1024; ++i)
        state = x + state;
    graph.root_ = state.slot_;
    const auto kernel = Compile(graph);
    ASSERT_EQ(kernel.workspacePacks_, 4U);
    std::vector<Pack_> space(kernel.workspacePacks_);
    space[0].fill(0.25);
    space[kernel.primalPacks_ + graph.Seed()].fill(1.0);
    kernel.run_(space.data());
    ASSERT_DOUBLE_EQ(space[kernel.payoff_][0], 256.0);
    ASSERT_DOUBLE_EQ(space[kernel.primalPacks_][0], 1024.0);
}

TEST(AadEngineTest, TestPassivePathChainNeedsOnlyItsLastValueInReverse) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{2, 2};
    const auto x = graph.Input(0), scale = graph.Input(3) * graph.Input(3);
    auto shock = graph.Input(2);
    for (size_t i = 0; i < 64; ++i)
        shock = shock * scale;
    graph.root_ = (x * shock).slot_;
    const auto kernel = Compile(graph);
    // Inputs, the scale, the final shock and the payoff.
    ASSERT_LE(kernel.primalPacks_, graph.Inputs() + 3);
    std::vector<Pack_> space(kernel.workspacePacks_);
    auto* adjoints = space.data() + kernel.primalPacks_;
    adjoints[graph.Seed()].fill(1.0);
    space[0].fill(3.0);
    space[3].fill(0.5);
    kernel.Prepare(space.data());
    for (double draw : {2.0, -0.5}) {
        space[2].fill(draw);
        kernel.run_(space.data());
        ASSERT_EQ(space[kernel.payoff_][0], 3.0 * std::ldexp(draw, -128));
        ASSERT_EQ(adjoints[0][0], std::ldexp(draw, -128));
        ASSERT_EQ(adjoints[1][0], 0.0);
    }
}

TEST(AadEngineTest, TestJitRetainsIndependentReverseContributionsWithoutSpills) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{1, 1};
    const auto x = graph.Input(0), noise = graph.Input(1);
    const auto a = x + noise, b = x - noise;
    const auto square = a * a;
    graph.root_ = (square * b + a * b).slot_;
    const auto kernel = Compile(graph);
    ASSERT_EQ(kernel.workspacePacks_ - kernel.primalPacks_, graph.active_ + 1);
    std::vector<Pack_> space(kernel.workspacePacks_);
    auto* adjoints = space.data() + kernel.primalPacks_;
    adjoints[graph.Seed()].fill(1.0);
    space[0].fill(2.0);
    kernel.Prepare(space.data());
    for (double draw : {0.0, 0.5}) {
        for (size_t i = 0; i < 4; ++i)
            space[1][i] = draw + i;
        kernel.run_(space.data());
        for (size_t i = 0; i < 4; ++i) {
            const double u = 2.0 + draw + i, v = 2.0 - draw - i;
            ASSERT_EQ(space[kernel.payoff_][i], u * (u + 1.0) * v);
            ASSERT_EQ(adjoints[0][i], (2.0 * u + 1.0) * v + u * (u + 1.0));
        }
    }
}

TEST(AadEngineTest, TestJitSpilledPartialsSurviveRepeatedPacks) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    constexpr size_t COUNT = 40;
    Graph_ graph{1, 1};
    const auto x = graph.Input(0), noise = graph.Input(1);
    std::vector<Scalar_> terms;
    for (size_t i = 1; i <= COUNT; ++i)
        terms.push_back(x + noise * static_cast<double>(i));
    auto total = x;
    for (auto term : terms)
        total = total + term * term;
    graph.root_ = total.slot_;
    const auto kernel = Compile(graph);
    std::vector<Pack_> space(kernel.workspacePacks_);
    auto* adjoints = space.data() + kernel.primalPacks_;
    adjoints[graph.Seed()].fill(1.0);
    space[0].fill(2.0);
    kernel.Prepare(space.data());
    for (double sign : {1.0, -1.0}) {
        for (size_t i = 0; i < 4; ++i)
            space[1][i] = sign * i;
        kernel.run_(space.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            double expected = 2.0, gradient = 1.0;
            for (size_t i = 1; i <= COUNT; ++i) {
                const auto term = 2.0 + sign * lane * i;
                expected += term * term;
                gradient += 2.0 * term;
            }
            ASSERT_EQ(space[kernel.payoff_][lane], expected);
            ASSERT_EQ(adjoints[0][lane], gradient);
        }
    }
}

TEST(AadEngineTest, TestJitRepeatedMarketFactorsShareValuesAndKeepSeparatePullbacks) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{2, 1};
    const auto x = graph.Input(0), y = graph.Input(1), noise = graph.Input(2);
    auto total = noise;
    for (size_t i = 0; i < 32; ++i)
        total = total + (x * y) * noise;
    graph.root_ = total.slot_;
    const auto kernel = Compile(graph);
    ASSERT_LE(kernel.primalPacks_, graph.Inputs() + 3);
    std::vector<Pack_> space(kernel.workspacePacks_);
    auto* adjoints = space.data() + kernel.primalPacks_;
    adjoints[graph.Seed()].fill(1.0);
    space[0].fill(3.0);
    space[1].fill(5.0);
    kernel.Prepare(space.data());
    for (double draw : {1.0, -0.25}) {
        space[2].fill(draw);
        kernel.run_(space.data());
        ASSERT_EQ(space[kernel.payoff_][0], draw * (1.0 + 32.0 * 15.0));
        ASSERT_EQ(adjoints[0][0], draw * 32.0 * 5.0);
        ASSERT_EQ(adjoints[1][0], draw * 32.0 * 3.0);
    }
}

TEST(AadEngineTest, TestJitSharedMarketValuesRetainRoundingOrder) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{2, 3};
    const auto x = graph.Input(0), y = graph.Input(1);
    auto total = (x * y) * graph.Input(2);
    total = total + (x * y) * graph.Input(3);
    graph.root_ = (total + (x * y) * graph.Input(4)).slot_;
    const auto kernel = Compile(graph);
    std::vector<Pack_> space(kernel.workspacePacks_);
    space[kernel.primalPacks_ + graph.Seed()].fill(1.0);
    space[0].fill(1.0);
    space[1].fill(0.1);
    space[2].fill(-10.0);
    space[3].fill(1.0);
    space[4].fill(10.0);
    kernel.Prepare(space.data());
    kernel.run_(space.data());
    ASSERT_EQ(space[kernel.primalPacks_][0], (1.0 + 0.1) - 1.0);
    ASSERT_EQ(space[kernel.primalPacks_ + 1][0], 1.0);
}

TEST(AadEngineTest, TestJitValidatesOnlyLiveLanesAndIncludesExactSmoothingBounds) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{4, 0};
    graph.guards_.spots_.push_back(0);
    graph.guards_.denominators_.push_back(1);
    graph.guards_.degrees_.push_back(2);
    graph.root_ = 3;
    const auto kernel = Compile(graph);
    std::vector<Pack_> space(kernel.workspacePacks_, Pack_{-3.0, 1.0, 2.0, 3.0});
    space[2] = {-0.0, Dal::EPSILON, 1.0 - Dal::EPSILON, 1.0};
    ASSERT_NO_THROW(kernel.Validate(space.data(), 4));
    for (const auto slot : {0U, 1U, 2U, 3U}) {
        const auto valid = space[slot];
        for (size_t lane = 0; lane < 4; ++lane) {
            space[slot][lane] = std::numeric_limits<double>::quiet_NaN();
            if (lane)
                ASSERT_NO_THROW(kernel.Validate(space.data(), lane));
            ASSERT_THROW(kernel.Validate(space.data(), lane + 1), Unsupported_);
            space[slot] = valid;
        }
    }
    for (const double divisor : {0.0, -0.0, std::numeric_limits<double>::infinity()}) {
        space[1][3] = divisor;
        ASSERT_THROW(kernel.Validate(space.data(), 4), Unsupported_);
    }
    space[1][3] = -1.0;
    for (const double degree : {std::nextafter(Dal::EPSILON, 0.0), std::nextafter(1.0 - Dal::EPSILON, 1.0)}) {
        space[2][2] = degree;
        ASSERT_THROW(kernel.Validate(space.data(), 4), Unsupported_);
    }
}

TEST(AadEngineTest, TestJitPreparesMarketOnlyValuesOncePerBinding) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{1, 1};
    const auto market = Exp(graph.Input(0) * 0.25);
    const auto path = market * graph.Input(1);
    graph.root_ = (path + market).slot_;
    graph.guards_.denominators_.push_back(market.slot_);
    const auto first = Compile(graph);
    for (double rate : {0.03, 0.09}) {
        const auto kernel = Compile(graph);
        ASSERT_TRUE(kernel.cacheHit_);
        ASSERT_EQ(kernel.run_, first.run_);
        std::vector<Pack_> space(kernel.workspacePacks_);
        space[0].fill(rate);
        space[kernel.primalPacks_ + graph.Seed()].fill(1.0);
        kernel.Prepare(space.data());
        const double discount = std::exp(0.25 * rate);
        ASSERT_DOUBLE_EQ(space[kernel.guards_->denominators_.at(0)][0], discount);
        for (double shift : {1.0, -2.0}) {
            for (size_t lane = 0; lane < 4; ++lane)
                space[1][lane] = shift + lane;
            kernel.run_(space.data());
            for (size_t lane = 0; lane < 4; ++lane) {
                const double payoff = discount * (1.0 + shift + lane);
                ASSERT_NEAR(space[kernel.payoff_][lane], payoff, 1e-14);
                ASSERT_NEAR(space[kernel.primalPacks_][lane], payoff * 0.25, 1e-14);
            }
        }
    }
}

TEST(AadEngineTest, TestSelectionRestoresNestedScopesAndTravelsWithTasks) {
    const auto original = AAD::CurrentEngine();
    {
        const AAD::EngineScope_ outer("AADET");
        ASSERT_EQ(AAD::CurrentEngine(), "AADET");
        {
            const AAD::EngineScope_ inner("JIT");
            ASSERT_EQ(AAD::CurrentEngine(), "JIT");
        }
        auto* pool = Dal::ThreadPool_::GetInstance();
        auto task = pool->SpawnTask([] { return AAD::CurrentEngine() == "AADET"; });
        pool->ActiveWait(task);
        ASSERT_TRUE(task.get());
    }
    ASSERT_EQ(AAD::CurrentEngine(), original);
    ASSERT_THROW(AAD::SetDefaultEngine("invalid"), Dal::Exception_);
    ASSERT_EQ(AAD::CurrentEngine(), original);
}

namespace {
    void CheckSweep(const AAD::SweepStatistics_& before, bool jit) {
        const auto after = AAD::SweepStatistics();
        if (jit && AAD::JitAvailable()) {
            ASSERT_GT(after.jit_, before.jit_);
            ASSERT_EQ(after.aadet_, before.aadet_);
        } else {
            ASSERT_GT(after.aadet_, before.aadet_);
            ASSERT_EQ(after.jit_, before.jit_);
        }
    }

    void CheckRecording(size_t width, bool jit) {
        const AAD::EngineScope_ select(jit ? "JIT" : "AADET");
        const auto mode = AAD::SetNumResultsForAAD(width > 0, std::max<size_t>(1, width));
        AAD::RecordingScope_ scope;
        AAD::Number_ x;
        scope.RegisterInput(x, 3.0);
        scope.StartRecording();
        AAD::Number_ square = x * x;
        const auto mark = scope.MakeCheckpoint();
        AAD::Number_ z = square;
        for (size_t i = 0; i < AAD::BLOCK_SIZE + 3; ++i)
            z = z + x;
        scope.FinishRecording();
        const size_t lanes = std::max<size_t>(1, width);
        for (bool dense : {true, false}) {
            const auto seed = [&](size_t i) { return dense || i == lanes - 1 ? 1.0 + i : 0.0; };
            scope.ClearAdjoints();
            for (size_t i = 0; i < lanes; ++i)
                AAD::NativeOperations_::SetSeed(z, seed(i), i);
            const auto before = AAD::SweepStatistics();
            scope.ReverseSuffix(mark);
            scope.ReversePrefix(mark);
            CheckSweep(before, jit);
            for (size_t i = 0; i < lanes; ++i) {
                ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x, i), seed(i) * (AAD::BLOCK_SIZE + 9));
                ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(z, i), 0.0);
            }
        }
    }
} // namespace

TEST(AadEngineTest, TestFixedKernelCacheHonorsEngineSelectionAndReusesEveryShape) {
    const AAD::EngineScope_ selected("JIT");
    const auto available = AAD::JitAvailable();
    const auto check = [available](const auto& resolve) {
        const auto first = resolve();
        ASSERT_EQ(first != nullptr, available);
        const auto before = AAD::SweepStatistics();
        {
            const AAD::EngineScope_ native("AADET");
            ASSERT_TRUE(resolve() == nullptr);
        }
        ASSERT_TRUE(resolve() == first);
        const auto after = AAD::SweepStatistics();
        ASSERT_EQ(after.codeBytes_, before.codeBytes_);
        ASSERT_EQ(after.compileSeconds_, before.compileSeconds_);
    };
    check([] { return AAD::Jit::ResolveSweep(false, 1); });
    for (size_t width : {1, 2, 3, 4, 8, 10, 16, 32, 64, 7}) {
        SCOPED_TRACE(width);
        check([width] { return AAD::Jit::ResolveSweep(true, width); });
    }
    check([] { return AAD::Jit::ResolveDual(); });
    for (bool shared : {false, true})
        check([shared] { return AAD::Jit::ResolveVisit(shared); });
}

TEST(AadEngineTest, TestRepeatedScalarAndVectorAcrossBlocksAndCheckpoints) {
    for (const size_t width : {0, 1, 2, 3, 4, 7, 8, 10, 16, 32, 33, 64, 65}) {
        SCOPED_TRACE(width);
        CheckRecording(width, false);
        CheckRecording(width, true);
    }
}

TEST(AadEngineTest, TestSparseScalarReverseHonorsCheckpointAndSignedZeroAcrossBlocks) {
    for (const auto* engine : {"AADET", "JIT"}) {
        SCOPED_TRACE(engine);
        const AAD::EngineScope_ selected(engine);
        AAD::RecordingScope_ scope;
        AAD::Number_ x;
        scope.RegisterInput(x, 2.0);
        scope.StartRecording();
        const AAD::Number_ prefix = x * x;
        const auto mark = scope.MakeCheckpoint();
        std::vector<AAD::Number_> outputs;
        AAD::Number_ leaf;
        for (size_t i = 0; i < AAD::BLOCK_SIZE + 13; ++i) {
            if (i == 7)
                leaf = 3.0;
            outputs.emplace_back(prefix * (i + 1.0));
        }
        scope.FinishRecording();
        for (size_t seed : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, AAD::BLOCK_SIZE - 3, AAD::BLOCK_SIZE + 3}) {
            scope.ClearAdjoints();
            AAD::Adjoint(prefix) = 0.25;
            AAD::Adjoint(leaf) = 7.0;
            AAD::Adjoint(outputs[seed]) = 1.0;
            AAD::Adjoint(outputs[seed + 1]) = -0.0;
            scope.ReverseSuffix(mark);
            ASSERT_DOUBLE_EQ(AAD::Adjoint(leaf), 7.0);
            ASSERT_DOUBLE_EQ(AAD::Adjoint(x), 0.0);
            ASSERT_DOUBLE_EQ(AAD::Adjoint(prefix), seed + 1.25);
            ASSERT_FALSE(std::signbit(AAD::Adjoint(outputs[seed + 1])));
            scope.ReversePrefix(mark);
            ASSERT_DOUBLE_EQ(AAD::Adjoint(x), 4.0 * (seed + 1.25));
        }
        scope.ClearAdjoints();
        AAD::Adjoint(outputs[0]) = std::numeric_limits<double>::denorm_min();
        scope.ReverseSuffix(mark);
        ASSERT_EQ(AAD::Adjoint(prefix), std::numeric_limits<double>::denorm_min());
        scope.ReversePrefix(mark);
    }
}

TEST(AadEngineTest, TestRealSwapFitJacobiansInverseDiscountsAndResiduals) {
    const auto run = [&](const Dal::CurveCalibrationSpec_& spec, bool jit) {
        const AAD::EngineScope_ select(jit ? "JIT" : "AADET");
        const auto before = AAD::SweepStatistics();
        const auto initial = Dal::Tape::SwapGraphStatistics();
        const auto result = Dal::JitCases::Calibrate(spec);
        CheckSweep(before, jit);
        const auto after = Dal::Tape::SwapGraphStatistics();
        if (jit && AAD::JitAvailable()) {
            EXPECT_EQ(after.builds_ - initial.builds_, 1U);
            EXPECT_GT(after.evaluations_ - initial.evaluations_, 1U);
            EXPECT_EQ(after.coupons_ - initial.coupons_, 552U);
            EXPECT_EQ(after.nodes_ - initial.nodes_, 46U);
        } else {
            EXPECT_EQ(after.builds_, initial.builds_);
            EXPECT_EQ(after.evaluations_, initial.evaluations_);
        }
        return result;
    };
    for (const double shift : {0.0, 0.002}) {
        const auto spec = Dal::JitCases::SwapCurve(shift);
        const auto reference = run(spec, false);
        const auto actual = run(spec, true);
        ASSERT_EQ(actual.size(), reference.size());
        for (size_t i = 0; i < actual.size(); ++i)
            ASSERT_NEAR(actual[i], reference[i], 1e-12) << i;
    }
}

TEST(AadEngineTest, TestSwapGraphDistinguishesCouponBasesAndFallsBackForMixedRates) {
    auto spec = Dal::JitCases::SwapCurve();
    const auto& swap = dynamic_cast<const Dal::Swap_&>(*spec.instruments_[10]);
    auto fixed = swap.FixedLegConvention();
    fixed.dayBasis_ = Dal::DayBasis_("ACT_360");
    auto floating = swap.FloatLegConvention();
    floating.paymentFrequency_ = Dal::PeriodLength_("6M");
    auto forecast = swap.FloatConvention();
    forecast.forecastTenor_ = floating.paymentFrequency_;
    spec.instruments_[10].reset(new Dal::Swap_(spec.today_, spec.today_, spec.knotDates_[11], swap.MarketRate(), fixed, forecast, floating));

    for (const bool mixed : {false, true}) {
        SCOPED_TRACE(mixed);
        if (mixed)
            spec.instruments_[0].reset(new Dal::Deposit_(spec.today_, spec.knotDates_[1], 0.01, spec.liborBasis_));
        const auto run = [&](const Dal::String_& name) {
            const AAD::EngineScope_ selected(name);
            return Dal::JitCases::Calibrate(spec);
        };
        const auto reference = run("AADET");
        const auto before = Dal::Tape::SwapGraphStatistics();
        const auto actual = run("JIT");
        const auto after = Dal::Tape::SwapGraphStatistics();
        ASSERT_EQ(after.builds_ - before.builds_, !mixed && AAD::JitAvailable() ? 1U : 0U);
        if (after.builds_ > before.builds_)
            ASSERT_GT(after.nodes_ - before.nodes_, 46U);
        ASSERT_EQ(actual.size(), reference.size());
        for (size_t i = 0; i < actual.size(); ++i)
            ASSERT_NEAR(actual[i], reference[i], 1e-12) << i;
    }
}

TEST(AadEngineTest, TestBothSecondOrderRecordingsUseSelectedReverseEngine) {
    Dal::Matrix_<> directions(2, 2, 0.0);
    directions(0, 0) = directions(1, 1) = 1.0;
    for (bool jit : {false, true}) {
        const AAD::EngineScope_ selection(jit ? "JIT" : "AADET");
        auto before = AAD::SweepStatistics();
        const auto one =
            AAD::EvaluateSecondOrder([](const auto& x) -> AAD::SecondOrderNumber_ { return x[0] * x[0] * x[1]; }, {2.0, 3.0}, directions);
        CheckSweep(before, jit);
        before = AAD::SweepStatistics();
        const auto shared = AAD::EvaluateSharedSecondOrder([](const auto& x) { return x[0] * x[0] * x[1]; }, {2.0, 3.0}, directions);
        CheckSweep(before, jit);
        ASSERT_DOUBLE_EQ(one.Gradient()[0], 12.0);
        ASSERT_EQ(one.Gradient(), shared.Gradient());
        ASSERT_DOUBLE_EQ(one.HessianProducts()(0, 0), 6.0);
        ASSERT_DOUBLE_EQ(one.HessianProducts()(1, 0), 4.0);
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 2; ++j)
                ASSERT_DOUBLE_EQ(one.HessianProducts()(i, j), shared.HessianProducts()(i, j));
    }
}

TEST(AadEngineTest, TestSecondOrderResumeAfterOneCommittedEdge) {
    for (const auto* engine : {"JIT", "AADET"}) {
        const AAD::EngineScope_ selection(engine);
        const auto before = AAD::SweepStatistics();
        const auto risk = AAD::EvaluateSecondOrder(
            [](const auto& x) -> AAD::SecondOrderNumber_ {
                AAD::SecondOrderNumber_ y = x[0] * x[0];
                return y + 0x1p30 * x[1] + y;
            },
            {3.0, 1.0}, Dal::Matrix_<>(1, 2, 1.0));
        CheckSweep(before, engine == std::string_view("JIT"));
        ASSERT_EQ(risk.Execution().safePathActivations_, 0U);
        ASSERT_DOUBLE_EQ(risk.Gradient()[0], 12.0);
        ASSERT_DOUBLE_EQ(risk.Gradient()[1], 0x1p30);
        ASSERT_DOUBLE_EQ(risk.HessianProducts()(0, 0), 4.0);
        ASSERT_DOUBLE_EQ(risk.HessianProducts()(0, 1), 0.0);
    }
}

TEST(AadEngineTest, TestProcessDefaultAndExceptionRestoration) {
    const auto original = AAD::CurrentEngine();
    const auto other = original == "JIT" ? "AADET" : "JIT";
    AAD::SetDefaultEngine(other);
    EXPECT_EQ(AAD::CurrentEngine(), other);
    try {
        const AAD::EngineScope_ inner(original);
        EXPECT_EQ(AAD::CurrentEngine(), original);
        throw std::runtime_error("unwind");
    } catch (const std::runtime_error&) {
        EXPECT_EQ(AAD::CurrentEngine(), other);
    }
    AAD::SetDefaultEngine(original);
    ASSERT_EQ(AAD::CurrentEngine(), original);
}

namespace {
    void CheckChain(AAD::RecordingScope_& scope,
                    const AAD::Number_& x,
                    const AAD::Number_& factor,
                    const AAD::Number_& bias,
                    AAD::Number_& previous,
                    AAD::Number_& root,
                    bool aliasFactor,
                    bool aliasBias,
                    double weight) {
        for (const auto* engine : {"AADET", "JIT"}) {
            const AAD::EngineScope_ select(engine);
            scope.ClearAdjoints();
            AAD::NativeOperations_::SetSeed(previous, -weight, 0);
            AAD::NativeOperations_::SetSeed(previous, 7.0, 6);
            AAD::NativeOperations_::SetSeed(root, 1.0, 0);
            AAD::NativeOperations_::SetSeed(root, -2.0, 7);
            scope.Reverse();
            ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x, 0), 0.0);
            ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x, 6), 14.0);
            ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x, 7), -4.0 * weight);
            ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(factor, 0), aliasFactor ? 0.0 : 2.0);
            ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(bias, 0), aliasBias ? 0.0 : 1.0);
            for (size_t i = 0; i < 8; ++i) {
                ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(previous, i), 0.0);
                ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(root, i), 0.0);
            }
        }
    }
} // namespace

TEST(AadEngineTest, TestEightLaneChainUsesFinalAccumulatedPredecessor) {
    const auto mode = AAD::SetNumResultsForAAD(true, 8);
    for (bool aliasFactor : {false, true}) {
        for (bool aliasBias : {false, true}) {
            AAD::RecordingScope_ scope;
            AAD::Number_ x, factor, bias;
            scope.RegisterInput(x, 1.0);
            scope.RegisterInput(factor, 3.0);
            scope.RegisterInput(bias, 5.0);
            scope.StartRecording();
            AAD::Number_ previous = x + x;
            AAD::Number_ root = previous * (aliasFactor ? previous : factor) + (aliasBias ? previous : bias);
            scope.FinishRecording();
            ASSERT_EQ(std::prev(AAD::Tape()->nodes_.End())->StoredEdges(), 1U);
            const double weight = (aliasFactor ? 4.0 : 3.0) + (aliasBias ? 1.0 : 0.0);
            CheckChain(scope, x, factor, bias, previous, root, aliasFactor, aliasBias, weight);
        }
    }
}

TEST(AadEngineTest, TestEightLaneChainKeepsUnseededPredecessorLanesAtSingularWeight) {
    const auto mode = AAD::SetNumResultsForAAD(true, 8);
    AAD::RecordingScope_ scope;
    AAD::Number_ x, factor, bias;
    scope.RegisterInput(x, 0.0);
    scope.RegisterInput(factor, 2.0);
    scope.RegisterInput(bias, 1.0);
    scope.StartRecording();
    AAD::Number_ previous = x + x;
    AAD::Number_ root = sqrt(previous) * factor + bias;
    scope.FinishRecording();
    ASSERT_EQ(std::prev(AAD::Tape()->nodes_.End())->StoredEdges(), 1U);
    for (const auto* engine : {"AADET", "JIT"}) {
        const AAD::EngineScope_ select(engine);
        scope.ClearAdjoints();
        AAD::NativeOperations_::SetSeed(previous, 3.0, 1);
        AAD::NativeOperations_::SetSeed(root, -0.0, 1);
        AAD::NativeOperations_::SetSeed(root, 1.0, 7);
        scope.Reverse();
        ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x, 1), 6.0);
        ASSERT_EQ(AAD::NativeOperations_::ReadAdjoint(x, 7), std::numeric_limits<double>::infinity());
        ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(bias, 7), 1.0);
    }
}

TEST(AadEngineTest, TestEightLaneSweepDistinguishesSignedZeroFromAnActiveLastLane) {
    for (const auto* engine : {"AADET", "JIT"}) {
        const AAD::EngineScope_ select(engine);
        const auto mode = AAD::SetNumResultsForAAD(true, 8);
        AAD::RecordingScope_ scope;
        AAD::Number_ x;
        scope.RegisterInput(x, 2.0);
        scope.StartRecording();
        AAD::Number_ root = x * x + x;
        scope.FinishRecording();
        for (double seed : {-0.0, std::numeric_limits<double>::denorm_min(), -1.0, std::numeric_limits<double>::infinity()}) {
            scope.ClearAdjoints();
            AAD::NativeOperations_::SetSeed(root, -0.0, 3);
            AAD::NativeOperations_::SetSeed(root, seed, 7);
            scope.Reverse();
            for (size_t i = 0; i < 8; ++i) {
                ASSERT_EQ(AAD::NativeOperations_::ReadAdjoint(x, i), i == 7 ? 5.0 * seed : 0.0);
                ASSERT_EQ(AAD::NativeOperations_::ReadAdjoint(root, i), 0.0);
                ASSERT_FALSE(std::signbit(AAD::NativeOperations_::ReadAdjoint(root, i)));
            }
        }
    }
}

TEST(AadEngineTest, TestNonFiniteDerivativeLeavesUnseededLanesClear) {
    for (bool jit : {false, true}) {
        const AAD::EngineScope_ select(jit ? "JIT" : "AADET");
        const auto mode = AAD::SetNumResultsForAAD(true, 8);
        AAD::RecordingScope_ scope;
        AAD::Number_ x;
        scope.RegisterInput(x, 0.0);
        scope.StartRecording();
        AAD::Number_ root = sqrt(x);
        scope.FinishRecording();
        scope.ClearAdjoints();
        AAD::NativeOperations_::SetSeed(root, 1.0, 1);
        AAD::NativeOperations_::SetSeed(root, -0.0, 7);
        scope.Reverse();
        for (size_t i = 0; i < 8; ++i) {
            if (i == 1)
                ASSERT_TRUE(std::isinf(AAD::NativeOperations_::ReadAdjoint(x, i)));
            else
                ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x, i), 0.0);
            ASSERT_FALSE(std::signbit(AAD::NativeOperations_::ReadAdjoint(root, i)));
        }
    }
}

namespace {
    void
    CheckSingularLanes(size_t width, bool first, const AAD::Number_& x, const AAD::Number_& y, const AAD::Number_& bias, const AAD::Number_& root) {
        for (size_t i = 0; i < width; ++i) {
            const bool active = i + 1 == width;
            const double singular = AAD::NativeOperations_::ReadAdjoint(first ? x : y, i);
            ASSERT_EQ(singular, active ? std::numeric_limits<double>::infinity() : 0.0);
            ASSERT_EQ(AAD::NativeOperations_::ReadAdjoint(first ? y : x, i), 0.0);
            ASSERT_EQ(AAD::NativeOperations_::ReadAdjoint(bias, i), active ? 1.0 : 0.0);
            ASSERT_EQ(AAD::NativeOperations_::ReadAdjoint(root, i), 0.0);
            ASSERT_FALSE(std::signbit(AAD::NativeOperations_::ReadAdjoint(root, i)));
        }
    }
} // namespace

TEST(AadEngineTest, TestVectorWeightedSumSkipsZeroLanesForEitherSingularWeight) {
    for (size_t width : {4U, 8U, 16U}) {
        const auto mode = AAD::SetNumResultsForAAD(true, width);
        for (bool first : {false, true}) {
            AAD::RecordingScope_ scope;
            AAD::Number_ bias, y, x;
            scope.RegisterInput(bias, 1.0);
            scope.RegisterInput(y, first ? 2.0 : 0.0);
            scope.RegisterInput(x, first ? 0.0 : 2.0);
            scope.StartRecording();
            AAD::Number_ root;
            if (first)
                root = sqrt(x) * y + bias;
            else
                root = x * sqrt(y) + bias;
            scope.FinishRecording();
            ASSERT_EQ(std::prev(AAD::Tape()->nodes_.End())->StoredEdges(), 1U);
            for (bool jit : {false, true}) {
                const AAD::EngineScope_ selection(jit ? "JIT" : "AADET");
                scope.ClearAdjoints();
                AAD::NativeOperations_::SetSeed(root, -0.0, 0);
                AAD::NativeOperations_::SetSeed(root, 1.0, width - 1);
                const auto before = AAD::SweepStatistics();
                scope.Reverse();
                CheckSweep(before, jit);
                CheckSingularLanes(width, first, x, y, bias, root);
            }
        }
    }
}

TEST(AadEngineTest, TestOneRecordingCanSwitchEnginesWithAliasedOperands) {
    AAD::RecordingScope_ scope;
    AAD::Number_ x;
    scope.RegisterInput(x, 3.0);
    scope.StartRecording();
    AAD::Number_ root = x * x + x * x + x;
    scope.FinishRecording();
    for (bool jit : {true, false, true}) {
        const AAD::EngineScope_ select(jit ? "JIT" : "AADET");
        const auto before = AAD::SweepStatistics();
        scope.ClearAdjoints();
        AAD::NativeOperations_::SetSeed(root, -2.0);
        scope.Reverse();
        CheckSweep(before, jit);
        ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x), -26.0);
    }
}

TEST(AadEngineTest, TestScaledSumsPreserveAliasedWeightsAndSubtraction) {
    AAD::RecordingScope_ scope;
    AAD::Number_ x, y;
    scope.RegisterInput(x, 2.0);
    scope.RegisterInput(y, 5.0);
    scope.StartRecording();
    AAD::Number_ sum = x + 3.0 * x;
    AAD::Number_ root = sum - y * 0.5;
    scope.FinishRecording();
    ASSERT_DOUBLE_EQ(AAD::Value(root), 5.5);
    for (const auto* engine : {"JIT", "AADET"}) {
        const AAD::EngineScope_ select(engine);
        scope.ClearAdjoints();
        AAD::NativeOperations_::SetSeed(root, -2.0);
        scope.Reverse();
        ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(x), -8.0);
        ASSERT_DOUBLE_EQ(AAD::NativeOperations_::ReadAdjoint(y), 1.0);
    }
}
