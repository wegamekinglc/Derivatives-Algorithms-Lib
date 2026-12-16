#include <gtest/gtest.h>

#include <cmath>
#include <type_traits>

#include <dal/platform/platform.hpp>

#include <dal/math/aad/recording.hpp>
#include <dal/model/gsr.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/json.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28);
    const Date_ EXPIRY(2027, 9, 28);
    constexpr double SIGMA = .0015;
    constexpr double RATE_VOL = .012;
    constexpr double ACCRUAL = 91. / 360.;
    constexpr double YEARS = 91. / 365.;
    const String_ TERM = "IR[USD,LIBOR_3M_LCH,2027-09-28]";
    const String_ OTHER = "IR[USD,LIBOR_6M_LCH,2027-09-28]";
    const String_ SWAP = "IR[USD,SWAP,1Y,2027-09-28]";

    Handle_<MultiFactorGSRModelData_> Gaussian(double sigma, double rho, double loading = 0.) {
        Matrix_<> projection(2, 2, 0.);
        projection(0, 1) = -.108;
        projection(1, 1) = -.12;
        const Handle_<GSRCurveData_> curve(
            new GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(1095)}, {0., -.09}, {"3M", "6M"}, projection));
        Matrix_<> g(2, 1, RATE_VOL), h(2, 1, 1.), correlation(2, 2, rho);
        g(1, 0) = sigma;
        h(1, 0) = loading;
        correlation(0, 0) = correlation(1, 1) = 1.;
        const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", {"ois", "basis"}, {TODAY}, g, {TODAY}, h, correlation));
        return Handle_<MultiFactorGSRModelData_>(new MultiFactorGSRModelData_("rates", curve, vol));
    }

    GSRBasisModelData_ Basis(double sigma, double rho) { return GSRBasisModelData_("basis", Gaussian(sigma, rho), {"3M"}, {"basis"}); }

    AAD::Sample_<> Sample(AAD::GSR_<>* model, double rateShock, double basisShock) {
        Vector_<AAD::SampleDef_> definitions(1);
        definitions[0].indexNames_ = {TERM, OTHER, SWAP, "IR[USD,DF,2027-12-28]"};
        definitions[0].discountMats_ = {1. + YEARS};
        model->Allocate({1.}, definitions);
        model->Init({1.}, definitions);
        AAD::Scenario_<> path;
        AAD::AllocatePath(definitions, path);
        model->GeneratePath({rateShock, basisShock}, &path);
        return path[0];
    }
} // namespace

TEST(GSRBasisTest, TestIndependentShockMovesOnlySelectedForwardsAndSwap) {
    AAD::GSR_<> model(Basis(SIGMA, 0.));
    const auto down = Sample(&model, .4, -1.);
    const auto up = Sample(&model, .4, 1.);
    ASSERT_NEAR((1. + ACCRUAL * up.observations_[0]) / (1. + ACCRUAL * down.observations_[0]), std::exp(2. * SIGMA), 1.e-12);
    ASSERT_GT(up.observations_[2], down.observations_[2]);
    ASSERT_DOUBLE_EQ(up.observations_[1], down.observations_[1]);
    ASSERT_DOUBLE_EQ(up.observations_[3], down.observations_[3]);
    ASSERT_DOUBLE_EQ(up.discounts_[0], down.discounts_[0]);
    ASSERT_DOUBLE_EQ(up.numeraire_, down.numeraire_);
}

TEST(GSRBasisTest, TestZeroVolatilityMatchesOrdinaryGsrForEverySample) {
    const auto data = Basis(0., -.4);
    AAD::GSR_<> model(data), original(*data.gaussian_);
    for (double z : {-.8, 0., .3}) {
        const auto actual = Sample(&model, z, .6);
        const auto expected = Sample(&original, z, .6);
        ASSERT_EQ(actual.observations_, expected.observations_);
        ASSERT_EQ(actual.discounts_, expected.discounts_);
        ASSERT_DOUBLE_EQ(actual.numeraire_, expected.numeraire_);
    }
}

