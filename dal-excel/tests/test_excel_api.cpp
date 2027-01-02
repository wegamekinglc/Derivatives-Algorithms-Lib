//
// Created by wegam on 2026/5/30.
//

#if defined(_WIN32) || defined(DAL_EXCEL_API_TESTS_PORTABLE)

#include <gtest/gtest.h>

#include <cmath>

#include <dal-excel/src/__curve_storable.hpp>
#include <dal-excel/src/__curvepricing_test_api.hpp>
#include <dal-excel/src/__xccy_test_api.hpp>
#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/curveinstrument.hpp>
#include <dal-public/src/curveprotocol.hpp>

namespace {
    using namespace Dal;

    Date_ Today() { return Date_(2025, 1, 16); }

    Handle_<StorableCurrencyPair_> Pair() { return Handle_<StorableCurrencyPair_>(new StorableCurrencyPair_(CurrencyPair_New("USD", "EUR"))); }

    Handle_<StorableRateLegConvention_> Leg(const char* basis) {
        return Handle_<StorableRateLegConvention_>(
            new StorableRateLegConvention_(RateLegConvention_New(PeriodLength_New("6M"), DayBasis_New(basis))));
    }

    Handle_<StorableRateIndexConvention_> Index(const char* basis) {
        return Handle_<StorableRateIndexConvention_>(
            new StorableRateIndexConvention_(RateIndexConvention_New(PeriodLength_New("3M"), DayBasis_New(basis), CollateralType_OIS())));
    }

    Handle_<StorableCrossCurrencySwapConfig_> ResettableConfig() {
        Handle_<StorableFxResetConvention_> reset;
        XccyResetConvention_New(0, "", "Preceding", 11, 0, &reset);

        Handle_<StorableCrossCurrencySwapConfig_> config;
        CrossCurrencySwapConfig_New(Pair(), Leg("ACT_365F"), Index("ACT_365F"), Leg("ACT_360"), Index("ACT_365F"), reset, "RESETTABLE", "USD-SOFR-3M",
                                    11, 0, "EUR-ESTR-3M", 11, 0, 110.0, 100.0, &config);
        return config;
    }

    Handle_<StorableJointXccyCalibrationResult_> JointResult(const Matrix_<Cell_>& settings, const Cell_& valuationTime = Cell_(DateTime_(Today()))) {
        const Date_ maturity = Today().AddDays(365);
        Vector_<Handle_<Storable_>> domestic;
        domestic.push_back(Handle_<Storable_>(new StorableYCInstrument_(DepositNew(
            Today(), Today(), maturity, 0.04, RateIndexConvention_New(PeriodLength_New("3M"), DayBasis_New("ACT_365F"), CollateralType_OIS())))));
        Vector_<Handle_<Storable_>> foreign;
        foreign.push_back(Handle_<Storable_>(new StorableYCInstrument_(DepositNew(
            Today(), Today(), maturity, 0.03, RateIndexConvention_New(PeriodLength_New("3M"), DayBasis_New("ACT_365F"), CollateralType_OIS())))));

        Handle_<StorableCrossCurrencySwap_> xccy;
        CrossCurrencySwap_Config_New(Today(), Today(), maturity, 0.001, ResettableConfig(), &xccy);
        Vector_<Handle_<Storable_>> basis{Handle_<Storable_>(xccy)};

        Handle_<StorableMarketFixingSnapshot_> fixings;
        MarketFixingSnapshot_New({}, {}, {}, &fixings);

        Handle_<StorableJointXccyCalibrationResult_> result;
        Calibrate_JointXccy(valuationTime, Pair(), "USD", 1.10, domestic, {maturity}, foreign, {maturity}, basis, {maturity}, fixings, settings,
                            &result);
        return result;
    }

    Handle_<StorableJointXccyCalibrationResult_> JointResult() {
        Matrix_<Cell_> settings(3, 2);
        settings(0, 0) = Cell_("initialGuess");
        settings(0, 1) = Cell_(0.01);
        settings(1, 0) = Cell_("tolerance");
        settings(1, 1) = Cell_(1.0e-9);
        settings(2, 0) = Cell_("maxEvaluations");
        settings(2, 1) = Cell_(400.0);
        return JointResult(settings);
    }

    Matrix_<Cell_> StagedSettings(const Vector_<std::pair<String_, Cell_>>& additions = {}) {
        Matrix_<Cell_> settings(3 + additions.size(), 2);
        settings(0, 0) = Cell_("fxSpot");
        settings(0, 1) = Cell_(1.10);
        settings(1, 0) = Cell_("initialGuess");
        settings(1, 1) = Cell_(0.01);
        settings(2, 0) = Cell_("tolerance");
        settings(2, 1) = Cell_(1.0e-8);
        for (int i = 0; i < additions.size(); ++i) {
            settings(3 + i, 0) = Cell_(additions[i].first);
            settings(3 + i, 1) = additions[i].second;
        }
        return settings;
    }

