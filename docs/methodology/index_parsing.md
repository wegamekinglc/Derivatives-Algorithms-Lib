# Index Names and Parsing

This note describes how `dal-cpp/dal/indice/` turns index name strings into
`Index_` objects and how indices resolve fixings.

## The `Index_` interface

`Index_` (`dal-cpp/dal/indice/index.hpp`) is the minimal market-observable
interface: `Name()` returns the canonical name, and
`Fixing(_ENV, fixingTime)` returns the value at a fixing time. The base
implementation of `Fixing` resolves the index by name through the
environment: `Index::PastFixing` fetches the `FixingsAccess_` environment
entry, retrieves the `Fixings_` record held for the name, and looks up the
exact `DateTime_` in its map. A missing record or time throws unless the
caller passes the `quiet` flag, which returns $-\infty$ instead. `IndexKey_`
wraps a handle with its name so scenario containers can order indices.

## Fixing history containers

These core fixing containers serve different roles:

- `Dal::IndexFixHistory_` in `dal-cpp/dal/indice/fixings.hpp` owns a copy of
  a `std::map<DateTime_, double>` (`vals_t`). `Find(time, quiet = false)`
  performs exact timestamp lookup. `Dal::FixHistory::Empty()` returns a
  reference to a process-lifetime const empty `IndexFixHistory_`.
- `Dal::FixHistory_` in `dal-cpp/dal/storage/globals.hpp` is the global-store
  aggregate with a public vector of timestamp/value pairs, `vals_`.
  `Global::Fixings_::History(name)` returns it, and `XGLOBAL::StoreFixings`
  accepts it. It has a separate C++ type identity from `IndexFixHistory_`.
- `Dal::Fixings_` in `dal-cpp/dal/indice/fixings.hpp` is the named `Storable_`
  with a const timestamp/value map. `FixingsAccess_` holds these records for
  environment-based index lookup; it does not hold `IndexFixHistory_` objects.

`IndexFixHistory_::Find` delegates to `LookupFixing`. A missing exact timestamp
throws with `no fixings for that time`, or returns $-\infty$ when `quiet` is
true. This lookup does not select nearby dates, validate quote values, parse
index names, or invert FX quotes. Index-specific behavior belongs to the
index's virtual `Fixing` implementation.

## Parse dispatch

`Index::Parse(const String_&)` (`dal-cpp/dal/indice/indexparse.cpp`) first
tries composite parsing, then single-index parsing. Single parsing splits the
name at the first `:` or `[`: the prefix before the separator selects a
parser from a process-wide registry, and the selected parser interprets the
complete string. A bare or empty name, or a registered parser returning a null
result, throws `InvalidIndex`; an unregistered prefix throws `UnknownIndex`.
The built-in EQ and FX parsers require the complete supported name and reject
malformed brackets or trailing characters.

Parsers self-register through `Index::RegisterParser(name, func)` under a
mutex. The built-in registrations are installed once by
`IndexParsers_::Init()` (`dal-cpp/dal/indice/parser/init.cpp`), which runs as
part of `RegisterAll_::Init` at library initialization:

