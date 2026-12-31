#include <gtest/gtest.h>

#include <cmath>

#include <dal/platform/platform.hpp>

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/random/base.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/model/gsrcalibration.hpp>
#include <dal/model/gsreuropean.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 10, 2);

    MultiFactorGSRModelData_ EuropeanModel(double g = 0.02) {
        const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", TODAY, "USD", {TODAY, TODAY.AddDays(1825)}, {0.0, -0.15}, {}, Matrix_<>(0, 0)));
        MultiFactorGSRVolSettings_ settings;
        settings.factorNames_ = {"level"};
        settings.gKnotDates_ = settings.hKnotDates_ = {TODAY};
        settings.gValues_ = Matrix_<>(1, 1, g);
        settings.hValues_ = Matrix_<>(1, 1, 1.0);
        settings.correlations_ = Matrix_<>(1, 1, 1.0);
        return MultiFactorGSRModelData_("model", curve, Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("vol", settings)));
    }

    constexpr double OFFSETTING_G = 1.0 / 16384.0;

    MultiFactorGSRModelData_ OffsettingFactors(double firstG) {
        Matrix_<> g(2, 3, OFFSETTING_G), h(2, 1, 1.0);
        g(0, 0) = firstG;
        h(1, 0) = -1.0;
        const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_(
            "vol", {"one", "two"}, {TODAY, TODAY.AddDays(365), TODAY.AddDays(730)}, g, {TODAY}, h, Matrix_<>(2, 2, 1.0)));
        const Handle_<GSRCurveData_> curve(new GSRCurveData_("flat", TODAY, "USD", {TODAY, TODAY.AddDays(730)}, {0.0, 0.0}, {}, Matrix_<>(0, 0)));
        return MultiFactorGSRModelData_("initial", curve, vol);
    }

    Swaption_ Swaption() {
        Swaption_ option;
        option.expiry_ = TODAY.AddDays(365);
        option.strike_ = 0.03;
        for (int year = 2; year <= 4; ++year) {
            option.fixed_.push_back({TODAY.AddDays(365 * year), 1.0});
            option.floating_.push_back({TODAY.AddDays(365 * (year - 1)), TODAY.AddDays(365 * (year - 1)), TODAY.AddDays(365 * year),
                                        TODAY.AddDays(365 * year), 1.0, 1.0, "12M"});
        }
        return option;
    }
} // namespace

TEST(GSREuropeanTest, TestBondOptionMatchesIndependentBlackPrice) {
    const BondOption_ option{TODAY.AddDays(365), TODAY.AddDays(1095), 0.94, OptionType_("CALL")};
    const double expected = std::exp(-0.03) * Distribution::BlackOpt(std::exp(-0.06), 0.04, 0.94, OptionType_("CALL"));
    const auto result = PriceGSREuropeanOption(EuropeanModel(), option);
    ASSERT_NEAR(result.price_, expected, 1e-12);
    ASSERT_EQ(result.numericalError_, 0.0);
}

TEST(GSREuropeanTest, TestFourFactorRankOneSwaptionMatchesOneFactor) {
    const auto one = EuropeanModel(0.04);
    MultiFactorGSRVolSettings_ settings;
    settings.factorNames_ = {"one", "two", "three", "four"};
    settings.gKnotDates_ = settings.hKnotDates_ = {TODAY};
    settings.gValues_ = Matrix_<>(4, 1, 0.02);
    settings.hValues_ = Matrix_<>(4, 1, 1.0);
    settings.correlations_ = Matrix_<>(4, 4, 0.0);
    for (int i = 0; i < 4; ++i)
        settings.correlations_(i, i) = 1.0;
    const MultiFactorGSRModelData_ four("four", one.curve_, Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("vol", settings)));
    const auto option = Swaption();
    const auto actual = PriceGSREuropeanOption(four, option);
    ASSERT_NEAR(actual.price_, PriceGSREuropeanOption(one, option).price_, 1e-10);
    ASSERT_NEAR(actual.numericalError_, 0.0, 1e-10);
}

TEST(GSREuropeanTest, TestFourIndependentSwaptionDirectionsAreRejected) {
    const auto original = EuropeanModel();
    MultiFactorGSRVolSettings_ settings;
    settings.factorNames_ = {"one", "two", "three", "four"};
    settings.gKnotDates_ = {TODAY};
    settings.hKnotDates_ = {TODAY, TODAY.AddDays(730), TODAY.AddDays(1095), TODAY.AddDays(1460)};
    settings.gValues_ = Matrix_<>(4, 1, 0.02);
    settings.hValues_ = Matrix_<>(4, 4, 0.0);
    settings.correlations_ = Matrix_<>(4, 4, 0.0);
    for (int i = 0; i < 4; ++i)
        settings.hValues_(i, i) = settings.correlations_(i, i) = 1.0;
    const MultiFactorGSRModelData_ model("four", original.curve_, Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("vol", settings)));
    auto option = Swaption();
    option.fixed_.push_back({TODAY.AddDays(1825), 1.0});
    option.floating_.push_back({TODAY.AddDays(1460), TODAY.AddDays(1460), TODAY.AddDays(1825), TODAY.AddDays(1825), 1.0, 1.0, "12M"});
    ASSERT_THROW(PriceGSREuropeanOption(model, option), Exception_);
}