    Handle_<StorableCrossCurrencyCalibrationResult_>
    StagedResult(const Matrix_<Cell_>& settings, const Cell_& time = {}, const Handle_<StorableMarketFixingSnapshot_>& fixings = {}) {
        const Date_ maturity = Today().AddDays(2 * 365);
        const Vector_<Date_> curveKnots{Today(), maturity};
        const Vector_<> flatRates{0.04, 0.04};
        const auto domesticCurve = DiscountPWLFNew("usd_ois", "USD", curveKnots, flatRates);
        const auto foreignCurve = DiscountPWLFNew("eur_ois", "EUR", curveKnots, flatRates);
        const Handle_<StorableCurveBlock_> domestic(new StorableCurveBlock_(CurveBlockNew(domesticCurve, DayBasis_New("ACT_365F"))));
        const Handle_<StorableCurveBlock_> foreign(new StorableCurveBlock_(CurveBlockNew(foreignCurve, DayBasis_New("ACT_360"))));

        const auto instrument = CrossCurrencySwapNew(Today(), Today(), maturity, 0.01, Pair()->val_, 100.0, 100.0 / 1.10,
                                                     RateLegConvention_New(PeriodLength_New("6M"), DayBasis_New("ACT_365F")),
                                                     RateIndexConvention_New(PeriodLength_New("3M"), DayBasis_New("ACT_360"), CollateralType_OIS()),
                                                     RateLegConvention_New(PeriodLength_New("6M"), DayBasis_New("ACT_360")),
                                                     RateIndexConvention_New(PeriodLength_New("6M"), DayBasis_New("ACT_360"), CollateralType_OIS()));
        Vector_<Handle_<Storable_>> instruments{
            Handle_<Storable_>(new StorableCrossCurrencySwap_(instrument)),
        };

        Handle_<StorableCrossCurrencyCalibrationResult_> result;
        Calibrate_XccyMarket(Today(), "USD", "EUR", domestic, foreign, instruments, {maturity}, settings, time, fixings, &result);
        return result;
    }

    Handle_<StorableCrossCurrencyCalibrationResult_> StagedResult() { return StagedResult(StagedSettings()); }

    Vector_<Handle_<Storable_>> RefitTrades() {
        Handle_<StorableRateTradeDefinition_> header, trade;
        RateTradeHeader_New("refit", Today(), Today(), Today().AddDays(730), "USD", &header);
        RateXccyTrade_New(header, 1., 0.001, true, true, ResettableConfig(), &trade);
        return {Handle_<Storable_>(trade), Handle_<Storable_>(trade)};
    }

    void AssertFixedSpillMatchesRefit(const Handle_<StorableRateTradeDefinition_>& trade,
                                      const Handle_<StorableCrossCurrencyCalibrationResult_>& base,
                                      const Cell_& valuationTime,
                                      const Handle_<StorableMarketFixingSnapshot_>& snapshot,
                                      const Matrix_<Cell_>& refit) {
        const Handle_<StorableCurveBlock_> domestic(new StorableCurveBlock_(base->spec_.domesticCurveBlock_));
        const Handle_<StorableCurveBlock_> foreign(new StorableCurveBlock_(base->spec_.foreignCurveBlock_));
        Handle_<StorableDiscountCurve_> basis;
        XccyCalibrationResult_Get_BasisCurve(base, &basis);
        Handle_<StorableRatePricingMarket_> market;
        RatePricingMarket_New(valuationTime, "USD", {}, {}, snapshot, domestic, foreign, base->spec_.fxSpot_, "USD", basis, &market);
        Matrix_<Cell_> fixed;
        XccyFxSpotDelta_Spill(trade, market, &fixed);
        ASSERT_EQ(fixed.Rows(), 2);
        ASSERT_EQ(fixed.Cols(), 10);
        for (int col = 0; col < fixed.Cols(); ++col)
            ASSERT_EQ(fixed(1, col), refit(1, col)) << col;
    }

    Matrix_<Cell_> IntradayRefit(int hour, const Cell_& valuationTime, const Cell_& fxFixing = {}) {
        const Date_ start(2024, 7, 16);
        Handle_<StorableFxResetConvention_> reset;
        XccyResetConvention_New(0, "", "Preceding", hour, 0, &reset);
        Handle_<StorableCrossCurrencySwapConfig_> config;
        CrossCurrencySwapConfig_New(Pair(), Leg("ACT_365F"), Index("ACT_365F"), Leg("ACT_360"), Index("ACT_365F"), reset, "MARK_TO_MARKET",
                                    "USD-SOFR-3M", 9, 0, "EUR-ESTR-3M", 12, 0, 110.0, 100.0, &config);
        Handle_<StorableRateTradeDefinition_> header, trade;
        RateTradeHeader_New("intraday", start, start, Date_(2026, 1, 16), "USD", &header);
        RateXccyTrade_New(header, 1., 0.001, true, true, config, &trade);

        // The 9am coupon fixing differs from the projected rate, exposing the later FX reset.
        Vector_<String_> indices{"USD-SOFR-3M", "EUR-ESTR-3M", "USD-SOFR-3M"};
        Vector_<Cell_> times{Cell_(DateTime_(start, 9, 0)), Cell_(DateTime_(start, 12, 0)), Cell_(DateTime_(Today(), 9, 0))};
        Vector_<> values{0.03, 0.03, 0.03};
        if (!Cell::IsEmpty(fxFixing)) {
            indices.push_back("FX[EUR/USD]");
            times.push_back(fxFixing);
            values.push_back(1.35);
        }
        Handle_<StorableMarketFixingSnapshot_> snapshot;
        MarketFixingSnapshot_New(indices, times, values, &snapshot);
        const auto base = StagedResult(StagedSettings(), valuationTime, snapshot);
        Matrix_<Cell_> spill;
        XccyFxSpotRefitDeltaBatch_Spill({Handle_<Storable_>(trade)}, base, 1e-4, &spill);
        AssertFixedSpillMatchesRefit(trade, base, valuationTime, snapshot, spill);
        return spill;
    }

    void AssertSameIntradayRisk(const Matrix_<Cell_>& actual, const Matrix_<Cell_>& expected) {
        for (int col : {8, 12, 13, 17})
            ASSERT_EQ(Cell::ToString(actual(1, col)), "OK") << Cell::ToString(actual(1, 9));
        for (int col : {3, 6, 10, 11, 14, 18})
            ASSERT_EQ(Cell::ToDouble(actual(1, col)), Cell::ToDouble(expected(1, col)));
    }

    void AssertMissingIntradayFixing(const Matrix_<Cell_>& spill) {
        for (int col : {8, 12})
            ASSERT_EQ(Cell::ToString(spill(1, col)), "MISSING_HISTORICAL_FIXING");
        for (int col : {13, 17})
            ASSERT_EQ(Cell::ToString(spill(1, col)), "NOT_PRICED");
        for (int col : {6, 10, 11, 14, 18})
            ASSERT_TRUE(Cell::IsEmpty(spill(1, col)));
    }

