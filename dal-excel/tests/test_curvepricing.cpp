#if defined(_WIN32) || defined(DAL_EXCEL_API_TESTS_PORTABLE)

#include <gtest/gtest.h>

#include <cmath>
#include <map>
#include <set>
#include <string>

#include <dal-excel/src/__curve_storable.hpp>
#include <dal-excel/src/__curvepricing_test_api.hpp>
#include <dal-excel/src/__xccy_test_api.hpp>
#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/curveinstrument.hpp>
#include <dal-public/src/curveprotocol.hpp>
#include <dal-public/src/curvespec.hpp>
#include <dal-public/tests/stagedquoteriskfixture.hpp>

#ifdef _WIN32
#define NOMINMAX
#include <array>
#include <memory>

#include <dal-excel/src/__script_test_api.hpp>
#include <dal-excel/src/_xlcall.hpp>
#include <dal-public/src/global.hpp>
#include "support/excelmodule.hpp"
#endif

namespace {
    using namespace Dal;

    Date_ Today() { return Date_(2026, 1, 15); }

    Handle_<StorableRateIndexConvention_> QuarterlyIndex() {
        return Handle_<StorableRateIndexConvention_>(
            new StorableRateIndexConvention_(RateIndexConvention_New(PeriodLength_New("3M"), DayBasis_New("ACT_365F"), CollateralType_OIS())));
    }

    Handle_<StorableRateLegConvention_> AnnualLeg() {
        return Handle_<StorableRateLegConvention_>(
            new StorableRateLegConvention_(RateLegConvention_New(PeriodLength_New("12M"), DayBasis_New("ACT_365F"))));
    }

    Handle_<StorableFixingIdentity_> SofrFixing() {
        Handle_<StorableFixingIdentity_> identity;
        RateFixingIdentity_New("USD-SOFR", 11, 0, &identity);
        return identity;
    }

    Handle_<Storable_> CurveComponent(const String_& name, const Date_& today, const Date_& maturity) {
        const Vector_<Date_> knots{Date_(2026, 4, 15), Date_(2026, 7, 15), Date_(2026, 10, 15), maturity};
        const Vector_<> rates{0.03, 0.031, 0.032, 0.033};
        return Handle_<Storable_>(new StorableDiscountCurve_(DiscountPWLFNew(name, "USD", knots, rates)));
    }

    Handle_<StorableRatePricingMarket_> Market(const Date_& today, const Date_& maturity) {
        Handle_<StorableRatePricingMarket_> market;
        RatePricingMarket_New(Cell_(DateTime_(today, 10, 30)), "USD", {"discount", "forecast"},
                              {CurveComponent("discount", today, maturity), CurveComponent("forecast", today, maturity)},
                              Handle_<StorableMarketFixingSnapshot_>(), Handle_<StorableCurveBlock_>(), Handle_<StorableCurveBlock_>(), 0.0,
                              String_(), Handle_<StorableDiscountCurve_>(), &market);
        return market;
    }

    Handle_<StorableRateTradeDefinition_> DepositTrade(const Date_& today, const Date_& maturity, double notional) {
        Handle_<StorableRateTradeDefinition_> header;
        RateTradeHeader_New("deposit-1", today, today, maturity, "USD", &header);
        Handle_<StorableRateTradeDefinition_> trade;
        RateDepositTrade_New(header, notional, 0.05, true, QuarterlyIndex(), "discount", &trade);
        return trade;
    }

    Handle_<StorableRateTradeDefinition_> IrsTrade(const Date_& today, const Date_& start, const Date_& maturity) {
        Handle_<StorableRateTradeDefinition_> header;
        RateTradeHeader_New("irs-1", today, start, maturity, "USD", &header);
        Handle_<StorableRateTradeDefinition_> trade;
        RateFixedFloatTrade_New(header, "IRS", 1'000'000.0, 0.03, true, AnnualLeg(), AnnualLeg(), QuarterlyIndex(), SofrFixing(), "forecast",
                                "discount", &trade);
        return trade;
    }

#ifdef _WIN32
    struct RawBatchHandle_ {
        std::wstring text_;
        OPER_ cell_{};

        explicit RawBatchHandle_(const Handle_<Storable_>& object) {
            const auto tag = Excel::ScriptTestStoreRepository(object);
            text_.push_back(static_cast<wchar_t>(tag.size()));
            text_.append(tag.begin(), tag.end());
            cell_.xltype = xltypeStr;
            cell_.val.str = text_.data();
        }
    };

    OPER_ RawBatchRange(OPER_* cells, int rows, int columns) {
        OPER_ range{};
        range.xltype = xltypeMulti;
        range.val.array.lparray = cells;
        range.val.array.rows = rows;
        range.val.array.columns = columns;
        return range;
    }

    using raw_batch_free_t = void (*)(OPER_*);
    using raw_batch_output_t = std::unique_ptr<OPER_, raw_batch_free_t>;

    raw_batch_output_t CallRawFxSpotDeltaBatch(const OPER_& trades, const OPER_& market) {
        const auto module = Excel::ModuleForTest();
        const auto call = reinterpret_cast<OPER_* (*)(const OPER_*, const OPER_*)>(GetProcAddress(module, "xl_XccyFxSpotDeltaBatch_Spill"));
        const auto free = reinterpret_cast<raw_batch_free_t>(GetProcAddress(module, "xlAutoFree12"));
        REQUIRE(call && free, "Missing Excel FX spot Delta batch entry or result deallocator");
        return raw_batch_output_t(call(&trades, &market), free);
    }

    std::wstring RawBatchText(const OPER_& cell) {
        REQUIRE(cell.xltype == xltypeStr && cell.val.str, "Expected an Excel text cell");
        return std::wstring(cell.val.str + 1, cell.val.str[0]);
    }

    void CheckRawBatchError(const raw_batch_output_t& result, const wchar_t* argument, const wchar_t* detail) {
        ASSERT_TRUE(result);
        ASSERT_TRUE(result->xltype & xltypeMulti);
        ASSERT_EQ(result->val.array.rows, 1);
        ASSERT_EQ(result->val.array.columns, 1);
        const auto message = RawBatchText(result->val.array.lparray[0]);
        ASSERT_EQ(message.find(L"#Error:"), 0u);
        ASSERT_NE(message.find(argument), std::wstring::npos);
        ASSERT_NE(message.find(detail), std::wstring::npos);
    }
#endif

    struct SingleQuoteRiskFixture_ {
        Handle_<StorableCurveCalibrationResult_> result_;
        Handle_<StorableRatePricingMarket_> market_;
        Handle_<StorableRateTradeDefinition_> trade_;
    };