TEST(GSRBasisTest, TestEndMeasurePreservesForwardAndPricesSecondMoment) {
    const double r = std::sqrt(10.);
    const double nodes[] = {0., -std::sqrt(5. - r), std::sqrt(5. - r), -std::sqrt(5. + r), std::sqrt(5. + r)};
    const double weights[] = {8. / 15., (7. + 2. * r) / 60., (7. + 2. * r) / 60., (7. - 2. * r) / 60., (7. - 2. * r) / 60.};
    const double df = std::exp(-.03 * (1. + 93. / 365.));
    const double growth = std::exp(.036 * YEARS);
    for (double rho : {-1., -.4, 0., .6, 1.}) {
        AAD::GSR_<> model(Basis(SIGMA, rho));
        Vector_<AAD::SampleDef_> definitions(1);
        definitions[0].indexNames_ = {"IR[USD,LIBOR_3M_LCH,2027-09-30]", "IR[USD,DF,2027-09-30]"};
        definitions[0].discountMats_ = {1. + 93. / 365.};
        model.Allocate({1.}, definitions);
        model.Init({1.}, definitions);
        AAD::Scenario_<> path;
        AAD::AllocatePath(definitions, path);
        double first = 0., second = 0., startBond = 0.;
        for (size_t i = 0; i < 5; ++i)
            for (size_t j = 0; j < 5; ++j) {
                model.GeneratePath({nodes[i], nodes[j]}, &path);
                const double factor = 1. + ACCRUAL * path[0].observations_[0];
                const double weight = weights[i] * weights[j] / path[0].numeraire_;
                first += weight * path[0].discounts_[0] * factor;
                second += weight * path[0].discounts_[0] * factor * factor;
                startBond += weight * path[0].observations_[1];
            }
        const double ois = RATE_VOL * YEARS;
        const double variance = ois * ois + SIGMA * SIGMA + 2. * rho * ois * SIGMA;
        ASSERT_NEAR(startBond, std::exp(-.03 * (1. + 2. / 365.)), 1.e-12);
        ASSERT_NEAR(first, df * growth, 1.e-12) << rho;
        ASSERT_NEAR(second, df * growth * growth * std::exp(variance), 1.e-12) << rho;
    }
}

TEST(GSRBasisTest, TestRejectsInvalidOrAmbiguousMappings) {
    const auto model = Gaussian(SIGMA, .2);
    ASSERT_THROW(GSRBasisModelData_("", {}, {"3M"}, {"basis"}), Exception_);
    ASSERT_THROW(GSRBasisModelData_("", model, {}, {}), Exception_);
    ASSERT_THROW(GSRBasisModelData_("", model, {"3M"}, {}), Exception_);
    ASSERT_THROW(GSRBasisModelData_("", model, {"1M"}, {"basis"}), Exception_);
    ASSERT_THROW(GSRBasisModelData_("", model, {"3M"}, {"unknown"}), Exception_);
    ASSERT_THROW(GSRBasisModelData_("", model, {"3M", "6M"}, {"basis", "BASIS"}), Exception_);
    ASSERT_THROW(GSRBasisModelData_("", model, {"3M", "Quarterly"}, {"basis", "ois"}), Exception_);
    ASSERT_THROW(GSRBasisModelData_("", Gaussian(SIGMA, .2, .1), {"3M"}, {"basis"}), Exception_);
    AAD::GSR_<> basis(Basis(SIGMA, .2));
    const Vector_<AAD::SampleDef_> defs(1);
    basis.Allocate({1.}, defs);
    ASSERT_THROW(basis.InitHybrid({1.}, defs), Exception_);
    ASSERT_THROW(basis.InitHJM({1.}, defs), Exception_);
}

TEST(GSRBasisTest, TestBasisAloneDoesNotMakeNumeraireStochastic) {
    AAD::GSR_<> model(Basis(SIGMA, .3));
    ASSERT_FALSE(model.NumeraireIsDeterministic());
    ASSERT_EQ(model.ParameterLabels().size(), 6U);
    ASSERT_EQ(model.ParameterLabels()[3], "g:ois:2026-09-28");
    *model.Parameters()[3] = 0.;
    ASSERT_TRUE(model.NumeraireIsDeterministic());
}

TEST(GSRBasisTest, TestArchivedScriptAndModelRetainPriceAndBasisRisk) {
    const Script::ScriptProductData_ source("basis", {Cell_(EXPIRY)},
                                            {"X = 1 + (91 / 360) * FIX(" + TERM + ") PAY PAYS (X - 1.009) * (X - 1.009) ON 2027-12-28"});
    const auto script = handle_cast<Script::ScriptProductData_>(JSON::ReadString(JSON::WriteString(source), false));
    Script::ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    constexpr int PATHS = 8192;
    const auto data = [](double sigma) { return handle_cast<ModelData_>(JSON::ReadString(JSON::WriteString(Basis(sigma, .4)), false)); };
    const auto restored = data(SIGMA);
    for (bool compiled : {false, true}) {
        Script::MonteCarloSettings_ settings;
        settings.compiled_ = compiled;
        settings.useBb_ = true;
        const auto value = [&](double sigma) {
            return Script::MCSimulation<double>(*script, data(sigma), PATHS, valuation, settings).aggregated_ / PATHS;
        };
        const auto risk = Script::MCSimulation<AAD::Number_>(*script, restored, PATHS, valuation, settings);
        const double v = RATE_VOL * YEARS;
        const double variance = v * v + SIGMA * SIGMA + .8 * v * SIGMA;
        const double growth = std::exp(.036 * YEARS);
        const double expected = std::exp(-.03 * (1. + YEARS)) * (growth * growth * std::expm1(variance) + std::pow(growth - 1.009, 2));
        ASSERT_NEAR(risk.aggregated_ / PATHS, value(SIGMA), 1.e-12);
        ASSERT_NEAR(risk.aggregated_ / PATHS, expected, 2.e-7);
        const double h = 1.e-6;
        ASSERT_NEAR(risk["g:basis:2026-09-28"], (value(SIGMA + h) - value(SIGMA - h)) / (2 * h), 1.e-9);
        ASSERT_GT(risk["g:basis:2026-09-28"], .004);
        ASSERT_THROW(static_cast<void>(risk["H:basis:2026-09-28"]), ScriptError_);
    }
}