    void AssertFraFixingResult(const Handle_<StorableRateTradeDefinition_>& trade,
                               const Handle_<StorableRatePricingMarket_>& market,
                               double time,
                               double serial,
                               bool fixed) {
        const auto price = PriceRateTrade(trade->val_, market->val_);
        Matrix_<Cell_> spill;
        RateTradeNodeSensitivitiesBatch_Spill({Handle_<Storable_>(trade)}, {"forecast"}, market, &spill);
        ASSERT_EQ(spill.Rows(), 1);
        if (time > serial && !fixed) {
            ASSERT_FALSE(price.succeeded_);
            ASSERT_EQ(price.missingHistoricalFixings_.size(), 1u);
            ASSERT_EQ(Cell::ToString(spill(0, 2)), "TRADE_VALIDATION_FAILED");
            ASSERT_TRUE(Cell::IsEmpty(spill(0, 5)));
            return;
        }
        const double tenor = 90.0 / 365.0;
        const double df = std::exp(-0.04 * tenor);
        const bool projected = time < serial || !fixed;
        ASSERT_TRUE(price.succeeded_) << price.error_;
        ASSERT_NEAR(price.pv_, projected ? 1e6 * (1. - df) : 0., 1e-8);
        ASSERT_TRUE(Cell::IsEmpty(spill(0, 2)));
        ASSERT_NEAR(Cell::ToDouble(spill(0, 3)), price.pv_, 1e-8);
        ASSERT_NEAR(Cell::ToDouble(spill(0, 5)), projected ? 1e6 * tenor * df : 0., 1e-8);
    }

    Handle_<StorableRateQuoteRiskProvenance_> JointProvenance(const Handle_<StorableJointXccyCalibrationResult_>& result,
                                                              const Cell_& valuationTime) {
        Handle_<StorableCurveBlock_> domestic, foreign;
        Handle_<StorableDiscountCurve_> basis;
        JointXccyCalibrationResult_Get_DomesticBlock(result, &domestic);
        JointXccyCalibrationResult_Get_ForeignBlock(result, &foreign);
        JointXccyCalibrationResult_Get_BasisCurve(result, &basis);
        const CollateralType_ ois(CollateralType_::Value_::OIS);
        const Vector_<Handle_<Storable_>> curves = {
            Handle_<Storable_>(new StorableDiscountCurve_(domestic->val_->DiscountCurves().at(ois))),
            Handle_<Storable_>(new StorableDiscountCurve_(foreign->val_->DiscountCurves().at(ois))),
            Handle_<Storable_>(basis),
        };
        REQUIRE(curves.size() == result->val_.parameterRanges_.size(), "Unexpected joint XCCY parameter range count");
        Vector_<String_> blockKeys, componentKeys;
        for (int index = 0; index < static_cast<int>(curves.size()); ++index) {
            blockKeys.push_back(result->val_.parameterRanges_[index].name_);
            componentKeys.push_back("joint-component-" + String::FromInt(index));
        }
        const Handle_<StorableMarketFixingSnapshot_> fixings(new StorableMarketFixingSnapshot_(result->val_.fixings_));
        Handle_<StorableRatePricingMarket_> market;
        RatePricingMarket_New(valuationTime, "USD", componentKeys, curves, fixings, domestic, foreign, 1.10, "USD", basis, &market);
        Handle_<StorableRateQuoteRiskProvenance_> provenance;
        JointXccyQuoteRiskProvenance_New(result, "joint", blockKeys, componentKeys, market, &provenance);
        return provenance;
    }

    Handle_<StorableRatePricingMarket_>
    StagedPricingMarket(const Handle_<StorableCrossCurrencyCalibrationResult_>& result, Vector_<String_>* blockKeys, Vector_<String_>* componentKeys) {
        blockKeys->push_back(String_("basis:xccy_basis_") + result->spec_.basisPair_.domestic_.String());
        componentKeys->push_back("staged-basis-component");
        RatePricingMarket_ market;
        market.valuationTime_ = result->spec_.valuationTime_.IsValid() ? result->spec_.valuationTime_ : DateTime_(result->spec_.today_);
        market.resultCurrency_ = result->spec_.basisPair_.domestic_;
        market.curveComponents_[componentKeys->front()] = result->basisCurve_;
        market.fixings_ = result->val_.market_.Fixings();
        market.xccyMarket_ = std::make_shared<CrossCurrencyMarket_>(result->val_.market_);
        return Handle_<StorableRatePricingMarket_>(new StorableRatePricingMarket_(market));
    }
} // namespace

TEST(ExcelApiTest, TestConfiguredCrossCurrencySwapConstruction) {
    const auto config = ResettableConfig();
    ASSERT_TRUE(config);
    ASSERT_EQ(config->val_.notionalMode_.Switch(), Dal::XccyNotionalMode_::Value_::RESETTABLE);
    ASSERT_EQ(config->val_.fxReset_.fixingHour_, 11);
    ASSERT_EQ(config->val_.domesticRateFixing_.indexName_, Dal::String_("USD-SOFR-3M"));

    Dal::Handle_<Dal::StorableCrossCurrencySwap_> instrument;
    CrossCurrencySwap_Config_New(Today(), Today(), Today().AddDays(365), 0.001, config, &instrument);
    ASSERT_TRUE(instrument);
    ASSERT_EQ(instrument->val_->Config().notionalMode_.Switch(), Dal::XccyNotionalMode_::Value_::RESETTABLE);
}

