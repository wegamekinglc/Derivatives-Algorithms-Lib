#include "__curve_storable.hpp"
#include "__curvepricing_test_api.hpp"
#include "__platform.hpp"
#include "__ratetime.hpp"
#include "__settingskeys.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <dal-public/src/curvepricing.hpp>
#include <dal-public/src/types.hpp>
#include <set>

// Native declarations must precede the Windows SDK's enum-name macros.
#include "__calibrationinput.hpp"
#include "_xlcall.hpp"

// clang-format off
/*IF--------------------------------------------------------------------------
public RateTradeHeader_New
    Create the shared header (identifier, schedule, currency) of a rate trade
&inputs
instrumentId is string
    Trade identifier
tradeDate is date
    The trade date
start is date
    The start date
maturity is date
    The maturity date
currency is string
    Trade currency code (for XCCY pass the domestic currency, the actual PV denomination)
&outputs
header is handle StorableRateTradeDefinition
    The trade header; pass it to one of the RATExxxTRADE.NEW builders
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateFixingIdentity_New
    Create a rate fixing publication identity
&inputs
indexName is string
    Fixing index name (e.g. "USD-LIBOR-3M")
hour is integer
    Fixing publication hour (0-23)
minute is integer
    Fixing publication minute (0-59)
&outputs
identity is handle StorableFixingIdentity
    The fixing identity
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateDepositTrade_New
    Create a deposit rate trade for node-sensitivity pricing
&inputs
header is handle StorableRateTradeDefinition
    The trade header (from RATETRADEHEADER.NEW)
notional is number
    Positive notional
contractRate is number
    Contract rate
lend is boolean
    True to lend (receive the maturity payment)
index is handle StorableRateIndexConvention
    The rate index convention
discountComponentKey is string
    Market component key of the discount curve
&outputs
trade is handle StorableRateTradeDefinition
    The deposit trade definition
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateFraTrade_New
    Create a FRA rate trade for node-sensitivity pricing
&inputs
header is handle StorableRateTradeDefinition
    The trade header (from RATETRADEHEADER.NEW)
notional is number
    Positive notional
contractRate is number
    Contract rate
receiveFloating is boolean
    True to receive the floating leg
settleAtStart is boolean
    True to settle at the period start
index is handle StorableRateIndexConvention
    The rate index convention
fixingIdentity is handle StorableFixingIdentity
    The fixing publication identity (from RATEFIXINGIDENTITY.NEW)
forecastComponentKey is string
    Market component key of the forecast curve
discountComponentKey is string
    Market component key of the discount curve
&outputs
trade is handle StorableRateTradeDefinition
    The FRA trade definition
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateFutureTrade_New
    Create a futures rate trade for node-sensitivity pricing
&inputs
header is handle StorableRateTradeDefinition
    The trade header (from RATETRADEHEADER.NEW)
contractCount is number
    Positive contract count
longPosition is boolean
    True when long the future
referencePrice is number
    Reference (trade) price
contractValuePerPricePoint is number
    Positive value per price point
convexityAdjustment is number
    Convexity adjustment
index is handle StorableRateIndexConvention
    The rate index convention
fixingIdentity is handle StorableFixingIdentity
    The fixing publication identity (from RATEFIXINGIDENTITY.NEW)
forecastComponentKey is string
    Market component key of the forecast curve
&outputs
trade is handle StorableRateTradeDefinition
    The futures trade definition
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateFixedFloatTrade_New
    Create an OIS or IRS rate trade for node-sensitivity pricing
&inputs
header is handle StorableRateTradeDefinition
    The trade header (from RATETRADEHEADER.NEW)
family is string
    Family: OIS or IRS
notional is number
    Positive notional
contractRate is number
    Fixed contract rate
payFixed is boolean
    True to pay the fixed leg
fixedLeg is handle StorableRateLegConvention
    Fixed leg convention
floatLeg is handle StorableRateLegConvention
    Float leg convention
floatIndex is handle StorableRateIndexConvention
    Float index convention
fixingIdentity is handle StorableFixingIdentity
    The fixing publication identity (from RATEFIXINGIDENTITY.NEW)
forecastComponentKey is string
    Market component key of the forecast curve
discountComponentKey is string
    Market component key of the discount curve
&outputs
trade is handle StorableRateTradeDefinition
    The fixed-float trade definition
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateIrsTrade_WithSchedule
    Copy an IRS trade with explicit schedule settings on both legs
&inputs
trade is handle StorableRateTradeDefinition
    IRS handle from RATEFIXEDFLOATTRADE.NEW
generation is string
    Forward from start or Backward from maturity
endOfMonth is boolean
    Preserve a month-end anchor
paymentLag is integer
    Payment lag in business days
&outputs
scheduled is handle StorableRateTradeDefinition
    IRS trade with the requested schedule
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateBasisTrade_New
    Create a basis swap rate trade for node-sensitivity pricing
&inputs
header is handle StorableRateTradeDefinition
    The trade header (from RATETRADEHEADER.NEW)
notional is number
    Positive notional
contractSpread is number
    Contract spread on the spread leg
receiveReference is boolean
    True to receive the reference leg
spreadLeg is handle StorableRateLegConvention
    Spread leg convention
referenceLeg is handle StorableRateLegConvention
    Reference leg convention
spreadIndex is handle StorableRateIndexConvention
    Spread leg index convention
referenceIndex is handle StorableRateIndexConvention
    Reference leg index convention
spreadFixingIdentity is handle StorableFixingIdentity
    Spread leg fixing identity
referenceFixingIdentity is handle StorableFixingIdentity
    Reference leg fixing identity
spreadForecastComponentKey is string
    Market component key of the spread forecast curve
referenceForecastComponentKey is string
    Market component key of the reference forecast curve
discountComponentKey is string
    Market component key of the discount curve
&outputs
trade is handle StorableRateTradeDefinition
    The basis swap trade definition
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateXccyTrade_New
    Create a cross-currency swap rate trade for node-sensitivity pricing
&inputs
header is handle StorableRateTradeDefinition
    The trade header (from RATETRADEHEADER.NEW); its currency must be the domestic currency
positionCount is number
    Positive position count
contractSpread is number
    Contract spread on the spread leg
spreadOnForeignLeg is boolean
    True when the spread rides the foreign leg (must match the config convention)
receiveNonSpread is boolean
    True to receive the non-spread leg
config is handle StorableCrossCurrencySwapConfig
    The cross-currency swap config
&outputs
trade is handle StorableRateTradeDefinition
    The cross-currency swap trade definition
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RatePricingMarket_New
    Assemble a rate pricing market from curve components and an optional XCCY market
&inputs
valuationTime is cell
    Valuation timestamp as an Excel date or date-time cell
resultCurrency is string
    Reported (passthrough) currency code; never the aggregation grouping key
componentKeys is string[]
    Component keys, parallel to componentCurves
componentCurves is handle[]
    Curve handles parallel to componentKeys. A declared unfitted route from a partial staged result leaves that component unavailable.
&optional
fixings is handle StorableMarketFixingSnapshot
    Immutable fixing snapshot
domesticBlock is handle StorableCurveBlock
    XCCY domestic curve block (required for XCCY trades)
foreignBlock is handle StorableCurveBlock
    XCCY foreign curve block (required for XCCY trades)
fxSpot is number (0.0)
    Positive domestic-per-foreign FX spot
collateralCurrency is string
    XCCY collateral currency code
basisCurve is handle StorableDiscountCurve
    XCCY basis curve
&outputs
market is handle StorableRatePricingMarket
    The rate pricing market
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public ExplainIrsCashflows_Spill
    Explain signed IRS cash flows and present values by coupon in trade currency
&inputs
trade is handle StorableRateTradeDefinition
    IRS handle from RATEFIXEDFLOATTRADE.NEW or RATEIRSTRADE.WITHSCHEDULE
market is handle StorableRatePricingMarket
    Pricing market from RATEPRICINGMARKET.NEW
&outputs
spill is cell[][]
    One row per unsettled coupon with dates, rate source, amount, discount factor and PV
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XccyFxSpotDelta_Spill
    Fixed-curve FX spot delta of a cross-currency rate trade
&inputs
trade is handle StorableRateTradeDefinition
    Rate trade handle created with RATEXCCYTRADE.NEW
market is handle StorableRatePricingMarket
    Shared rate pricing market with a domestic-per-foreign FX spot
&outputs
spill is cell[][]
    Header and one row with PV, FX spot delta, units and status
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XccyFxSpotDeltaBatch_Spill
    Fixed-curve FX spot deltas of cross-currency rate trades in input order
&inputs
trades is handle[] or XccyFxSpotDelta->true
    Row or column of rate trade handles followed by any trailing blanks. A blank selection produces the header only.
market is handle StorableRatePricingMarket
    Required shared rate pricing market with a domestic-per-foreign FX spot
&outputs
spill is cell[][]
    Header and one PV, FX spot delta, units and status row per input trade
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public XccyFxSpotRefitDeltaBatch_Spill
    Fixed-curve and staged EXACT basis-refitted FX spot deltas in input order
&inputs
trades is handle[] or XccyFxSpotDelta->true
    Row or column of rate trade handles with optional trailing blanks
base is handle StorableCrossCurrencyCalibrationResult
    Staged EXACT result from CALIBRATE.XCCYMARKET
step is number
    Positive absolute domestic-per-foreign spot step smaller than spot
&outputs
spill is cell[][]
    Fixed and refitted deltas, refitted minus fixed, and both sides' PVs, residuals and statuses
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateTradeNodeSensitivitiesBatch_Spill
    Node sensitivities of a trade batch as a long-form spill
&inputs
trades is handle[]
    Rate trade definition handles (created with the RATExxxTRADE.NEW builders)
componentKeys is string[]
    One shared component key list applied to every trade
market is handle StorableRatePricingMarket
    The rate pricing market
&outputs
spill is cell[][]
    Long-form rows of trade, component, reason, pv, node, value: one row per node of each eligible
    (trade, component) cell, one reason row per failed cell. Node labels pair the parameter date
    with its free-parameter component.
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RatePortfolioNodeRisk_Spill
    Portfolio node-risk aggregation as a long-form spill
&inputs
trades is handle[]
    Rate trade definition handles
componentKeys is string[]
    One shared component key list applied to every trade
market is handle StorableRatePricingMarket
    The rate pricing market
&outputs
spill is cell[][]
    Long-form rows of trade, component, reason, pv, node, value, currency: one row per node of each
    component's dense tensor, one aggregate row per actual PV currency carrying the
    UnconvertedByActualPvCcy policy label, and one reason row per failed (trade, component) cell.
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public SingleCurveQuoteRiskProvenance_New
    Freeze quote-risk provenance from one single-curve calibration result
&inputs
result is handle StorableCurveCalibrationResult
    The exact result returned by CALIBRATE.SINGLECURVE
calibrationId is string
    Non-empty identifier used to join and order quote-risk rows
parameterBlockKeys is string[]
    Calibration parameter block keys, in calibration order
componentKeys is string[]
    Pricing-market component keys parallel to parameterBlockKeys
market is handle StorableRatePricingMarket
    The exact pricing market bound to the calibrated curve
+argName = "retainCalibrationRecord"; xl_retainCalibrationRecord = Excel::ScriptScalarInput(xl_retainCalibrationRecord);
+Excel::ValidateCalibrationRecordCaptureInput(xl_retainCalibrationRecord);
&optional
retainCalibrationRecord is cell
    TRUE retains the canonical state record; FALSE or blank disables capture
&outputs
provenance is handle StorableRateQuoteRiskProvenance
    Immutable single-curve provenance; unavailable states retain their stable reason token
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public StagedMultiCurveQuoteRiskProvenance_New
    Bind sequential discount and forward quote risk to a pricing market
&inputs
result is handle StorableMultiCurveCalibrationResult
    The result of CALIBRATE.MULTICURVE with recordQuoteRisk enabled
calibrationId is string
    Identifier used to join and order quote-risk rows
parameterBlockKeys is string[]
    Original stage keys stage:0 and stage:1
componentKeys is string[]
    Corresponding discount and forecast component keys in the market
market is handle StorableRatePricingMarket
    The pricing market with the fitted curves, valuation time and fixings
+argName = "retainCalibrationRecord"; xl_retainCalibrationRecord = Excel::ScriptScalarInput(xl_retainCalibrationRecord);
+Excel::ValidateCalibrationRecordCaptureInput(xl_retainCalibrationRecord);
&optional
retainCalibrationRecord is cell
    TRUE retains the canonical provenance state for inspection
&outputs
provenance is handle StorableRateQuoteRiskProvenance
    Source for RATEPORTFOLIOQUOTERISK.SPILL
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public JointMultiCurveQuoteRiskProvenance_New
    Freeze v2 quote-risk provenance from an exact generic joint calibration result
&inputs
result is handle StorableJointMultiCurveCalibrationResult
    The result returned by CALIBRATE.JOINTMULTICURVE with computeEffJacobianInverse enabled
calibrationId is string
    Non-empty identifier used to join and order quote-risk rows
parameterBlockKeys is string[]
    Ordered declaration keys: curve:0, curve:1, and so on
componentKeys is string[]
    Pricing-market component keys parallel to parameterBlockKeys
market is handle StorableRatePricingMarket
    The pricing market bound to all calibrated blocks, valuation time and fixings
+argName = "retainCalibrationRecord"; xl_retainCalibrationRecord = Excel::ScriptScalarInput(xl_retainCalibrationRecord);
+Excel::ValidateCalibrationRecordCaptureInput(xl_retainCalibrationRecord);
&optional
retainCalibrationRecord is cell
    TRUE retains the canonical state record; FALSE or blank disables capture
&outputs
provenance is handle StorableRateQuoteRiskProvenance
    Immutable generic joint provenance. The legacy RATEQUOTERISKPROVENANCE.NEW dispatcher retains its v1 exclusion.
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public JointXccyQuoteRiskProvenance_New
    Freeze quote-risk provenance from one joint XCCY calibration result
&inputs
result is handle StorableJointXccyCalibrationResult
    The exact result returned by CALIBRATE.JOINTXCCY
calibrationId is string
    Non-empty identifier used to join and order quote-risk rows
parameterBlockKeys is string[]
    Joint calibration parameter block keys, in calibration order
componentKeys is string[]
    Pricing-market component keys parallel to parameterBlockKeys
market is handle StorableRatePricingMarket
    The exact pricing market bound to all calibrated blocks
+argName = "retainCalibrationRecord"; xl_retainCalibrationRecord = Excel::ScriptScalarInput(xl_retainCalibrationRecord);
+Excel::ValidateCalibrationRecordCaptureInput(xl_retainCalibrationRecord);
&optional
retainCalibrationRecord is cell
    TRUE retains the canonical state record; FALSE or blank disables capture
&outputs
provenance is handle StorableRateQuoteRiskProvenance
    Immutable joint-XCCY provenance; unavailable states retain their stable reason token
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public StagedXccyBasisQuoteRiskProvenance_New
    Freeze quote-risk provenance from one staged XCCY basis calibration result
&inputs
result is handle StorableCrossCurrencyCalibrationResult
    The exact result returned by CALIBRATE.XCCYMARKET
calibrationId is string
    Non-empty identifier used to join and order quote-risk rows
parameterBlockKeys is string[]
    Staged basis parameter block key
componentKeys is string[]
    Pricing-market basis component key parallel to parameterBlockKeys
market is handle StorableRatePricingMarket
    The exact pricing market bound to the calibrated basis curve
+argName = "retainCalibrationRecord"; xl_retainCalibrationRecord = Excel::ScriptScalarInput(xl_retainCalibrationRecord);
+Excel::ValidateCalibrationRecordCaptureInput(xl_retainCalibrationRecord);
&optional
retainCalibrationRecord is cell
    TRUE retains the canonical state record; FALSE or blank disables capture
&outputs
provenance is handle StorableRateQuoteRiskProvenance
    Immutable staged-XCCY-basis provenance; unavailable states retain their stable reason token
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RateQuoteRiskProvenance_New
    Dispatch quote-risk provenance construction from a calibration-result handle
&inputs
result is handle
    A supported single/joint-XCCY/staged-XCCY result, or an excluded staged/generic result.
    Excluded-domain result handles are not yet producible from Excel; only the C++ test
    surface constructs them today.
calibrationId is string
    Non-empty identifier used to join and order quote-risk rows
parameterBlockKeys is string[]
    Calibration parameter block keys, in calibration order
componentKeys is string[]
    Pricing-market component keys parallel to parameterBlockKeys
market is handle StorableRatePricingMarket
    The exact pricing market bound to the calibration result
+argName = "retainCalibrationRecord"; xl_retainCalibrationRecord = Excel::ScriptScalarInput(xl_retainCalibrationRecord);
+Excel::ValidateCalibrationRecordCaptureInput(xl_retainCalibrationRecord);
&optional
retainCalibrationRecord is cell
    TRUE retains the canonical state record; FALSE or blank disables capture
&outputs
provenance is handle StorableRateQuoteRiskProvenance
    Immutable provenance; excluded domains return frozen unavailable reason tokens
-IF-------------------------------------------------------------------------*/

