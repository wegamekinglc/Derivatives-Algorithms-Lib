#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string_view>

#include <dal/platform/platform.hpp>
#include <dal/math/buffercapacity.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/pde/pdegrid.hpp>
#include <dal/math/pde/thetascheme.hpp>
#include <dal/protocol/optiontype.hpp>
#include <dal/utilities/exceptions.hpp>

using namespace Dal;
using namespace Dal::PDE;

namespace {
    constexpr double kRate = 0.05;
    constexpr double kDiv = 0.03;
    constexpr double kVol = 0.15;
    constexpr double kStrike = 120.0;
    constexpr double kSpot = 100.0;
    constexpr double kT = 3.0;
    constexpr double kMaxX = 500.0;

    struct BlackScholesPde_ {
        CoordinateVector_ x;
        Vector_<CoordinateVector_> grids;
        Vector_<> loc;
        Handle_<ScalarCoeff_> disc;
        Handle_<VectorCoeff_> mu;
        Handle_<MatrixCoeff_> var;

        explicit BlackScholesPde_(int n)
            : x(MakeUniformGrid(0.0, kMaxX, n)), grids(1, x), loc(GridLocations(x)), disc(NewConstCoeff(kRate)),
              mu(NewVectorCoeff([](double s) { return (kRate - kDiv) * s; })), var(NewMatrixCoeff([](double s) { return kVol * kVol * s * s; })) {}
    };

    Vector_<std::shared_ptr<Cube_<>>> TerminalCallValue(const Vector_<>& loc) {
        Vector_<std::shared_ptr<Cube_<>>> vals(1, std::make_shared<Cube_<>>(1, 1, static_cast<int>(loc.size())));
        for (int k = 0; k < static_cast<int>(loc.size()); ++k)
            (*vals[0])(0, 0, k) = std::max(loc[k] - kStrike, 0.0);
        return vals;
    }

    void ApplyBoundary(Vector_<std::shared_ptr<Cube_<>>>* vals, int step, double dt) {
        const double tau = step * dt;
        (*(*vals)[0])(0, 0, 0) = 0.0;
        (*(*vals)[0])(0, 0, (*vals)[0]->SizeK() - 1) = kMaxX * std::exp(-kDiv * tau) - std::exp(-kRate * tau) * kStrike;
    }

    Vector_<std::shared_ptr<Cube_<>>> RollCall(const BlackScholesPde_& pde, double theta, int steps) {
        Vector_<std::shared_ptr<Cube_<>>> vals = TerminalCallValue(pde.loc);
        Vector_<std::shared_ptr<Cube_<>>> next(1, std::make_shared<Cube_<>>(1, 1, static_cast<int>(pde.loc.size())));
        ThetaScheme_ scheme(theta);
        const double dt = kT / steps;
        scheme.Prepare(dt, pde.grids, *pde.disc, *pde.mu, *pde.var);
        for (int n = 0; n < steps; ++n) {
            ApplyBoundary(&next, n + 1, dt);
            scheme(dt, pde.grids, vals, *pde.disc, *pde.mu, *pde.var, &next);
            vals.Swap(&next);
        }
        return vals;
    }

    int SpotIndex(const Vector_<>& loc) {
        for (int i = 0; i < static_cast<int>(loc.size()); ++i)
            if (loc[i] == kSpot)
                return i;
        THROW("spot must land exactly on the test grid");
    }

    using ValueLayers_ = Vector_<std::shared_ptr<Cube_<>>>;

    ValueLayers_ SingleLayer(const Vector_<>& values) {
        ValueLayers_ layers(1, std::make_shared<Cube_<>>(1, 1, static_cast<int>(values.size())));
        std::copy(values.begin(), values.end(), layers[0]->SliceBegin(0, 0));
        return layers;
    }

    Vector_<> LayerValues(const Cube_<>& layer) { return Vector_<>(layer.SliceBegin(0, 0), layer.SliceEnd(0, 0)); }

    void AssertNodeValues(const Vector_<>& actual, const Vector_<>& expected) {
        ASSERT_EQ(actual.size(), expected.size());
        for (size_t node = 0; node < expected.size(); ++node)
            ASSERT_DOUBLE_EQ(actual[node], expected[node]) << "node " << node;
    }