TEST(GSREuropeanTest, TestCapletPaymentLagUsesPaymentMeasure) {
    const Caplet_ option{TODAY.AddDays(365), TODAY.AddDays(365), TODAY.AddDays(730), TODAY.AddDays(912), 1.0, 0.75, "12M", 0.03, OptionType_("CALL")};
    const double payTime = 912.0 / 365.0;
    const double forward = std::exp(0.03 - 0.0004 * (payTime - 2.0));
    const double expected = std::exp(-0.03 * payTime) * 0.75 * Distribution::BlackOpt(forward, 0.02, 1.03, OptionType_("CALL"));
    ASSERT_NEAR(PriceGSREuropeanOption(EuropeanModel(), option).price_, expected, 1e-12);
}

TEST(GSRCalibrationTest, TestIndependentBondQuotesRecoverVolatility) {
    const auto initial = EuropeanModel(0.009);
    Vector_<CalibrationQuote_> quotes;
    for (int expiry = 1; expiry <= 3; ++expiry) {
        const BondOption_ option{TODAY.AddDays(365 * expiry), TODAY.AddDays(365 * (expiry + 1)), 0.97, OptionType_("CALL")};
        const double target = std::exp(-0.03 * expiry) * Distribution::BlackOpt(std::exp(-0.03), 0.02 * std::sqrt(expiry), 0.97, OptionType_("CALL"));
        quotes.push_back({"bond" + String::FromInt(expiry), option, target, 1e-6});
    }
    const auto result = CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.0, 0.1}});
    ASSERT_TRUE(result.converged_) << result.terminationReason_ << " objective=" << result.objective_;
    ASSERT_TRUE(result.fitWithinTolerance_);
    ASSERT_TRUE(result.numericalValidationPassed_);
    ASSERT_NEAR(result.model_->vol_->gValues_(0, 0), 0.02, 1e-9);
    ASSERT_EQ(initial.vol_->gValues_(0, 0), 0.009);
    ASSERT_EQ(result.jacobianRank_, 1);
    const double forward = std::exp(-0.03);
    const double dPlus = std::log(forward / 0.97) / 0.02 + 0.01;
    const double vega = std::exp(-0.03) * forward * std::exp(-0.5 * dPlus * dPlus) / std::sqrt(2.0 * 3.14159265358979323846);
    ASSERT_NEAR(result.quoteJacobian_(0, 0), vega, 1e-8);
}

TEST(GSREuropeanTest, TestOnePeriodSwaptionMatchesBondPutAndCaplet) {
    auto option = Swaption();
    option.fixed_.Resize(1);
    option.floating_.Resize(1);
    const double expected = std::exp(-0.03) * 1.03 * Distribution::BlackOpt(std::exp(-0.03), 0.02, 1.0 / 1.03, OptionType_("PUT"));
    const auto result = PriceGSREuropeanOption(EuropeanModel(), option);
    ASSERT_NEAR(result.price_, expected, 1e-12);
    const Caplet_ caplet{option.expiry_, option.expiry_, TODAY.AddDays(730), TODAY.AddDays(730), 1.0, 1.0, "12M", 0.03, OptionType_("CALL")};
    ASSERT_NEAR(result.price_, PriceGSREuropeanOption(EuropeanModel(), caplet).price_, 1e-12);
}

