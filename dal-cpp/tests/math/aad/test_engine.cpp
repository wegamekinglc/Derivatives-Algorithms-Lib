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
    // Separate ordered pullbacks (10, 1, -10) differ from merged CSE (0.1) under both FMA and non-FMA rounding.
    const double orderedNoFma = (1.0 + 0.1) - 1.0;
    const double orderedFma = std::fma(-10.0, 0.1, std::fma(1.0, 0.1, 10.0 * 0.1));
    const double actualX = space[kernel.primalPacks_][0];
    ASSERT_NE(actualX, 0.1);
    ASSERT_TRUE(actualX == orderedFma || actualX == orderedNoFma);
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

TEST(AadEngineTest, TestJitVectorExpLogCoversWideRangeAndColdFallback) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{2, 2};
    const auto x = graph.Input(0), y = graph.Input(1), s0 = graph.Input(2), s1 = graph.Input(3);
    // Keep several path-local intermediates live across Exp and Log calls.
    const auto liveA = x + s0;
    const auto liveB = y - s1;
    const auto liveC = liveA * 0.5 + liveB;
    const auto e = Exp(x + s0);
    const auto l = Log(y + s1);
    graph.root_ = (e + l + liveC * (liveA - liveB)).slot_;
    const auto kernel = Compile(graph);
    std::vector<Pack_> space(kernel.workspacePacks_);
    auto* adjoints = space.data() + kernel.primalPacks_;
    adjoints[graph.Seed()].fill(1.0);
    // Wide normal fast-path lanes.
    space[0].fill(0.0);
    space[1].fill(0.0);
    kernel.Prepare(space.data());
    space[2] = {-650.0, -10.25, 0.0, 650.0};
    space[3] = {1e-200, 0.5, 1.0, 1e200};
    kernel.run_(space.data());
    for (size_t lane = 0; lane < 4; ++lane) {
        const double a = space[2][lane], b = space[3][lane];
        const double liveVal = (0.5 * a - b) * (a + b);
        const double expected = std::exp(a) + std::log(b) + liveVal;
        const double tol = std::max(1e-13, 1e-14 * std::abs(expected));
        ASSERT_NEAR(space[kernel.payoff_][lane], expected, tol) << lane;
        const double expDx = std::exp(a) + (a - 0.5 * b);
        const double expDy = 1.0 / b + (0.5 * a + 2.0 * b);
        ASSERT_NEAR(adjoints[0][lane], expDx, std::max(1e-12, 1e-14 * std::abs(expDx))) << lane;
        ASSERT_NEAR(adjoints[1][lane], expDy, std::max(1e-12, 1e-14 * std::abs(expDy))) << lane;
    }
    // Cold fallback: mix extreme/overflow/underflow/subnormal/NaN lanes with normal lanes.
    space[2] = {710.0, -720.0, 1.5, std::numeric_limits<double>::quiet_NaN()};
    space[3] = {-1.0, 0.0, 1e-315, 2.0};
    kernel.run_(space.data());
    ASSERT_TRUE(std::isinf(std::exp(space[2][0])) && std::isnan(space[kernel.payoff_][0]));
    ASSERT_TRUE(std::isinf(space[kernel.payoff_][1]));
    const double a2 = 1.5, b2 = 1e-315;
    const double expected2 = std::exp(a2) + std::log(b2) + (0.5 * a2 - b2) * (a2 + b2);
    ASSERT_NEAR(space[kernel.payoff_][2], expected2, 1e-12 * std::abs(expected2));
    ASSERT_TRUE(std::isnan(space[kernel.payoff_][3]));
}