    SingleQuoteRiskFixture_ SingleQuoteRiskFixture(const CurveCalibrationOptions_& options = CurveCalibrationOptions_()) {
        CurveCalibrationSpecBuilder_ builder;
        builder.today_ = Today();
        builder.ccy_ = "USD";
        builder.curveName_ = "single_quote_risk";
        builder.parameterization_ = CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
        // A piecewise-constant forward applies to the right of its knot, so a maturity at the
        // last knot leaves that forward unconstrained and the residual Jacobian rank-deficient;
        // anchoring knot 0 at today keeps every quoted forward instrument-constrained.
        builder.knotDates_ = {builder.today_, Date::AddMonths(builder.today_, 6), Date::AddMonths(builder.today_, 12)};
        const auto known = DiscountPWCNew(builder.curveName_, builder.ccy_, builder.knotDates_, {0.02, 0.025, 0.03});
        const CurveBlock_ knownBlock(known, DayBasis_New("ACT_365F"));
        const RateIndexConvention_ index = QuarterlyIndex()->val_;
        for (const auto& maturity : {Date::AddMonths(builder.today_, 6), Date::AddMonths(builder.today_, 12)}) {
            const auto prototype = DepositNew(builder.today_, builder.today_, maturity, 0.0, index);
            const double quote = (*prototype->Precompute(Handle_<YieldCurve_>()))(knownBlock);
            builder.instruments_.push_back(DepositNew(builder.today_, builder.today_, maturity, quote, index));
        }

        const auto spec = builder.Build();
        const auto calibrated = CalibrateSingleCurve(spec, options);
        SingleQuoteRiskFixture_ result;
        result.result_ = Handle_<StorableCurveCalibrationResult_>(new StorableCurveCalibrationResult_(calibrated, spec, options));

        RatePricingMarket_ market;
        market.valuationTime_ = DateTime_(builder.today_, 10, 30);
        market.resultCurrency_ = Ccy_("USD");
        market.curveComponents_["discount"] = calibrated.curve_;
        market.fixings_ = Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_());
        result.market_ = Handle_<StorableRatePricingMarket_>(new StorableRatePricingMarket_(market));
        result.trade_ = DepositTrade(builder.today_, builder.knotDates_.back(), 1'000'000.0);
        return result;
    }

    Vector_<Handle_<Storable_>> TradeHandles(const Vector_<Handle_<StorableRateTradeDefinition_>>& trades) {
        Vector_<Handle_<Storable_>> result;
        for (const auto& trade : trades)
            result.push_back(Handle_<Storable_>(new StorableRateTradeDefinition_(trade->val_)));
        return result;
    }

    std::string StdString(const String_& value) { return std::string(value.c_str()); }

    Vector_<Handle_<Storable_>> StageHandles(const MultiCurveCalibrationSpec_& spec) {
        Vector_<Handle_<Storable_>> stages;
        for (auto stage : spec.stages_) {
            stage.ccy_ = spec.ccy_;
            stages.emplace_back(new StorableCurveCalibrationSpec_(stage));
        }
        return stages;
    }

    Handle_<StorableRatePricingMarket_>
    StagedMarket(const Handle_<StorableMultiCurveCalibrationResult_>& fit, int minute = 0, bool includeThreeMonths = false) {
        Handle_<Storable_> discount, forward;
        MultiCurveCalibrationResult_Get_Curve(fit, "Discount", "OIS", &discount);
        MultiCurveCalibrationResult_Get_Curve(fit, "Forward", "6M", &forward);
        Vector_<String_> keys{"ESTR", "Euribor6M"};
        Vector_<Handle_<Storable_>> components{discount, forward};
        if (includeThreeMonths) {
            Handle_<Storable_> quarterly;
            MultiCurveCalibrationResult_Get_Curve(fit, "Forward", "3M", &quarterly);
            keys.push_back("Euribor3M");
            components.push_back(quarterly);
        }
        Handle_<StorableRatePricingMarket_> market;
        RatePricingMarket_New(Cell_(DateTime_(StagedQuoteRiskTest::TODAY, 10, minute)), "USD", keys, components, {}, {}, {}, 0., {}, {}, &market);
        return market;
    }

    Vector_<Handle_<Storable_>> StagedSources(const Handle_<StorableMultiCurveCalibrationResult_>& fit,
                                              const Handle_<StorableRatePricingMarket_>& market,
                                              const RateQuoteRiskProvenanceConfig_& config = StagedQuoteRiskTest::CONFIG) {
        Handle_<StorableRateQuoteRiskProvenance_> source;
        Vector_<String_> blocks, components;
        for (const auto& [block, component] : config.componentKeyByParameterBlock_) {
            blocks.push_back(block);
            components.push_back(component);
        }
        StagedMultiCurveQuoteRiskProvenance_New(fit, config.calibrationId_, blocks, components, market, {}, &source);
        return {Handle_<Storable_>(source)};
    }

    Vector_<Handle_<Storable_>> StagedTrades(bool threeMonthReceiver = false) {
        return {Handle_<Storable_>(new StorableRateTradeDefinition_(StagedQuoteRiskTest::SwapTrade(true))),
                Handle_<Storable_>(new StorableRateTradeDefinition_(StagedQuoteRiskTest::SwapTrade(false, threeMonthReceiver)))};
    }

    bool IsNodeLabel(const Cell_& cell) {
        if (!Cell::IsString(cell))
            return false;
        const std::string label = StdString(Cell::ToString(cell));
        const auto separator = label.rfind(':');
        if (separator == std::string::npos || separator == 0 || separator + 1 >= label.size())
            return false;
        const std::string component = label.substr(separator + 1);
        return component == "RIGHT_FORWARD" || component == "LEFT_FORWARD" || component == "ZERO_RATE" || component == "LOG_DISCOUNT_FACTOR";
    }
} // namespace

