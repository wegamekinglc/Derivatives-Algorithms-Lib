#include <gtest/gtest.h>

#include <dal/curve/termcurves.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/gsrmarketcalibration.hpp>
#include <dal/script/simulation.hpp>
#include <dal/storage/json.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28), FIXING(2027, 9, 28), END(2027, 12, 28);
    const Ccy_ USD("USD");
    const TermCollateral_ CSA{USD, CollateralType_("OIS"), "CSA1"};
    const TermIndex_ A{USD, "A", PeriodLength_("3M")}, B{USD, "B", PeriodLength_("3M")};

    Handle_<DiscountCurve_> Flat(double rate) {
        return Handle_<DiscountCurve_>(NewDiscountLogDF("curve", "USD", {TODAY, END}, {0.0, -rate * (END - TODAY) / DAYS_PER_YEAR},
                                                       DayBasis::Act365F(), LogDfScheme_::Value_::LOG_LINEAR));
    }

    TermCurveBook_ Book() {
        TermCurveBook_ book;
        book.AddDiscount(CSA, Flat(0.02));
        book.AddProjection(CSA, A, Flat(0.04));
        book.AddProjection(CSA, B, Flat(0.05));
        return book;
    }

    Handle_<MultiFactorGSRModelData_> Gaussian(const Handle_<GSRCurveData_>& curve) {
        Matrix_<> g(3, 1, 0.01), h(3, 1, 0.0), rho(3, 3, 0.0);
        h(0, 0) = 1.0;
        for (int i = 0; i < 3; ++i)
            rho(i, i) = 1.0;
        const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", {"ois", "a", "b"}, {TODAY}, g, {TODAY}, h, rho));
        return Handle_<MultiFactorGSRModelData_>(new MultiFactorGSRModelData_("rates", curve, vol));
    }
} // namespace

TEST(GSRTermRouteTest, TestStaticForwardsAndDistinctRiskLabels) {
    const auto book = Book();
    const auto curve = SnapshotGSRTermCurves("usd", book, CSA, {A, B}, {TODAY, FIXING, END});
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {TODAY}, {0.0}, {TODAY}, {1.0}));
    const Handle_<ModelData_> model(new GSRModelData_("gsr", curve, vol));
    const Index::TermRate_ a(A, FIXING, END, DayBasis::Act365F()), b(B, FIXING, END, DayBasis::Act365F());
    const Script::ScriptProductData_ product("spread", {Cell_(FIXING)}, {"pay PAYS FIX(" + a.Name() + ") - FIX(" + b.Name() + ") ON 2027-12-28"});
    Script::ScriptValuationSettings_ valuation;
    valuation.evaluationDate_ = TODAY;
    Script::MonteCarloSettings_ settings;
    settings.enableAad_ = true;
    const auto risk = Script::MCSimulation<AAD::Number_>(product, model, 64, valuation, settings);
    const double df = book.Discount(CSA, TODAY, END);
    ASSERT_NEAR(risk.aggregated_ / 64.0, df * (book.Forward(CSA, a) - book.Forward(CSA, b)), 1e-12);
    const String_ suffix = ":" + Date::ToString(END);
    ASSERT_LT(risk["logdf:" + CSA.ProjectionRoute(A) + suffix], -3.0);
    ASSERT_GT(risk["logdf:" + CSA.ProjectionRoute(B) + suffix], 3.0);
}

TEST(GSRTermRouteTest, TestIndependentBasisFactorsSurviveArchive) {
    const auto curve = SnapshotGSRTermCurves("usd", Book(), CSA, {A, B}, {TODAY, FIXING, END});
    const GSRBasisModelData_ data("basis", Gaussian(curve), {CSA.ProjectionRoute(B), CSA.ProjectionRoute(A)}, {"b", "a"});
    const auto restored = handle_cast<GSRBasisModelData_>(JSON::ReadString(JSON::WriteString(data), false));
    ASSERT_TRUE(restored);
    AAD::GSR_<> model(*restored);
    Vector_<AAD::SampleDef_> definitions(1);
    definitions[0].indexNames_ = {Index::TermRate_(A, FIXING, END, DayBasis::Act365F()).Name(),
                                  Index::TermRate_(B, FIXING, END, DayBasis::Act365F()).Name()};
    model.Allocate({1.0}, definitions);
    model.Init({1.0}, definitions);
    AAD::Scenario_<> path;
    AAD::AllocatePath(definitions, path);
    model.GeneratePath({0.0, 0.0, 0.0}, &path);
    const auto base = path[0].observations_;
    model.GeneratePath({0.0, 1.0, 0.0}, &path);
    ASSERT_NE(base[0], path[0].observations_[0]);
    ASSERT_DOUBLE_EQ(base[1], path[0].observations_[1]);
    model.GeneratePath({0.0, 0.0, 1.0}, &path);
    ASSERT_DOUBLE_EQ(base[0], path[0].observations_[0]);
    ASSERT_NE(base[1], path[0].observations_[1]);
}

TEST(GSRTermRouteTest, TestTenorOnlyVolatilityQuotesCannotChooseAnIndex) {
    const auto curve = SnapshotGSRTermCurves("usd", Book(), CSA, {A, B}, {TODAY, FIXING, END});
    const Caplet_ caplet{FIXING, FIXING, END, END, 0.25, 0.25, "3M", 0.04, OptionType_("CALL")};
    const VolQuote_ quote{"caplet", caplet, 0.01, 0.001};
    ASSERT_THROW((void)ConvertVolQuotes(*curve, {quote}), Exception_);
    ASSERT_TRUE(ConvertVolQuotes(*curve, {}).empty());
}

TEST(GSRTermRouteTest, TestRejectAmbiguousOrMissingRoutes) {
    const auto curve = SnapshotGSRTermCurves("usd", Book(), CSA, {A}, {TODAY, FIXING, END});
    const auto gaussian = Gaussian(curve);
    AAD::GSR_<> model(*gaussian);
    ASSERT_FALSE(model.SupportsIndex(Index::TermRate_(B, FIXING, END, DayBasis::Act365F())));
    ASSERT_THROW((void)model.InitialLogProjection(1.0, "3M"), Exception_);
    ASSERT_THROW((void)GSRBasisModelData_("missing", gaussian, {"3M"}, {"a"}), Exception_);
    ASSERT_THROW((void)SnapshotGSRTermCurves("dup", Book(), CSA, {A, A}, {TODAY, END}), Exception_);
    const TermCollateral_ other{USD, CollateralType_("OIS"), "CSA2"};
    ASSERT_THROW((void)GSRCurveData_("mixed", TODAY, "USD", {TODAY, END}, {0., -0.02},
                                     {CSA.ProjectionRoute(A), other.ProjectionRoute(B)}, Matrix_<>(2, 2, 0.0)), Exception_);
}
