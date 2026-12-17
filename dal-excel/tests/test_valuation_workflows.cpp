#include <gtest/gtest.h>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/models.hpp>

#include <dal-excel/src/__valuationworkflows.hpp>

using namespace Dal;

namespace {
    const Date_ TODAY(2026, 9, 28), EXPIRY(2027, 9, 28), END(2028, 9, 28);

    Handle_<ModelData_> Model() { return NewBSModelData("BS", 100.0, 0.2, 0.05, 0.0); }

    Handle_<StorableEquityVanilla_> Put() {
        Handle_<StorableEquityVanilla_> result;
        EquityVanilla_New("PUT", 100.0, {EXPIRY}, &result);
        return result;
    }

    Handle_<StorableDiscountCurve_> Curve(double logDf) {
        return Handle_<StorableDiscountCurve_>(new StorableDiscountCurve_(DiscountLogDFNew("usd", "USD", {TODAY, END}, {0.0, logDf})));
    }
} // namespace

TEST(ExcelValuationWorkflowTest, TestInspectAndChooseByMethod) {
    Handle_<StorablePricingRequest_> request;
    const Handle_<Storable_> put(Put());
    PricingRequest_New(put, Model(), TODAY, Cell_(1.0), {}, {}, &request);
    Matrix_<Cell_> output;
    InspectPricingMethods(request, &output);
    ASSERT_EQ(output.Rows(), 4);
    ASSERT_EQ(Cell::ToString(output(1, 0)), "Analytic");
    ValueByPricingMethod(request, "", &output);
    ASSERT_EQ(Cell::ToString(output(1, 1)), "Black");
    ASSERT_EQ(Cell::ToString(output(1, 3)), "PV");
    ASSERT_NEAR(Cell::ToDouble(output(1, 4)), 5.573526, 1e-5);
    ASSERT_EQ(Cell::ToString(output(2, 3)), "Delta");
    ASSERT_NEAR(Cell::ToDouble(output(2, 4)), -0.363169, 1e-5);
    ASSERT_THROW(ValueByPricingMethod(request, "Unknown", &output), Exception_);
    ASSERT_THROW(PricingRequest_New(put, Model(), TODAY, Cell_(1.5), {}, {}, &request), Exception_);
    ASSERT_THROW(PricingRequest_New(put, Model(), TODAY, {}, Cell_(0.0), {}, &request), Exception_);
    ASSERT_THROW(PricingRequest_New(Handle_<Storable_>(Curve(-0.04)), Model(), TODAY, {}, {}, {}, &request), Exception_);
}

TEST(ExcelValuationWorkflowTest, TestReconcileOrderedScenarioSpills) {
    RatePricingMarket_ data;
    data.valuationTime_ = DateTime_(TODAY, 9);
    data.resultCurrency_ = Ccy_("USD");
    data.curveComponents_["usd"] = Curve(-0.04)->val_;
    const Handle_<StorableRatePricingMarket_> market(new StorableRatePricingMarket_(data));
    Handle_<StorableScenarioOption_> option;
    ScenarioOption_New("put", "USD", Put(), Model(), &option);
    Handle_<StorableScenarioPortfolio_> book;
    ScenarioPortfolio_New(market, {Handle_<Storable_>(option)}, &book);
    Handle_<StorableScenarioShift_> add, scale, curve;
    SpotShift_New("put", 1.0, 10.0, &add);
    SpotShift_New("put", 0.8, 0.0, &scale);
    LogDiscountShift_New("usd", END, -0.001, &curve);
    Handle_<StorableScenarioReport_> report;
    RevaluePortfolio(book, {Handle_<Storable_>(add), Handle_<Storable_>(scale), Handle_<Storable_>(curve)}, &report);
    Matrix_<Cell_> output;
    ScenarioReport_Get(report, "Steps", &output);
    ASSERT_EQ(output.Rows(), 4);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(output(2, 6)), 88.0);
    ASSERT_EQ(Cell::ToDate(output(3, 2)), END);
    ScenarioReport_Get(report, "Trades", &output);
    const double change = Cell::ToDouble(output(1, 4));
    ASSERT_GT(change, 0.0);
    ScenarioReport_Get(report, "Totals", &output);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(output(1, 1)), change);
    ASSERT_THROW(ScenarioReport_Get(report, "typo", &output), Exception_);
    EstimatePortfolioChange(book, {Handle_<Storable_>(add)}, &report);
    ScenarioReport_Get(report, "Settings", &output);
    ASSERT_TRUE(Cell::ToBool(output(1, 0)));
    ASSERT_FALSE(Cell::ToBool(output(1, 1)));
    ASSERT_FALSE(Cell::ToBool(output(1, 2)));
    ASSERT_THROW(RevaluePortfolio(book, {Handle_<Storable_>(option)}, &report), Exception_);
}

