#include <gtest/gtest.h>

#include <cmath>

#include <dal-excel/src/__models_test_api.hpp>
#include <dal-excel/src/__xva_test_api.hpp>

using namespace Dal;

TEST(ExcelXvaTest, TestPortfolioSnapshotIncrementalMarketRiskSecondOrderAndAllocation) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const auto curve = NewGSRCurveData("eur_curve", today, "EUR", {today, y1, y2, y3}, {0.0, -0.02, -0.04, -0.06}, {}, Matrix_<>(0, 0));
    MultiFactorGSRVolSettings_ vol;
    vol.factorNames_ = {"f1"};
    vol.gKnotDates_ = vol.hKnotDates_ = {today};
    vol.gValues_ = Matrix_<>(1, 1, 0.01);
    vol.hValues_ = vol.correlations_ = Matrix_<>(1, 1, 1.0);
    const Handle_<ModelData_> model = NewMultiFactorGSRModelData("gsr1f", curve, NewMultiFactorGSRVolData("vol", vol));

    const double kAtm = std::expm1(0.02);
    Handle_<StorableXvaTrade_> swapA, swapB;
    XVA_SwapTrade_New("A", "NS1", y1, 2, 365, 1.0e6, kAtm + 0.001, true, &swapA);
    XVA_SwapTrade_New("B", "NS1", y1, 2, 365, 0.5e6, kAtm - 0.001, false, &swapB);

    const Vector_<Date_> obsDates{today, y1, y2, y3};
    Matrix_<Cell_> settings(6, 2);
    settings(0, 0) = Cell_("paths");
    settings(0, 1) = Cell_(1024.0);
    settings(1, 0) = Cell_("seed");
    settings(1, 1) = Cell_(77.0);
    settings(2, 0) = Cell_("cptyHazard");
    settings(2, 1) = Cell_(0.03);
    settings(3, 0) = Cell_("ownHazard");
    settings(3, 1) = Cell_(0.02);
    settings(4, 0) = Cell_("csaNettingSet");
    settings(4, 1) = Cell_("NS1");
    settings(5, 0) = Cell_("csaThreshold");
    settings(5, 1) = Cell_(2000.0);

    const Vector_<Handle_<Storable_>> bothTrades{Handle_<Storable_>(swapA), Handle_<Storable_>(swapB)};
    const Vector_<Handle_<Storable_>> onlyA{Handle_<Storable_>(swapA)};
    const Vector_<Handle_<Storable_>> onlyB{Handle_<Storable_>(swapB)};

    Handle_<StorableXvaPortfolioResult_> portRes;
    XVA_EvaluatePortfolio(model, bothTrades, obsDates, settings, &portRes);
    Matrix_<Cell_> cvaCell;
    XVA_Result_Get(portRes, "totalCva", &cvaCell);
    const double totalCva = Cell::ToDouble(cvaCell(0, 0));
    ASSERT_LT(totalCva, 0.0);

    Handle_<StorableXvaSnapshot_> snap;
    XVA_BuildSnapshot(model, onlyA, obsDates, settings, {}, &snap);
    Handle_<StorableXvaIncrementalResult_> incRes;
    XVA_FastIncremental(snap, onlyB, &incRes);
    Matrix_<Cell_> incCvaCell;
    XVA_IncrementalResult_Get(incRes, "incrementalCva", &incCvaCell);
    ASSERT_TRUE(std::isfinite(Cell::ToDouble(incCvaCell(0, 0))));

    Matrix_<Cell_> rs(1, 2);
    rs(0, 0) = Cell_("csaSmoothEpsilon");
    rs(0, 1) = Cell_(100.0);
    Handle_<StorableXvaMarketRiskResult_> mrRes;
    XVA_PortfolioMarketRisk(model, bothTrades, obsDates, settings, rs, &mrRes);
    Matrix_<Cell_> mrCva, mrLabels;
    XVA_MarketRisk_Get(mrRes, "cva", &mrCva);
    XVA_MarketRisk_Get(mrRes, "labels", &mrLabels);
    ASSERT_GT(mrLabels.Rows(), 0);
    ASSERT_TRUE(std::isfinite(Cell::ToDouble(mrCva(0, 0))));

    Matrix_<Cell_> so(1, 2);
    so(0, 0) = Cell_("smoothEpsilon");
    so(0, 1) = Cell_(100.0);
    Handle_<StorableXvaSecondOrderRiskResult_> soRes;
    XVA_PortfolioSecondOrderRisk(model, bothTrades, obsDates, settings, so, &soRes);
    Matrix_<Cell_> cgMat;
    XVA_SecondOrderRisk_Get(soRes, "crossGamma", &cgMat);
    ASSERT_GT(cgMat.Rows(), 0);
    ASSERT_GT(cgMat.Cols(), 0);

    Handle_<StorableXvaAllocationResult_> allocRes;
    XVA_TradeAllocation(model, bothTrades, obsDates, settings, "AumannShapley", &allocRes);
    Matrix_<Cell_> allocVals, baseColl;
    XVA_Allocation_Get(allocRes, "tradeCvaAllocation", &allocVals);
    XVA_Allocation_Get(allocRes, "baselineCollateralCva", &baseColl);
    ASSERT_EQ(allocVals.Rows(), 2);
    ASSERT_NEAR(Cell::ToDouble(allocVals(0, 0)) + Cell::ToDouble(allocVals(1, 0)) + Cell::ToDouble(baseColl(0, 0)), totalCva, 1e-8);

    Matrix_<Cell_> cirParams(2, 2);
    cirParams(0, 0) = Cell_("rhoMkt0");
    cirParams(0, 1) = Cell_(0.5);
    cirParams(1, 0) = Cell_("xi");
    cirParams(1, 1) = Cell_(0.08);
    Handle_<StorableXvaPortfolioResult_> cirRes;
    XVA_EvaluateCirWwrPortfolio(model, bothTrades, obsDates, cirParams, settings, &cirRes);
    Matrix_<Cell_> cirCva;
    XVA_Result_Get(cirRes, "totalCva", &cirCva);
    ASSERT_TRUE(std::isfinite(Cell::ToDouble(cirCva(0, 0))));

    Matrix_<Cell_> corrTbl, replTbl;
    XVA_EvaluateCorrelatedBilateral(model, bothTrades, obsDates, 0.4, "", settings, &corrTbl);
    ASSERT_EQ(corrTbl.Rows(), 5);
    ASSERT_LT(Cell::ToDouble(corrTbl(0, 1)), 0.0);

    XVA_EvaluateReplacementCloseout(model, bothTrades, obsDates, "", settings, &replTbl);
    ASSERT_EQ(replTbl.Rows(), 6);
    ASSERT_TRUE(std::isfinite(Cell::ToDouble(replTbl(2, 1))));
}