    struct FivePointPde_ {
        static constexpr int NODES = 5;
        const Vector_<CoordinateVector_> grids_{1, MakeUniformGrid(0.0, 4.0, NODES)};
        const Handle_<ScalarCoeff_> disc_{NewConstCoeff(0.0)};
        const Handle_<VectorCoeff_> mu_{NewConstCoeff(Vector_<>{0.0})};
        const Handle_<MatrixCoeff_> var_{NewConstCoeff(Matrix_<>(1, 1, 2.0))};
        const ValueLayers_ source_ = SingleLayer({2.0, 6.0, 14.0, 10.0, 18.0});

        void Prepare(ThetaScheme_* scheme, double dt, const ScalarCoeff_& disc) const { scheme->Prepare(dt, grids_, disc, *mu_, *var_); }

        Vector_<> Roll(const ThetaScheme_& scheme, double dt, const ScalarCoeff_& disc) const {
            ValueLayers_ target(1, nullptr);
            scheme(dt, grids_, source_, disc, *mu_, *var_, &target);
            return LayerValues(*target[0]);
        }
    };

    struct QuoteUnavailable_ : std::runtime_error {
        QuoteUnavailable_() : std::runtime_error("discount quote unavailable") {}
    };

    template <class E_ = Exception_, class R_> void AssertRollbackRejected(R_ roll) {
        const Vector_<> sentinel{-1.0, -2.0, -3.0, -4.0, -5.0};
        auto target = SingleLayer(sentinel);
        target.push_back(nullptr);
        const auto layer = target[0];
        ASSERT_THROW(roll(&target), E_);
        ASSERT_EQ(target.size(), 2U);
        ASSERT_EQ(target[0], layer);
        ASSERT_EQ(target[1], nullptr);
        AssertNodeValues(LayerValues(*target[0]), sentinel);
    }

    template <class P_> void AssertPrepareError(P_ prepare, std::string_view message) {
        try {
            prepare();
            FAIL() << "Expected Prepare to throw Dal::Exception_";
        } catch (const Exception_& error) {
            ASSERT_NE(std::string_view(error.what()).find(message), std::string_view::npos) << error.what();
        }
    }
} // namespace

TEST(ThetaSchemeTest, TestPrepareAndRollReuseSingleDecomposition) {
    BlackScholesPde_ pde(41);
    auto vals = TerminalCallValue(pde.loc);
    vals.push_back(std::make_shared<Cube_<>>(1, 1, static_cast<int>(pde.loc.size())));
    for (int k = 0; k < static_cast<int>(pde.loc.size()); ++k)
        (*vals[1])(0, 0, k) = (*vals[0])(0, 0, k) + 1.0;

    ThetaScheme_ scheme(0.5);
    const double dt = 0.01;
    scheme.Prepare(dt, pde.grids, *pde.disc, *pde.mu, *pde.var);
    ASSERT_EQ(scheme.Decompositions(), 1);

    for (int n = 0; n < 10; ++n)
        scheme(dt, pde.grids, vals, *pde.disc, *pde.mu, *pde.var, &vals);
    ASSERT_EQ(scheme.Decompositions(), 1);
    ASSERT_GT((*vals[0])(0, 0, pde.loc.size() / 2), 0.0);
}

TEST(ThetaSchemeTest, TestExplicitThetaSkipsDecomposition) {
    BlackScholesPde_ pde(41);
    auto vals = TerminalCallValue(pde.loc);
    ThetaScheme_ scheme(0.0);
    const double dt = 0.0001;
    scheme.Prepare(dt, pde.grids, *pde.disc, *pde.mu, *pde.var);
    ASSERT_EQ(scheme.Decompositions(), 0);
    scheme(dt, pde.grids, vals, *pde.disc, *pde.mu, *pde.var, &vals);
    ASSERT_EQ(scheme.Decompositions(), 0);
}