TEST(ExcelApiTest, TestMarketFixingSnapshotRejectsNonParallelInputs) {
    Dal::Handle_<Dal::StorableMarketFixingSnapshot_> snapshot;
    ASSERT_THROW(MarketFixingSnapshot_New({"USD-SOFR-3M"}, {}, {0.04}, &snapshot), Dal::Exception_);
    ASSERT_THROW(MarketFixingSnapshot_New({"USD-SOFR-3M"}, {Dal::Cell_(Dal::DateTime_(Today(), 11, 0))}, {}, &snapshot), Dal::Exception_);

    const Dal::Cell_ fixingTime(Dal::DateTime_(Today(), 11, 0));
    ASSERT_THROW(MarketFixingSnapshot_New({"USD-SOFR-3M", "USD-SOFR-3M"}, {fixingTime, fixingTime}, {0.04, 0.041}, &snapshot), Dal::Exception_);
}

TEST(ExcelApiTest, TestJointCalibrationAndEveryResultView) {
    const auto result = JointResult();
    ASSERT_TRUE(result);

    Dal::Handle_<Dal::StorableCurveBlock_> domestic;
    Dal::Handle_<Dal::StorableCurveBlock_> foreign;
    Dal::Handle_<Dal::StorableDiscountCurve_> basis;
    JointXccyCalibrationResult_Get_DomesticBlock(result, &domestic);
    JointXccyCalibrationResult_Get_ForeignBlock(result, &foreign);
    JointXccyCalibrationResult_Get_BasisCurve(result, &basis);
    ASSERT_TRUE(domestic);
    ASSERT_TRUE(foreign);
    ASSERT_TRUE(basis);
    ASSERT_EQ(domestic->val_, result->domesticBlock_);
    ASSERT_EQ(foreign->val_, result->foreignBlock_);
    ASSERT_EQ(basis->val_, result->basisCurve_);

    const auto& calibration = result->val_;
    const char* const attributes[] = {"FxFoRwArDs", "mArKeTrAtEs", "MoDeLrAtEs", "rEsIdUaLs", "JaCoBiAn", "eFfJaCoBiAnInVeRsE",
                                      "PaRaMeTeRrAnGeS", "rEsIdUaLrAnGeS"};
    const int rows[] = {
        static_cast<int>(JointXccyResultFxForwards(calibration).dates_.size()),
        static_cast<int>(JointXccyResultMarketRates(calibration).size()),
        static_cast<int>(JointXccyResultModelRates(calibration).size()),
        static_cast<int>(JointXccyResultResiduals(calibration).size()),
        JointXccyResultJacobian(calibration).Rows(),
        JointXccyResultEffJacobianInverse(calibration).Rows(),
        static_cast<int>(JointXccyResultParameterRanges(calibration).size()),
        static_cast<int>(JointXccyResultResidualRanges(calibration).size()),
    };
    const int cols[] = {
        2,
        1,
        1,
        1,
        JointXccyResultJacobian(calibration).Cols(),
        JointXccyResultEffJacobianInverse(calibration).Cols(),
        3,
        3,
    };
    Matrix_<Cell_> values[8];
    for (int i = 0; i < 8; ++i) {
        const char* const attribute = attributes[i];
        auto& value = values[i];
        JointXccyCalibrationResult_Get(result, attribute, &value);
        ASSERT_EQ(value.Rows(), rows[i]) << attribute;
        ASSERT_EQ(value.Cols(), cols[i]) << attribute;
    }

    const auto& forwards = JointXccyResultFxForwards(calibration);
    for (int i = 0; i < forwards.dates_.size(); ++i) {
        ASSERT_EQ(Cell::ToDate(values[0](i, 0)), forwards.dates_[i]);
        ASSERT_DOUBLE_EQ(Cell::ToDouble(values[0](i, 1)), forwards.forwards_[i]);
    }
    const Vector_<>* const vectors[] = {
        &JointXccyResultMarketRates(calibration),
        &JointXccyResultModelRates(calibration),
        &JointXccyResultResiduals(calibration),
    };
    for (int view = 0; view < 3; ++view)
        for (int row = 0; row < vectors[view]->size(); ++row)
            ASSERT_DOUBLE_EQ(Cell::ToDouble(values[view + 1](row, 0)), (*vectors[view])[row]);
    const Matrix_<>* const matrices[] = {
        &JointXccyResultJacobian(calibration),
        &JointXccyResultEffJacobianInverse(calibration),
    };
    for (int view = 0; view < 2; ++view)
        for (int row = 0; row < matrices[view]->Rows(); ++row)
            for (int col = 0; col < matrices[view]->Cols(); ++col)
                ASSERT_DOUBLE_EQ(Cell::ToDouble(values[view + 4](row, col)), (*matrices[view])(row, col));
    const Vector_<CalibrationBlockRange_>* const ranges[] = {
        &JointXccyResultParameterRanges(calibration),
        &JointXccyResultResidualRanges(calibration),
    };
    for (int view = 0; view < 2; ++view)
        for (int row = 0; row < ranges[view]->size(); ++row) {
            ASSERT_EQ(Cell::ToString(values[view + 6](row, 0)), (*ranges[view])[row].name_);
            ASSERT_DOUBLE_EQ(Cell::ToDouble(values[view + 6](row, 1)), (*ranges[view])[row].offset_);
            ASSERT_DOUBLE_EQ(Cell::ToDouble(values[view + 6](row, 2)), (*ranges[view])[row].size_);
        }
}

TEST(ExcelApiTest, TestUnknownJointResultViewListsEveryAcceptedAttribute) {
    const auto result = JointResult();
    for (const char* attribute : {"unknown", "DOMESTICBLOCK", "FOREIGNBLOCK", "BASISCURVE"}) {
        try {
            Dal::Matrix_<Dal::Cell_> value;
            JointXccyCalibrationResult_Get(result, attribute, &value);
            FAIL() << "Expected an unknown joint result attribute to fail";
        } catch (const Dal::Exception_& exception) {
            const std::string message(exception.what());
            const std::string expected =
                std::string("Unknown joint XCCY calibration attribute: ") + attribute +
                " (accepted views: domesticBlock, foreignBlock, basisCurve, fxForwards, marketRates, modelRates, residuals, jacobian, "
                "effJacobianInverse, parameterRanges, residualRanges; use the dedicated DOMESTICBLOCK, FOREIGNBLOCK, and BASISCURVE getter "
                "functions for handle views)";
            ASSERT_GE(message.size(), expected.size());
            ASSERT_EQ(message.substr(message.size() - expected.size()), expected);
        }
    }
}