TEST(ExcelValuationWorkflowTest, TestSnapshotSpreadOverNamedProjection) {
    Handle_<StorableGsrTermProjection_> direct, spread;
    GsrTermProjection_New("A", "3M", Curve(-0.08), "", "", &direct);
    GsrTermProjection_New("B", "3M", Curve(-0.02), "A", "3M", &spread);
    Handle_<GSRCurveData_> result;
    const Vector_<Handle_<Storable_>> projections{Handle_<Storable_>(spread), Handle_<Storable_>(direct)};
    SnapshotGSRTermCurves("term", "OIS", "CSA1", Curve(-0.04), projections, {TODAY, END}, &result);
    ASSERT_NEAR(result->projectionLogDF_(0, 1), -0.10, 1e-14);
    ASSERT_NEAR(result->projectionLogDF_(1, 1), -0.08, 1e-14);
    const auto vol = NewGSRVolData("vol", {TODAY}, {0.0}, {TODAY}, {1.0});
    const auto model = NewGSRModelData("rates", result, vol);
    const Handle_<Storable_> product(new ScriptProductData_(
        "physical", {Cell_("STREAM swap"), Cell_(EXPIRY), Cell_(END)}, {"USD", "EXERCISE INTO swap", "swap PAYS 0.03"}));
    Handle_<StorablePricingRequest_> request;
    PricingRequest_New(product, model, TODAY, {}, Cell_(128.0), {}, &request);
    Matrix_<Cell_> output;
    ValueByPricingMethod(request, "MonteCarlo", &output);
    ASSERT_EQ(Cell::ToString(output(1, 1)), "PhysicalAMC");
    ASSERT_NEAR(Cell::ToDouble(output(1, 4)), 0.03 * std::exp(-0.04), 1e-12);
    ASSERT_THROW(SnapshotGSRTermCurves("term", "OIS", "CSA1", Curve(-0.04), {projections[0]}, {TODAY, END}, &result), Exception_);
}

TEST(ExcelValuationWorkflowTest, TestWithholdIncompleteCurrencyWhenOneSwapLacksHistory) {
    RatePricingMarket_ data;
    data.valuationTime_ = DateTime_(TODAY, 9);
    data.resultCurrency_ = Ccy_("USD");
    data.curveComponents_["usd"] = Curve(-0.04)->val_;
    const Handle_<StorableRatePricingMarket_> market(new StorableRatePricingMarket_(data));
    RateLegConvention_ leg;
    leg.paymentFrequency_ = PeriodLength_("3M");
    RateIndexConvention_ index;
    index.forecastTenor_ = leg.paymentFrequency_;
    const FixedFloatTradeTerms_ terms{100000.0, 0.05, true, leg, leg, index, {"USD-3M", 11, 0}, "usd", "usd"};
    const Date_ start(2026, 9, 1);
    const Handle_<Storable_> swap(
        new StorableRateTradeDefinition_({"swap", RateInstrumentType_("IRS"), start, start, EXPIRY, Ccy_("USD"), IrsTradeTerms_{terms}}));
    Handle_<StorableScenarioOption_> option;
    ScenarioOption_New("put", "USD", Put(), Model(), &option);
    Handle_<StorableScenarioPortfolio_> book;
    ScenarioPortfolio_New(market, {swap, Handle_<Storable_>(option)}, &book);
    Handle_<StorableScenarioReport_> report;
    RevaluePortfolio(book, {}, &report);
    Matrix_<Cell_> output;
    ScenarioReport_Get(report, "Trades", &output);
    ASSERT_EQ(output.Rows(), 3);
    ASSERT_TRUE(Cell::IsEmpty(output(1, 4)));
    ASSERT_FALSE(Cell::ToString(output(1, 5)).empty());
    ASSERT_DOUBLE_EQ(Cell::ToDouble(output(2, 4)), 0.0);
    ScenarioReport_Get(report, "Totals", &output);
    ASSERT_EQ(output.Rows(), 1);
}