TEST(ExcelCurvePricingTest, TestExplainIrsCashflowsSpill) {
    const Date_ today(2025, 1, 15);
    const Date_ start(2025, 1, 30);
    const Date_ end(2025, 4, 30);
    auto monthly = RateLegConvention_New(PeriodLength_New("1M"), DayBasis_New("ACT_365F"));
    monthly.businessDayConvention_ = monthly.paymentConvention_ = BizDayConvention_("Unadjusted");
    const Handle_<StorableRateLegConvention_> leg(new StorableRateLegConvention_(monthly));
    const Handle_<StorableRateIndexConvention_> index(
        new StorableRateIndexConvention_(RateIndexConvention_New(monthly.paymentFrequency_, monthly.dayBasis_, CollateralType_OIS())));
    Handle_<StorableRateTradeDefinition_> header, trade;
    RateTradeHeader_New("monthly", today, start, end, "USD", &header);
    RateFixedFloatTrade_New(header, "IRS", 100'000'000.0, 0.05, true, leg, leg, index, SofrFixing(), "usd", "usd", &trade);
    const auto curve = DiscountLogDFNew("usd", "USD", {today, today.AddDays(365)}, {0.0, -0.0205});
    const auto market = [&](const Date_& date) {
        Handle_<StorableRatePricingMarket_> result;
        RatePricingMarket_New(Cell_(DateTime_(date, 12)), "EUR", {"usd"}, {Handle_<Storable_>(new StorableDiscountCurve_(curve))}, {}, {}, {}, 0.0,
                              {}, {}, &result);
        return result;
    };
    Matrix_<Cell_> spill;
    ExplainIrsCashflows_Spill(trade, market(today), &spill);
    const Vector_<String_> headers{"InstrumentId", "Currency",   "Leg",         "Period", "UnadjustedStart", "UnadjustedEnd",
                                   "AccrualStart", "AccrualEnd", "PaymentDate", "IsStub", "AccrualFactor",   "IndexName",
                                   "FixingTime",   "RateSource", "Rate",        "Amount", "DiscountFactor",  "Pv"};
    ASSERT_EQ(spill.Rows(), 7);
    ASSERT_EQ(spill.Cols(), headers.size());
    for (int i = 0; i < spill.Cols(); ++i)
        ASSERT_EQ(Cell::ToString(spill(0, i)), headers[i]);
    const Date_ dates[] = {start, Date_(2025, 2, 28), Date_(2025, 3, 30), end};
    double total = 0.0;
    for (int i = 1; i <= 6; ++i) {
        const int k = (i - 1) % 3;
        const bool fixed = i <= 3;
        ASSERT_EQ(Cell::ToString(spill(i, 0)), "monthly");
        ASSERT_EQ(Cell::ToString(spill(i, 1)), "USD");
        ASSERT_EQ(Cell::ToString(spill(i, 2)), fixed ? "FIXED" : "FLOAT");
        ASSERT_EQ(Cell::ToInt(spill(i, 3)), k + 1);
        ASSERT_EQ(Cell::ToDate(spill(i, 6)), dates[k]);
        ASSERT_EQ(Cell::ToDate(spill(i, 8)), dates[k + 1]);
        ASSERT_FALSE(Cell::ToBool(spill(i, 9)));
        ASSERT_EQ(Cell::IsEmpty(spill(i, 12)), fixed);
        if (!fixed)
            ASSERT_EQ(Cell::ToDateTime(spill(i, 12)), DateTime_(dates[k], 11));
        ASSERT_EQ(Cell::ToString(spill(i, 13)), fixed ? "CONTRACT" : "PROJECTED");
        ASSERT_EQ(Cell::ToDouble(spill(i, 15)) < 0.0, fixed);
        total += Cell::ToDouble(spill(i, 17));
    }
    ASSERT_NEAR(total, -723915.33, 0.005);
    ExplainIrsCashflows_Spill(trade, market(Date_(2025, 3, 1)), &spill);
    ASSERT_EQ(spill.Rows(), 5);
    ASSERT_EQ(Cell::ToInt(spill(3, 3)), 2);
    ASSERT_EQ(Cell::ToString(spill(3, 13)), "MISSING_HISTORICAL_FIXING");
    for (const int col : {14, 15, 17})
        ASSERT_TRUE(Cell::IsString(spill(3, col)) && Cell::IsEmpty(spill(3, col)));
    ASSERT_TRUE(Cell::IsDouble(spill(3, 16)));
    ExplainIrsCashflows_Spill(trade, market(end.AddDays(1)), &spill);
    ASSERT_EQ(spill.Rows(), 1);
    Handle_<StorableRateTradeDefinition_> backward;
    RateIrsTrade_WithSchedule(trade, "Backward", true, 1, &backward);
    ExplainIrsCashflows_Spill(backward, market(today), &spill);
    ASSERT_TRUE(Cell::ToBool(spill(1, 9)));
    ASSERT_EQ(Cell::ToDate(spill(1, 5)), Date_(2025, 1, 31));
    ASSERT_EQ(Cell::ToDate(spill(1, 8)), Date_(2025, 2, 3));
    ASSERT_THROW(ExplainIrsCashflows_Spill({}, market(today), &spill), Exception_);
}

TEST(ExcelCurvePricingTest, TestExplainIrsFixingSerialRoundTrip) {
    const Date_ today(2025, 1, 15), start(2025, 1, 30);
    const auto trade = IrsTrade(today, start, Date_(2025, 4, 30));
    const auto curve = DiscountLogDFNew("usd", "USD", {today, today.AddDays(365)}, {0.0, -0.0205});
    const Handle_<Storable_> component(new StorableDiscountCurve_(curve));
    Matrix_<Cell_> spill;
    const auto explain = [&](double valuation, const Handle_<StorableMarketFixingSnapshot_>& snapshot) {
        Handle_<StorableRatePricingMarket_> market;
        RatePricingMarket_New(Cell_(valuation), "USD", {"discount", "forecast"}, {component, component}, snapshot, {}, {}, 0.0, {}, {}, &market);
        ExplainIrsCashflows_Spill(trade, market, &spill);
    };
    Handle_<StorableMarketFixingSnapshot_> empty, zero;
    MarketFixingSnapshot_New({}, {}, {}, &empty);
    explain(Date::ToExcel(today), empty);
    ASSERT_EQ(spill.Rows(), 3);
    ASSERT_EQ(Cell::ToString(spill(2, 2)), "FLOAT");
    const auto fixing = Cell::ToDateTime(spill(2, 12));
    ASSERT_EQ(fixing, DateTime_(start, 11));
    const double serial = Date::ToExcel(fixing.Date()) + fixing.Frac();
    const double noon = Date::ToExcel(start) + 0.5;
    MarketFixingSnapshot_New({"USD-SOFR"}, {Cell_(serial)}, {0.0}, &zero);
    const auto check = [&](double valuation, const Handle_<StorableMarketFixingSnapshot_>& snapshot, const String_& source) {
        SCOPED_TRACE(valuation);
        SCOPED_TRACE(source);
        explain(valuation, snapshot);
        ASSERT_EQ(spill.Rows(), 3);
        ASSERT_EQ(Cell::ToString(spill(2, 13)), source);
        for (const int col : {14, 15, 17}) {
            if (source == "MISSING_HISTORICAL_FIXING") {
                ASSERT_TRUE(Cell::IsEmpty(spill(2, col)));
                continue;
            }
            ASSERT_TRUE(Cell::IsDouble(spill(2, col)));
            if (source == "FIXING")
                ASSERT_EQ(Cell::ToDouble(spill(2, col)), 0.0);
            else
                ASSERT_GT(Cell::ToDouble(spill(2, col)), 0.0);
        }
    };
    check(serial, zero, "FIXING");
    check(serial, empty, "PROJECTED");
    check(noon, zero, "FIXING");
    check(noon, empty, "MISSING_HISTORICAL_FIXING");

    const double before = std::nextafter(serial, serial - 1.0);
    const double after = std::nextafter(serial, serial + 1.0);
    check(before, zero, "PROJECTED");
    check(after, empty, "MISSING_HISTORICAL_FIXING");
    Handle_<StorableMarketFixingSnapshot_> neighbors;
    MarketFixingSnapshot_New({"USD-SOFR", "USD-SOFR"}, {Cell_(before), Cell_(after)}, {0.01, 0.02}, &neighbors);
    ASSERT_EQ(neighbors->val_->Find("USD-SOFR", DateTime_(start, before - Date::ToExcel(start))), 0.01);
    ASSERT_EQ(neighbors->val_->Find("USD-SOFR", DateTime_(start, after - Date::ToExcel(start))), 0.02);
    check(noon, neighbors, "MISSING_HISTORICAL_FIXING");
}