| Prefix | Parser                                                         | Produces                               |
|--------|----------------------------------------------------------------|----------------------------------------|
| `EQ`   | `Index::EquityParser` (`dal-cpp/dal/indice/parser/equity.cpp`) | `Index::Equity_`                       |
| `FX`   | `Index::FxParser` (`dal-cpp/dal/indice/parser/fx.cpp`)         | `Index::Fx_`                           |
| `IR`   | `Index::IRParser` (`dal-cpp/dal/indice/parser/ir.cpp`)         | [Rate indices](#interest-rate-indices) |

`Index::Clone` re-parses `src.Name()`, so round-tripping an index through its
name works only for families with a registered parser.

## Equity names

The equity grammar is `EQ[stock]` with an optional delivery suffix
(`dal-cpp/dal/indice/parser/equity.cpp`):

- `EQ[stock]` — spot equity; the delivery date falls back to
  `Date::Maximum()`;
- `EQ[stock]@2027-06-18` — forward with an explicit delivery date parsed by
  `Date::FromString`;
- `EQ[stock]>3M` — forward whose delivery is the fixing date stepped by a
  date increment (see [dates, calendars, and schedules](dates.md)).

The stock name must be nonempty and cannot contain nested brackets, quotes, or
line breaks. Other name content is retained, including punctuation such as
`AAPL(US)` or `BRK/B`. An explicit delivery date must be valid, and a delivery
increment must parse completely; compound increments cannot contain empty
components such as the trailing component in `3M&`.

## FX names

The FX grammar is `FX[fgn/dom]` (`dal-cpp/dal/indice/parser/fx.cpp`) — for
example `FX[USD/JPY]` is one USD priced in JPY. `Index::Fx_::Fixing` first
looks up `FX[fgn/dom]` in the environment's fixings and falls back to the
reciprocal of `FX[dom/fgn]`.

Both currency codes must be nonempty and valid. The grammar requires exactly
one slash and a final closing bracket with no delivery suffix or trailing text.
The two FX directions retain distinct names.

The script [named fixing syntax](script_engine.md#named-fixing-syntax) passes
these complete index literals to `Index::Parse`. Successful parsing establishes
index identity only. Core [historical preparation](script_engine.md#historical-fixing-preparation)
admits equity, FX, Libor and term-rate indices and preserves their virtual `Fixing`
behavior through a snapshot-backed environment. It does not admit arbitrary
registered index types as historical adapters. Core
[double/tree](script_engine.md#core-doubletree-fixing-valuation) and
[AAD/tree FIX valuation](script_engine.md#core-aadtree-fixing-valuation)
bind observations by name according to the model's capabilities. A C++
[Hybrid FX basket](../models/hybrid-model.md#fx-and-foreign-equities) supplies
future FX observations in the configured direction only. Historical reciprocal
lookup does not apply to model values. Equity delivery suffixes are unsupported
for model observations.
Raw unprepared FIX raises `PreparationRequired`, and preparation without a
model cannot value a nonexpired product. Prepared AAD replay preserves
parameter risk through historical expressions, with hard past and fuzzy future
conditions in both tree and compiled modes. The
[public C++ settings overload](script_engine.md#public-c-settings) exposes the
same preparation, explicit dates, and snapshots. Python and Excel
project the same settings and the Describe/Explain diagnostics in their own
forms — Python keyword-only settings and Excel settings handles.

## Interest-rate indices

Interest-rate indices (`dal-cpp/dal/indice/index/ir.hpp`) have canonical name
formats. `Libor_`, `Swap_`, and `DF_` can be built directly in C++ or parsed
from these canonical names:

- `Libor_(ccy, tenor)` names itself `IR:<ccy>,<tenor>` (for example,
  `Libor_(Ccy_("USD"), TradedRate_("LIBOR3MLCH"))` produces
  `IR:USD,LIBOR_3M_LCH`);
- `Swap_(ccy, tenor)` uses `IR:<ccy>,<tenor>` for year tenors (for example
  `IR:USD,5Y`). A month tenor keeps the explicit form
  `IR[<ccy>,SWAP,<tenor>]` (for example `IR[USD,SWAP,18M]`) so parsing the
  name preserves its swap type;
- `DF_(ccy, maturity)` names itself `IR[DF]:<ccy>,<maturity>`.

Start and maturity offsets are `Cell_` values resolved against the fixing
date: empty means the fixing date itself, an integer is a day offset, a date
or datetime is absolute, and a string is applied as a date increment.
`Libor_` and `Swap_` start dates then roll by the currency's spot-lag
convention (`Libor::StartFromFix` in `dal-cpp/dal/protocol/conventions.cpp`).
The script-friendly aliases `IR[USD,DF,2028-09-28]`,
`IR[USD,LIBOR_3M_LCH]`, and `IR[USD,SWAP,5Y]` parse to those same canonical
objects. An optional start date or date increment follows the maturity or
tenor. The [Gaussian Short Rate model](../models/gaussian-short-rate.md) supplies
future values for these names in one currency.

The bracketed IR parser also handles two families of curve observations.

- `TERM` creates `Index::TermRate_`. The literal includes the accrual dates
  and day basis. Historical lookup uses the currency, family and tenor,
  for example `IR:USD,TERM,A,3M`. See [term projection keys](../yield-curves/term-projection-keys.md#run-the-same-payment-through-script-engine).
- `ON` creates `Index::Overnight_` and `ON2` creates
  `Index::OvernightObservation_`. The [compounded OIS](../ccy-curves/compounded-ois.md)
  adapters use these forms. General script Monte Carlo rejects both.

## Composites and historical paths

`Index::Composite_` (`dal-cpp/dal/indice/indexcomposite.hpp`) declares a
weighted component list; the composite parsing hook is a placeholder that
currently matches nothing. `IndexPathHistorical_`
(`dal-cpp/dal/indice/indexpath.hpp`) adapts a fixing time series to the
`IndexPath_` interface used where models need path-level expectations and
range probabilities.

## Examples

No dedicated example program exercises index parsing in isolation; the
snippet below is drawn from the public headers in `dal-cpp/dal/indice/` and
shows the parse-then-construct surface. Every symbol matches the current
signatures in `index.hpp`, `indexparse.hpp`, `index/equity.hpp`,
`index/fx.hpp`, and `index/ir.hpp`.

```cpp
// Inline snippet drawn from the public headers in dal-cpp/dal/indice/.
#include <dal/currency/currency.hpp>
#include <dal/indice/index/equity.hpp>
#include <dal/indice/index/fx.hpp>
#include <dal/indice/index/ir.hpp>
#include <dal/indice/index.hpp>
#include <dal/indice/indexparse.hpp>
#include <dal/math/cell.hpp>
#include <dal/protocol/couponrate.hpp>
#include <dal/time/date.hpp>

using namespace Dal;

// Registered parsers: EQ, FX, and IR.
// Index::Parse returns std::unique_ptr<Index_>; the prefix before ':' or '['
// selects the parser, and an unregistered prefix throws.
std::unique_ptr<Index_> spotEq = Index::Parse("EQ[SPX]");
std::unique_ptr<Index_> fwdEq  = Index::Parse("EQ[SPX]>3M");
std::unique_ptr<Index_> usdJpy = Index::Parse("FX[USD/JPY]");
const String_ fxCanonical      = usdJpy->Name();     // "FX[USD/JPY]"

// IR indices may also be built directly. Libor_ takes a TradedRate_ tenor;
// Swap_ takes a swap-tenor string.
const Index::Libor_ libor(Ccy_("USD"), TradedRate_("LIBOR3MLCH"));
const Index::Swap_  swap(Ccy_("USD"), "5Y");
const Index::DF_    df(Ccy_("USD"), Cell_(Date_(2027, 6, 18)));
const String_ liborName = libor.Name();              // "IR:USD,LIBOR_3M_LCH"
const String_ swapName  = swap.Name();               // "IR:USD,5Y"

// FxIndexName(domestic, foreign) produces the canonical 'FX[fgn/dom]' name used
// by fixing snapshots and XCCY reset conventions; it round-trips with Index::Parse.
const String_ usdGbp = FxIndexName(Ccy_("GBP"), Ccy_("USD"));  // "FX[USD/GBP]" (domestic=GBP, foreign=USD)
```

The build-tree test binary covers the parse dispatch table and canonical name
formats: `./build/Release-linux/dal-cpp/dal_cpp_tests --gtest_filter=IndexParseTest.*`
exercises the registered parsers, and `--gtest_filter=IndexTest.*` covers
`Libor_`, `Swap_`, and `DF_` name generation and fixing lookup.

## Historical monitoring

`IndexPathHistorical_` samples `[from, to)` at a positive, finite interval
in calendar days. Whole-day steps preserve the exact time of day. Both
`AllInRangeProb` and `Extremum` require a nonempty window and a finite
fixing at every scheduled time. Extra observations are ignored. A daily
grid spanning a weekend requires weekend fixings. For an irregular
business calendar, query the actual observation times individually.

Range probabilities multiply the per-fixing ramp weights. An extremum is
the observed maximum or minimum clipped to the supplied collar. Other
path types must supply their own extremum calculation or the call throws.