TEST(GSREuropeanTest, TestTwoFactorSwaptionMatchesIndependentSobolIntegration) {
    const auto original = EuropeanModel();
    Matrix_<> g(2, 1), h(2, 2), correlation(2, 2, 0.25);
    g(0, 0) = 0.02;
    g(1, 0) = 0.015;
    h(0, 0) = h(0, 1) = 1.0;
    h(1, 0) = 0.3;
    h(1, 1) = -0.4;
    correlation(0, 0) = correlation(1, 1) = 1.0;
    const Handle_<MultiFactorGSRVolData_> vol(
        new MultiFactorGSRVolData_("vol", {"level", "slope"}, {TODAY}, g, {TODAY, TODAY.AddDays(1095)}, h, correlation));
    const MultiFactorGSRModelData_ model("two", original.curve_, vol);
    auto option = Swaption();
    const auto result = PriceGSREuropeanOption(model, option, {24, true});
    auto random = NewSobol(2, 1);
    Vector_<> normals(2);
    double value = 0.0;
    for (int path = 0; path < 131072; ++path) {
        random->FillNormal(&normals);
        double annuity = 0.0, finalBond = 0.0;
        for (int year = 2; year <= 4; ++year) {
            const double b0 = year - 1.0;
            const double b1 = year <= 3 ? 0.3 * (year - 1.0) : 0.6 - 0.4 * (year - 3.0);
            const double beta0 = -b0 * 0.02 - b1 * 0.015 * 0.25;
            const double beta1 = -b1 * 0.015 * std::sqrt(1.0 - 0.25 * 0.25);
            const double bond = std::exp(-0.03 * (year - 1) - 0.5 * (beta0 * beta0 + beta1 * beta1) + beta0 * normals[0] + beta1 * normals[1]);
            annuity += bond;
            finalBond = bond;
        }
        value += std::max(1.0 - finalBond - 0.03 * annuity, 0.0);
    }
    ASSERT_NEAR(result.price_, std::exp(-0.03) * value / 131072, 2e-6);
    ASSERT_LT(result.numericalError_, 1e-7);
    option.type_ = OptionType_("PUT");
    const auto receiver = PriceGSREuropeanOption(model, option, {24, true});
    const double parity = std::exp(-0.03) - std::exp(-0.12) - 0.03 * (std::exp(-0.06) + std::exp(-0.09) + std::exp(-0.12));
    ASSERT_NEAR(result.price_ - receiver.price_, parity, 1e-11);
}

TEST(GSREuropeanTest, TestZeroVolatilityNegativeStrikeAndSingularFactors) {
    auto option = Swaption();
    option.strike_ = -0.01;
    const double intrinsic = std::exp(-0.03) - std::exp(-0.12) + 0.01 * (std::exp(-0.06) + std::exp(-0.09) + std::exp(-0.12));
    ASSERT_NEAR(PriceGSREuropeanOption(EuropeanModel(0.0), option).price_, intrinsic, 1e-12);
    const auto original = EuropeanModel();
    const Handle_<MultiFactorGSRVolData_> vol(
        new MultiFactorGSRVolData_("vol", {"first", "second"}, {TODAY}, Matrix_<>(2, 1, 0.01), {TODAY}, Matrix_<>(2, 1, 1.0), Matrix_<>(2, 2, 1.0)));
    const MultiFactorGSRModelData_ singular("singular", original.curve_, vol);
    ASSERT_NEAR(PriceGSREuropeanOption(singular, option).price_, PriceGSREuropeanOption(original, option).price_, 1e-12);
    const BondOption_ negative{TODAY.AddDays(365), TODAY.AddDays(730), -0.2, OptionType_("CALL")};
    ASSERT_NEAR(PriceGSREuropeanOption(original, negative).price_, std::exp(-0.06) + 0.2 * std::exp(-0.03), 1e-12);
}

TEST(GSREuropeanTest, TestRejectsInvalidOptionInputs) {
    const auto model = EuropeanModel();
    auto option = Swaption();
    option.expiry_ = TODAY.AddDays(-1);
    ASSERT_THROW(PriceGSREuropeanOption(model, option), Exception_);
    option = Swaption();
    option.floating_[0].start_ = TODAY;
    ASSERT_THROW(PriceGSREuropeanOption(model, option), Exception_);
    option = Swaption();
    option.fixed_[0].accrual_ = 0.0;
    ASSERT_THROW(PriceGSREuropeanOption(model, option), Exception_);
    option = Swaption();
    option.type_ = OptionType_("STRADDLE");
    ASSERT_THROW(PriceGSREuropeanOption(model, option), Exception_);
    ASSERT_THROW(PriceGSREuropeanOption(model, Swaption(), {1, false}), Exception_);
}

TEST(GSREuropeanTest, TestRejectsDatesBeyondCurveCoverage) {
    const auto model = EuropeanModel();
    const Date_ beyond = TODAY.AddDays(1826);
    ASSERT_THROW(PriceGSREuropeanOption(model, BondOption_({beyond, beyond.AddDays(365), 0.97, OptionType_("CALL")})), Exception_);
    ASSERT_THROW(PriceGSREuropeanOption(model, BondOption_({TODAY.AddDays(365), beyond, 0.97, OptionType_("CALL")})), Exception_);
    auto swaption = Swaption();
    swaption.fixed_.back().payment_ = beyond;
    ASSERT_THROW(PriceGSREuropeanOption(model, swaption), Exception_);
    const Caplet_ caplet{TODAY.AddDays(365), TODAY.AddDays(365), TODAY.AddDays(730), beyond, 1.0, 1.0, "12M", 0.03, OptionType_("CALL")};
    ASSERT_THROW(PriceGSREuropeanOption(model, caplet), Exception_);
    swaption = Swaption();
    swaption.floating_.back().fixing_ = swaption.floating_.back().start_ = beyond;
    swaption.floating_.back().end_ = swaption.floating_.back().payment_ = beyond.AddDays(365);
    ASSERT_THROW(PriceGSREuropeanOption(model, swaption), Exception_);
}