TEST(AadEngineTest, TestJitSimplifyFoldsIdentitiesAndHoistsMarketDivisors) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    Graph_ graph{2, 1};
    const auto x = graph.Input(0), rate = graph.Input(1), shock = graph.Input(2);
    const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
    const auto degree = (x + shock - 1.0) / 0.5;
    const auto clamped = Min(one, Max(zero, degree));
    graph.guards_.degrees_.push_back(clamped.slot_);
    const auto numeraire = Exp(rate * 0.5);
    // Deliberately include 0+v, v-0, 1*v, v/1, 0*clamped, x/const and path/market_divisor.
    const auto blended = clamped * zero + (one - clamped) * ((x + zero) * one - zero);
    const auto payoff = ((blended / one) / 4.0 + shock) / numeraire;
    graph.root_ = payoff.slot_;
    const auto kernel = Compile(graph);
    std::vector<Pack_> space(kernel.workspacePacks_);
    auto* adjoints = space.data() + kernel.primalPacks_;
    adjoints[graph.Seed()].fill(1.0);
    space[0].fill(1.2);
    space[1].fill(0.06);
    kernel.Prepare(space.data());
    space[2] = {-0.5, 0.0, 0.1, 0.8};
    kernel.run_(space.data());
    ASSERT_NO_THROW(kernel.Validate(space.data(), 4));
    const double df = std::exp(-0.03);
    for (size_t lane = 0; lane < 4; ++lane) {
        const double z = space[2][lane];
        const double d = (1.2 + z - 1.0) / 0.5;
        const double c = std::min(1.0, std::max(0.0, d));
        const double val = ((1.0 - c) * 1.2 * 0.25 + z) * df;
        const double dc = (d > 0.0 && d < 1.0) ? 2.0 : 0.0;
        const double dx = ((1.0 - c) - dc * 1.2) * 0.25 * df;
        const double dr = -0.5 * val;
        ASSERT_NEAR(space[kernel.payoff_][lane], val, 1e-14) << lane;
        ASSERT_NEAR(adjoints[0][lane], dx, 1e-14) << lane;
        ASSERT_NEAR(adjoints[1][lane], dr, 1e-14) << lane;
    }
}

TEST(AadEngineTest, TestJitSharedCacheRetainsMultipleGraphsAndEvictsCleanly) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    const auto makeGraph = [](double factor) {
        Graph_ g{1, 1};
        g.root_ = (g.Input(0) * factor + g.Input(1)).slot_;
        return g;
    };
    const auto a = makeGraph(1.25);
    const auto b = makeGraph(2.50);
    const auto c = makeGraph(3.75);
    const auto ka = Compile(a);
    const auto kb = Compile(b);
    const auto kc = Compile(c);
    ASSERT_NE(ka.run_, kb.run_);
    ASSERT_NE(kb.run_, kc.run_);
    // Alternating back to earlier graphs must hit the shared multi-entry cache.
    const auto kaHit = Compile(a);
    const auto kbHit = Compile(b);
    ASSERT_TRUE(kaHit.cacheHit_);
    ASSERT_TRUE(kbHit.cacheHit_);
    ASSERT_EQ(kaHit.run_, ka.run_);
    ASSERT_EQ(kbHit.run_, kb.run_);
    // Another thread querying the same graph must also hit the shared cache.
    auto* pool = Dal::ThreadPool_::GetInstance();
    auto task = pool->SpawnTask([&] { return Compile(a).cacheHit_; });
    pool->ActiveWait(task);
    ASSERT_TRUE(task.get());
    // Fill past the 64-entry capacity to exercise LRU eviction and verify evicted graphs recompile cleanly.
    for (int i = 0; i < 70; ++i) {
        const auto gi = makeGraph(10.0 + static_cast<double>(i));
        const auto ki = Compile(gi);
        ASSERT_NE(ki.run_, nullptr);
    }
    const auto kaAfterEvict = Compile(a);
    ASSERT_FALSE(kaAfterEvict.cacheHit_);
    ASSERT_TRUE(Compile(a).cacheHit_);
}

namespace {
    AAD::Jit::Graph_ MakeGuardedBatchGraph() {
        using namespace AAD::Jit;
        Graph_ graph{2, 2};
        const auto s0 = graph.Input(0), rate = graph.Input(1), z0 = graph.Input(2), z1 = graph.Input(3);
        const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
        const auto spot = s0 * Exp((rate - 0.02) + z0 * 0.2);
        graph.guards_.spots_.push_back(spot.slot_);
        const auto denom = s0 + z1 * 100.0;
        graph.guards_.denominators_.push_back(denom.slot_);
        const auto deg = Min(one, Max(zero, (denom - 95.0) / 20.0));
        graph.guards_.degrees_.push_back(deg.slot_);
        const auto payoff = (deg * (spot - 90.0) + (one - deg) * (spot / denom)) * Exp(rate * -0.5);
        graph.root_ = payoff.slot_;
        return graph;
    }

    std::vector<AAD::Jit::Pack_> MakeBatchNormals(size_t packs) {
        std::vector<AAD::Jit::Pack_> normals(packs * 2);
        for (size_t p = 0; p < packs; ++p)
            for (size_t lane = 0; lane < 4; ++lane) {
                const double t = 0.05 * static_cast<double>(p * 4 + lane) - 1.5;
                normals[p * 2][lane] = 0.35 * std::sin(t);
                normals[p * 2 + 1][lane] = 0.25 * std::cos(1.3 * t);
            }
        return normals;
    }