/*IF--------------------------------------------------------------------------
public RatePortfolioQuoteRisk_Spill
    Aggregate portfolio quote sensitivity and DV01 into a fixed long-form spill
&inputs
trades is handle[]
    Rate trade definition handles
market is handle StorableRatePricingMarket
    The rate pricing market used by the immutable provenance handles
provenances is handle[]
    Quote-risk provenance handles with unique non-empty calibration identifiers
&outputs
spill is cell[][]
    Ten columns in order: calibration, axis_fingerprint, quote_key, quote_name, block,
    currency, quote_sensitivity, dv01, availability, reason. Bucket rows fill every column.
    Failure rows mark availability "unavailable", leave quote_sensitivity and dv01 empty, and
    repurpose quote_key/quote_name with the failure subject and detail: state fingerprints for
    provenance failures, instrument id and original node-risk reason for trade failures.
    Row order: deterministic buckets, provenance failures, trade failures, excluded-domain failures.
-IF-------------------------------------------------------------------------*/
// clang-format on

#ifdef _WIN32
namespace Dal::Excel {
    namespace {
        bool IsBlankXccyTradeCell(const OPER_& cell) {
            REQUIRE(!(cell.xltype & xltypeStr) || cell.val.str, "Trade selection has an invalid text cell");
            return (cell.xltype & (xltypeMissing | xltypeNil)) || ((cell.xltype & xltypeStr) && cell.val.str[0] == 0);
        }