TEST(ThetaSchemeTest, TestExplicitRollFitsTwoScratchVectors) {
    constexpr int kNodes = 5;
    const Vector_<CoordinateVector_> grids(1, MakeUniformGrid(0.0, 4.0, kNodes));
    const Handle_<ScalarCoeff_> disc(NewConstCoeff(0.0));
    const Handle_<VectorCoeff_> mu(NewConstCoeff(Vector_<>{0.0}));
    const Handle_<MatrixCoeff_> var(NewConstCoeff(Matrix_<>(1, 1, 2.0)));

    Vector_<std::shared_ptr<Cube_<>>> source(1, std::make_shared<Cube_<>>(1, 1, kNodes));
    Vector_<std::shared_ptr<Cube_<>>> target(1, std::make_shared<Cube_<>>(1, 1, kNodes));
    const Vector_<> initial{2.0, 6.0, 14.0, 10.0, 18.0};
    const Vector_<> expected{-1.0, 7.0, 11.0, 13.0, 20.0};
    std::copy(initial.begin(), initial.end(), source[0]->SliceBegin(0, 0));
    (*target[0])(0, 0, 0) = expected.front();
    (*target[0])(0, 0, kNodes - 1) = expected.back();

    ThetaScheme_ scheme(0.0);
    const double dt = 0.25;
    scheme.Prepare(dt, grids, *disc, *mu, *var);
    BufferCapacityBudget_ budget(2 * kNodes * sizeof(double));
    {
        BufferCapacityScope_ scope(&budget);
        ASSERT_NO_THROW(scheme(dt, grids, source, *disc, *mu, *var, &target));
        ASSERT_EQ(budget.CapacityBytes(), 0);
    }
    for (int k = 0; k < kNodes; ++k)
        ASSERT_DOUBLE_EQ((*target[0])(0, 0, k), expected[k]);
}

TEST(ThetaSchemeTest, TestInPlaceAndOutOfPlaceRollsMatchBitwise) {
    BlackScholesPde_ pde(41);
    auto inPlace = TerminalCallValue(pde.loc);
    auto outSource = TerminalCallValue(pde.loc);
    Vector_<std::shared_ptr<Cube_<>>> outTarget(1, nullptr);

    ThetaScheme_ scheme(0.5);
    const double dt = 0.01;
    scheme.Prepare(dt, pde.grids, *pde.disc, *pde.mu, *pde.var);
    scheme(dt, pde.grids, inPlace, *pde.disc, *pde.mu, *pde.var, &inPlace);
    scheme(dt, pde.grids, outSource, *pde.disc, *pde.mu, *pde.var, &outTarget);

    ASSERT_NE(outTarget[0], nullptr);
    ASSERT_EQ(outTarget[0]->SizeI(), 1);
    ASSERT_EQ(outTarget[0]->SizeJ(), 1);
    ASSERT_EQ(outTarget[0]->SizeK(), static_cast<int>(pde.loc.size()));
    for (int k = 0; k < static_cast<int>(pde.loc.size()); ++k)
        ASSERT_DOUBLE_EQ((*inPlace[0])(0, 0, k), (*outTarget[0])(0, 0, k));
}

TEST(ThetaSchemeTest, TestCrankNicolsonUsesTargetBoundaryInImplicitHalfStep) {
    const CoordinateVector_ x = MakeUniformGrid(0.0, 2.0, 3);
    const Vector_<CoordinateVector_> grids(1, x);

    const Handle_<ScalarCoeff_> disc(NewConstCoeff(0.0));
    const Handle_<VectorCoeff_> mu(NewConstCoeff(Vector_<>{0.0}));
    Matrix_<> variance(1, 1);
    variance(0, 0) = 2.0;
    const Handle_<MatrixCoeff_> var(NewConstCoeff(variance));

    Vector_<std::shared_ptr<Cube_<>>> oldVals(1, std::make_shared<Cube_<>>(1, 1, 3));
    for (int k = 0; k < 3; ++k)
        (*oldVals[0])(0, 0, k) = 0.0;

    Vector_<std::shared_ptr<Cube_<>>> newVals(1, std::make_shared<Cube_<>>(1, 1, 3));
    (*newVals[0])(0, 0, 0) = 0.0;
    (*newVals[0])(0, 0, 1) = -999.0;
    (*newVals[0])(0, 0, 2) = 10.0;

    ThetaScheme_ scheme(0.5);
    const double dt = 0.1;
    scheme.Prepare(dt, grids, *disc, *mu, *var);
    scheme(dt, grids, oldVals, *disc, *mu, *var, &newVals);

    ASSERT_EQ((*newVals[0])(0, 0, 0), 0.0);
    ASSERT_EQ((*newVals[0])(0, 0, 2), 10.0);
    ASSERT_NEAR((*newVals[0])(0, 0, 1), 0.5 / 1.1, 1e-12);
}

