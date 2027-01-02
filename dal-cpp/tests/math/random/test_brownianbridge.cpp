//
// Created by wegam on 2022/10/30.
//

#include <gtest/gtest.h>

#include <cmath>
#include <limits>

#include <dal/platform/platform.hpp>
#include <dal/math/operators.hpp>
#include <dal/math/random/brownianbridge.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/math/random/sobolbatch_internal.hpp>

using namespace Dal;

namespace {
    struct BridgeStreamMode_ {
        const char* name_;
        void (Random_::*fill_)(Vector_<>*);
        void (Random_::*seek_)(size_t);
    };

    std::unique_ptr<Random_> NewTestBridge(const char* engine, bool factorAware) {
        auto random = New(RNGType_(engine), 1024, 6, false);
        if (factorAware)
            return std::make_unique<FactorBrownianBridge_>(std::move(random), 2);
        return std::make_unique<BrownianBridge_>(std::move(random));
    }

    class FixedBridgeRandom_ : public Random_ {
        Vector_<> values_;

    public:
        explicit FixedBridgeRandom_(Vector_<> values) : values_(std::move(values)) {}
        void FillUniform(Vector_<>* deviates) override { *deviates = values_; }
        void FillNormal(Vector_<>* deviates) override { *deviates = values_; }
        void SkipTo(size_t) override {}
        [[nodiscard]] std::unique_ptr<Random_> Clone() const override { return std::make_unique<FixedBridgeRandom_>(*this); }
        [[nodiscard]] size_t NDim() const override { return values_.size(); }
    };
} // namespace

TEST(RandomTest, TestBridgePseudoSeekingMatchesSequentialPaths) {
    const BridgeStreamMode_ modes[] = {{"uniform", &Random_::FillUniform, &Random_::SkipTo},
                                       {"normal", &Random_::FillNormal, &Random_::SkipNormalTo}};
    for (const auto* engine : {"IRN", "MRG32"}) {
        for (const bool factorAware : {false, true}) {
            for (const auto& mode : modes) {
                auto skipped = NewTestBridge(engine, factorAware);
                Vector_<> expected, actual;
                for (size_t offset : {0, 1, 2, 17, 32, 3, 0}) {
                    auto replay = NewTestBridge(engine, factorAware);
                    for (size_t path = 0; path < offset; ++path)
                        (replay.get()->*mode.fill_)(&expected);
                    (skipped.get()->*mode.seek_)(offset);
                    for (int path = 0; path < 4; ++path) {
                        (replay.get()->*mode.fill_)(&expected);
                        (skipped.get()->*mode.fill_)(&actual);
                        ASSERT_EQ(actual, expected) << engine << "; factorAware=" << factorAware << "; mode=" << mode.name_ << "; offset=" << offset;
                    }
                }
            }
        }
    }
}

TEST(RandomTest, TestTwoStepBridgeReturnsOppositeIncrements) {
    const BrownianBridgeTransform_ bridge(2);
    Vector_<> increments;
    bridge.Apply({0., 1.}, &increments);

    const double midpoint = 1. / std::sqrt(2.);
    ASSERT_EQ(increments.size(), 2U);
    ASSERT_DOUBLE_EQ(increments[0], midpoint);
    ASSERT_DOUBLE_EQ(increments[1], -midpoint);
}

TEST(RandomTest, TestBrownBridgeFillNormal) {
    int ndim = 10;
    auto bw = std::make_unique<BrownianBridge_>(std::unique_ptr<Random_>(NewSobol(ndim, 1024)));
    int n_paths = pow(2, 24);
    Vector_<> deviates;

    Vector_<> means(ndim, 0.);
    Vector_<> vars(ndim, 0.);

    for (int i = 0; i < n_paths; ++i) {
        bw->FillNormal(&deviates);
        for (int j = 0; j < ndim; ++j) {
            means[j] += deviates[j];
            vars[j] += Square(deviates[j]);
        }
    }

    for (auto k = 0; k < ndim; ++k) {
        means[k] /= n_paths;
        vars[k] /= n_paths;
        ASSERT_NEAR(means[k], 0.0, 1e-3);
        ASSERT_NEAR(vars[k], 1.0, 1e-3);
    }
}