TEST(ExcelApiTest, TestUnknownJointSettingsKeyListsEveryAcceptedKey) {
    Dal::Matrix_<Dal::Cell_> settings(1, 2);
    settings(0, 0) = Dal::Cell_("bogusKey");
    settings(0, 1) = Dal::Cell_(1.0);
    try {
        JointResult(settings);
        FAIL() << "Expected an unknown joint settings key to fail";
    } catch (const Dal::Exception_& exception) {
        const std::string message(exception.what());
        // the settings dictionary stores condensed (uppercase) keys, as in Dictionary_::At errors
        ASSERT_NE(message.find("BOGUSKEY"), std::string::npos) << message;
        for (const char* key : {"domesticCurveName", "basisSmoothingWeight", "solveMode", "jacobianMode", "computeForwardJacobian"})
            ASSERT_NE(message.find(key), std::string::npos) << key << ": " << message;
    }
}

TEST(ExcelApiTest, TestXccyFxSpotRefitDeltaBatchSpill) {
    const DateTime_ time(Today(), 11, 0);
    Handle_<StorableMarketFixingSnapshot_> snapshot;
    MarketFixingSnapshot_New({"USD-SOFR-3M"}, {Cell_(time)}, {0.0}, &snapshot);
    const auto base = StagedResult(StagedSettings(), Cell_(time), snapshot);
    ASSERT_EQ(base->val_.market_.ValuationTime(), time);
    ASSERT_EQ(base->val_.market_.Fixings(), snapshot->val_);
    Matrix_<Cell_> spill;
    XccyFxSpotRefitDeltaBatch_Spill(RefitTrades(), base, 1e-4, &spill);
    const Vector_<String_> headers{
        "InstrumentId", "Domestic",           "Foreign",    "Pv",     "PvCurrency", "SpotUnit", "FixedDelta",       "DeltaUnit", "FixedStatus",
        "FixedError",   "RefitDelta",         "Difference", "Status", "UpStatus",   "UpPv",     "UpMaxAbsResidual", "UpError",   "DownStatus",
        "DownPv",       "DownMaxAbsResidual", "DownError"};
    ASSERT_EQ(spill.Rows(), 3);
    ASSERT_EQ(spill.Cols(), headers.size());
    for (int col = 0; col < spill.Cols(); ++col) {
        ASSERT_EQ(Cell::ToString(spill(0, col)), headers[col]);
        ASSERT_EQ(spill(1, col), spill(2, col));
    }
    ASSERT_EQ(Cell::ToString(spill(1, 5)), "USD/EUR");
    ASSERT_EQ(Cell::ToString(spill(1, 7)), "EUR");
    for (int col : {8, 12, 13, 17})
        ASSERT_EQ(Cell::ToString(spill(1, col)), "OK");
    const double expected = (Cell::ToDouble(spill(1, 14)) - Cell::ToDouble(spill(1, 18))) / 2e-4;
    ASSERT_NEAR(Cell::ToDouble(spill(1, 10)), expected, 1e-9);
    ASSERT_NEAR(Cell::ToDouble(spill(1, 11)), expected - Cell::ToDouble(spill(1, 6)), 1e-9);
    XccyFxSpotRefitDeltaBatch_Spill({}, base, 1e-4, &spill);
    ASSERT_EQ(spill.Rows(), 1);
    ASSERT_THROW(XccyFxSpotRefitDeltaBatch_Spill({}, {}, 1e-4, &spill), Exception_);
}

TEST(ExcelApiTest, TestFraFixingSerialIndependentOfXccyBlocks) {
    const Date_ end = Today().AddDays(90);
    const auto usd = DiscountPWCNew("usd", "USD", {end}, {0.04});
    const Handle_<Storable_> component(new StorableDiscountCurve_(usd));
    const Handle_<StorableCurveBlock_> domestic(new StorableCurveBlock_(CurveBlockNew(usd)));
    const Handle_<StorableCurveBlock_> foreign(new StorableCurveBlock_(CurveBlockNew(DiscountPWCNew("eur", "EUR", {end}, {0.03}))));
    Handle_<StorableRateTradeDefinition_> header, trade;
    RateTradeHeader_New("fra", Today(), Today(), end, "USD", &header);
    Handle_<StorableMarketFixingSnapshot_> empty;
    MarketFixingSnapshot_New({}, {}, {}, &empty);
    struct MarketInputs_ {
        Handle_<StorableCurveBlock_> domestic_, foreign_;
        double fxSpot_;
        String_ collateral_;
    };
    const MarketInputs_ markets[] = {{{}, {}, 0., ""}, {domestic, foreign, 1.10, "USD"}};
    for (int hour : {10, 11}) {
        SCOPED_TRACE(hour);
        Handle_<StorableFixingIdentity_> identity;
        RateFixingIdentity_New("USD-SOFR", hour, 0, &identity);
        RateFraTrade_New(header, 1'000'000., 0., true, true, ::Index("ACT_365F"), identity, "forecast", "discount", &trade);
        const double serial = Date::ToExcel(Today()) + hour / 24.0;
        Handle_<StorableMarketFixingSnapshot_> zero;
        MarketFixingSnapshot_New({"USD-SOFR"}, {Cell_(serial)}, {0.0}, &zero);
        for (double time : {std::nextafter(serial, 0.), serial, std::nextafter(serial, serial + 1.), Date::ToExcel(Today()) + 0.5}) {
            SCOPED_TRACE(time);
            for (bool fixed : {false, true}) {
                SCOPED_TRACE(fixed);
                for (const auto& inputs : markets) {
                    SCOPED_TRACE(bool(inputs.domestic_));
                    Handle_<StorableRatePricingMarket_> market;
                    RatePricingMarket_New(Cell_(time), "USD", {"forecast", "discount"}, {component, component}, fixed ? zero : empty,
                                          inputs.domestic_, inputs.foreign_, inputs.fxSpot_, inputs.collateral_, {}, &market);
                    AssertFraFixingResult(trade, market, time, serial, fixed);
                }
            }
        }
    }
}