TEST(ThetaSchemeTest, TestPreparedStateValidationThrowsOnStaleInputs) {
    BlackScholesPde_ pde(41);
    auto vals = TerminalCallValue(pde.loc);
    ThetaScheme_ scheme(0.5);
    const double dt = 0.01;

    ASSERT_THROW(scheme(dt, pde.grids, vals, *pde.disc, *pde.mu, *pde.var, &vals), Exception_);

    scheme.Prepare(dt, pde.grids, *pde.disc, *pde.mu, *pde.var);
    ASSERT_THROW(scheme(0.02, pde.grids, vals, *pde.disc, *pde.mu, *pde.var, &vals), Exception_);

    const Handle_<ScalarCoeff_> otherDisc(NewConstCoeff(kRate));
    ASSERT_THROW(scheme(dt, pde.grids, vals, *otherDisc, *pde.mu, *pde.var, &vals), Exception_);

    double mutableRate = kRate;
    const Handle_<ScalarCoeff_> timeDependentDisc(NewScalarCoeff([&](double) { return mutableRate; }));
    ThetaScheme_ guarded(0.5);
    guarded.Prepare(dt, pde.grids, *timeDependentDisc, *pde.mu, *pde.var);
    mutableRate = 0.07;
    ASSERT_THROW(guarded(dt, pde.grids, vals, *timeDependentDisc, *pde.mu, *pde.var, &vals), Exception_);
}

TEST(ThetaSchemeTest, TestFirstFailedPrepareLeavesSchemeUnprepared) {
    const FivePointPde_ pde;
    constexpr double DT = 0.125;
    bool quoteUnavailable = true;
    const Handle_<ScalarCoeff_> disc(NewScalarCoeff([&](double x) {
        if (quoteUnavailable && x == 1.0)
            throw QuoteUnavailable_();
        return 0.0;
    }));
    ThetaScheme_ scheme(0.0);
    ASSERT_THROW(pde.Prepare(&scheme, DT, *disc), QuoteUnavailable_);
    ASSERT_EQ(scheme.Decompositions(), 0);

    quoteUnavailable = false;
    AssertRollbackRejected([&](ValueLayers_* target) { scheme(DT, pde.grids_, pde.source_, *disc, *pde.mu_, *pde.var_, target); });
    pde.Prepare(&scheme, DT, *disc);
    AssertNodeValues(pde.Roll(scheme, DT, *disc), {2.0, 6.5, 12.5, 11.5, 18.0});
    ASSERT_EQ(scheme.Decompositions(), 0);
}

TEST(ThetaSchemeTest, TestFailedPrepareWithNewTimeStepPreservesPreviousState) {
    const FivePointPde_ pde;
    constexpr double PREPARED_DT = 0.25;
    constexpr double OTHER_DT = 0.125;
    bool quoteUnavailable = true;
    const Handle_<ScalarCoeff_> otherDisc(NewScalarCoeff([&](double x) {
        if (quoteUnavailable && x == 1.0)
            throw QuoteUnavailable_();
        return 0.0;
    }));
    ThetaScheme_ scheme(0.0);
    pde.Prepare(&scheme, PREPARED_DT, *pde.disc_);
    ASSERT_THROW(pde.Prepare(&scheme, OTHER_DT, *otherDisc), QuoteUnavailable_);
    ASSERT_EQ(scheme.Decompositions(), 0);

    quoteUnavailable = false;
    for (const ScalarCoeff_* disc : {otherDisc.get(), pde.disc_.get()})
        AssertRollbackRejected([&](ValueLayers_* target) { scheme(OTHER_DT, pde.grids_, pde.source_, *disc, *pde.mu_, *pde.var_, target); });

    ThetaScheme_ reference(0.0);
    pde.Prepare(&reference, PREPARED_DT, *pde.disc_);
    const auto expected = pde.Roll(reference, PREPARED_DT, *pde.disc_);
    AssertNodeValues(expected, {2.0, 7.0, 11.0, 13.0, 18.0});
    AssertNodeValues(pde.Roll(scheme, PREPARED_DT, *pde.disc_), expected);

    pde.Prepare(&scheme, OTHER_DT, *otherDisc);
    AssertNodeValues(pde.Roll(scheme, OTHER_DT, *otherDisc), {2.0, 6.5, 12.5, 11.5, 18.0});
    AssertRollbackRejected([&](ValueLayers_* target) { scheme(PREPARED_DT, pde.grids_, pde.source_, *pde.disc_, *pde.mu_, *pde.var_, target); });
    ASSERT_EQ(scheme.Decompositions(), 0);
}