TEST(ExcelXvaTest, TestGsrSlvEnhancedPricing) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const auto curve = NewGSRCurveData("curve", today, "USD", {today, y1, y2}, {0.0, -0.03, -0.06}, {}, Matrix_<>(0, 0));
    MultiFactorGSRVolSettings_ vol;
    vol.factorNames_ = {"f1", "f2"};
    vol.gKnotDates_ = vol.hKnotDates_ = {today};
    vol.gValues_ = Matrix_<>(2, 1, 0.01);
    vol.hValues_ = Matrix_<>(2, 1, 1.0);
    vol.correlations_ = Matrix_<>(2, 2, 0.0);
    vol.correlations_(0, 0) = vol.correlations_(1, 1) = 1.0;
    const Handle_<ModelData_> model = NewMultiFactorGSRModelData("mf", curve, NewMultiFactorGSRVolData("vol", vol));

    Handle_<StorableFloatingCoupon_> flt;
    FloatingCoupon_New(y1, y1, y2, y2, 1.0, 1.0, "", &flt);
    Handle_<StorableEuropeanRateOption_> caplet;
    Caplet_New(y1, flt, 0.03, "CALL", &caplet);

    Matrix_<Cell_> settings(2, 2);
    settings(0, 0) = Cell_("paths");
    settings(0, 1) = Cell_(1024.0);
    settings(1, 0) = Cell_("seed");
    settings(1, 1) = Cell_(17.0);
    Matrix_<Cell_> priced;
    const Vector_<Handle_<Storable_>> optList{Handle_<Storable_>(caplet)};
    GSRSLVEnhanced_PriceOptions(model, optList, settings, &priced);
    ASSERT_EQ(priced.Rows(), 1);
    ASSERT_GT(Cell::ToDouble(priced(0, 0)), 0.0);
}