TEST(ExcelCurvePricingTest, TestXccyFxSpotDeltaSpillContract) {
    const Date_ today = Today();
    const Date_ start(2026, 4, 15);
    const Date_ maturity(2027, 4, 15);
    const auto block = [&](const String_& currency, double rate) {
        const auto discount = DiscountPWCNew(currency, currency, {maturity}, {rate});
        return Handle_<StorableCurveBlock_>(new StorableCurveBlock_(Handle_<CurveBlock_>(new CurveBlock_(discount))));
    };
    Handle_<StorableRatePricingMarket_> market;
    RatePricingMarket_New(Cell_(DateTime_(today, 10, 30)), "GBP", {}, {}, {}, block("USD", 0.03), block("EUR", 0.02), 1.2, "USD", {}, &market);

    CrossCurrencySwapConfig_ config;
    config.pair_ = CurrencyPair_New("USD", "EUR");
    config.convention_.domesticIndex_ = config.convention_.foreignIndex_ = QuarterlyIndex()->val_;
    config.convention_.domesticLeg_ = config.convention_.foreignLeg_ = AnnualLeg()->val_;
    config.convention_.finalNotionalExchange_ = true;
    const Handle_<StorableCrossCurrencySwapConfig_> storedConfig(new StorableCrossCurrencySwapConfig_(config));
    Handle_<StorableRateTradeDefinition_> header, trade;
    RateTradeHeader_New("xccy", today, start, maturity, "USD", &header);
    RateXccyTrade_New(header, 1.0, 0.001, true, true, storedConfig, &trade);

    Matrix_<Cell_> single;
    XccyFxSpotDelta_Spill(trade, market, &single);
    ASSERT_EQ(single.Rows(), 2);
    ASSERT_EQ(single.Cols(), 10);
    const Vector_<String_> headers{"InstrumentId", "Domestic", "Foreign", "Pv", "PvCurrency", "SpotUnit", "Delta", "DeltaUnit", "Status", "Error"};
    for (int i = 0; i < single.Cols(); ++i)
        ASSERT_EQ(Cell::ToString(single(0, i)), headers[i]);
    ASSERT_EQ(Cell::ToString(single(1, 0)), "xccy");
    ASSERT_EQ(Cell::ToString(single(1, 1)), "USD");
    ASSERT_EQ(Cell::ToString(single(1, 2)), "EUR");
    ASSERT_EQ(Cell::ToString(single(1, 4)), "USD");
    ASSERT_EQ(Cell::ToString(single(1, 5)), "USD/EUR");
    ASSERT_EQ(Cell::ToString(single(1, 7)), "EUR");
    ASSERT_EQ(Cell::ToString(single(1, 8)), "OK");
    ASSERT_TRUE(Cell::IsEmpty(single(1, 9)));
    const auto native = XccyFxSpotDelta(trade->val_, market->val_);
    ASSERT_TRUE(native.pv_);
    ASSERT_TRUE(native.delta_);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(single(1, 3)), *native.pv_);
    ASSERT_DOUBLE_EQ(Cell::ToDouble(single(1, 6)), *native.delta_);

    Matrix_<Cell_> batch;
    const auto deposit = DepositTrade(today, maturity, 100.0);
    XccyFxSpotDeltaBatch_Spill(TradeHandles({trade, deposit, trade}), market, &batch);
    ASSERT_EQ(batch.Rows(), 4);
    ASSERT_EQ(batch.Cols(), single.Cols());
    for (int i = 0; i < single.Cols(); ++i) {
        ASSERT_EQ(batch(0, i), single(0, i));
        ASSERT_EQ(batch(1, i), single(1, i));
        ASSERT_EQ(batch(3, i), single(1, i));
    }
    ASSERT_EQ(Cell::ToString(batch(2, 0)), "deposit-1");
    ASSERT_EQ(Cell::ToString(batch(2, 8)), "UNSUPPORTED_TRADE_TYPE");
    ASSERT_TRUE(Cell::IsString(batch(2, 3)) && Cell::IsEmpty(batch(2, 3)));
    ASSERT_TRUE(Cell::IsString(batch(2, 6)) && Cell::IsEmpty(batch(2, 6)));
    ASSERT_FALSE(Cell::IsEmpty(batch(2, 9)));
    XccyFxSpotDeltaBatch_Spill({}, market, &batch);
    ASSERT_EQ(batch.Rows(), 1);
    ASSERT_EQ(batch.Cols(), 10);
    ASSERT_THROW(XccyFxSpotDeltaBatch_Spill({Handle_<Storable_>(storedConfig)}, market, &batch), Dal::Exception_);
    ASSERT_THROW(XccyFxSpotDelta_Spill({}, market, &single), Dal::Exception_);
}

#ifdef _WIN32
TEST(ExcelCurvePricingTest, TestXccyFxSpotDeltaBatchRawValidatesWholeTradeSelection) {
    InitGlobalData();
    Excel::ScriptTestInitialize(1);
    const Date_ today = Today();
    const Date_ maturity(2027, 4, 15);
    const RawBatchHandle_ market(Handle_<Storable_>(Market(today, maturity)));
    const RawBatchHandle_ deposit(Handle_<Storable_>(DepositTrade(today, maturity, 100.0)));
    const RawBatchHandle_ irs(Handle_<Storable_>(IrsTrade(today, Date_(2026, 4, 15), maturity)));
    OPER_ blank{};
    blank.xltype = xltypeNil;
    wchar_t emptyText[]{0};
    OPER_ blankText{};
    blankText.xltype = xltypeStr;
    blankText.val.str = emptyText;

    for (const bool horizontal : {true, false}) {
        SCOPED_TRACE(horizontal ? "row" : "column");
        const int rows = horizontal ? 1 : 3;
        const int columns = horizontal ? 3 : 1;
        for (const auto& gap : {blank, blankText}) {
            std::array<OPER_, 3> gapped{deposit.cell_, gap, irs.cell_};
            const auto range = RawBatchRange(gapped.data(), rows, columns);
            ASSERT_NO_FATAL_FAILURE(
                CheckRawBatchError(CallRawFxSpotDeltaBatch(range, market.cell_), L"trades (input #1)", L"nonblank cell follows a blank"));
        }

        std::array<OPER_, 3> padded{deposit.cell_, irs.cell_, blank};
        const auto paddedRange = RawBatchRange(padded.data(), rows, columns);
        const auto result = CallRawFxSpotDeltaBatch(paddedRange, market.cell_);
        ASSERT_TRUE(result);
        ASSERT_TRUE(result->xltype & xltypeMulti);
        ASSERT_EQ(result->val.array.rows, 3);
        ASSERT_EQ(result->val.array.columns, 10);
        ASSERT_EQ(RawBatchText(result->val.array.lparray[10]), L"deposit-1");
        ASSERT_EQ(RawBatchText(result->val.array.lparray[20]), L"irs-1");
    }
}

TEST(ExcelCurvePricingTest, TestXccyFxSpotDeltaBatchRawAllowsBlankTradesAndRequiresMarket) {
    InitGlobalData();
    Excel::ScriptTestInitialize(1);
    const Date_ today = Today();
    const Date_ maturity(2027, 4, 15);
    const RawBatchHandle_ market(Handle_<Storable_>(Market(today, maturity)));
    const RawBatchHandle_ wrongType(Handle_<Storable_>(DepositTrade(today, maturity, 100.0)));
    OPER_ blank{};
    blank.xltype = xltypeNil;
    OPER_ missing{};
    missing.xltype = xltypeMissing;
    std::array<OPER_, 2> emptyCells{blank, blank};
    const auto emptyRange = RawBatchRange(emptyCells.data(), 2, 1);

    for (const auto& empty : {blank, missing, emptyRange}) {
        const auto result = CallRawFxSpotDeltaBatch(empty, market.cell_);
        ASSERT_TRUE(result);
        ASSERT_TRUE(result->xltype & xltypeMulti);
        ASSERT_EQ(result->val.array.rows, 1);
        ASSERT_EQ(result->val.array.columns, 10);
        ASSERT_EQ(RawBatchText(result->val.array.lparray[0]), L"InstrumentId");
        ASSERT_EQ(RawBatchText(result->val.array.lparray[9]), L"Error");

        ASSERT_NO_FATAL_FAILURE(CheckRawBatchError(CallRawFxSpotDeltaBatch(empty, missing), L"market (input #2)", L"Missing input string"));
        ASSERT_NO_FATAL_FAILURE(CheckRawBatchError(CallRawFxSpotDeltaBatch(empty, wrongType.cell_), L"market (input #2)", L"wrong type"));
    }
}