    void PrepareBatchSpace(const AAD::Jit::Graph_& graph, const AAD::Jit::Kernel_& kernel, std::vector<AAD::Jit::Pack_>* space) {
        space->assign(kernel.workspacePacks_, AAD::Jit::Pack_{});
        (*space)[0].fill(100.0);
        (*space)[1].fill(0.03);
        kernel.Prepare(space->data());
        auto* adj = space->data() + kernel.primalPacks_;
        adj[graph.active_].fill(1.0);
        for (size_t i = 0; i < graph.active_; ++i)
            adj[i].fill(0.0);
    }

    void RunSinglePackReference(const AAD::Jit::Graph_& graph,
                                const AAD::Jit::Kernel_& kernel,
                                const std::vector<AAD::Jit::Pack_>& normals,
                                size_t packs,
                                AAD::Jit::Pack_* refPayoff,
                                std::array<AAD::Jit::Pack_, 2>* refGrad) {
        std::vector<AAD::Jit::Pack_> refSpace(kernel.workspacePacks_);
        auto* refAdj = refSpace.data() + kernel.primalPacks_;
        refSpace[0].fill(100.0);
        refSpace[1].fill(0.03);
        kernel.Prepare(refSpace.data());
        refAdj[graph.Seed()].fill(1.0);
        refPayoff->fill(0.0);
        (*refGrad)[0].fill(0.0);
        (*refGrad)[1].fill(0.0);
        for (size_t p = 0; p < packs; ++p) {
            refSpace[2] = normals[p * 2];
            refSpace[3] = normals[p * 2 + 1];
            kernel.run_(refSpace.data());
            ASSERT_NO_THROW(kernel.Validate(refSpace.data(), 4));
            for (size_t lane = 0; lane < 4; ++lane) {
                (*refPayoff)[lane] += refSpace[kernel.payoff_][lane];
                (*refGrad)[0][lane] += refAdj[0][lane];
                (*refGrad)[1][lane] += refAdj[1][lane];
            }
        }
    }

    void CheckBatchGuardFailure(const AAD::Jit::Graph_& graph,
                                const AAD::Jit::Kernel_& kernel,
                                const std::vector<AAD::Jit::Pack_>& normals,
                                size_t packs,
                                size_t packIndex,
                                size_t dimIndex,
                                size_t lane,
                                double value,
                                const char* expectedReason) {
        SCOPED_TRACE(expectedReason);
        std::vector<AAD::Jit::Pack_> space;
        PrepareBatchSpace(graph, kernel, &space);
        auto badNormals = normals;
        badNormals[packIndex * 2 + dimIndex][lane] = value;
        AAD::Jit::Pack_ payoffAcc{};
        payoffAcc.fill(0.0);
        ASSERT_EQ(kernel.runBatch_(space.data(), badNormals.data(), packs, &payoffAcc), packIndex + 1);
        try {
            kernel.Validate(space.data(), 4);
            FAIL() << "Expected Validate() to reject failing pack";
        } catch (const AAD::Jit::Unsupported_& err) {
            ASSERT_STREQ(err.reason_, expectedReason);
        }
    }

    void CheckNonFinitePayoffGuard() {
        using namespace AAD::Jit;
        Graph_ payGraph{1, 1};
        payGraph.root_ = (payGraph.Input(0) * Exp(payGraph.Input(1))).slot_;
        const auto pk = Compile(payGraph);
        std::vector<Pack_> ps(pk.workspacePacks_);
        auto* padj = ps.data() + pk.primalPacks_;
        ps[0].fill(1.0);
        pk.Prepare(ps.data());
        padj[payGraph.active_].fill(1.0);
        padj[0].fill(0.0);
        std::vector<Pack_> pn(4);
        for (auto& pack : pn)
            pack.fill(0.0);
        pn[2][1] = 800.0;
        Pack_ pacc{};
        pacc.fill(0.0);
        ASSERT_EQ(pk.runBatch_(ps.data(), pn.data(), 4, &pacc), 3U);
        try {
            pk.Validate(ps.data(), 4);
            FAIL() << "Expected Validate() to reject non-finite payoff";
        } catch (const Unsupported_& err) {
            ASSERT_STREQ(err.reason_, "Non-finite JIT payoff");
        }
    }