TEST(ExcelXvaTest, Phase8SimmCapitalAndAdvancedCollateralWorksheets) {
    const Date_ today(2026, 1, 5);
    const Date_ y1 = today.AddDays(365);
    const Date_ y2 = today.AddDays(730);
    const Date_ y3 = today.AddDays(1095);
    const auto curve =
        NewGSRCurveData("eur_p8", today, "EUR", {today, y1, y2, y3}, {0.0, -0.02, -0.04, -0.06}, {}, Matrix_<>(0, 0));
    MultiFactorGSRVolSettings_ vol;
    vol.factorNames_ = {"f1"};
    vol.gKnotDates_ = vol.hKnotDates_ = {today};
    vol.gValues_ = Matrix_<>(1, 1, 0.01);
    vol.hValues_ = vol.correlations_ = Matrix_<>(1, 1, 1.0);
    const Handle_<ModelData_> model = NewMultiFactorGSRModelData("gsr1f_p8", curve, NewMultiFactorGSRVolData("vol_p8", vol));

    Handle_<StorableXvaTrade_> swap;
    XVA_SwapTrade_New("SW1", "NS1", today, 3, 365, 5.0e6, std::expm1(0.02) - 0.003, true, &swap);
    const Vector_<Handle_<Storable_>> trades{Handle_<Storable_>(swap)};
    const Vector_<Date_> obs{today, y1, y2, y3};

    Matrix_<Cell_> settings(4, 2);
    settings(0, 0) = Cell_("paths");
    settings(0, 1) = Cell_(256.0);
    settings(1, 0) = Cell_("seed");
    settings(1, 1) = Cell_(88.0);
    settings(2, 0) = Cell_("cptyHazard");
    settings(2, 1) = Cell_(0.03);
    settings(3, 0) = Cell_("ownHazard");
    settings(3, 1) = Cell_(0.02);

    Matrix_<Cell_> simmOut, capOut, collOut;
    XVA_DynamicSimmMva(model, trades, obs, Matrix_<Cell_>(), settings, &simmOut);
    ASSERT_EQ(simmOut.Rows(), 6);
    ASSERT_LT(Cell::ToDouble(simmOut(0, 1)), 0.0);
    ASSERT_GT(Cell::ToDouble(simmOut(1, 1)), 0.0);

    XVA_SaCcrAndRegulatoryCapital(model, trades, obs, Matrix_<Cell_>(), settings, &capOut);
    ASSERT_EQ(capOut.Rows(), 8);
    ASSERT_GT(Cell::ToDouble(capOut(0, 1)), 0.0);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(capOut(7, 1)), 1.0);

    Matrix_<Cell_> collCfg(3, 2);
    collCfg(0, 0) = Cell_("assetHaircut");
    collCfg(0, 1) = Cell_(0.08);
    collCfg(1, 0) = Cell_("receivedIm");
    collCfg(1, 1) = Cell_(50000.0);
    collCfg(2, 0) = Cell_("disputeLagDays");
    collCfg(2, 1) = Cell_(30.0);
    XVA_AdvancedCollateral(model, trades, obs, collCfg, settings, &collOut);
    ASSERT_EQ(collOut.Rows(), 9);
    ASSERT_GT(Cell::ToDouble(collOut(5, 1)), 0.0);
}