TEST(ExcelCurvePricingTest, TestXccyFxSpotDeltaBatchRawRejectsMatrixInput) {
    InitGlobalData();
    Excel::ScriptTestInitialize(1);
    OPER_ blank{};
    blank.xltype = xltypeNil;
    std::array<OPER_, 4> cells{blank, blank, blank, blank};
    const auto range = RawBatchRange(cells.data(), 2, 2);
    ASSERT_NO_FATAL_FAILURE(CheckRawBatchError(CallRawFxSpotDeltaBatch(range, blank), L"trades (input #1)", L"one-dimensional vector expected"));
}
#endif

TEST(ExcelCurvePricingTest, TestBatchSpillLongFormContract) {
    const Date_ today = Today();
    const Date_ maturity(2027, 1, 15);
    const auto market = Market(today, maturity);
    const auto trades = TradeHandles({DepositTrade(today, maturity, 100.0)});

    Matrix_<Cell_> spill;
    RateTradeNodeSensitivitiesBatch_Spill(trades, {"discount", "forecast"}, market, &spill);

    // Six columns; one node row for the eligible (deposit x discount) cell plus one reason row
    // for the dependency failure (deposit x forecast). The deposit curve has 2x4 PWLF knots.
    ASSERT_EQ(spill.Cols(), 6);
    ASSERT_EQ(spill.Rows(), 9);

    const auto& single = RateTradeNodeSensitivities(DepositTrade(today, maturity, 100.0)->val_, market->val_, "discount");
    ASSERT_TRUE(single.eligible_);
    ASSERT_EQ(static_cast<int>(single.gradient_.size()), 8);
    for (int node = 0; node < 8; ++node) {
        ASSERT_EQ(StdString(Cell::ToString(spill(node, 0))), "deposit-1");
        ASSERT_EQ(StdString(Cell::ToString(spill(node, 1))), "discount");
        ASSERT_TRUE(Cell::IsEmpty(spill(node, 2))) << "eligible rows carry no reason";
        ASSERT_DOUBLE_EQ(Cell::ToDouble(spill(node, 3)), single.pv_);
        ASSERT_TRUE(IsNodeLabel(spill(node, 4))) << "node labels must be <date>:<free-parameter component>, got "
                                                 << StdString(Cell::ToString(spill(node, 4)));
        ASSERT_DOUBLE_EQ(Cell::ToDouble(spill(node, 5)), single.gradient_[node]);
    }
    ASSERT_EQ(StdString(Cell::ToString(spill(8, 0))), "deposit-1");
    ASSERT_EQ(StdString(Cell::ToString(spill(8, 1))), "forecast");
    ASSERT_EQ(StdString(Cell::ToString(spill(8, 2))), "TRADE_DOES_NOT_DEPEND_ON_COMPONENT");
    ASSERT_DOUBLE_EQ(Cell::ToDouble(spill(8, 3)), 0.0);
    ASSERT_TRUE(Cell::IsEmpty(spill(8, 4)));
    ASSERT_TRUE(Cell::IsEmpty(spill(8, 5)));
}

TEST(ExcelCurvePricingTest, TestPortfolioSpillLongFormContractWithCurrencyOnAggregateRows) {
    const Date_ today = Today();
    const Date_ start(2026, 4, 15);
    const Date_ maturity(2029, 1, 15);
    const auto market = Market(today, maturity);
    const auto trades = TradeHandles({DepositTrade(today, maturity, 100.0), IrsTrade(today, start, maturity)});

    Matrix_<Cell_> spill;
    RatePortfolioNodeRisk_Spill(trades, {"discount", "forecast"}, market, &spill);

    // Seven columns. Rows: discount tensor (8 nodes) + forecast tensor (8 nodes) + one aggregate
    // PV row per actual PV currency (both trades are USD, PV counted once per trade) + one
    // failure row for the deposit x forecast dependency failure.
    ASSERT_EQ(spill.Cols(), 7);
    ASSERT_EQ(spill.Rows(), 18);

    const auto deposit = RateTradeNodeSensitivities(DepositTrade(today, maturity, 100.0)->val_, market->val_, "discount");
    const auto irs = RateTradeNodeSensitivities(IrsTrade(today, start, maturity)->val_, market->val_, "discount");
    for (int node = 0; node < 8; ++node) {
        ASSERT_EQ(StdString(Cell::ToString(spill(node, 1))), "discount");
        ASSERT_TRUE(IsNodeLabel(spill(node, 4)));
        ASSERT_NEAR(Cell::ToDouble(spill(node, 5)), deposit.gradient_[node] + irs.gradient_[node], 1.0e-12);
        ASSERT_TRUE(Cell::IsEmpty(spill(node, 6))) << "node rows carry no currency";
    }
    for (int node = 0; node < 8; ++node) {
        ASSERT_EQ(StdString(Cell::ToString(spill(8 + node, 1))), "forecast");
        ASSERT_TRUE(IsNodeLabel(spill(8 + node, 4)));
    }

    const Cell_& aggregate = spill(16, 2);
    ASSERT_EQ(StdString(Cell::ToString(aggregate)), "UnconvertedByActualPvCcy");
    ASSERT_NEAR(Cell::ToDouble(spill(16, 3)), deposit.pv_ + irs.pv_, 1.0e-10 * std::max(1.0, std::abs(deposit.pv_ + irs.pv_)));
    ASSERT_EQ(StdString(Cell::ToString(spill(16, 6))), "USD");

    ASSERT_EQ(StdString(Cell::ToString(spill(17, 0))), "deposit-1");
    ASSERT_EQ(StdString(Cell::ToString(spill(17, 1))), "forecast");
    ASSERT_EQ(StdString(Cell::ToString(spill(17, 2))), "TRADE_DOES_NOT_DEPEND_ON_COMPONENT");
    ASSERT_TRUE(Cell::IsEmpty(spill(17, 5)));
}

TEST(ExcelCurvePricingTest, TestSpillsCarryNoInternalObjectStructure) {
    const Date_ today = Today();
    const Date_ maturity(2027, 1, 15);
    const auto market = Market(today, maturity);
    const auto trades = TradeHandles({DepositTrade(today, maturity, 100.0)});

    Matrix_<Cell_> batchSpill;
    RateTradeNodeSensitivitiesBatch_Spill(trades, {"discount", "missing"}, market, &batchSpill);
    Matrix_<Cell_> aggregateSpill;
    RatePortfolioNodeRisk_Spill(trades, {"discount", "missing"}, market, &aggregateSpill);

    // Every emitted cell is an empty, string, number, or date -- never a handle, pointer, or any
    // internal object structure; failure reasons are the stable six-token set only.
    const std::map<std::string, int> tokens = {{"TRADE_FAMILY_NOT_AAD_ENABLED", 1}, {"TRADE_DOES_NOT_DEPEND_ON_COMPONENT", 2},
                                               {"CURVE_COMPONENT_UNAVAILABLE", 3},  {"CURVE_REPRESENTATION_NOT_AAD_ENABLED", 4},
                                               {"TRADE_VALIDATION_FAILED", 5},      {"AAD_EVALUATION_FAILED", 6}};
    for (const auto& spill : {batchSpill, aggregateSpill}) {
        for (int row = 0; row < spill.Rows(); ++row)
            for (int col = 0; col < spill.Cols(); ++col) {
                const Cell_& cell = spill(row, col);
                ASSERT_TRUE(Cell::IsEmpty(cell) || Cell::IsString(cell) || Cell::IsDouble(cell) || Cell::IsDate(cell))
                    << "spill leaked a non-scalar cell at (" << row << ", " << col << ")";
                if (col == 2 && Cell::IsString(cell) && !Cell::IsEmpty(cell)) {
                    const std::string reason = StdString(Cell::ToString(cell));
                    ASSERT_TRUE(reason == "UnconvertedByActualPvCcy" || tokens.count(reason)) << "unexpected reason token: " << reason;
                }
            }
    }
}