TEST(GSREuropeanTest, TestSignedLoadingsRetainBothExerciseBoundaries) {
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("zero", TODAY, "USD", {TODAY, TODAY.AddDays(1095)}, {0.0, 0.0}, {}, Matrix_<>(0, 0)));
    Matrix_<> h(1, 2);
    h(0, 0) = 1.0;
    h(0, 1) = -2.0;
    const Handle_<MultiFactorGSRVolData_> vol(
        new MultiFactorGSRVolData_("vol", {"level"}, {TODAY}, Matrix_<>(1, 1, 0.02), {TODAY, TODAY.AddDays(730)}, h, Matrix_<>(1, 1, 1.0)));
    const MultiFactorGSRModelData_ model("model", curve, vol);
    Swaption_ option;
    option.expiry_ = TODAY.AddDays(365);
    option.fixed_ = {{option.expiry_, 1.0}};
    option.floating_ = {{option.expiry_, option.expiry_, TODAY.AddDays(730), TODAY.AddDays(730), 1.0, 1.0, "12M"},
                        {option.expiry_, option.expiry_, TODAY.AddDays(1095), TODAY.AddDays(1095), 2.0, 2.0, "12M"}};
    const double strike = 0.0001;
    option.strike_ = strike;
    const double coshBoundary = (2.0 - strike) * std::exp(0.5 * 0.02 * 0.02) / 2.0;
    ASSERT_GT(coshBoundary, 1.0);
    const double boundary = std::acosh(coshBoundary) / 0.02;
    const auto cdf = [](double x) { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
    const double expected = (2.0 - strike) * (cdf(boundary) - cdf(-boundary)) - 2.0 * (cdf(boundary - 0.02) - cdf(-boundary - 0.02));
    ASSERT_NEAR(PriceGSREuropeanOption(model, option).price_, expected, 1e-12);
}

TEST(GSREuropeanTest, TestFutureCouponFixingAndPaymentLagConvexity) {
    Swaption_ option;
    option.expiry_ = TODAY;
    option.fixed_ = {{TODAY.AddDays(1278), 1.0}};
    option.floating_ = {{TODAY.AddDays(548), TODAY.AddDays(730), TODAY.AddDays(1095), TODAY.AddDays(1278), 1.0, 1.0, "12M"}};
    option.strike_ = -0.1;
    const double fixing = 548.0 / 365.0, pay = 1278.0 / 365.0;
    const double expected = std::exp(-0.03 * pay) * (std::exp(0.03 - 0.0004 * fixing * (pay - 3.0)) - 0.9);
    ASSERT_NEAR(PriceGSREuropeanOption(EuropeanModel(), option).price_, expected, 1e-12);
    option.floating_[0].fixing_ = TODAY.AddDays(-1);
    ASSERT_THROW(PriceGSREuropeanOption(EuropeanModel(), option), Exception_);
}

TEST(GSREuropeanTest, TestThreeFactorConstantShapesMatchScalarEquivalent) {
    const auto original = EuropeanModel();
    Matrix_<> g(3, 1), h(3, 1), correlation(3, 3, 0.0);
    double variance = 0.0;
    for (int factor = 0; factor < 3; ++factor) {
        g(factor, 0) = 0.008 + 0.002 * factor;
        h(factor, 0) = factor == 1 ? -0.5 : 1.0;
        correlation(factor, factor) = 1.0;
        variance += std::pow(g(factor, 0) * h(factor, 0), 2);
    }
    const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", {"one", "two", "three"}, {TODAY}, g, {TODAY}, h, correlation));
    const MultiFactorGSRModelData_ model("three", original.curve_, vol);
    const auto actual = PriceGSREuropeanOption(model, Swaption(), {24, true});
    ASSERT_NEAR(actual.price_, PriceGSREuropeanOption(EuropeanModel(std::sqrt(variance)), Swaption()).price_, 1e-9);
    ASSERT_LT(actual.numericalError_, 1e-8);
}