TEST(ThetaSchemeTest, TestFailedPrepareWithSameTimeStepPreservesCoefficientIdentity) {
    const FivePointPde_ pde;
    constexpr double DT = 0.25;
    bool quoteUnavailable = true;
    double midpointDiscount = 0.0;
    const Handle_<ScalarCoeff_> otherDisc(NewScalarCoeff([&](double x) {
        if (quoteUnavailable && x == 1.0)
            throw QuoteUnavailable_();
        return x == 2.0 ? midpointDiscount : 0.0;
    }));
    ThetaScheme_ scheme(0.0);
    pde.Prepare(&scheme, DT, *pde.disc_);
    ASSERT_THROW(pde.Prepare(&scheme, DT, *otherDisc), QuoteUnavailable_);
    ASSERT_EQ(scheme.Decompositions(), 0);

    quoteUnavailable = false;
    AssertRollbackRejected([&](ValueLayers_* target) { scheme(DT, pde.grids_, pde.source_, *otherDisc, *pde.mu_, *pde.var_, target); });
    AssertNodeValues(pde.Roll(scheme, DT, *pde.disc_), {2.0, 7.0, 11.0, 13.0, 18.0});

    midpointDiscount = 1.0;
    pde.Prepare(&scheme, DT, *otherDisc);
    ThetaScheme_ reference(0.0);
    pde.Prepare(&reference, DT, *otherDisc);
    const auto expected = pde.Roll(reference, DT, *otherDisc);
    ASSERT_DOUBLE_EQ(expected[2], 7.5);
    AssertNodeValues(pde.Roll(scheme, DT, *otherDisc), expected);
    AssertRollbackRejected([&](ValueLayers_* target) { scheme(DT, pde.grids_, pde.source_, *pde.disc_, *pde.mu_, *pde.var_, target); });
    ASSERT_EQ(scheme.Decompositions(), 0);
}

TEST(ThetaSchemeTest, TestFailedPrepareWithSameInputsPreservesPreparedProbes) {
    const FivePointPde_ pde;
    constexpr double DT = 0.25;
    int unavailableNode = -1;
    double midpointDiscount = 0.0;
    const Handle_<ScalarCoeff_> disc(NewScalarCoeff([&](double x) {
        if (x == unavailableNode)
            throw QuoteUnavailable_();
        return x == 2.0 ? midpointDiscount : 0.0;
    }));
    ThetaScheme_ scheme(0.0);
    ThetaScheme_ reference(0.0);
    pde.Prepare(&scheme, DT, *disc);
    pde.Prepare(&reference, DT, *disc);
    const auto expected = pde.Roll(reference, DT, *disc);
    unavailableNode = 1;
    ASSERT_THROW(pde.Prepare(&scheme, DT, *disc), QuoteUnavailable_);

    unavailableNode = -1;
    AssertNodeValues(pde.Roll(scheme, DT, *disc), expected);
    const auto roll = [&](ValueLayers_* target) { scheme(DT, pde.grids_, pde.source_, *disc, *pde.mu_, *pde.var_, target); };
    midpointDiscount = 1.0;
    AssertRollbackRejected(roll);
    unavailableNode = 2;
    AssertRollbackRejected<QuoteUnavailable_>(roll);
    ASSERT_EQ(scheme.Decompositions(), 0);
}

TEST(ThetaSchemeTest, TestFailedPrepareWithZeroPivotPreservesBothOperators) {
    const FivePointPde_ pde;
    constexpr double DT = 0.25;
    double discountAtFirstInteriorNode = 0.0;
    const Handle_<ScalarCoeff_> disc(NewScalarCoeff([&](double x) { return x == 1.0 ? discountAtFirstInteriorNode : 0.0; }));
    ThetaScheme_ scheme(0.5);
    pde.Prepare(&scheme, DT, *disc);
    ASSERT_EQ(scheme.Decompositions(), 1);

    // The first interior pivot is zero, but all three coefficient probes retain their original values.
    discountAtFirstInteriorNode = -10.0;
    ASSERT_NO_FATAL_FAILURE(AssertPrepareError([&] { pde.Prepare(&scheme, DT, *disc); }, "Tri-diagonal decomposition failed"));
    ASSERT_EQ(scheme.Decompositions(), 1);

    discountAtFirstInteriorNode = 0.0;
    ThetaScheme_ reference(0.5);
    pde.Prepare(&reference, DT, *disc);
    const auto expected = pde.Roll(reference, DT, *disc);
    AssertNodeValues(pde.Roll(scheme, DT, *disc), expected);
    ASSERT_EQ(scheme.Decompositions(), 1);

    pde.Prepare(&scheme, DT, *disc);
    ASSERT_EQ(scheme.Decompositions(), 2);
    AssertNodeValues(pde.Roll(scheme, DT, *disc), expected);
    ASSERT_EQ(scheme.Decompositions(), 2);
}