TEST(ExcelCurvePricingTest, TestQuoteRiskEmptySpillKeepsFixedColumnShape) {
    const Date_ today = Today();
    const Date_ maturity(2027, 1, 15);
    Matrix_<Cell_> spill;

    RatePortfolioQuoteRisk_Spill({}, Market(today, maturity), {}, &spill);

    ASSERT_EQ(spill.Rows(), 0);
    ASSERT_EQ(spill.Cols(), 10);
}

TEST(ExcelCurvePricingTest, TestSingleCurveQuoteRiskProvenanceRejectsMissingHandles) {
    Handle_<StorableRateQuoteRiskProvenance_> provenance;
    ASSERT_THROW(SingleCurveQuoteRiskProvenance_New({}, "single", {"curve"}, {"discount"}, {}, &provenance), Exception_);
}

TEST(ExcelCurvePricingTest, TestStagedCalibrationRejectsConflictingDayBasesBeforeFitting) {
    auto spec = StagedQuoteRiskTest::Spec();
    spec.stages_[1].liborBasis_ = DayBasis_("BOND");
    const auto stages = StageHandles(spec);
    for (bool record : {false, true}) {
        Handle_<StorableMultiCurveCalibrationResult_> fit;
        try {
            Calibrate_MultiCurve(stages, record, &fit);
            FAIL() << "Calibration accepted conflicting stage day bases";
        } catch (const Exception_& error) {
            const std::string message(error.what());
            ASSERT_NE(message.find("stage:1 (Euribor6M) uses BOND"), std::string::npos) << message;
            ASSERT_NE(message.find("stage:0 (ESTR) uses ACT_365F"), std::string::npos) << message;
        }
        ASSERT_FALSE(fit);
    }
}

TEST(ExcelCurvePricingTest, TestStagedCalibrationAcceptsAliasesOfOneNondefaultBasis) {
    auto spec = StagedQuoteRiskTest::Spec();
    spec.stages_[0].liborBasis_ = DayBasis_("30/360");
    spec.stages_[1].liborBasis_ = DayBasis_("BOND");
    Handle_<StorableMultiCurveCalibrationResult_> fit;
    Calibrate_MultiCurve(StageHandles(spec), true, &fit);
    ASSERT_EQ(fit->val_.diagnostics_.size(), 2);
    ASSERT_TRUE(fit->val_.riskRecord_);
    ASSERT_EQ(fit->val_.riskRecord_->stages_.size(), 2);
    for (const auto& stage : fit->val_.riskRecord_->stages_)
        ASSERT_STREQ(stage.spec_.liborBasis_.String(), "BOND");
}

TEST(ExcelCurvePricingTest, TestPartialStagedFitSpillsOriginalFailureWithBothMarketRoutes) {
    using namespace StagedQuoteRiskTest;
    auto spec = Spec();
    spec.stages_[1].targetCollateral_ = CollateralType_("GC");
    Handle_<StorableMultiCurveCalibrationResult_> fit;
    Calibrate_MultiCurve(StageHandles(spec), true, &fit);
    ASSERT_EQ(fit->val_.diagnostics_.size(), 1);
    ASSERT_TRUE(fit->val_.riskRecord_);
    const auto& record = *fit->val_.riskRecord_;
    ASSERT_EQ(record.unavailableStage_, "Euribor6M");
    ASSERT_NE(StdString(record.unavailableReason_).find("Forward-curve calibration requires a preloaded discount curve for the requested collateral"),
              std::string::npos);
    const auto market = StagedMarket(fit);
    ASSERT_EQ(market->val_.curveComponents_.size(), 1);
    ASSERT_EQ(market->val_.curveComponents_.at("ESTR"), fit->val_.discountCurves_.at(CollateralType_("OIS")));
    Handle_<Storable_> undeclared;
    ASSERT_THROW(MultiCurveCalibrationResult_Get_Curve(fit, "Forward", "3M", &undeclared), Exception_);
    ASSERT_THROW(MultiCurveCalibrationResult_Get_Curve(fit, "Discount", "GC", &undeclared), Exception_);
    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(StagedTrades(), market, StagedSources(fit, market), &spill);
    ASSERT_EQ(spill.Rows(), 1);
    ASSERT_EQ(spill.Cols(), 10);
    ASSERT_EQ(Cell::ToString(spill(0, 0)), CONFIG.calibrationId_);
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 6)));
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 7)));
    ASSERT_EQ(Cell::ToString(spill(0, 8)), "unavailable");
    ASSERT_EQ(Cell::ToString(spill(0, 9)), record.unavailableStage_ + " " + record.unavailableReason_);
}

TEST(ExcelCurvePricingTest, TestStagedPortfolioSpillsFourEurBucketsAndStaleSourceRow) {
    using namespace StagedQuoteRiskTest;
    Handle_<StorableMultiCurveCalibrationResult_> fit;
    Calibrate_MultiCurve(StageHandles(Spec()), true, &fit);
    const auto market = StagedMarket(fit);
    const auto sources = StagedSources(fit, market);
    const auto trades = StagedTrades();
    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(trades, market, sources, &spill);
    ASSERT_EQ(spill.Rows(), 4);
    ASSERT_EQ(spill.Cols(), 10);
    for (int i = 0; i < 4; ++i) {
        ASSERT_EQ(Cell::ToString(spill(i, 2)), "stage:" + String::FromInt(i / 2) + ":" + String::FromInt(i % 2));
        ASSERT_EQ(Cell::ToString(spill(i, 5)), "EUR");
        ASSERT_NEAR(Cell::ToDouble(spill(i, 6)), PORTFOLIO_DV01[i] * 1.e4, 1.e-4);
        ASSERT_NEAR(Cell::ToDouble(spill(i, 7)), PORTFOLIO_DV01[i], 1.e-8);
        ASSERT_EQ(Cell::ToString(spill(i, 8)), "available");
        ASSERT_TRUE(Cell::IsEmpty(spill(i, 9)));
    }
    RatePortfolioQuoteRisk_Spill(trades, StagedMarket(fit, 1), sources, &spill);
    ASSERT_EQ(spill.Rows(), 1);
    ASSERT_EQ(spill.Cols(), 10);
    ASSERT_EQ(Cell::ToString(spill(0, 0)), CONFIG.calibrationId_);
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 6)));
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 7)));
    ASSERT_EQ(Cell::ToString(spill(0, 8)), "unavailable");
    ASSERT_EQ(Cell::ToString(spill(0, 9)), "QUOTE_RISK_CALIBRATION_STATE_MISMATCH");
}