TEST(ExcelApiTest, TestXccyFxSpotRefitMinuteSerialMatchesNativeFixing) {
    for (int hour : {10, 11}) {
        SCOPED_TRACE(hour);
        const Cell_ native(DateTime_(Today(), hour, 0));
        const Cell_ serial(Date::ToExcel(Today()) + hour / 24.0);
        const auto known = IntradayRefit(hour, native, native);
        const auto projected = IntradayRefit(hour, native);
        ASSERT_EQ(Cell::ToString(known(1, 12)), "OK") << Cell::ToString(known(1, 9));
        ASSERT_EQ(Cell::ToString(projected(1, 12)), "OK") << Cell::ToString(projected(1, 9));
        const double accrual = (Date_(2025, 7, 16) - Today()) / 365.;
        const double fixingDelta = 100. * (1. - (1. + .03 * accrual) * std::exp(-.04 * accrual));
        ASSERT_NEAR(Cell::ToDouble(known(1, 10)) - Cell::ToDouble(projected(1, 10)), fixingDelta, 1e-8);
        AssertSameIntradayRisk(IntradayRefit(hour, serial, serial), known);
        AssertSameIntradayRisk(IntradayRefit(hour, serial), projected);
        const Cell_ noon(Date::ToExcel(Today()) + 0.5);
        AssertSameIntradayRisk(IntradayRefit(hour, noon, serial), known);
        AssertMissingIntradayFixing(IntradayRefit(hour, noon));
    }
}

TEST(ExcelApiTest, TestXccyFxSpotRefitAdjacentSerialsStayDistinct) {
    for (int hour : {10, 11}) {
        SCOPED_TRACE(hour);
        const double serial = Date::ToExcel(Today()) + hour / 24.0;
        const Cell_ before(std::nextafter(serial, 0.0)), after(std::nextafter(serial, serial + 1.0));
        const Cell_ native(DateTime_(Today(), hour, 0));
        const auto projected = IntradayRefit(hour, native);
        const auto known = IntradayRefit(hour, native, native);
        AssertSameIntradayRisk(IntradayRefit(hour, before), projected);
        AssertSameIntradayRisk(IntradayRefit(hour, before, Cell_(serial)), projected);
        AssertSameIntradayRisk(IntradayRefit(hour, after, Cell_(serial)), known);
        AssertMissingIntradayFixing(IntradayRefit(hour, after));
        for (const auto& adjacent : {before, after}) {
            AssertSameIntradayRisk(IntradayRefit(hour, Cell_(serial), adjacent), projected);
            AssertMissingIntradayFixing(IntradayRefit(hour, Cell_(Date::ToExcel(Today()) + 0.5), adjacent));
        }
    }
}

TEST(ExcelApiTest, TestXccyFxSpotRefitDeltaMissingSideIsBlank) {
    auto spec = StagedResult()->spec_;
    auto config = spec.instruments_.front()->Config();
    config.convention_.initialNotionalExchange_ = false;
    spec.instruments_ = {CrossCurrencySwapNew(Today(), Today(), spec.knotDates_.front(), -0.01, config)};
    spec.initialGuess_ = 0.0;
    spec.tolerance_ = 0.015;
    spec.maxEvaluations_ = 1;
    const CrossCurrencyCalibrationOptions_ options;
    const auto fit = CalibrateXccyMarket(spec, options);
    const Handle_<StorableCrossCurrencyCalibrationResult_> base(
        new StorableCrossCurrencyCalibrationResult_(fit, spec, options, XccyResultBasisCurve(fit)));
    Matrix_<Cell_> spill;
    XccyFxSpotRefitDeltaBatch_Spill(RefitTrades(), base, 0.02, &spill);
    ASSERT_TRUE(Cell::IsDouble(spill(1, 6)));
    ASSERT_EQ(Cell::ToString(spill(1, 12)), "REFIT_FAILED");
    ASSERT_EQ(Cell::ToString(spill(1, 13)), "OK");
    ASSERT_TRUE(Cell::IsDouble(spill(1, 14)));
    ASSERT_EQ(Cell::ToString(spill(1, 17)), "NOT_CONVERGED");
    ASSERT_FALSE(Cell::IsEmpty(spill(1, 20)));
    for (int col : {10, 11, 18, 19})
        ASSERT_TRUE(Cell::IsEmpty(spill(1, col)));
}