TEST(RandomTest, TestFactorBridgeUsesFactorMajorInputsAndTimeMajorOutputs) {
    BrownianBridge_ first(std::make_unique<FixedBridgeRandom_>(Vector_<>{0.4, -0.2, 0.7}));
    BrownianBridge_ second(std::make_unique<FixedBridgeRandom_>(Vector_<>{-0.3, 0.9, -0.5}));
    FactorBrownianBridge_ combined(std::make_unique<FixedBridgeRandom_>(Vector_<>{0.4, -0.2, 0.7, -0.3, 0.9, -0.5}), 2);
    Vector_<> firstOutput;
    Vector_<> secondOutput;
    Vector_<> combinedOutput;
    first.FillNormal(&firstOutput);
    second.FillNormal(&secondOutput);
    combined.FillNormal(&combinedOutput);
    ASSERT_EQ(combinedOutput.size(), 6);
    for (size_t step = 0; step < 3; ++step) {
        ASSERT_DOUBLE_EQ(combinedOutput[step * 2], firstOutput[step]);
        ASSERT_DOUBLE_EQ(combinedOutput[step * 2 + 1], secondOutput[step]);
    }
    auto copy = combined.Clone();
    Vector_<> copyOutput;
    copy->FillNormal(&copyOutput);
    ASSERT_EQ(copyOutput, combinedOutput);
    FactorBrownianBridge_ oneFactor(std::make_unique<FixedBridgeRandom_>(Vector_<>{0.4, -0.2, 0.7}), 1);
    oneFactor.FillNormal(&copyOutput);
    ASSERT_EQ(copyOutput, firstOutput);
    ASSERT_THROW((FactorBrownianBridge_(std::make_unique<FixedBridgeRandom_>(Vector_<>{0.1, 0.2, 0.3}), 2)), Exception_);
}

TEST(RandomTest, TestFactorBridgeSobolSkipMatchesSequentialPaths) {
    FactorBrownianBridge_ sequential(std::unique_ptr<Random_>(NewSobol(6, 0)), 2);
    FactorBrownianBridge_ skipped(std::unique_ptr<Random_>(NewSobol(6, 0)), 2);
    Vector_<> expected;
    Vector_<> actual;
    for (size_t path = 0; path < 18; ++path)
        sequential.FillNormal(&expected);
    skipped.SkipTo(17);
    skipped.FillNormal(&actual);
    ASSERT_EQ(actual, expected);
}

namespace {
    std::unique_ptr<Random_> MakeBridgeForPackTest(bool useSobol, bool shifted, bool precise, size_t nSteps, size_t nFactors) {
        const size_t dim = nSteps * nFactors;
        std::unique_ptr<Random_> inner;
        if (useSobol) {
            constexpr uint64_t KEY = 0x51a7b3c9d1e2f304ULL;
            inner = shifted ? NewDigitallyShiftedSobol(static_cast<int>(dim), 2048, KEY, precise, precise)
                            : NewSobol(static_cast<int>(dim), 2048, precise, precise);
        } else {
            inner = New(RNGType_("MRG32"), 1024, dim, precise);
        }
        if (nFactors > 1)
            return std::make_unique<FactorBrownianBridge_>(std::move(inner), nFactors);
        return std::make_unique<BrownianBridge_>(std::move(inner));
    }

    void CheckBridgeNormalPacksCase(bool useSobol, bool shifted, bool precise, size_t nSteps, size_t nFactors, size_t nPacks) {
        auto batched = MakeBridgeForPackTest(useSobol, shifted, precise, nSteps, nFactors);
        auto scalar = MakeBridgeForPackTest(useSobol, shifted, precise, nSteps, nFactors);
        const size_t dim = nSteps * nFactors;
        Vector_<> buf(nPacks * dim * 4);
        ASSERT_TRUE(Detail::TryFillNormalPacks(batched.get(), buf.data(), nPacks));
        Vector_<> draw(dim);
        for (size_t pack = 0; pack < nPacks; ++pack) {
            for (size_t lane = 0; lane < 4; ++lane) {
                scalar->FillNormal(&draw);
                for (size_t k = 0; k < dim; ++k)
                    ASSERT_NEAR(buf[(pack * dim + k) * 4 + lane], draw[k], 1e-13);
            }
        }
        auto cloned = batched->Clone();
        Vector_<> nextBatched, nextScalar, nextClone;
        batched->FillNormal(&nextBatched);
        scalar->FillNormal(&nextScalar);
        cloned->FillNormal(&nextClone);
        ASSERT_EQ(nextBatched, nextScalar);
        ASSERT_EQ(nextClone, nextScalar);
    }