TEST(GSRCalibrationTest, TestBucketRecoveryHeldOutPricingAndSmoothPrior) {
    const auto original = EuropeanModel();
    Matrix_<> g(1, 3);
    g(0, 0) = 0.008;
    g(0, 1) = 0.009;
    g(0, 2) = 0.01;
    const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", {"level"}, {TODAY, TODAY.AddDays(365), TODAY.AddDays(730)}, g,
                                                                         {TODAY}, Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0)));
    const MultiFactorGSRModelData_ initial("initial", original.curve_, vol);
    Vector_<CalibrationQuote_> quotes;
    double variance = 0.0;
    const Vector_<> target{0.012, 0.018, 0.015};
    for (int year = 1; year <= 3; ++year) {
        variance += target[year - 1] * target[year - 1];
        const BondOption_ option{TODAY.AddDays(365 * year), TODAY.AddDays(365 * (year + 1)), 0.97, OptionType_("CALL")};
        quotes.push_back({"bond" + String::FromInt(year), option,
                          std::exp(-0.03 * year) * Distribution::BlackOpt(std::exp(-0.03), std::sqrt(variance), 0.97, OptionType_("CALL")), 1e-6});
    }
    const Vector_<GSRCalibrationParameter_> parameters{{0, 0, 0.0, 0.05}, {0, 1, 0.0, 0.05}, {0, 2, 0.0, 0.05}};
    const auto result = CalibrateGSRVolatility(initial, quotes, parameters);
    ASSERT_TRUE(result.converged_) << result.terminationReason_;
    ASSERT_TRUE(result.fitWithinTolerance_);
    ASSERT_EQ(result.jacobianRank_, 3);
    for (int knot = 0; knot < 3; ++knot)
        ASSERT_NEAR(result.parameters_[knot], target[knot], 1e-9);
    const BondOption_ heldOut{TODAY.AddDays(548), TODAY.AddDays(1278), 0.94, OptionType_("PUT")};
    const double expectedVariance = target[0] * target[0] + (183.0 / 365.0) * target[1] * target[1];
    const double expected =
        std::exp(-0.03 * (548.0 / 365.0)) * Distribution::BlackOpt(std::exp(-0.06), 2.0 * std::sqrt(expectedVariance), 0.94, OptionType_("PUT"));
    ASSERT_NEAR(PriceGSREuropeanOption(*result.model_, heldOut).price_, expected, 1e-10);
    GSRCalibrationSettings_ regularized;
    regularized.priorWeight_ = 0.1;
    regularized.smoothingWeight_ = 10.0;
    auto loose = quotes;
    for (auto& quote : loose)
        quote.priceScale_ = 0.001;
    const auto smooth = CalibrateGSRVolatility(initial, loose, parameters, regularized);
    ASSERT_TRUE(smooth.converged_) << smooth.terminationReason_;
    const double firstChange = smooth.parameters_[0] - g(0, 0);
    const double secondChange = smooth.parameters_[1] - g(0, 1);
    const double rawDifference = (result.parameters_[0] - g(0, 0)) - (result.parameters_[1] - g(0, 1));
    ASSERT_LT(std::abs(firstChange - secondChange), std::abs(rawDifference));
}

TEST(GSRCalibrationTest, TestUnderdeterminedFactorsReportRankDeficiency) {
    const auto original = EuropeanModel();
    Matrix_<> correlation(2, 2, 0.0);
    correlation(0, 0) = correlation(1, 1) = 1.0;
    const Handle_<MultiFactorGSRVolData_> vol(
        new MultiFactorGSRVolData_("vol", {"first", "second"}, {TODAY}, Matrix_<>(2, 1, 0.01), {TODAY}, Matrix_<>(2, 1, 1.0), correlation));
    const MultiFactorGSRModelData_ initial("initial", original.curve_, vol);
    const BondOption_ option{TODAY.AddDays(365), TODAY.AddDays(730), 0.97, OptionType_("CALL")};
    const double target = std::exp(-0.03) * Distribution::BlackOpt(std::exp(-0.03), 0.02, 0.97, OptionType_("CALL"));
    GSRCalibrationSettings_ settings;
    settings.priorWeight_ = 1e-4;
    const auto result = CalibrateGSRVolatility(initial, {{"bond", option, target, 1e-6}}, {{0, 0, 0.0, 0.1}, {1, 0, 0.0, 0.1}}, settings);
    ASSERT_TRUE(result.converged_) << result.terminationReason_;
    ASSERT_EQ(result.jacobianRank_, 1);
    ASSERT_TRUE(std::isinf(result.jacobianConditionEstimate_));
    ASSERT_TRUE(result.fitWithinTolerance_);
}