        Vector_<Handle_<Storable_>> ToHandleBaseVector_orXccyFxSpotDelta(_ENV, const OPER_* input, bool allowEmpty) {
            REQUIRE(input, "Missing trade selection");
            if (input->xltype & xltypeMulti) {
                const auto& range = input->val.array;
                REQUIRE(range.rows >= 0 && range.columns >= 0 && (range.rows == 1 || range.columns == 1),
                        "Invalid input size -- one-dimensional vector expected");
                const int count = range.rows * range.columns;
                REQUIRE(count == 0 || range.lparray, "Trade selection has no cell storage");
                // The shared vector reader stops at the first blank. Check for later content first.
                bool seenBlank = false;
                for (int i = 0; i < count; ++i) {
                    if (IsBlankXccyTradeCell(range.lparray[i]))
                        seenBlank = true;
                    else
                        REQUIRE(!seenBlank, "A nonblank cell follows a blank in the trade selection");
                }
            }
            return ToHandleBaseVector(_env, input, allowEmpty);
        }
    } // namespace
} // namespace Dal::Excel
#endif

namespace Dal {
    namespace {
        // Family of the terms alternative -- the immutable terms/type pairing the core validates.
        RateInstrumentType_ FamilyOfTerms(const RateTradeTerms_& terms) {
            return std::visit(
                [](const auto& value) {
                    using terms_t = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<terms_t, DepositTradeTerms_>)
                        return RateInstrumentType_(RateInstrumentType_::Value_::DEPOSIT);
                    else if constexpr (std::is_same_v<terms_t, FraTradeTerms_>)
                        return RateInstrumentType_(RateInstrumentType_::Value_::FRA);
                    else if constexpr (std::is_same_v<terms_t, FutureTradeTerms_>)
                        return RateInstrumentType_(RateInstrumentType_::Value_::FUTURE);
                    else if constexpr (std::is_same_v<terms_t, OisTradeTerms_>)
                        return RateInstrumentType_(RateInstrumentType_::Value_::OIS);
                    else if constexpr (std::is_same_v<terms_t, IrsTradeTerms_>)
                        return RateInstrumentType_(RateInstrumentType_::Value_::IRS);
                    else if constexpr (std::is_same_v<terms_t, BasisTradeTerms_>)
                        return RateInstrumentType_(RateInstrumentType_::Value_::BASIS_SWAP);
                    else
                        return RateInstrumentType_(RateInstrumentType_::Value_::XCCY);
                },
                terms);
        }

        // Completes a trade header with family terms: the header's identifier, schedule, and
        // currency carry over unchanged.
        StorableRateTradeDefinition_ TradeFromHeader(const Handle_<StorableRateTradeDefinition_>& header, RateTradeTerms_ terms) {
            REQUIRE(header, "Invalid rate trade header handle (created with RATETRADEHEADER.NEW)");
            RateTradeDefinition_ definition = header->val_;
            definition.terms_ = std::move(terms);
            definition.instrumentType_ = FamilyOfTerms(definition.terms_);
            return StorableRateTradeDefinition_(definition);
        }

        const FixingIdentity_& FixingIdentityFromHandle(const Handle_<StorableFixingIdentity_>& identity) {
            REQUIRE(identity, "Invalid fixing identity handle (created with RATEFIXINGIDENTITY.NEW)");
            REQUIRE(ValidFixingIdentity(identity->val_), "Rate trade fixing identity requires a name and a valid publication time");
            return identity->val_;
        }

        Vector_<RateTradeDefinition_> TradesFromHandles(const Vector_<Handle_<Storable_>>& trades) {
            Vector_<RateTradeDefinition_> result;
            result.reserve(trades.size());
            for (const auto& handle : trades) {
                const auto* trade = dynamic_cast<const StorableRateTradeDefinition_*>(handle.get());
                REQUIRE(trade, "Rate risk inputs must be rate trade definition handles (created with the RATExxxTRADE.NEW builders)");
                result.push_back(trade->val_);
            }
            return result;
        }

        Cell_ SpotNumber(const std::optional<double>& value) { return value ? Cell_(*value) : Cell_(""); }

        void WriteSpotRow(const XccyFxSpotDeltaResult_& row, int index, Matrix_<Cell_>* spill) {
            const auto currencyCell = [](const Ccy_& ccy) {
                const char* name = ccy.String();
                return Cell_(name ? name : "");
            };
            (*spill)(index, 0) = Cell_(row.instrumentId_);
            (*spill)(index, 1) = row.pair_ ? currencyCell(row.pair_->domestic_) : Cell_("");
            (*spill)(index, 2) = row.pair_ ? currencyCell(row.pair_->foreign_) : Cell_("");
            (*spill)(index, 3) = SpotNumber(row.pv_);
            (*spill)(index, 4) = currencyCell(row.pvCurrency_);
            (*spill)(index, 5) = Cell_(row.spotUnit_);
            (*spill)(index, 6) = SpotNumber(row.delta_);
            (*spill)(index, 7) = currencyCell(row.deltaUnit_);
            (*spill)(index, 8) = Cell_(row.status_);
            (*spill)(index, 9) = Cell_(row.error_);
        }

        template <size_t N> void SpotHeaders(const std::array<const char*, N>& headers, size_t rows, Matrix_<Cell_>* spill) {
            spill->Resize(static_cast<int>(rows) + 1, static_cast<int>(N));
            for (int col = 0; col < static_cast<int>(N); ++col)
                (*spill)(0, col) = Cell_(headers[col]);
        }

        void WriteXccyFxSpotDeltaSpill(const Vector_<XccyFxSpotDeltaResult_>& rows, Matrix_<Cell_>* spill) {
            static constexpr std::array HEADERS{"InstrumentId", "Domestic", "Foreign",   "Pv",     "PvCurrency",
                                                "SpotUnit",     "Delta",    "DeltaUnit", "Status", "Error"};
            SpotHeaders(HEADERS, rows.size(), spill);
            int index = 1;
            for (const auto& row : rows)
                WriteSpotRow(row, index++, spill);
        }

        void WriteRefitSide(const XccyFxSpotRefitSide_& side, int row, int col, Matrix_<Cell_>* spill) {
            (*spill)(row, col) = Cell_(side.status_);
            (*spill)(row, col + 1) = SpotNumber(side.pv_);
            (*spill)(row, col + 2) = SpotNumber(side.maxAbsResidual_);
            (*spill)(row, col + 3) = Cell_(side.error_);
        }

        RateQuoteRiskProvenanceConfig_
        QuoteRiskConfig(const String_& calibrationId, const Vector_<String_>& parameterBlockKeys, const Vector_<String_>& componentKeys) {
            REQUIRE(parameterBlockKeys.size() == componentKeys.size(), "Quote-risk parameter blocks and component keys must be parallel arrays");
            RateQuoteRiskProvenanceConfig_ result;
            result.calibrationId_ = calibrationId;
            for (int index = 0; index < static_cast<int>(parameterBlockKeys.size()); ++index) {
                const auto inserted = result.componentKeyByParameterBlock_.emplace(parameterBlockKeys[index], componentKeys[index]);
                REQUIRE(inserted.second, "Quote-risk parameter block keys must be unique");
            }
            return result;
        }

        template <class R_, class F_>
        void CapturedQuoteRiskProvenance(const Handle_<R_>& result,
                                         const String_& calibrationId,
                                         const Vector_<String_>& parameterBlockKeys,
                                         const Vector_<String_>& componentKeys,
                                         const Handle_<StorableRatePricingMarket_>& market,
                                         const Cell_& retainCalibrationRecord,
                                         const char* resultError,
                                         F_ build,
                                         Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
            const bool retain = Excel::CalibrationRecordCapture(retainCalibrationRecord);
            REQUIRE(result, resultError);
            REQUIRE(market, "Invalid rate pricing market handle");
            auto config = QuoteRiskConfig(calibrationId, parameterBlockKeys, componentKeys);
            config.retainCalibrationRecord_ = retain;
            provenance->reset(new StorableRateQuoteRiskProvenance_(build(result->spec_, result->val_, result->options_, market->val_, config)));
        }