    void CheckBridgeNormalPacks8Case(bool useSobol, bool shifted, bool precise, size_t nSteps, size_t nFactors, size_t nPacks) {
        auto batched = MakeBridgeForPackTest(useSobol, shifted, precise, nSteps, nFactors);
        auto scalar = MakeBridgeForPackTest(useSobol, shifted, precise, nSteps, nFactors);
        const size_t dim = nSteps * nFactors;
        Vector_<> buf(nPacks * dim * 8);
        ASSERT_TRUE(Detail::TryFillNormalPacks8(batched.get(), buf.data(), nPacks));
        Vector_<> draw(dim);
        for (size_t pack = 0; pack < nPacks; ++pack) {
            for (size_t lane = 0; lane < 8; ++lane) {
                scalar->FillNormal(&draw);
                for (size_t k = 0; k < dim; ++k)
                    ASSERT_NEAR(buf[(pack * dim + k) * 8 + lane], draw[k], 1e-13);
            }
        }
        auto cloned = batched->Clone();
        Vector_<> nextBatched, nextScalar, nextClone;
        batched->FillNormal(&nextBatched);
        scalar->FillNormal(&nextScalar);
        cloned->FillNormal(&nextClone);
        ASSERT_EQ(nextBatched, nextScalar);
        ASSERT_EQ(nextClone, nextScalar);
    }

    void CheckBridgePackRejectionAndExhaustion() {
        for (const bool factor : {false, true}) {
            auto irnBatched = NewTestBridge("IRN", factor);
            auto irnScalar = NewTestBridge("IRN", factor);
            const size_t dim = irnBatched->NDim();
            Vector_<> buf4(dim * 4);
            ASSERT_TRUE(Detail::TryFillNormalPacks(irnBatched.get(), buf4.data(), 1));
            Vector_<> draw(dim);
            for (size_t lane = 0; lane < 4; ++lane) {
                irnScalar->FillNormal(&draw);
                for (size_t k = 0; k < dim; ++k)
                    ASSERT_NEAR(buf4[k * 4 + lane], draw[k], 1e-13);
            }
            Vector_<> buf8(dim * 8);
            ASSERT_TRUE(Detail::TryFillNormalPacks8(irnBatched.get(), buf8.data(), 1));
            for (size_t lane = 0; lane < 8; ++lane) {
                irnScalar->FillNormal(&draw);
                for (size_t k = 0; k < dim; ++k)
                    ASSERT_NEAR(buf8[k * 8 + lane], draw[k], 1e-13);
            }
        }
        Vector_<> tmp(48);
        auto sobolBridge = MakeBridgeForPackTest(true, false, false, 4, 1);
        ASSERT_FALSE(Detail::TryFillNormalPacks(sobolBridge.get(), tmp.data(), 0));
        ASSERT_FALSE(Detail::TryFillNormalPacks8(sobolBridge.get(), tmp.data(), 0));
        const size_t maximum = std::numeric_limits<uint32_t>::max();
        BrownianBridge_ nearEnd(std::unique_ptr<Random_>(NewSobol(2, maximum - 2)));
        Vector_<> sentinel(16, 7.0);
        try {
            Detail::TryFillNormalPacks(&nearEnd, sentinel.data(), 1);
            FAIL() << "Expected bridged Sobol exhaustion";
        } catch (const Exception_& error) {
            ASSERT_NE(String_(error.what()).find("RandomSequenceExhausted"), String_::npos);
        }
        try {
            Detail::TryFillNormalPacks8(&nearEnd, sentinel.data(), 1);
            FAIL() << "Expected bridged Sobol 8-lane exhaustion";
        } catch (const Exception_& error) {
            ASSERT_NE(String_(error.what()).find("RandomSequenceExhausted"), String_::npos);
        }
        ASSERT_EQ(sentinel, Vector_<>(16, 7.0));
    }
} // namespace

TEST(RandomTest, TestBridgeBatchedNormalPacksMatchScalarDraws) {
    for (const bool precise : {false, true}) {
        for (const size_t nSteps : {size_t{1}, size_t{4}, size_t{10}, size_t{12}}) {
            for (const size_t nPacks : {size_t{1}, size_t{4}}) {
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacksCase(true, false, precise, nSteps, 1, nPacks));
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacksCase(true, true, precise, nSteps, 2, nPacks));
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacksCase(false, false, precise, nSteps, 1, nPacks));
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacksCase(false, false, precise, nSteps, 3, nPacks));
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacks8Case(true, false, precise, nSteps, 1, nPacks));
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacks8Case(true, true, precise, nSteps, 2, nPacks));
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacks8Case(false, false, precise, nSteps, 1, nPacks));
                ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacks8Case(false, false, precise, nSteps, 3, nPacks));
            }
        }
    }
    ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacksCase(true, false, false, 52, 1, 8));
    ASSERT_NO_FATAL_FAILURE(CheckBridgeNormalPacks8Case(true, false, false, 52, 1, 8));
    ASSERT_NO_FATAL_FAILURE(CheckBridgePackRejectionAndExhaustion());
}