TEST(ExcelCurvePricingTest, TestSharedDiscountStagedPortfolioSpillsSixEurBuckets) {
    using namespace StagedQuoteRiskTest;
    Handle_<StorableMultiCurveCalibrationResult_> fit;
    Calibrate_MultiCurveWithSharedDiscountRisk(StageHandles(Spec(true)), &fit);
    ASSERT_TRUE(fit->val_.riskRecord_);
    ASSERT_TRUE(fit->val_.riskRecord_->unavailableReason_.empty()) << fit->val_.riskRecord_->unavailableReason_;
    const auto market = StagedMarket(fit, 0, true);
    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(StagedTrades(true), market, StagedSources(fit, market, SHARED_CONFIG), &spill);
    ASSERT_EQ(spill.Rows(), 6);
    ASSERT_EQ(spill.Cols(), 10);
    for (int i = 0; i < spill.Rows(); ++i) {
        ASSERT_EQ(Cell::ToString(spill(i, 2)), "stage:" + String::FromInt(i / 2) + ":" + String::FromInt(i % 2));
        ASSERT_EQ(Cell::ToString(spill(i, 5)), "EUR");
        ASSERT_NEAR(Cell::ToDouble(spill(i, 7)), SHARED_PORTFOLIO_DV01[i], 1.e-8);
        ASSERT_EQ(Cell::ToString(spill(i, 8)), "available");
        ASSERT_TRUE(Cell::IsEmpty(spill(i, 9)));
    }
}

TEST(ExcelCurvePricingTest, TestExcludedCalibrationDomainsSpillFrozenUnavailableReasons) {
    const auto market = Market(Today(), Date_(2027, 1, 15));
    const Vector_<Handle_<Storable_>> results = {
        Handle_<Storable_>(new StorableMultiCurveCalibrationResult_(MultiCurveCalibrationResult_())),
        Handle_<Storable_>(new StorableJointMultiCurveCalibrationResult_(JointMultiCurveCalibrationResult_())),
    };
    Vector_<Handle_<Storable_>> provenances;
    for (int index = 0; index < static_cast<int>(results.size()); ++index) {
        Handle_<StorableRateQuoteRiskProvenance_> provenance;
        RateQuoteRiskProvenance_New(results[index], String_("excluded-") + String::FromInt(index), {}, {}, market, &provenance);
        provenances.push_back(Handle_<Storable_>(provenance));
    }

    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill({}, market, provenances, &spill);

    ASSERT_EQ(spill.Rows(), 2);
    ASSERT_EQ(spill.Cols(), 10);
    ASSERT_EQ(Cell::ToString(spill(0, 0)), String_("excluded-0"));
    ASSERT_EQ(Cell::ToString(spill(0, 8)), String_("unavailable"));
    ASSERT_EQ(Cell::ToString(spill(0, 9)), String_("QUOTE_RISK_NOT_AVAILABLE_FOR_STAGED_CHAIN_RULE"));
    ASSERT_EQ(Cell::ToString(spill(1, 0)), String_("excluded-1"));
    ASSERT_EQ(Cell::ToString(spill(1, 8)), String_("unavailable"));
    ASSERT_EQ(Cell::ToString(spill(1, 9)), String_("QUOTE_RISK_EFFECTIVE_INVERSE_UNAVAILABLE"));
    for (int row = 0; row < spill.Rows(); ++row) {
        ASSERT_TRUE(Cell::IsEmpty(spill(row, 6)));
        ASSERT_TRUE(Cell::IsEmpty(spill(row, 7)));
    }
}

TEST(ExcelCurvePricingTest, TestUnavailableSingleProvenanceSpillsReasonWithoutBuckets) {
    CurveCalibrationOptions_ options;
    options.computeEffJacobianInverse_ = false;
    const auto fixture = SingleQuoteRiskFixture(options);
    Handle_<StorableRateQuoteRiskProvenance_> provenance;
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", {fixture.result_->spec_.curveName_}, {"discount"}, fixture.market_, &provenance);
    ASSERT_FALSE(provenance->val_->Available());

    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(TradeHandles({fixture.trade_}), fixture.market_, {Handle_<Storable_>(provenance)}, &spill);

    ASSERT_EQ(spill.Rows(), 1);
    ASSERT_EQ(spill.Cols(), 10);
    ASSERT_EQ(Cell::ToString(spill(0, 0)), String_("single"));
    ASSERT_EQ(Cell::ToString(spill(0, 1)), provenance->val_->Axis().fingerprint_);
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 6)));
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 7)));
    ASSERT_EQ(Cell::ToString(spill(0, 8)), String_("unavailable"));
    ASSERT_EQ(Cell::ToString(spill(0, 9)), String_("QUOTE_RISK_INVERSE_NOT_REQUESTED"));
}

TEST(ExcelCurvePricingTest, TestStaleProvenanceSpillsOneDeterministicFailureRow) {
    const auto fixture = SingleQuoteRiskFixture();
    Handle_<StorableRateQuoteRiskProvenance_> provenance;
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", {fixture.result_->spec_.curveName_}, {"discount"}, fixture.market_, &provenance);
    RatePricingMarket_ stale = fixture.market_->val_;
    stale.valuationTime_ = DateTime_(Today(), 11, 0);
    const Handle_<StorableRatePricingMarket_> staleMarket(new StorableRatePricingMarket_(stale));

    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(TradeHandles({fixture.trade_}), staleMarket, {Handle_<Storable_>(provenance)}, &spill);

    ASSERT_EQ(spill.Rows(), 1);
    ASSERT_EQ(spill.Cols(), 10);
    ASSERT_EQ(Cell::ToString(spill(0, 0)), String_("single"));
    ASSERT_EQ(Cell::ToString(spill(0, 1)), provenance->val_->Axis().fingerprint_);
    ASSERT_EQ(Cell::ToString(spill(0, 4)), String_("discount"));
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 6)));
    ASSERT_TRUE(Cell::IsEmpty(spill(0, 7)));
    ASSERT_EQ(Cell::ToString(spill(0, 8)), String_("unavailable"));
    ASSERT_EQ(Cell::ToString(spill(0, 9)), String_("QUOTE_RISK_CALIBRATION_STATE_MISMATCH"));
}

TEST(ExcelCurvePricingTest, TestIncompleteTradeSpillsOneFailureAndOnlyScalarCells) {
    const auto fixture = SingleQuoteRiskFixture();
    Handle_<StorableRateQuoteRiskProvenance_> provenance;
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", {fixture.result_->spec_.curveName_}, {"discount"}, fixture.market_, &provenance);
    auto invalid = fixture.trade_->val_;
    std::get<DepositTradeTerms_>(invalid.terms_).notional_ = 0.0;
    const Vector_<Handle_<Storable_>> trades{Handle_<Storable_>(new StorableRateTradeDefinition_(invalid))};

    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(trades, fixture.market_, {Handle_<Storable_>(provenance)}, &spill);

    ASSERT_EQ(spill.Rows(), 1);
    ASSERT_EQ(spill.Cols(), 10);
    ASSERT_EQ(Cell::ToString(spill(0, 2)), invalid.instrumentId_);
    ASSERT_EQ(Cell::ToString(spill(0, 3)), String_("TRADE_VALIDATION_FAILED"));
    ASSERT_EQ(Cell::ToString(spill(0, 8)), String_("unavailable"));
    ASSERT_EQ(Cell::ToString(spill(0, 9)), String_("QUOTE_RISK_TRADE_PROVENANCE_INCOMPLETE"));
    for (int col = 0; col < spill.Cols(); ++col)
        ASSERT_TRUE(Cell::IsEmpty(spill(0, col)) || Cell::IsString(spill(0, col)) || Cell::IsDouble(spill(0, col)))
            << "non-scalar quote-risk spill cell in column " << col;
}