        template <class R_>
        bool TryQuoteRiskFactory(const Handle_<Storable_>& result,
                                 const String_& calibrationId,
                                 const Vector_<String_>& parameterBlockKeys,
                                 const Vector_<String_>& componentKeys,
                                 const Handle_<StorableRatePricingMarket_>& market,
                                 const Cell_& retainCalibrationRecord,
                                 void (*factory)(const Handle_<R_>&,
                                                 const String_&,
                                                 const Vector_<String_>&,
                                                 const Vector_<String_>&,
                                                 const Handle_<StorableRatePricingMarket_>&,
                                                 const Cell_&,
                                                 Handle_<StorableRateQuoteRiskProvenance_>*),
                                 Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
            const auto typed = handle_cast<R_>(result);
            if (!typed)
                return false;
            factory(typed, calibrationId, parameterBlockKeys, componentKeys, market, retainCalibrationRecord, provenance);
            return true;
        }

        void DispatchQuoteRiskProvenance(const Handle_<Storable_>& result,
                                         const String_& calibrationId,
                                         const Vector_<String_>& parameterBlockKeys,
                                         const Vector_<String_>& componentKeys,
                                         const Handle_<StorableRatePricingMarket_>& market,
                                         const Cell_& retainCalibrationRecord,
                                         Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
            Excel::CalibrationRecordCapture(retainCalibrationRecord);
            REQUIRE(result, "Invalid calibration result handle");
            REQUIRE(market, "Invalid rate pricing market handle");
            if (TryQuoteRiskFactory<StorableCurveCalibrationResult_>(result, calibrationId, parameterBlockKeys, componentKeys, market,
                                                                     retainCalibrationRecord, SingleCurveQuoteRiskProvenance_New, provenance) ||
                TryQuoteRiskFactory<StorableJointXccyCalibrationResult_>(result, calibrationId, parameterBlockKeys, componentKeys, market,
                                                                         retainCalibrationRecord, JointXccyQuoteRiskProvenance_New, provenance) ||
                TryQuoteRiskFactory<StorableCrossCurrencyCalibrationResult_>(result, calibrationId, parameterBlockKeys, componentKeys, market,
                                                                             retainCalibrationRecord, StagedXccyBasisQuoteRiskProvenance_New,
                                                                             provenance))
                return;
            REQUIRE(!calibrationId.empty(), "QUOTE_RISK_CALIBRATION_ID_EMPTY");
            if (handle_cast<StorableMultiCurveCalibrationResult_>(result)) {
                provenance->reset(
                    new StorableRateQuoteRiskProvenance_(calibrationId, "STAGED_MULTI_CURVE", "QUOTE_RISK_NOT_AVAILABLE_FOR_STAGED_CHAIN_RULE"));
                return;
            }
            if (handle_cast<StorableJointMultiCurveCalibrationResult_>(result)) {
                provenance->reset(
                    new StorableRateQuoteRiskProvenance_(calibrationId, "JOINT_MULTI_CURVE", "QUOTE_RISK_EFFECTIVE_INVERSE_UNAVAILABLE"));
                return;
            }
            THROW("Unsupported quote-risk calibration result handle");
        }

        // Registers the parallel key/curve arrays into the market's component map.
        void
        AddCurveComponents(const Vector_<String_>& componentKeys, const Vector_<Handle_<Storable_>>& componentCurves, RatePricingMarket_* market) {
            REQUIRE(componentKeys.size() == componentCurves.size(), "Rate pricing market component keys and curves must be parallel arrays");
            for (int index = 0; index < static_cast<int>(componentKeys.size()); ++index) {
                if (handle_cast<StorableUnfittedCurve_>(componentCurves[index])) {
                    market->curveComponents_.erase(componentKeys[index]);
                    continue;
                }
                const auto* curve = dynamic_cast<const StorableDiscountCurve_*>(componentCurves[index].get());
                REQUIRE(curve && curve->val_, "Rate pricing market component " + componentKeys[index] + " must be a discount curve handle");
                market->curveComponents_[componentKeys[index]] = curve->val_;
            }
        }

        std::shared_ptr<CrossCurrencyMarket_> BuildXccyMarket(const Handle_<StorableCurveBlock_>& domesticBlock,
                                                              const Handle_<StorableCurveBlock_>& foreignBlock,
                                                              double fxSpot,
                                                              const String_& collateralCurrency,
                                                              const Handle_<StorableDiscountCurve_>& basisCurve,
                                                              const DateTime_& valuationTime,
                                                              const Handle_<MarketFixingSnapshot_>& fixings) {
            return NewCrossCurrencyMarket(domesticBlock->val_, foreignBlock->val_, fxSpot, valuationTime, Ccy_(collateralCurrency), fixings,
                                          basisCurve ? basisCurve->val_ : Handle_<DiscountCurve_>());
        }

        // Optional XCCY market: both blocks and a positive FX spot are required once any XCCY
        // input is present.
        void AddXccyMarket(const Handle_<StorableCurveBlock_>& domesticBlock,
                           const Handle_<StorableCurveBlock_>& foreignBlock,
                           double fxSpot,
                           const String_& collateralCurrency,
                           const Handle_<StorableDiscountCurve_>& basisCurve,
                           const RatePricingMarket_& market,
                           RatePricingMarket_* result) {
            const bool hasXccy = domesticBlock || foreignBlock || basisCurve;
            REQUIRE(!hasXccy || (domesticBlock && foreignBlock), "An XCCY rate pricing market needs both the domestic and foreign curve blocks");
            if (!hasXccy)
                return;
            REQUIRE(std::isfinite(fxSpot) && fxSpot > 0.0, "An XCCY rate pricing market needs a positive FX spot");
            REQUIRE(!collateralCurrency.empty(), "An XCCY rate pricing market needs a collateral currency");
            result->xccyMarket_ =
                BuildXccyMarket(domesticBlock, foreignBlock, fxSpot, collateralCurrency, basisCurve, market.valuationTime_, market.fixings_);
        }

        // Long-form rows per batch cell: one row per node of an eligible cell (label = parameter
        // date and free-parameter component), one reason row per failed cell.
        void WriteBatchCellRows(const RateTradeNodeSensitivityCell_& cell, const Vector_<String_>& axisLabels, Matrix_<Cell_>* spill, int* row) {
            const auto write = [&](const Cell_& reason, const Cell_& pv, const Cell_& node, const Cell_& value) {
                (*spill)(*row, 0) = Cell_(cell.instrumentId_);
                (*spill)(*row, 1) = Cell_(cell.componentKey_);
                (*spill)(*row, 2) = reason;
                (*spill)(*row, 3) = pv;
                (*spill)(*row, 4) = node;
                (*spill)(*row, 5) = value;
                ++(*row);
            };
            if (!cell.result_.eligible_) {
                write(Cell_(cell.result_.reason_), Cell_(0.0), Cell_(), Cell_());
                return;
            }
            for (int node = 0; node < static_cast<int>(axisLabels.size()); ++node)
                write(Cell_(), Cell_(cell.result_.pv_), Cell_(axisLabels[node]), Cell_(cell.result_.gradient_[node]));
        }

        // Long-form rows per aggregated component: one row per node of the dense tensor.
        void WriteComponentNodeRows(const RatePortfolioNodeRiskComponent_& component, Matrix_<Cell_>* spill, int* row) {
            if (!component.values_)
                return;
            const int nodeCount = component.values_->Size("node");
            const auto& header = component.values_->Header("node");
            Report::Address_ address = component.values_->MakeAddress();
            for (int node = 0; node < nodeCount; ++node) {
                address["node"] = node;
                const String_ label = Date::ToString(Cell::ToDate(header.values_(node, 0))) + ":" + Cell::ToString(header.values_(node, 1));
                (*spill)(*row, 0) = Cell_();
                (*spill)(*row, 1) = Cell_(component.componentKey_);
                (*spill)(*row, 2) = Cell_();
                (*spill)(*row, 3) = Cell_();
                (*spill)(*row, 4) = Cell_(label);
                (*spill)(*row, 5) = Cell_((*component.values_)[address]);
                (*spill)(*row, 6) = Cell_();
                ++(*row);
            }
        }