TEST(ThetaSchemeTest, TestFailedPrepareWithCapacityLimitPreservesGridAndReleasesBuffers) {
    const FivePointPde_ pde;
    constexpr double DT = 0.25;
    const Vector_<CoordinateVector_> otherGrid(1, MakeUniformGrid(1.0, 5.0, FivePointPde_::NODES));
    ThetaScheme_ scheme(0.0);
    pde.Prepare(&scheme, DT, *pde.disc_);
    BufferCapacityBudget_ budget(FivePointPde_::NODES * sizeof(double));
    {
        BufferCapacityScope_ scope(&budget);
        const auto prepare = [&] { scheme.Prepare(DT, otherGrid, *pde.disc_, *pde.mu_, *pde.var_); };
        ASSERT_NO_FATAL_FAILURE(AssertPrepareError(prepare, "Scratch buffer capacity budget exceeded"));
        ASSERT_EQ(budget.CapacityBytes(), 0U);
    }
    ASSERT_EQ(scheme.Decompositions(), 0);

    ThetaScheme_ reference(0.0);
    pde.Prepare(&reference, DT, *pde.disc_);
    AssertNodeValues(pde.Roll(scheme, DT, *pde.disc_), pde.Roll(reference, DT, *pde.disc_));
    AssertRollbackRejected([&](ValueLayers_* target) { scheme(DT, otherGrid, pde.source_, *pde.disc_, *pde.mu_, *pde.var_, target); });
}

TEST(ThetaSchemeTest, TestCoefficientScratchPreservesEmptyAndZeroInitializedOutputs) {
    struct Advection_ : VectorCoeff_ {
        void Value(const Vector_<>& x, Vector_<>* value) const override {
            REQUIRE(value->empty(), "coefficient output must start empty");
            value->Resize(1);
            REQUIRE((*value)[0] == 0.0, "coefficient output must start zero initialized");
            if (x[0] == 0.0)
                (*value)[0] = 0.02;
        }
        Vector_<x_dep_t> XDependence() const override { return {x_dep_t(1)}; }
    } advection;

    BlackScholesPde_ pde(41);
    const Handle_<VectorCoeff_> reference(NewVectorCoeff([](double x) { return x == 0.0 ? 0.02 : 0.0; }));
    auto values = TerminalCallValue(pde.loc);
    auto expected = TerminalCallValue(pde.loc);
    ThetaScheme_ scheme(0.5);
    ThetaScheme_ referenceScheme(0.5);
    const double dt = 0.01;
    scheme.Prepare(dt, pde.grids, *pde.disc, advection, *pde.var);
    referenceScheme.Prepare(dt, pde.grids, *pde.disc, *reference, *pde.var);
    for (int i = 0; i < 3; ++i) {
        scheme(dt, pde.grids, values, *pde.disc, advection, *pde.var, &values);
        referenceScheme(dt, pde.grids, expected, *pde.disc, *reference, *pde.var, &expected);
        for (int k = 0; k < static_cast<int>(pde.loc.size()); ++k)
            ASSERT_DOUBLE_EQ((*values[0])(0, 0, k), (*expected[0])(0, 0, k));
    }
}

TEST(ThetaSchemeTest, TestCrankNicolsonEuropeanCallMatchesBlackPrice) {
    const int numX = 201;
    const int numT = 200;
    BlackScholesPde_ pde(numX);
    const auto vals = RollCall(pde, 0.5, numT);
    const int spotIndex = SpotIndex(pde.loc);
    const double calculated = (*vals[0])(0, 0, spotIndex);

    const double discounts = std::exp(-kRate * kT);
    const double fwd = std::exp((kRate - kDiv) * kT) * kSpot;
    const double volStd = std::sqrt(kT) * kVol;
    const double benchmark = discounts * Distribution::BlackOpt(fwd, volStd, kStrike, OptionType_::Value_::CALL);
    ASSERT_NEAR(calculated, benchmark, 0.05);
}