TEST(ExcelCurvePricingTest, TestDuplicateQuoteRiskCalibrationIdsFailClosed) {
    const auto fixture = SingleQuoteRiskFixture();
    Handle_<StorableRateQuoteRiskProvenance_> provenance;
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", {fixture.result_->spec_.curveName_}, {"discount"}, fixture.market_, &provenance);
    try {
        Matrix_<Cell_> spill;
        RatePortfolioQuoteRisk_Spill(TradeHandles({fixture.trade_}), fixture.market_,
                                     {Handle_<Storable_>(provenance), Handle_<Storable_>(provenance)}, &spill);
        FAIL() << "Expected duplicate calibration ids to fail";
    } catch (const Exception_& exception) {
        ASSERT_NE(std::string(exception.what()).find("QUOTE_RISK_DUPLICATE_CALIBRATION_ID"), std::string::npos) << exception.what();
    }
}

TEST(ExcelCurvePricingTest, TestQuoteRiskMixedCurrenciesRemainSeparateAndOrderedLikePublicAggregate) {
    const auto fixture = SingleQuoteRiskFixture();
    Handle_<StorableRateQuoteRiskProvenance_> provenance;
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", {fixture.result_->spec_.curveName_}, {"discount"}, fixture.market_, &provenance);
    auto eurTrade = fixture.trade_->val_;
    eurTrade.instrumentId_ = "eur-deposit";
    eurTrade.currencyOrPair_ = Ccy_("EUR");
    const Handle_<StorableRateTradeDefinition_> eur(new StorableRateTradeDefinition_(eurTrade));

    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(TradeHandles({fixture.trade_, eur}), fixture.market_, {Handle_<Storable_>(provenance)}, &spill);
    const auto native = AggregateRatePortfolioQuoteRisk({fixture.trade_->val_, eurTrade}, fixture.market_->val_, {*provenance->val_});

    ASSERT_EQ(spill.Rows(), static_cast<int>(native.buckets_.size()));
    ASSERT_EQ(spill.Cols(), 10);
    std::set<String_> currencies;
    for (int row = 0; row < spill.Rows(); ++row) {
        ASSERT_EQ(Cell::ToString(spill(row, 2)), native.buckets_[row].quoteKey_);
        ASSERT_EQ(Cell::ToString(spill(row, 5)), native.buckets_[row].actualPvCcy_.String());
        ASSERT_DOUBLE_EQ(Cell::ToDouble(spill(row, 6)), native.buckets_[row].dPvDDecimalQuote_);
        ASSERT_DOUBLE_EQ(Cell::ToDouble(spill(row, 7)), native.buckets_[row].dv01_);
        currencies.insert(Cell::ToString(spill(row, 5)));
    }
    ASSERT_EQ(currencies, (std::set<String_>{"EUR", "USD"}));
}

TEST(ExcelCurvePricingTest, TestSingleCurveQuoteRiskSpillMatchesPublicAggregate) {
    const auto fixture = SingleQuoteRiskFixture();
    Handle_<StorableRateQuoteRiskProvenance_> provenance;
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", {fixture.result_->spec_.curveName_}, {"discount"}, fixture.market_, &provenance);

    Matrix_<Cell_> spill;
    RatePortfolioQuoteRisk_Spill(TradeHandles({fixture.trade_}), fixture.market_, {Handle_<Storable_>(provenance)}, &spill);

    const auto native = AggregateRatePortfolioQuoteRisk({fixture.trade_->val_}, fixture.market_->val_, {*provenance->val_});
    ASSERT_EQ(spill.Rows(), static_cast<int>(native.buckets_.size()));
    ASSERT_EQ(spill.Cols(), 10);
    for (int row = 0; row < spill.Rows(); ++row) {
        const auto& bucket = native.buckets_[row];
        ASSERT_EQ(Cell::ToString(spill(row, 0)), bucket.calibrationId_);
        ASSERT_EQ(Cell::ToString(spill(row, 1)), bucket.axisFingerprint_);
        ASSERT_EQ(Cell::ToString(spill(row, 2)), bucket.quoteKey_);
        ASSERT_EQ(Cell::ToString(spill(row, 3)), bucket.quoteName_);
        ASSERT_EQ(Cell::ToString(spill(row, 4)), bucket.residualBlock_);
        ASSERT_EQ(Cell::ToString(spill(row, 5)), bucket.actualPvCcy_.String());
        ASSERT_DOUBLE_EQ(Cell::ToDouble(spill(row, 6)), bucket.dPvDDecimalQuote_);
        ASSERT_DOUBLE_EQ(Cell::ToDouble(spill(row, 7)), bucket.dv01_);
        ASSERT_EQ(Cell::ToString(spill(row, 8)), String_("available"));
        ASSERT_TRUE(Cell::IsEmpty(spill(row, 9)));
    }
}

TEST(ExcelCurvePricingTest, TestOptInRecordCapturePreservesSingleCurveIdentity) {
    const auto fixture = SingleQuoteRiskFixture();
    Handle_<StorableRateQuoteRiskProvenance_> original, captured;
    const Vector_<String_> blocks{fixture.result_->spec_.curveName_};
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", blocks, {"discount"}, fixture.market_, &original);
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", blocks, {"discount"}, fixture.market_, Cell_(true), &captured);
    ASSERT_TRUE(original->val_->CalibrationRecord().empty());
    ASSERT_FALSE(captured->val_->CalibrationRecord().empty());
    ASSERT_EQ(original->val_->Axis().fingerprint_, captured->val_->Axis().fingerprint_);
    ASSERT_EQ(original->val_->State().fingerprint_, captured->val_->State().fingerprint_);
    ASSERT_EQ(original->val_->Tolerance(), captured->val_->Tolerance());
    const auto& before = original->val_->EffectiveInverse();
    const auto& after = captured->val_->EffectiveInverse();
    ASSERT_EQ(before.Rows(), after.Rows());
    ASSERT_EQ(before.Cols(), after.Cols());
    for (int row = 0; row < before.Rows(); ++row)
        for (int col = 0; col < before.Cols(); ++col)
            ASSERT_EQ(before(row, col), after(row, col));
}

TEST(ExcelCurvePricingTest, TestCaptureOptionRejectsCoercionAndPreservesPriorOutput) {
    const auto fixture = SingleQuoteRiskFixture();
    Handle_<StorableRateQuoteRiskProvenance_> captured;
    const Vector_<String_> blocks{fixture.result_->spec_.curveName_};
    SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", blocks, {"discount"}, fixture.market_, Cell_(true), &captured);
    const auto* before = captured.get();
    for (const Cell_& invalid : {Cell_(0.0), Cell_(1.0), Cell_("true"), Cell_(Date_(2026, 10, 5))}) {
        ASSERT_THROW(SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", blocks, {"discount"}, fixture.market_, invalid, &captured),
                     Exception_);
        ASSERT_EQ(captured.get(), before);
    }
    for (const Cell_& disabled : {Cell_(), Cell_(false), Cell_("")}) {
        Handle_<StorableRateQuoteRiskProvenance_> result;
        SingleCurveQuoteRiskProvenance_New(fixture.result_, "single", blocks, {"discount"}, fixture.market_, disabled, &result);
        ASSERT_TRUE(result->val_->CalibrationRecord().empty());
        ASSERT_EQ(result->val_->State().fingerprint_, captured->val_->State().fingerprint_);
    }
}
#endif