        // Aggregate PV rows (currency + policy label) and failure rows from the meta table.
        void WriteAggregateRows(const RatePortfolioNodeRisk_& aggregate, Matrix_<Cell_>* spill, int* row) {
            for (const auto& [ccy, pv] : aggregate.pvByActualPvCcy_) {
                (*spill)(*row, 0) = Cell_();
                (*spill)(*row, 1) = Cell_();
                (*spill)(*row, 2) = Cell_(aggregate.policy_);
                (*spill)(*row, 3) = Cell_(pv);
                (*spill)(*row, 4) = Cell_();
                (*spill)(*row, 5) = Cell_();
                (*spill)(*row, 6) = Cell_(ccy);
                ++(*row);
            }
            for (const auto& meta : aggregate.meta_) {
                if (meta.eligible_)
                    continue;
                (*spill)(*row, 0) = Cell_(meta.instrumentId_);
                (*spill)(*row, 1) = Cell_(meta.componentKey_);
                (*spill)(*row, 2) = Cell_(meta.reason_);
                (*spill)(*row, 3) = Cell_();
                (*spill)(*row, 4) = Cell_();
                (*spill)(*row, 5) = Cell_();
                (*spill)(*row, 6) = Cell_(meta.actualPvCcy_.String());
                ++(*row);
            }
        }

        constexpr int QUOTE_RISK_COLUMN_COUNT = 10;

        Vector_<Handle_<StorableRateQuoteRiskProvenance_>> QuoteRiskProvenancesFromHandles(const Vector_<Handle_<Storable_>>& provenances) {
            Vector_<Handle_<StorableRateQuoteRiskProvenance_>> result;
            result.reserve(provenances.size());
            std::set<String_> calibrationIds;
            for (const auto& handle : provenances) {
                const auto provenance = handle_cast<StorableRateQuoteRiskProvenance_>(handle);
                REQUIRE(provenance, "Quote-risk inputs must be quote-risk provenance handles");
                REQUIRE(!provenance->calibrationId_.empty(), "QUOTE_RISK_CALIBRATION_ID_EMPTY");
                REQUIRE(calibrationIds.insert(provenance->calibrationId_).second, "QUOTE_RISK_DUPLICATE_CALIBRATION_ID");
                result.push_back(provenance);
            }
            return result;
        }

        Vector_<RateQuoteRiskProvenance_> NativeQuoteRiskProvenances(const Vector_<Handle_<StorableRateQuoteRiskProvenance_>>& provenances) {
            Vector_<RateQuoteRiskProvenance_> result;
            for (const auto& provenance : provenances)
                if (provenance->Native())
                    result.push_back(*provenance->val_);
            return result;
        }

        const StorableRateQuoteRiskProvenance_* FindQuoteRiskProvenance(const Vector_<Handle_<StorableRateQuoteRiskProvenance_>>& provenances,
                                                                        const String_& calibrationId) {
            for (const auto& provenance : provenances)
                if (provenance->calibrationId_ == calibrationId)
                    return provenance.get();
            return nullptr;
        }

        void WriteQuoteRiskBucketRow(const RateQuoteRiskBucket_& bucket, Matrix_<Cell_>* spill, int* row) {
            (*spill)(*row, 0) = Cell_(bucket.calibrationId_);
            (*spill)(*row, 1) = Cell_(bucket.axisFingerprint_);
            (*spill)(*row, 2) = Cell_(bucket.quoteKey_);
            (*spill)(*row, 3) = Cell_(bucket.quoteName_);
            (*spill)(*row, 4) = Cell_(bucket.residualBlock_);
            (*spill)(*row, 5) = Cell_(bucket.actualPvCcy_.String());
            (*spill)(*row, 6) = Cell_(bucket.dPvDDecimalQuote_);
            (*spill)(*row, 7) = Cell_(bucket.dv01_);
            (*spill)(*row, 8) = Cell_("available");
            (*spill)(*row, 9) = Cell_();
            ++(*row);
        }

        void WriteQuoteRiskFailureRow(const String_& calibrationId,
                                      const String_& axisFingerprint,
                                      const String_& subject,
                                      const String_& detail,
                                      const String_& block,
                                      const String_& currency,
                                      const String_& reason,
                                      Matrix_<Cell_>* spill,
                                      int* row) {
            (*spill)(*row, 0) = Cell_(calibrationId);
            (*spill)(*row, 1) = axisFingerprint.empty() ? Cell_() : Cell_(axisFingerprint);
            (*spill)(*row, 2) = subject.empty() ? Cell_() : Cell_(subject);
            (*spill)(*row, 3) = detail.empty() ? Cell_() : Cell_(detail);
            (*spill)(*row, 4) = block.empty() ? Cell_() : Cell_(block);
            (*spill)(*row, 5) = currency.empty() ? Cell_() : Cell_(currency);
            (*spill)(*row, 6) = Cell_();
            (*spill)(*row, 7) = Cell_();
            (*spill)(*row, 8) = Cell_("unavailable");
            (*spill)(*row, 9) = Cell_(reason);
            ++(*row);
        }

        int QuoteRiskRowCount(const RatePortfolioQuoteRisk_& aggregate, const Vector_<Handle_<StorableRateQuoteRiskProvenance_>>& provenances) {
            int result = static_cast<int>(aggregate.buckets_.size() + aggregate.provenanceFailures_.size());
            for (const auto& meta : aggregate.meta_)
                if (!meta.eligible_)
                    ++result;
            for (const auto& provenance : provenances)
                if (!provenance->Native())
                    ++result;
            return result;
        }