TEST(GSRCalibrationTest, TestDifferentMaturitiesIdentifyTwoFactors) {
    const auto original = EuropeanModel();
    Matrix_<> g(2, 1, 0.009), h(2, 2), correlation(2, 2, 0.2);
    h(0, 0) = h(0, 1) = 1.0;
    h(1, 0) = 0.8;
    h(1, 1) = -0.3;
    correlation(0, 0) = correlation(1, 1) = 1.0;
    const Handle_<MultiFactorGSRVolData_> vol(
        new MultiFactorGSRVolData_("vol", {"level", "slope"}, {TODAY}, g, {TODAY, TODAY.AddDays(1095)}, h, correlation));
    const MultiFactorGSRModelData_ initial("initial", original.curve_, vol);
    Vector_<CalibrationQuote_> quotes;
    for (int maturity : {2, 4}) {
        const double b0 = maturity - 1.0, b1 = maturity == 2 ? 0.8 : 1.3;
        const double variance = std::pow(b0 * 0.015, 2) + std::pow(b1 * 0.025, 2) + 2.0 * 0.2 * b0 * b1 * 0.015 * 0.025;
        const BondOption_ option{TODAY.AddDays(365), TODAY.AddDays(365 * maturity), 0.97, OptionType_("CALL")};
        quotes.push_back({"bond" + String::FromInt(maturity), option,
                          std::exp(-0.03) * Distribution::BlackOpt(std::exp(-0.03 * (maturity - 1)), std::sqrt(variance), 0.97, OptionType_("CALL")),
                          1e-6});
    }
    const auto result = CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.0, 0.1}, {1, 0, 0.0, 0.1}});
    ASSERT_TRUE(result.converged_) << result.terminationReason_;
    ASSERT_TRUE(result.fitWithinTolerance_);
    ASSERT_EQ(result.jacobianRank_, 2);
    ASSERT_NEAR(result.parameters_[0], 0.015, 1e-8);
    ASSERT_NEAR(result.parameters_[1], 0.025, 1e-8);
}

TEST(GSRCalibrationTest, TestBoundsAndNonConvergenceAreExplicit) {
    const auto initial = EuropeanModel(0.009);
    const BondOption_ option{TODAY.AddDays(365), TODAY.AddDays(730), 0.97, OptionType_("CALL")};
    const double target = std::exp(-0.03) * Distribution::BlackOpt(std::exp(-0.03), 0.04, 0.97, OptionType_("CALL"));
    const Vector_<CalibrationQuote_> quotes{{"bond", option, target, 1e-6}};
    const auto bounded = CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.0, 0.015}});
    ASSERT_TRUE(bounded.converged_);
    ASSERT_FALSE(bounded.fitWithinTolerance_);
    ASSERT_TRUE(bounded.activeBounds_[0]);
    ASSERT_NEAR(bounded.parameters_[0], 0.015, 1e-14);
    GSRCalibrationSettings_ settings;
    settings.maxIterations_ = 1;
    ASSERT_FALSE(CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.0, 0.1}}, settings).converged_);
    ASSERT_THROW(CalibrateGSRVolatility(initial, quotes, {{1, 0, 0.0, 0.1}}), Exception_);
    ASSERT_THROW(CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.02, 0.1}}), Exception_);
    ASSERT_THROW(CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.0, 0.1}, {0, 0, 0.0, 0.1}}), Exception_);
    auto invalid = quotes;
    invalid[0].priceScale_ = 0.0;
    ASSERT_THROW(CalibrateGSRVolatility(initial, invalid, {{0, 0, 0.0, 0.1}}), Exception_);
}

TEST(GSRCalibrationTest, TestJacobianFallbackCount) {
    const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_(
        "vol", {"level"}, {TODAY, TODAY.AddDays(365)}, Matrix_<>(1, 2, 0.0), {TODAY}, Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0)));
    const MultiFactorGSRModelData_ initial("initial", EuropeanModel().curve_, vol);
    const BondOption_ option{TODAY.AddDays(730), TODAY.AddDays(1095), 0.97, OptionType_("CALL")};
    const double price = PriceGSREuropeanOption(initial, option).price_;
    const auto before = AAD::SweepStatistics().jit_;
    const auto result = CalibrateGSRVolatility(initial, {{"bond", option, price, 1e-6}}, {{0, 0, 0.0, 0.1}, {0, 1, 0.0, 0.1}});
    ASSERT_TRUE(result.converged_);
    ASSERT_TRUE(result.fitWithinTolerance_);
    ASSERT_EQ(1, result.iterations_);
    ASSERT_EQ(0u, AAD::SweepStatistics().jit_ - before);
    // One initial basket and four bumped baskets for each of the two Jacobians.
    ASSERT_EQ(9, result.evaluations_);
}

TEST(GSRCalibrationTest, TestJacobianFallbackAfterForward) {
    // The recording probe bumps only the first factor. At the actual input the loadings cancel exactly.
    const auto initial = OffsettingFactors(OFFSETTING_G);
    for (double strike : {0.97, 1.0}) {
        const BondOption_ option{TODAY.AddDays(365), TODAY.AddDays(730), strike, OptionType_("CALL")};
        const double price = PriceGSREuropeanOption(initial, option).price_;
        const auto before = AAD::SweepStatistics().jit_;
        const auto result = CalibrateGSRVolatility(initial, {{"bond", option, price, 1e-6}}, {{0, 0, 0.0, 0.1}});
        ASSERT_TRUE(result.converged_);
        ASSERT_TRUE(result.fitWithinTolerance_);
        ASSERT_EQ(1, result.iterations_);
        ASSERT_EQ(0u, AAD::SweepStatistics().jit_ - before);
        // Both Jacobians discard a forward. At the money the initial residual also needs repricing.
        const int jitEvaluations = strike == 1.0 ? 8 : 7;
        ASSERT_EQ(AAD::Jit::Available() ? jitEvaluations : 5, result.evaluations_) << strike;
    }
}