TEST(ExcelApiTest, TestStagedCalibrationExposesFrozenSensitivityViews) {
    const auto result = StagedResult();
    ASSERT_TRUE(result);

    Matrix_<Cell_> marketRates;
    Matrix_<Cell_> modelRates;
    Matrix_<Cell_> residuals;
    Matrix_<Cell_> maxAbsResidual;
    Matrix_<Cell_> rmsResidual;
    Matrix_<Cell_> instrumentNames;
    Matrix_<Cell_> knotDates;
    Matrix_<Cell_> jacobian;
    Matrix_<Cell_> inverse;
    XccyCalibrationResult_Get(result, "marketRates", &marketRates);
    XccyCalibrationResult_Get(result, "modelRates", &modelRates);
    XccyCalibrationResult_Get(result, "residuals", &residuals);
    XccyCalibrationResult_Get(result, "maxAbsResidual", &maxAbsResidual);
    XccyCalibrationResult_Get(result, "rmsResidual", &rmsResidual);
    XccyCalibrationResult_Get(result, "instrumentNames", &instrumentNames);
    XccyCalibrationResult_Get(result, "parameterKnotDates", &knotDates);
    XccyCalibrationResult_Get(result, "jacobian", &jacobian);
    XccyCalibrationResult_Get(result, "effJacobianInverse", &inverse);
    ASSERT_EQ(marketRates.Rows(), 1);
    ASSERT_EQ(marketRates.Cols(), 1);
    ASSERT_EQ(modelRates.Rows(), 1);
    ASSERT_EQ(modelRates.Cols(), 1);
    ASSERT_EQ(residuals.Rows(), 1);
    ASSERT_EQ(residuals.Cols(), 1);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(marketRates(0, 0)), 0.01);
    const double modelRate = Cell::ToDouble(modelRates(0, 0));
    const double residual = Cell::ToDouble(residuals(0, 0));
    ASSERT_TRUE(std::isfinite(modelRate));
    ASSERT_TRUE(std::isfinite(residual));
    ASSERT_NEAR(modelRate - Cell::ToDouble(marketRates(0, 0)), residual, 1.0e-15);
    ASSERT_EQ(maxAbsResidual.Rows(), 1);
    ASSERT_EQ(maxAbsResidual.Cols(), 1);
    ASSERT_EQ(rmsResidual.Rows(), 1);
    ASSERT_EQ(rmsResidual.Cols(), 1);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(maxAbsResidual(0, 0)), std::abs(residual));
    ASSERT_DOUBLE_EQ(Cell::ToDouble(rmsResidual(0, 0)), std::abs(residual));
    ASSERT_EQ(instrumentNames.Rows(), 1);
    ASSERT_EQ(instrumentNames.Cols(), 1);
    ASSERT_TRUE(Cell::IsString(instrumentNames(0, 0)));
    ASSERT_EQ(knotDates.Rows(), 1);
    ASSERT_EQ(knotDates.Cols(), 1);
    ASSERT_TRUE(Cell::IsDate(knotDates(0, 0)));
    ASSERT_EQ(Cell::ToDate(knotDates(0, 0)), Today().AddDays(2 * 365));
    ASSERT_EQ(jacobian.Rows(), instrumentNames.Rows());
    ASSERT_EQ(jacobian.Cols(), knotDates.Rows());
    ASSERT_EQ(inverse.Rows(), knotDates.Rows());
    ASSERT_EQ(inverse.Cols(), instrumentNames.Rows());

    const std::pair<const char*, const char*> textViews[] = {
        {"jacobianAvailability", "available"},
        {"effJacobianInverseAvailability", "available"},
        {"jacobianScaling", "unscaled"},
        {"effJacobianInverseScaling", "solver_scaled"},
    };
    for (const auto& view : textViews) {
        Matrix_<Cell_> value;
        XccyCalibrationResult_Get(result, view.first, &value);
        ASSERT_EQ(value.Rows(), 1);
        ASSERT_EQ(value.Cols(), 1);
        ASSERT_EQ(Cell::ToString(value(0, 0)), String_(view.second));
    }

    Matrix_<Cell_> tolerance;
    XccyCalibrationResult_Get(result, "residualTolerance", &tolerance);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(tolerance(0, 0)), 1.0e-8);
}

TEST(ExcelApiTest, TestJointQuoteRiskPairsOnlyMatchingExcelSerials) {
    const double serial = Date::ToExcel(Today()) + 10.0 / 24.0;
    const double times[] = {serial, std::nextafter(serial, serial - 1.0), std::nextafter(serial, serial + 1.0)};
    for (const double calibrationTime : times) {
        const auto result = JointResult({}, Cell_(calibrationTime));
        for (const double marketTime : times) {
            SCOPED_TRACE(calibrationTime);
            SCOPED_TRACE(marketTime);
            if (calibrationTime == marketTime) {
                const auto provenance = JointProvenance(result, Cell_(marketTime));
                ASSERT_TRUE(provenance && provenance->val_ && provenance->val_->Available());
                ASSERT_EQ(provenance->val_->Kind(), String_("JOINT_XCCY"));
            } else {
                try {
                    JointProvenance(result, Cell_(marketTime));
                    FAIL() << "Expected different valuation times to fail pairing";
                } catch (const Exception_& error) {
                    ASSERT_NE(std::string(error.what()).find("QUOTE_RISK_SPEC_MARKET_MISMATCH"), std::string::npos) << error.what();
                }
            }
        }
    }
}

TEST(ExcelApiTest, TestJointAndStagedQuoteRiskProvenanceHandlesUsePublicFactories) {
    {
        const auto result = JointResult();
        const auto provenance = JointProvenance(result, Cell_(DateTime_(Today())));
        ASSERT_TRUE(provenance->val_->Available());
        ASSERT_EQ(provenance->val_->Kind(), String_("JOINT_XCCY"));
    }
    {
        const auto result = StagedResult();
        Vector_<String_> blockKeys;
        Vector_<String_> componentKeys;
        const auto market = StagedPricingMarket(result, &blockKeys, &componentKeys);
        Handle_<StorableRateQuoteRiskProvenance_> provenance;
        StagedXccyBasisQuoteRiskProvenance_New(result, "staged", blockKeys, componentKeys, market, &provenance);
        ASSERT_TRUE(provenance->val_->Available());
        ASSERT_EQ(provenance->val_->Kind(), String_("STAGED_XCCY_BASIS"));
    }
}