        void WriteQuoteRiskFailureRows(const RatePortfolioQuoteRisk_& aggregate,
                                       const Vector_<Handle_<StorableRateQuoteRiskProvenance_>>& provenances,
                                       Matrix_<Cell_>* spill,
                                       int* row) {
            for (const auto& failure : aggregate.provenanceFailures_) {
                const auto* provenance = FindQuoteRiskProvenance(provenances, failure.calibrationId_);
                WriteQuoteRiskFailureRow(failure.calibrationId_, provenance ? provenance->AxisFingerprint() : String_(),
                                         failure.expectedStateFingerprint_, failure.actualStateFingerprint_, failure.componentKey_, String_(),
                                         failure.reason_, spill, row);
            }
            for (const auto& meta : aggregate.meta_) {
                if (meta.eligible_)
                    continue;
                const auto* provenance = FindQuoteRiskProvenance(provenances, meta.calibrationId_);
                WriteQuoteRiskFailureRow(meta.calibrationId_, provenance ? provenance->AxisFingerprint() : String_(), meta.instrumentId_,
                                         meta.originalNodeRiskReason_, meta.failingComponentKey_, meta.actualPvCcy_.String(), meta.reason_, spill,
                                         row);
            }
            for (const auto& provenance : provenances)
                if (!provenance->Native())
                    WriteQuoteRiskFailureRow(provenance->calibrationId_, String_(), String_(), String_(), provenance->kind_, String_(),
                                             provenance->reason_, spill, row);
        }
    } // namespace

    void RateTradeHeader_New(const String_& instrumentId,
                             const Date_& tradeDate,
                             const Date_& start,
                             const Date_& maturity,
                             const String_& currency,
                             Handle_<StorableRateTradeDefinition_>* header) {
        RateTradeDefinition_ definition;
        definition.instrumentId_ = instrumentId;
        definition.tradeDate_ = tradeDate;
        definition.startDate_ = start;
        definition.maturityDate_ = maturity;
        definition.currencyOrPair_ = Ccy_(currency);
        header->reset(new StorableRateTradeDefinition_(definition));
    }

    void RateFixingIdentity_New(const String_& indexName, int hour, int minute, Handle_<StorableFixingIdentity_>* identity) {
        FixingIdentity_ value;
        value.indexName_ = indexName;
        value.fixingHour_ = hour;
        value.fixingMinute_ = minute;
        REQUIRE(ValidFixingIdentity(value), "Rate trade fixing identity requires a name and a valid publication time");
        identity->reset(new StorableFixingIdentity_(value));
    }

    void RateDepositTrade_New(const Handle_<StorableRateTradeDefinition_>& header,
                              double notional,
                              double contractRate,
                              bool lend,
                              const Handle_<StorableRateIndexConvention_>& index,
                              const String_& discountComponentKey,
                              Handle_<StorableRateTradeDefinition_>* trade) {
        REQUIRE(index, "Invalid rate index convention handle");
        DepositTradeTerms_ terms;
        terms.notional_ = notional;
        terms.contractRate_ = contractRate;
        terms.lend_ = lend;
        terms.index_ = index->val_;
        terms.discountComponentKey_ = discountComponentKey;
        trade->reset(new StorableRateTradeDefinition_(TradeFromHeader(header, std::move(terms))));
    }

    void RateFraTrade_New(const Handle_<StorableRateTradeDefinition_>& header,
                          double notional,
                          double contractRate,
                          bool receiveFloating,
                          bool settleAtStart,
                          const Handle_<StorableRateIndexConvention_>& index,
                          const Handle_<StorableFixingIdentity_>& fixingIdentity,
                          const String_& forecastComponentKey,
                          const String_& discountComponentKey,
                          Handle_<StorableRateTradeDefinition_>* trade) {
        REQUIRE(index, "Invalid rate index convention handle");
        FraTradeTerms_ terms;
        terms.notional_ = notional;
        terms.contractRate_ = contractRate;
        terms.receiveFloating_ = receiveFloating;
        terms.settleAtStart_ = settleAtStart;
        terms.index_ = index->val_;
        terms.fixingIdentity_ = FixingIdentityFromHandle(fixingIdentity);
        terms.forecastComponentKey_ = forecastComponentKey;
        terms.discountComponentKey_ = discountComponentKey;
        trade->reset(new StorableRateTradeDefinition_(TradeFromHeader(header, std::move(terms))));
    }

    void RateFutureTrade_New(const Handle_<StorableRateTradeDefinition_>& header,
                             double contractCount,
                             bool longPosition,
                             double referencePrice,
                             double contractValuePerPricePoint,
                             double convexityAdjustment,
                             const Handle_<StorableRateIndexConvention_>& index,
                             const Handle_<StorableFixingIdentity_>& fixingIdentity,
                             const String_& forecastComponentKey,
                             Handle_<StorableRateTradeDefinition_>* trade) {
        REQUIRE(index, "Invalid rate index convention handle");
        FutureTradeTerms_ terms;
        terms.contractCount_ = contractCount;
        terms.long_ = longPosition;
        terms.referencePrice_ = referencePrice;
        terms.contractValuePerPricePoint_ = contractValuePerPricePoint;
        terms.convexityAdjustment_ = convexityAdjustment;
        terms.index_ = index->val_;
        terms.fixingIdentity_ = FixingIdentityFromHandle(fixingIdentity);
        terms.forecastComponentKey_ = forecastComponentKey;
        trade->reset(new StorableRateTradeDefinition_(TradeFromHeader(header, std::move(terms))));
    }

    void RateFixedFloatTrade_New(const Handle_<StorableRateTradeDefinition_>& header,
                                 const String_& family,
                                 double notional,
                                 double contractRate,
                                 bool payFixed,
                                 const Handle_<StorableRateLegConvention_>& fixedLeg,
                                 const Handle_<StorableRateLegConvention_>& floatLeg,
                                 const Handle_<StorableRateIndexConvention_>& floatIndex,
                                 const Handle_<StorableFixingIdentity_>& fixingIdentity,
                                 const String_& forecastComponentKey,
                                 const String_& discountComponentKey,
                                 Handle_<StorableRateTradeDefinition_>* trade) {
        REQUIRE(fixedLeg && floatLeg && floatIndex, "Invalid fixed-float leg or index convention handle");
        const RateInstrumentType_ type(family);
        REQUIRE(type == RateInstrumentType_(RateInstrumentType_::Value_::OIS) || type == RateInstrumentType_(RateInstrumentType_::Value_::IRS),
                "RateFixedFloatTrade_New family must be OIS or IRS");
        FixedFloatTradeTerms_ terms;
        terms.notional_ = notional;
        terms.contractRate_ = contractRate;
        terms.payFixed_ = payFixed;
        terms.fixedLeg_ = fixedLeg->val_;
        terms.floatLeg_ = floatLeg->val_;
        terms.floatIndex_ = floatIndex->val_;
        terms.fixingIdentity_ = FixingIdentityFromHandle(fixingIdentity);
        terms.forecastComponentKey_ = forecastComponentKey;
        terms.discountComponentKey_ = discountComponentKey;
        const RateTradeTerms_ wrapped = type == RateInstrumentType_(RateInstrumentType_::Value_::OIS) ? RateTradeTerms_(OisTradeTerms_{terms})
                                                                                                      : RateTradeTerms_(IrsTradeTerms_{terms});
        trade->reset(new StorableRateTradeDefinition_(TradeFromHeader(header, wrapped)));
    }

    void RateIrsTrade_WithSchedule(const Handle_<StorableRateTradeDefinition_>& trade,
                                   const String_& generation,
                                   bool endOfMonth,
                                   int paymentLag,
                                   Handle_<StorableRateTradeDefinition_>* scheduled) {
        REQUIRE(trade && trade->val_.instrumentType_ == RateInstrumentType_::Value_::IRS &&
                    std::holds_alternative<IrsTradeTerms_>(trade->val_.terms_),
                "RateIrsTrade_WithSchedule requires an IRS trade");
        auto definition = trade->val_;
        auto& terms = std::get<IrsTradeTerms_>(definition.terms_);
        terms.generation_ = DateGeneration_(generation);
        for (auto* leg : {&terms.value_.fixedLeg_, &terms.value_.floatLeg_}) {
            leg->endOfMonth_ = endOfMonth;
            leg->paymentLag_ = paymentLag;
        }
        scheduled->reset(new StorableRateTradeDefinition_(definition));
    }

    void RateBasisTrade_New(const Handle_<StorableRateTradeDefinition_>& header,
                            double notional,
                            double contractSpread,
                            bool receiveReference,
                            const Handle_<StorableRateLegConvention_>& spreadLeg,
                            const Handle_<StorableRateLegConvention_>& referenceLeg,
                            const Handle_<StorableRateIndexConvention_>& spreadIndex,
                            const Handle_<StorableRateIndexConvention_>& referenceIndex,
                            const Handle_<StorableFixingIdentity_>& spreadFixingIdentity,
                            const Handle_<StorableFixingIdentity_>& referenceFixingIdentity,
                            const String_& spreadForecastComponentKey,
                            const String_& referenceForecastComponentKey,
                            const String_& discountComponentKey,
                            Handle_<StorableRateTradeDefinition_>* trade) {
        REQUIRE(spreadLeg && referenceLeg && spreadIndex && referenceIndex, "Invalid basis swap leg or index convention handle");
        BasisTradeTerms_ terms;
        terms.notional_ = notional;
        terms.contractSpread_ = contractSpread;
        terms.receiveReferencePaySpread_ = receiveReference;
        terms.spreadLeg_ = spreadLeg->val_;
        terms.referenceLeg_ = referenceLeg->val_;
        terms.spreadIndex_ = spreadIndex->val_;
        terms.referenceIndex_ = referenceIndex->val_;
        terms.spreadFixingIdentity_ = FixingIdentityFromHandle(spreadFixingIdentity);
        terms.referenceFixingIdentity_ = FixingIdentityFromHandle(referenceFixingIdentity);
        terms.spreadForecastComponentKey_ = spreadForecastComponentKey;
        terms.referenceForecastComponentKey_ = referenceForecastComponentKey;
        terms.discountComponentKey_ = discountComponentKey;
        trade->reset(new StorableRateTradeDefinition_(TradeFromHeader(header, std::move(terms))));
    }

    void RateXccyTrade_New(const Handle_<StorableRateTradeDefinition_>& header,
                           double positionCount,
                           double contractSpread,
                           bool spreadOnForeignLeg,
                           bool receiveNonSpread,
                           const Handle_<StorableCrossCurrencySwapConfig_>& config,
                           Handle_<StorableRateTradeDefinition_>* trade) {
        REQUIRE(config, "Invalid cross-currency swap config handle");
        XccyTradeTerms_ terms;
        terms.positionCount_ = positionCount;
        terms.contractSpread_ = contractSpread;
        terms.spreadOnForeignLeg_ = spreadOnForeignLeg;
        terms.receiveNonSpreadPaySpread_ = receiveNonSpread;
        terms.config_ = config->val_;
        REQUIRE(header && header->val_.currencyOrPair_ == terms.config_.pair_.domestic_,
                "RateXccyTrade_New header currency must be the config's domestic currency (the actual PV denomination)");
        trade->reset(new StorableRateTradeDefinition_(TradeFromHeader(header, std::move(terms))));
    }

    void RatePricingMarket_New(const Cell_& valuationTime,
                               const String_& resultCurrency,
                               const Vector_<String_>& componentKeys,
                               const Vector_<Handle_<Storable_>>& componentCurves,
                               const Handle_<StorableMarketFixingSnapshot_>& fixings,
                               const Handle_<StorableCurveBlock_>& domesticBlock,
                               const Handle_<StorableCurveBlock_>& foreignBlock,
                               double fxSpot,
                               const String_& collateralCurrency,
                               const Handle_<StorableDiscountCurve_>& basisCurve,
                               Handle_<StorableRatePricingMarket_>* market) {
        RatePricingMarket_ result;
        result.valuationTime_ = Excel::RateTime(valuationTime, "Rate pricing valuation time");
        result.resultCurrency_ = Ccy_(resultCurrency);
        AddCurveComponents(componentKeys, componentCurves, &result);
        if (fixings)
            result.fixings_ = fixings->val_;
        AddXccyMarket(domesticBlock, foreignBlock, fxSpot, collateralCurrency, basisCurve, result, &result);
        market->reset(new StorableRatePricingMarket_(result));
    }

    void ExplainIrsCashflows_Spill(const Handle_<StorableRateTradeDefinition_>& trade,
                                   const Handle_<StorableRatePricingMarket_>& market,
                                   Matrix_<Cell_>* spill) {
        REQUIRE(trade, "Invalid rate trade definition handle");
        REQUIRE(market, "Invalid rate pricing market handle");
        const auto rows = ExplainIrsCashflows(trade->val_, market->val_);
        static constexpr std::array HEADERS{"InstrumentId", "Currency",   "Leg",         "Period", "UnadjustedStart", "UnadjustedEnd",
                                            "AccrualStart", "AccrualEnd", "PaymentDate", "IsStub", "AccrualFactor",   "IndexName",
                                            "FixingTime",   "RateSource", "Rate",        "Amount", "DiscountFactor",  "Pv"};
        const auto optionalCell = [](const auto& value) { return value ? Cell_(*value) : Cell_(""); };
        spill->Resize(static_cast<int>(rows.size()) + 1, static_cast<int>(HEADERS.size()));
        for (int col = 0; col < static_cast<int>(HEADERS.size()); ++col)
            (*spill)(0, col) = Cell_(HEADERS[col]);
        int i = 1;
        for (const auto& row : rows) {
            (*spill)(i, 0) = row.instrumentId_;
            (*spill)(i, 1) = row.currency_.String();
            (*spill)(i, 2) = row.leg_;
            (*spill)(i, 3) = row.period_;
            (*spill)(i, 4) = row.unadjustedStart_;
            (*spill)(i, 5) = row.unadjustedEnd_;
            (*spill)(i, 6) = row.accrualStart_;
            (*spill)(i, 7) = row.accrualEnd_;
            (*spill)(i, 8) = row.paymentDate_;
            (*spill)(i, 9) = row.isStub_;
            (*spill)(i, 10) = row.accrualFactor_;
            (*spill)(i, 11) = row.indexName_;
            (*spill)(i, 12) = optionalCell(row.fixingTime_);
            (*spill)(i, 13) = row.rateSource_;
            (*spill)(i, 14) = optionalCell(row.rate_);
            (*spill)(i, 15) = optionalCell(row.amount_);
            (*spill)(i, 16) = row.discountFactor_;
            (*spill)(i, 17) = optionalCell(row.pv_);
            ++i;
        }
    }

    void XccyFxSpotDelta_Spill(const Handle_<StorableRateTradeDefinition_>& trade,
                               const Handle_<StorableRatePricingMarket_>& market,
                               Matrix_<Cell_>* spill) {
        REQUIRE(trade, "Invalid rate trade definition handle");
        REQUIRE(market, "Invalid rate pricing market handle");
        WriteXccyFxSpotDeltaSpill({XccyFxSpotDelta(trade->val_, market->val_)}, spill);
    }

    void
    XccyFxSpotDeltaBatch_Spill(const Vector_<Handle_<Storable_>>& trades, const Handle_<StorableRatePricingMarket_>& market, Matrix_<Cell_>* spill) {
        REQUIRE(market, "Invalid rate pricing market handle");
        WriteXccyFxSpotDeltaSpill(XccyFxSpotDeltaBatch(TradesFromHandles(trades), market->val_), spill);
    }

    void XccyFxSpotRefitDeltaBatch_Spill(const Vector_<Handle_<Storable_>>& trades,
                                         const Handle_<StorableCrossCurrencyCalibrationResult_>& base,
                                         double step,
                                         Matrix_<Cell_>* spill) {
        REQUIRE(base, "Invalid staged XCCY calibration result handle");
        const auto rows = XccyFxSpotRefitDeltaBatch(TradesFromHandles(trades), base->val_, step);
        static constexpr std::array HEADERS{
            "InstrumentId", "Domestic",           "Foreign",    "Pv",     "PvCurrency", "SpotUnit", "FixedDelta",       "DeltaUnit", "FixedStatus",
            "FixedError",   "RefitDelta",         "Difference", "Status", "UpStatus",   "UpPv",     "UpMaxAbsResidual", "UpError",   "DownStatus",
            "DownPv",       "DownMaxAbsResidual", "DownError"};
        SpotHeaders(HEADERS, rows.size(), spill);
        int index = 1;
        for (const auto& row : rows) {
            WriteSpotRow(row.fixed_, index, spill);
            (*spill)(index, 10) = SpotNumber(row.refitDelta_);
            (*spill)(index, 11) = SpotNumber(row.difference_);
            (*spill)(index, 12) = Cell_(row.status_);
            WriteRefitSide(row.up_, index, 13, spill);
            WriteRefitSide(row.down_, index, 17, spill);
            ++index;
        }
    }

    void RateTradeNodeSensitivitiesBatch_Spill(const Vector_<Handle_<Storable_>>& trades,
                                               const Vector_<String_>& componentKeys,
                                               const Handle_<StorableRatePricingMarket_>& market,
                                               Matrix_<Cell_>* spill) {
        REQUIRE(market, "Invalid rate pricing market handle");
        const auto cells = RateTradeNodeSensitivitiesBatch(TradesFromHandles(trades), market->val_, componentKeys);

        std::map<String_, Vector_<String_>> axisLabels;
        int rowCount = 0;
        for (const auto& cell : cells) {
            if (!cell.result_.eligible_) {
                rowCount += 1;
                continue;
            }
            auto found = axisLabels.find(cell.componentKey_);
            if (found == axisLabels.end())
                found = axisLabels.emplace(cell.componentKey_, RateNodeSensitivityAxisLabels(market->val_, cell.componentKey_)).first;
            rowCount += static_cast<int>(found->second.size());
        }

        spill->Resize(rowCount, 6);
        int row = 0;
        for (const auto& cell : cells)
            WriteBatchCellRows(cell, cell.result_.eligible_ ? axisLabels.at(cell.componentKey_) : Vector_<String_>(), spill, &row);
    }

    void RatePortfolioNodeRisk_Spill(const Vector_<Handle_<Storable_>>& trades,
                                     const Vector_<String_>& componentKeys,
                                     const Handle_<StorableRatePricingMarket_>& market,
                                     Matrix_<Cell_>* spill) {
        REQUIRE(market, "Invalid rate pricing market handle");
        const auto aggregate = AggregateRatePortfolioNodeRisk(TradesFromHandles(trades), market->val_, componentKeys);

        int rowCount = 0;
        for (const auto& component : aggregate.components_)
            rowCount += component.values_ ? component.values_->Size("node") : 0;
        rowCount += static_cast<int>(aggregate.pvByActualPvCcy_.size());
        for (const auto& meta : aggregate.meta_)
            if (!meta.eligible_)
                rowCount += 1;

        spill->Resize(rowCount, 7);
        int row = 0;
        for (const auto& component : aggregate.components_)
            WriteComponentNodeRows(component, spill, &row);
        WriteAggregateRows(aggregate, spill, &row);
    }

    void RatePortfolioQuoteRisk_Spill(const Vector_<Handle_<Storable_>>& trades,
                                      const Handle_<StorableRatePricingMarket_>& market,
                                      const Vector_<Handle_<Storable_>>& provenances,
                                      Matrix_<Cell_>* spill) {
        REQUIRE(market, "Invalid rate pricing market handle");
        const auto handles = QuoteRiskProvenancesFromHandles(provenances);
        const auto aggregate = AggregateRatePortfolioQuoteRisk(TradesFromHandles(trades), market->val_, NativeQuoteRiskProvenances(handles));
        spill->Resize(QuoteRiskRowCount(aggregate, handles), QUOTE_RISK_COLUMN_COUNT);
        int row = 0;
        for (const auto& bucket : aggregate.buckets_)
            WriteQuoteRiskBucketRow(bucket, spill, &row);
        WriteQuoteRiskFailureRows(aggregate, handles, spill, &row);
    }

    void SingleCurveQuoteRiskProvenance_New(const Handle_<StorableCurveCalibrationResult_>& result,
                                            const String_& calibrationId,
                                            const Vector_<String_>& parameterBlockKeys,
                                            const Vector_<String_>& componentKeys,
                                            const Handle_<StorableRatePricingMarket_>& market,
                                            Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        REQUIRE(result, "Invalid single-curve calibration result handle");
        REQUIRE(market, "Invalid rate pricing market handle");
        provenance->reset(new StorableRateQuoteRiskProvenance_(BuildSingleCurveQuoteRiskProvenance(
            result->spec_, result->val_, result->options_, market->val_, QuoteRiskConfig(calibrationId, parameterBlockKeys, componentKeys))));
    }

    void SingleCurveQuoteRiskProvenance_New(const Handle_<StorableCurveCalibrationResult_>& result,
                                            const String_& calibrationId,
                                            const Vector_<String_>& parameterBlockKeys,
                                            const Vector_<String_>& componentKeys,
                                            const Handle_<StorableRatePricingMarket_>& market,
                                            const Cell_& retainCalibrationRecord,
                                            Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        CapturedQuoteRiskProvenance(
            result, calibrationId, parameterBlockKeys, componentKeys, market, retainCalibrationRecord,
            "Invalid single-curve calibration result handle",
            [](const auto& spec, const auto& value, const auto& options, const auto& boundMarket, const auto& config) {
                return BuildSingleCurveQuoteRiskProvenance(spec, value, options, boundMarket, config);
            },
            provenance);
    }

    void StagedMultiCurveQuoteRiskProvenance_New(const Handle_<StorableMultiCurveCalibrationResult_>& result,
                                                 const String_& calibrationId,
                                                 const Vector_<String_>& parameterBlockKeys,
                                                 const Vector_<String_>& componentKeys,
                                                 const Handle_<StorableRatePricingMarket_>& market,
                                                 const Cell_& retainCalibrationRecord,
                                                 Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        REQUIRE(result, "Invalid staged multi-curve calibration result handle");
        REQUIRE(market, "Invalid rate pricing market handle");
        auto config = QuoteRiskConfig(calibrationId, parameterBlockKeys, componentKeys);
        config.retainCalibrationRecord_ = Excel::CalibrationRecordCapture(retainCalibrationRecord);
        provenance->reset(new StorableRateQuoteRiskProvenance_(BuildStagedMultiCurveQuoteRiskProvenance(result->val_, market->val_, config)));
    }

    void JointMultiCurveQuoteRiskProvenance_New(const Handle_<StorableJointMultiCurveCalibrationResult_>& result,
                                                const String_& calibrationId,
                                                const Vector_<String_>& parameterBlockKeys,
                                                const Vector_<String_>& componentKeys,
                                                const Handle_<StorableRatePricingMarket_>& market,
                                                Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        REQUIRE(result, "Invalid generic joint calibration result handle");
        REQUIRE(market, "Invalid rate pricing market handle");
        provenance->reset(new StorableRateQuoteRiskProvenance_(BuildJointMultiCurveQuoteRiskProvenance(
            result->spec_, result->val_, result->options_, market->val_, QuoteRiskConfig(calibrationId, parameterBlockKeys, componentKeys))));
    }

    void JointMultiCurveQuoteRiskProvenance_New(const Handle_<StorableJointMultiCurveCalibrationResult_>& result,
                                                const String_& calibrationId,
                                                const Vector_<String_>& parameterBlockKeys,
                                                const Vector_<String_>& componentKeys,
                                                const Handle_<StorableRatePricingMarket_>& market,
                                                const Cell_& retainCalibrationRecord,
                                                Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        CapturedQuoteRiskProvenance(result, calibrationId, parameterBlockKeys, componentKeys, market, retainCalibrationRecord,
                                    "Invalid generic joint calibration result handle", BuildJointMultiCurveQuoteRiskProvenance, provenance);
    }

    void RateQuoteRiskProvenance_New(const Handle_<Storable_>& result,
                                     const String_& calibrationId,
                                     const Vector_<String_>& parameterBlockKeys,
                                     const Vector_<String_>& componentKeys,
                                     const Handle_<StorableRatePricingMarket_>& market,
                                     Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        DispatchQuoteRiskProvenance(result, calibrationId, parameterBlockKeys, componentKeys, market, {}, provenance);
    }

    void RateQuoteRiskProvenance_New(const Handle_<Storable_>& result,
                                     const String_& calibrationId,
                                     const Vector_<String_>& parameterBlockKeys,
                                     const Vector_<String_>& componentKeys,
                                     const Handle_<StorableRatePricingMarket_>& market,
                                     const Cell_& retainCalibrationRecord,
                                     Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        DispatchQuoteRiskProvenance(result, calibrationId, parameterBlockKeys, componentKeys, market, retainCalibrationRecord, provenance);
    }

    void JointXccyQuoteRiskProvenance_New(const Handle_<StorableJointXccyCalibrationResult_>& result,
                                          const String_& calibrationId,
                                          const Vector_<String_>& parameterBlockKeys,
                                          const Vector_<String_>& componentKeys,
                                          const Handle_<StorableRatePricingMarket_>& market,
                                          Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        REQUIRE(result, "Invalid joint XCCY calibration result handle");
        REQUIRE(market, "Invalid rate pricing market handle");
        provenance->reset(new StorableRateQuoteRiskProvenance_(BuildJointXccyQuoteRiskProvenance(
            result->spec_, result->val_, result->options_, market->val_, QuoteRiskConfig(calibrationId, parameterBlockKeys, componentKeys))));
    }

    void JointXccyQuoteRiskProvenance_New(const Handle_<StorableJointXccyCalibrationResult_>& result,
                                          const String_& calibrationId,
                                          const Vector_<String_>& parameterBlockKeys,
                                          const Vector_<String_>& componentKeys,
                                          const Handle_<StorableRatePricingMarket_>& market,
                                          const Cell_& retainCalibrationRecord,
                                          Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        CapturedQuoteRiskProvenance(result, calibrationId, parameterBlockKeys, componentKeys, market, retainCalibrationRecord,
                                    "Invalid joint XCCY calibration result handle", BuildJointXccyQuoteRiskProvenance, provenance);
    }

    void StagedXccyBasisQuoteRiskProvenance_New(const Handle_<StorableCrossCurrencyCalibrationResult_>& result,
                                                const String_& calibrationId,
                                                const Vector_<String_>& parameterBlockKeys,
                                                const Vector_<String_>& componentKeys,
                                                const Handle_<StorableRatePricingMarket_>& market,
                                                Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        REQUIRE(result, "Invalid staged XCCY calibration result handle");
        REQUIRE(market, "Invalid rate pricing market handle");
        provenance->reset(new StorableRateQuoteRiskProvenance_(BuildStagedXccyBasisQuoteRiskProvenance(
            result->spec_, result->val_, result->options_, market->val_, QuoteRiskConfig(calibrationId, parameterBlockKeys, componentKeys))));
    }

    void StagedXccyBasisQuoteRiskProvenance_New(const Handle_<StorableCrossCurrencyCalibrationResult_>& result,
                                                const String_& calibrationId,
                                                const Vector_<String_>& parameterBlockKeys,
                                                const Vector_<String_>& componentKeys,
                                                const Handle_<StorableRatePricingMarket_>& market,
                                                const Cell_& retainCalibrationRecord,
                                                Handle_<StorableRateQuoteRiskProvenance_>* provenance) {
        CapturedQuoteRiskProvenance(result, calibrationId, parameterBlockKeys, componentKeys, market, retainCalibrationRecord,
                                    "Invalid staged XCCY calibration result handle", BuildStagedXccyBasisQuoteRiskProvenance, provenance);
    }

    // clang-format off
