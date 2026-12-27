# Comparing script Monte Carlo in Excel

The XLL passes these products to the prepared script valuation API.
Use the **same AAD formula** in two fresh Excel processes. DAL reads
`DAL_AAD_ENGINE` at first use. In PowerShell, launch the first process
with the matching DAL XLL installed, then open the workbook.

```powershell
$env:DAL_NUM_THREADS = "4"
$env:DAL_AAD_ENGINE = "AADET"
Start-Process excel.exe -ArgumentList "/x"
```

Close that process and repeat with `$env:DAL_AAD_ENGINE = "JIT"`. Keep
any explicit `INIT.GLOBALDATA` thread argument identical in both runs.

| Workbook                                     | First-order array anchor      | Settings to keep fixed                                 |
|----------------------------------------------|-------------------------------|--------------------------------------------------------|
| 003.european                                 | `script（european）!A10`        | 2²⁰ Sobol paths, smoothing 0.5                         |
| 004.up and out call                          | `script（bs）!A10`              | BS contract, 2²⁰ Sobol paths, smoothing 0.5            |
| 005.snowball                                 | `script（snowball）!D7`         | 2²⁰ Sobol paths, smoothing 0.01                        |
| [Ten autocallables](autocallables/README.md) | `Pricing!A15`                 | `Inputs!B4` paths and `Inputs!H6:I10` settings         |
| 015.valuation_lab                            | `Policy!A15` and `Policy!D15` | Compare each policy separately using `Policy!E6` paths |

Force a full recalculation once to initialize the handles. Warm the AAD
array once. Time four recalculations of the same entire array with
`Range.Calculate` and compare the medians. Check PV and every named
derivative. The plain autocallable array at `Pricing!A10` uses hard
barriers and serves as a separate reference.

These timings include Excel and XLL overhead. The result cells expose
the requested valuation's price and sensitivities only. A JIT request
can fall back if a kernel guard fails or native code is unavailable.
Eligible hybrid local-volatility paths and compiled historical prefixes
can use [whole-path JIT](../../docs/methodology/aad/engines.md#script-path-selection).
Use the [core examples](../../dal-cpp/examples/README.md#comparing-first-order-monte-carlo)
to inspect actual execution on representative contracts.