TEST(ExcelApiTest, TestStagedRectangularJacobianAndEmptyColumn) {
    const auto base = StagedResult();
    auto calibration = base->val_;
    auto& diag = calibration.diagnostics_;
    diag.instrumentNames_.clear();
    diag.jacobian_.Resize(2, 3);
    for (int row = 0; row < 2; ++row)
        for (int col = 0; col < 3; ++col)
            diag.jacobian_(row, col) = 10.0 * row + col;
    const Handle_<StorableCrossCurrencyCalibrationResult_> result(
        new StorableCrossCurrencyCalibrationResult_(calibration, base->spec_, base->options_, base->basisCurve_));
    Matrix_<Cell_> cells;
    XccyCalibrationResult_Get(result, "jacobian", &cells);
    ASSERT_EQ(cells.Rows(), 2);
    ASSERT_EQ(cells.Cols(), 3);
    for (int row = 0; row < 2; ++row)
        for (int col = 0; col < 3; ++col)
            ASSERT_DOUBLE_EQ(Cell::ToDouble(cells(row, col)), diag.jacobian_(row, col));
    XccyCalibrationResult_Get(result, "instrumentNames", &cells);
    ASSERT_EQ(cells.Rows(), 0);
    ASSERT_EQ(cells.Cols(), 1);
}

TEST(ExcelApiTest, TestStagedAvailabilitySeparatesRequestFlagsAndMode) {
    const auto disabled = StagedResult(StagedSettings({
        {"computeForwardJacobian", Cell_(false)},
        {"computeEffJacobianInverse", Cell_(false)},
    }));
    for (const char* attribute : {"jacobianAvailability", "effJacobianInverseAvailability"}) {
        Matrix_<Cell_> value;
        XccyCalibrationResult_Get(disabled, attribute, &value);
        ASSERT_EQ(Cell::ToString(value(0, 0)), String_("not_requested"));
    }

    Matrix_<Cell_> matrix;
    XccyCalibrationResult_Get(disabled, "jacobian", &matrix);
    ASSERT_TRUE(matrix.Empty());
    ASSERT_EQ(matrix.Rows(), 0);
    ASSERT_EQ(matrix.Cols(), 0);
    XccyCalibrationResult_Get(disabled, "effJacobianInverse", &matrix);
    ASSERT_TRUE(matrix.Empty());
    ASSERT_EQ(matrix.Rows(), 0);
    ASSERT_EQ(matrix.Cols(), 0);

    const auto bumped = StagedResult(StagedSettings({{"jacobianMode", Cell_("BUMPED")}}));
    Matrix_<Cell_> forwardAvailability;
    Matrix_<Cell_> inverseAvailability;
    XccyCalibrationResult_Get(bumped, "jacobianAvailability", &forwardAvailability);
    XccyCalibrationResult_Get(bumped, "effJacobianInverseAvailability", &inverseAvailability);
    ASSERT_EQ(Cell::ToString(forwardAvailability(0, 0)), String_("not_available_for_mode"));
    ASSERT_EQ(Cell::ToString(inverseAvailability(0, 0)), String_("available"));
}

TEST(ExcelApiTest, TestNewStagedSettingsRejectWrongTypesWithoutChangingLegacyLooseKeys) {
    ASSERT_NO_THROW(StagedResult(StagedSettings({{"maxEvaluations", Cell_("ignored-as-before")}})));

    for (const auto& setting : Vector_<std::pair<String_, Cell_>>{
             {"jacobianMode", Cell_(1.0)},
             {"computeForwardJacobian", Cell_("false")},
             {"computeEffJacobianInverse", Cell_("false")},
         }) {
        try {
            StagedResult(StagedSettings({setting}));
            FAIL() << "Expected wrong-typed staged setting to fail: " << setting.first;
        } catch (const Exception_& exception) {
            const std::string message(exception.what());
            const char* normalizedKey = setting.first == "jacobianMode"
                                            ? "JACOBIANMODE"
                                            : (setting.first == "computeForwardJacobian" ? "COMPUTEFORWARDJACOBIAN" : "COMPUTEEFFJACOBIANINVERSE");
            ASSERT_NE(message.find(normalizedKey), std::string::npos) << message;
            ASSERT_NE(message.find("received"), std::string::npos) << message;
            ASSERT_NE(message.find(setting.first == "jacobianMode" ? "number" : "string"), std::string::npos) << message;
            ASSERT_NE(message.find(setting.first == "jacobianMode" ? "string" : "boolean"), std::string::npos) << message;
        }
    }
}

TEST(ExcelApiTest, TestUnknownStagedSettingsAndViewsListNewContractSurface) {
    try {
        StagedResult(StagedSettings({{"bogusKey", Cell_(1.0)}}));
        FAIL() << "Expected an unknown staged setting to fail";
    } catch (const Exception_& exception) {
        const std::string message(exception.what());
        for (const char* key : {"jacobianMode", "computeForwardJacobian", "computeEffJacobianInverse"})
            ASSERT_NE(message.find(key), std::string::npos) << key << ": " << message;
    }

    try {
        Matrix_<Cell_> value;
        XccyCalibrationResult_Get(StagedResult(), "unknown", &value);
        FAIL() << "Expected an unknown staged result view to fail";
    } catch (const Exception_& exception) {
        const std::string message(exception.what());
        const std::string expected =
            "Unknown XCCY calibration attribute: unknown (accepted views: marketRates, modelRates, residuals, maxAbsResidual, rmsResidual, "
            "instrumentNames, parameterKnotDates, jacobian, effJacobianInverse, residualTolerance, jacobianScaling, "
            "effJacobianInverseScaling, jacobianAvailability, effJacobianInverseAvailability)";
        ASSERT_GE(message.size(), expected.size());
        ASSERT_EQ(message.substr(message.size() - expected.size()), expected);
        for (const char* attribute : {"instrumentNames", "parameterKnotDates", "jacobian", "effJacobianInverse", "jacobianAvailability",
                                      "effJacobianInverseAvailability", "residualTolerance", "jacobianScaling", "effJacobianInverseScaling"})
            ASSERT_NE(message.find(attribute), std::string::npos) << attribute << ": " << message;
    }
}

#endif // defined(_WIN32) || defined(DAL_EXCEL_API_TESTS_PORTABLE)