TEST(GSRCalibrationTest, TestJacobianFallbackAtTrialBound) {
    const auto initial = OffsettingFactors(0.2);
    const BondOption_ option{TODAY.AddDays(365), TODAY.AddDays(730), 1.0, OptionType_("CALL")};
    const Vector_<GSRCalibrationParameter_> parameters{{0, 0, OFFSETTING_G, 0.5}, {0, 1, 0.0, 0.5}, {0, 2, 0.0, 0.5}};
    GSRCalibrationSettings_ settings;
    settings.maxIterations_ = 1;
    const auto result = CalibrateGSRVolatility(initial, {{"bond", option, 0.0, 1e-6}}, parameters, settings);
    ASSERT_EQ(1, result.iterations_);
    ASSERT_TRUE(result.activeBounds_[0]);
    ASSERT_DOUBLE_EQ(OFFSETTING_G, result.parameters_[0]);
    ASSERT_TRUE(result.fitWithinTolerance_);
    // The trial, the clamped down bump and all four bumps at or after expiry need repricing.
    ASSERT_EQ(AAD::Jit::Available() ? 16 : 14, result.evaluations_);
}

TEST(GSRCalibrationTest, TestJacobianAcrossQuoteBatches) {
    const auto initial = EuropeanModel(0.02);
    Vector_<CalibrationQuote_> quotes;
    for (int i = 0; i < 9; ++i) {
        const BondOption_ option{TODAY.AddDays(365), TODAY.AddDays(730), 0.95 + 0.005 * i, OptionType_(i % 2 ? "PUT" : "CALL")};
        quotes.push_back({"bond" + String::FromInt(i), option, PriceGSREuropeanOption(initial, option).price_, 1e-6});
    }
    const auto before = AAD::SweepStatistics().jit_;
    const auto result = CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.0, 0.1}});
    ASSERT_TRUE(result.converged_);
    ASSERT_TRUE(result.fitWithinTolerance_);
    ASSERT_EQ(1, result.iterations_);
    const bool jit = AAD::Jit::Available();
    ASSERT_EQ(jit ? 2u : 0u, AAD::SweepStatistics().jit_ - before);
    ASSERT_EQ(jit ? 3 : 5, result.evaluations_);
    ASSERT_EQ(9, result.quoteJacobian_.Rows());
    ASSERT_EQ(1, result.quoteJacobian_.Cols());

    const double step = 1e-6;
    const auto up = EuropeanModel(0.02 + step), down = EuropeanModel(0.02 - step);
    for (int row = 0; row < result.quoteJacobian_.Rows(); ++row) {
        const auto& option = quotes[row].option_;
        const double fd = (PriceGSREuropeanOption(up, option).price_ - PriceGSREuropeanOption(down, option).price_) / (2.0 * step);
        ASSERT_NEAR(result.quoteJacobian_(row, 0), fd, 1e-8) << row;
    }
}