#ifdef _WIN32
#include <dal-excel/auto/MG_RateTradeHeader_New_public.inc>
#include <dal-excel/auto/MG_RateFixingIdentity_New_public.inc>
#include <dal-excel/auto/MG_RateDepositTrade_New_public.inc>
#include <dal-excel/auto/MG_RateFraTrade_New_public.inc>
#include <dal-excel/auto/MG_RateFutureTrade_New_public.inc>
#include <dal-excel/auto/MG_RateFixedFloatTrade_New_public.inc>
#include <dal-excel/auto/MG_RateIrsTrade_WithSchedule_public.inc>
#include <dal-excel/auto/MG_RateBasisTrade_New_public.inc>
#include <dal-excel/auto/MG_RateXccyTrade_New_public.inc>
#include <dal-excel/auto/MG_RatePricingMarket_New_public.inc>
#include <dal-excel/auto/MG_ExplainIrsCashflows_Spill_public.inc>
#include <dal-excel/auto/MG_XccyFxSpotDelta_Spill_public.inc>
#include <dal-excel/auto/MG_XccyFxSpotDeltaBatch_Spill_public.inc>
#include <dal-excel/auto/MG_XccyFxSpotRefitDeltaBatch_Spill_public.inc>
#include <dal-excel/auto/MG_RateTradeNodeSensitivitiesBatch_Spill_public.inc>
#include <dal-excel/auto/MG_RatePortfolioNodeRisk_Spill_public.inc>
#include <dal-excel/auto/MG_SingleCurveQuoteRiskProvenance_New_public.inc>
#include <dal-excel/auto/MG_JointXccyQuoteRiskProvenance_New_public.inc>
#include <dal-excel/auto/MG_JointMultiCurveQuoteRiskProvenance_New_public.inc>
#include <dal-excel/auto/MG_StagedMultiCurveQuoteRiskProvenance_New_public.inc>
#include <dal-excel/auto/MG_StagedXccyBasisQuoteRiskProvenance_New_public.inc>
#include <dal-excel/auto/MG_RateQuoteRiskProvenance_New_public.inc>
#include <dal-excel/auto/MG_RatePortfolioQuoteRisk_Spill_public.inc>
#endif
    // clang-format on
} // namespace Dal