TEST(GSRBasisTest, TestTwoTenorsKeepSeparateShocksAcrossKnotsAndClones) {
    Matrix_<> g(3, 2, .001), h(3, 1, 0.), correlation(3, 3, 0.);
    g(0, 0) = g(0, 1) = RATE_VOL;
    g(2, 1) = .002;
    h(0, 0) = 1.;
    for (int i = 0; i < 3; ++i)
        correlation(i, i) = 1.;
    const auto curve = Gaussian(0., 0.)->curve_;
    const Handle_<MultiFactorGSRVolData_> vol(
        new MultiFactorGSRVolData_("vol", {"OIS", "b6", "b3"}, {TODAY, TODAY.AddDays(180)}, g, {TODAY}, h, correlation));
    const Handle_<MultiFactorGSRModelData_> gaussian(new MultiFactorGSRModelData_("rates", curve, vol));
    AAD::GSR_<> model(GSRBasisModelData_("two", gaussian, {"Quarterly", "6M"}, {"B3", "B6"}));
    const Vector_<> times{0., 180. / 365., 1.};
    Vector_<AAD::SampleDef_> defs(3);
    defs.front().indexNames_ = defs.back().indexNames_ = {TERM, OTHER, "IR[USD,DF,2027-12-28]"};
    model.Allocate(times, defs);
    model.Init(times, defs);
    auto clone = model.Clone();
    ASSERT_EQ(clone->SimDim(), 6U);
    ASSERT_NE(clone->Parameters().back(), model.Parameters().back());
    AAD::Scenario_<> path;
    AAD::AllocatePath(defs, path);
    clone->GeneratePath({0., 0., 0., 0., 0., 0.}, &path);
    ASSERT_NEAR(1. + ACCRUAL * path.front().observations_[0], std::exp(.036 * YEARS), 1.e-12);
    const auto base = path.back().observations_;
    clone->GeneratePath({0., 0., 1., 0., 0., -1.}, &path);
    ASSERT_NEAR((1. + ACCRUAL * path.back().observations_[0]) / (1. + ACCRUAL * base[0]),
                std::exp(.001 * std::sqrt(times[1]) - .002 * std::sqrt(1. - times[1])), 1.e-12);
    ASSERT_DOUBLE_EQ(path.back().observations_[1], base[1]);
    clone->GeneratePath({0., 0., 0., 0., 1., 0.}, &path);
    ASSERT_DOUBLE_EQ(path.back().observations_[0], base[0]);
    ASSERT_GT(path.back().observations_[1], base[1]);
    ASSERT_DOUBLE_EQ(path.back().observations_[2], base[2]);
}

TEST(GSRBasisTest, TestAllSwapAndTermInputAdjointsMatchPathBumps) {
    const auto data = Basis(SIGMA, -.35);
    AAD::GSR_<> plain(data);
    AAD::RecordingScope_ recording;
    AAD::GSR_<AAD::Number_> active(data);
    ASSERT_EQ(active.ParameterLabels(), plain.ParameterLabels());
    ASSERT_EQ(active.ParameterLabels().size(), 6U);
    for (size_t i = 0; i < plain.NumParams(); ++i)
        recording.RegisterInput(*active.Parameters()[i], *plain.Parameters()[i]);
    recording.StartRecording();
    const auto price = [](auto* model, auto* path) {
        Vector_<AAD::SampleDef_> defs(2);
        defs.back().indexNames_ = {TERM, OTHER, SWAP};
        const Vector_<> times{100. / 365., 1.};
        model->Allocate(times, defs);
        model->Init(times, defs);
        AAD::AllocatePath(defs, *path);
        model->GeneratePath({.7, -.2, -.3, .9}, path);
        const auto& last = path->back();
        const auto& rates = last.observations_;
        using T_ = std::decay_t<decltype(last.numeraire_)>;
        return T_((rates[0] - rates[1] + rates[2]) / last.numeraire_);
    };
    AAD::Scenario_<AAD::Number_> activePath;
    auto pv = price(&active, &activePath);
    recording.FinishRecording();
    AAD::Adjoint(pv) = 1.;
    recording.Reverse();
    AAD::Scenario_<> plainPath;
    ASSERT_NEAR(AAD::Value(pv), price(&plain, &plainPath), 1.e-12);
    for (size_t i = 0; i < plain.NumParams(); ++i) {
        const double x = *plain.Parameters()[i];
        *plain.Parameters()[i] = x + 1.e-6;
        const double up = price(&plain, &plainPath);
        *plain.Parameters()[i] = x - 1.e-6;
        const double down = price(&plain, &plainPath);
        *plain.Parameters()[i] = x;
        ASSERT_NEAR(AAD::AdjointValue(*active.Parameters()[i]), (up - down) / 2.e-6, 1.e-8) << plain.ParameterLabels()[i];
    }
}