    void CheckTrivialRootBatchAndSingle(bool rawTrivial) {
        using namespace AAD::Jit;
        Graph_ trivial{2, 1};
        const auto x = trivial.Input(0);
        trivial.root_ = rawTrivial ? x.slot_ : (x * 1.0 + 0.0).slot_;
        const auto tk = Compile(trivial);
        std::vector<Pack_> ts(tk.workspacePacks_);
        auto* tadj = ts.data() + tk.primalPacks_;
        ts[0].fill(3.5);
        ts[1].fill(9.0);
        tk.Prepare(ts.data());
        tadj[trivial.Seed()].fill(2.0);
        tk.run_(ts.data());
        for (size_t lane = 0; lane < 4; ++lane) {
            ASSERT_DOUBLE_EQ(ts[tk.payoff_][lane], 3.5);
            ASSERT_DOUBLE_EQ(tadj[0][lane], 2.0);
            ASSERT_DOUBLE_EQ(tadj[1][lane], 0.0);
        }
        tadj[trivial.active_].fill(1.0);
        tadj[0].fill(0.0);
        tadj[1].fill(0.0);
        Pack_ tacc{};
        tacc.fill(0.0);
        std::vector<Pack_> tn(5);
        ASSERT_EQ(tk.runBatch_(ts.data(), tn.data(), 5, &tacc), 0U);
        for (size_t lane = 0; lane < 4; ++lane) {
            ASSERT_DOUBLE_EQ(tacc[lane], 17.5);
            ASSERT_DOUBLE_EQ(tadj[0][lane], 5.0);
            ASSERT_DOUBLE_EQ(tadj[1][lane], 0.0);
        }
    }
} // namespace

TEST(AadEngineTest, TestJitBatchedOuterLoopMatchesSinglePackAndReportsFailingPack) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    constexpr size_t PACKS = 16;
    const auto graph = MakeGuardedBatchGraph();
    const auto kernel = Compile(graph);
    const auto normals = MakeBatchNormals(PACKS);

    std::vector<Pack_> batchSpace;
    PrepareBatchSpace(graph, kernel, &batchSpace);
    auto* batchAdj = batchSpace.data() + kernel.primalPacks_;
    Pack_ payoffAcc{};
    payoffAcc.fill(0.0);
    ASSERT_EQ(kernel.runBatch_(batchSpace.data(), normals.data(), 0, &payoffAcc), 0U);
    ASSERT_EQ(payoffAcc[0], 0.0);
    ASSERT_EQ(batchAdj[0][0], 0.0);
    ASSERT_EQ(kernel.runBatch_(batchSpace.data(), normals.data(), PACKS, &payoffAcc), 0U);

    Pack_ refPayoff{};
    std::array<Pack_, 2> refGrad{};
    ASSERT_NO_FATAL_FAILURE(RunSinglePackReference(graph, kernel, normals, PACKS, &refPayoff, &refGrad));
    for (size_t lane = 0; lane < 4; ++lane) {
        ASSERT_NEAR(payoffAcc[lane], refPayoff[lane], 1e-12) << lane;
        ASSERT_NEAR(batchAdj[0][lane], refGrad[0][lane], 1e-12) << lane;
        ASSERT_NEAR(batchAdj[1][lane], refGrad[1][lane], 1e-12) << lane;
    }

    ASSERT_NO_FATAL_FAILURE(
        CheckBatchGuardFailure(graph, kernel, normals, PACKS, 5, 0, 2, std::numeric_limits<double>::infinity(), "Non-finite model path"));
    ASSERT_NO_FATAL_FAILURE(CheckBatchGuardFailure(graph, kernel, normals, PACKS, 5, 1, 1, -1.0, "Invalid division"));
    ASSERT_NO_FATAL_FAILURE(
        CheckBatchGuardFailure(graph, kernel, normals, PACKS, 5, 1, 3, (-5.0 + 10.0 * Dal::EPSILON) / 100.0, "Branch near smoothing boundary"));
    ASSERT_NO_FATAL_FAILURE(CheckNonFinitePayoffGuard());
    ASSERT_NO_FATAL_FAILURE(CheckTrivialRootBatchAndSingle(true));
    ASSERT_NO_FATAL_FAILURE(CheckTrivialRootBatchAndSingle(false));
}