TEST(GSRCalibrationTest, TestMultiKnotBondAndCapletCalibrationUsesJitAndMatchesFD) {
    const auto original = EuropeanModel();
    Matrix_<> g(1, 4);
    g(0, 0) = 0.010;
    g(0, 1) = 0.011;
    g(0, 2) = 0.012;
    g(0, 3) = 0.013;
    const Vector_<Date_> gKnots{TODAY, TODAY.AddDays(365), TODAY.AddDays(730), TODAY.AddDays(1095)};
    const Handle_<MultiFactorGSRVolData_> initVol(
        new MultiFactorGSRVolData_("vol", {"level"}, gKnots, g, {TODAY}, Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0)));
    const MultiFactorGSRModelData_ initial("initial", original.curve_, initVol);

    Matrix_<> targetG(1, 4);
    targetG(0, 0) = 0.014;
    targetG(0, 1) = 0.019;
    targetG(0, 2) = 0.016;
    targetG(0, 3) = 0.022;
    const Handle_<MultiFactorGSRVolData_> targetVol(
        new MultiFactorGSRVolData_("vol", {"level"}, gKnots, targetG, {TODAY}, Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0)));
    const MultiFactorGSRModelData_ targetModel("target", original.curve_, targetVol);

    const Vector_<EuropeanRateOption_> options{
        BondOption_{TODAY.AddDays(365), TODAY.AddDays(730), 0.97, OptionType_("CALL")},
        Caplet_{TODAY.AddDays(730), TODAY.AddDays(730), TODAY.AddDays(1095), TODAY.AddDays(1278), 1.0, 0.75, "12M", 0.03, OptionType_("CALL")},
        BondOption_{TODAY.AddDays(1095), TODAY.AddDays(1460), 0.96, OptionType_("PUT")},
        Caplet_{TODAY.AddDays(1460), TODAY.AddDays(1460), TODAY.AddDays(1825), TODAY.AddDays(1825), 1.0, 1.0, "12M", 0.028, OptionType_("PUT")},
    };
    Vector_<CalibrationQuote_> quotes;
    for (size_t i = 0; i < options.size(); ++i)
        quotes.push_back({"q" + String::FromInt(static_cast<int>(i)), options[i], PriceGSREuropeanOption(targetModel, options[i]).price_, 1e-6});

    const Vector_<GSRCalibrationParameter_> params{{0, 0, 0.0, 0.06}, {0, 1, 0.0, 0.06}, {0, 2, 0.0, 0.06}, {0, 3, 0.0, 0.06}};
    const auto beforeSweeps = AAD::SweepStatistics().jit_;
    const auto result = CalibrateGSRVolatility(initial, quotes, params);
    const auto afterSweeps = AAD::SweepStatistics().jit_;
    ASSERT_TRUE(result.converged_) << result.terminationReason_;
    ASSERT_TRUE(result.fitWithinTolerance_);
    ASSERT_EQ(result.jacobianRank_, 4);
    if (AAD::Jit::Available())
        ASSERT_GT(afterSweeps, beforeSweeps);
    for (int k = 0; k < 4; ++k)
        ASSERT_NEAR(result.parameters_[k], targetG(0, k), 1e-8);

    const double eps = 1e-6;
    for (int col = 0; col < 4; ++col) {
        auto upG = result.model_->vol_->gValues_, dnG = result.model_->vol_->gValues_;
        upG(0, col) += eps;
        dnG(0, col) -= eps;
        const MultiFactorGSRModelData_ upM("up", original.curve_,
                                           Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("v", {"level"}, gKnots, upG, {TODAY},
                                                                                                      Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0))));
        const MultiFactorGSRModelData_ dnM("dn", original.curve_,
                                           Handle_<MultiFactorGSRVolData_>(new MultiFactorGSRVolData_("v", {"level"}, gKnots, dnG, {TODAY},
                                                                                                      Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0))));
        for (size_t row = 0; row < options.size(); ++row) {
            const double fd = (PriceGSREuropeanOption(upM, options[row]).price_ - PriceGSREuropeanOption(dnM, options[row]).price_) / (2.0 * eps);
            ASSERT_NEAR(result.quoteJacobian_(static_cast<int>(row), col), fd, 1e-7);
        }
    }
}

TEST(GSRCalibrationTest, TestMultiKnotSwaptionCalibrationMatchesTarget) {
    const auto original = EuropeanModel();
    Matrix_<> g(1, 2);
    g(0, 0) = 0.012;
    g(0, 1) = 0.012;
    const Vector_<Date_> gKnots{TODAY, TODAY.AddDays(365)};
    const Handle_<MultiFactorGSRVolData_> initVol(
        new MultiFactorGSRVolData_("vol", {"level"}, gKnots, g, {TODAY}, Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0)));
    const MultiFactorGSRModelData_ initial("initial", original.curve_, initVol);

    Matrix_<> targetG(1, 2);
    targetG(0, 0) = 0.018;
    targetG(0, 1) = 0.024;
    const Handle_<MultiFactorGSRVolData_> targetVol(
        new MultiFactorGSRVolData_("vol", {"level"}, gKnots, targetG, {TODAY}, Matrix_<>(1, 1, 1.0), Matrix_<>(1, 1, 1.0)));
    const MultiFactorGSRModelData_ targetModel("target", original.curve_, targetVol);

    Swaption_ s1 = Swaption();
    Swaption_ s2;
    s2.expiry_ = TODAY.AddDays(730);
    s2.strike_ = 0.03;
    for (int year = 3; year <= 5; ++year) {
        s2.fixed_.push_back({TODAY.AddDays(365 * year), 1.0});
        s2.floating_.push_back({TODAY.AddDays(365 * (year - 1)), TODAY.AddDays(365 * (year - 1)), TODAY.AddDays(365 * year),
                                TODAY.AddDays(365 * year), 1.0, 1.0, "12M"});
    }
    const Vector_<CalibrationQuote_> quotes{
        {"sw1", s1, PriceGSREuropeanOption(targetModel, s1).price_, 1e-6},
        {"sw2", s2, PriceGSREuropeanOption(targetModel, s2).price_, 1e-6},
    };
    const auto result = CalibrateGSRVolatility(initial, quotes, {{0, 0, 0.0, 0.06}, {0, 1, 0.0, 0.06}});
    ASSERT_TRUE(result.converged_) << result.terminationReason_;
    ASSERT_TRUE(result.fitWithinTolerance_);
    ASSERT_NEAR(result.parameters_[0], 0.018, 1e-7);
    ASSERT_NEAR(result.parameters_[1], 0.024, 1e-7);
}