TEST(AadEngineTest, TestJitKernelsPreserveLiveFloatingStateAcrossCalls) {
    using namespace AAD::Jit;
    if (!Available())
        GTEST_SKIP();
    // Hold live floating-point values across Tier 1 (including cold exp/log fallback) and Tier 2 kernels.
    double live0 = 1.125, live1 = -2.375, live2 = 3.625, live3 = -4.875;
    double live4 = 5.0625, live5 = -6.1875, live6 = 7.3125, live7 = -8.4375;
    double live8 = 9.5625, live9 = -10.6875, live10 = 11.8125, live11 = -12.9375;

    const auto graph = MakeGuardedBatchGraph();
    const auto kernel = Compile(graph);
    const auto normals = MakeBatchNormals(4);
    std::vector<Pack_> space;
    PrepareBatchSpace(graph, kernel, &space);
    Pack_ acc{};
    acc.fill(0.0);
    ASSERT_EQ(kernel.runBatch_(space.data(), normals.data(), 4, &acc), 0U);

    // Exercise cold scalar exp/log fallback inside run_ as well.
    Graph_ fallbackGraph{1, 1};
    fallbackGraph.root_ = (Exp(fallbackGraph.Input(0) + fallbackGraph.Input(1)) + Log(fallbackGraph.Input(0))).slot_;
    const auto fk = Compile(fallbackGraph);
    std::vector<Pack_> fspace(fk.workspacePacks_);
    fspace[0].fill(2.0);
    fk.Prepare(fspace.data());
    fspace[1] = {-720.0, 0.0, 1.0, 710.0};
    fspace[fk.primalPacks_ + fallbackGraph.Seed()].fill(1.0);
    fk.run_(fspace.data());
    ASSERT_TRUE(std::isinf(fspace[fk.payoff_][3]));

    // Exercise Tier 2 vector sweep (width 16 touches YMM6) and second-order Dual/Visit kernels.
    const AAD::EngineScope_ jitScope("JIT");
    Dal::Matrix_<> dirs(2, 2, 0.0);
    dirs(0, 0) = dirs(1, 1) = 1.0;
    const auto so = AAD::EvaluateSecondOrder([](const auto& x) -> AAD::SecondOrderNumber_ { return x[0] * x[0] * x[1]; }, {2.0, 3.0}, dirs);
    const auto sh = AAD::EvaluateSharedSecondOrder([](const auto& x) { return x[0] * x[0] * x[1]; }, {2.0, 3.0}, dirs);
    ASSERT_DOUBLE_EQ(so.Gradient()[0], 12.0);
    ASSERT_DOUBLE_EQ(sh.Gradient()[0], 12.0);

    ASSERT_DOUBLE_EQ(live0, 1.125);
    ASSERT_DOUBLE_EQ(live1, -2.375);
    ASSERT_DOUBLE_EQ(live2, 3.625);
    ASSERT_DOUBLE_EQ(live3, -4.875);
    ASSERT_DOUBLE_EQ(live4, 5.0625);
    ASSERT_DOUBLE_EQ(live5, -6.1875);
    ASSERT_DOUBLE_EQ(live6, 7.3125);
    ASSERT_DOUBLE_EQ(live7, -8.4375);
    ASSERT_DOUBLE_EQ(live8, 9.5625);
    ASSERT_DOUBLE_EQ(live9, -10.6875);
    ASSERT_DOUBLE_EQ(live10, 11.8125);
    ASSERT_DOUBLE_EQ(live11, -12.9375);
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
    for (size_t lanes : {size_t{1}, size_t{2}, size_t{3}}) {
        SCOPED_TRACE(lanes);
        check([lanes] { return AAD::Jit::ResolveSharedForward(lanes); });
        check([lanes] { return AAD::Jit::ResolveSharedReverse(lanes); });
    }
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

TEST(AadEngineTest, TestDualKernelReturnsResumePairOnThreshold) {
    if (!AAD::JitAvailable())
        GTEST_SKIP();
    const AAD::EngineScope_ selection("JIT");
    const auto kernel = AAD::Jit::ResolveDual();
    ASSERT_NE(kernel, nullptr);
    const std::uint32_t statements[2]{2U, 5U};
    const std::uint32_t targets[5]{0U, 0U, 2U, 1U, 2U};
    const double weights[10]{3.0, 1.0, 3.0, 1.0, 1.0, 0.0, 0x1p30, 0.0, 1.0, 0.0};
    double adjoints[8]{0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0};
    const AAD::Jit::DualArgs_ args{statements, 2U, weights, targets, adjoints, adjoints + 8};
    const auto resume = kernel(&args);
    ASSERT_EQ(resume >> 32, 2ULL);
    ASSERT_EQ(resume & 0xffffffffULL, 3ULL);
    ASSERT_DOUBLE_EQ(adjoints[4], 1.0);
    ASSERT_DOUBLE_EQ(adjoints[5], 0.0);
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
