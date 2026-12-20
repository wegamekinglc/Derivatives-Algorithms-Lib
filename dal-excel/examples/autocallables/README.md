# Autocallable workbooks

The ten numbered `.xlsx` files match the [C++ contract catalog](../../../dal-cpp/examples/products/autocallables/README.md)
and [Python examples](../../../dal-python/examples/autocallables/README.md).
Each workbook contains visible event scripts, model inputs and double/AAD
valuation formulas rather than precomputed prices.

Load the DAL XLL in Windows Excel, open a workbook and force a full
recalculation with Ctrl+Alt+F9. `Inputs!B2` initializes DAL. Valuation uses an
explicit date from the workbook, so it does not depend on the global evaluation
date set by another workbook.

- `Read me` explains units and conventions.
- `Inputs` contains editable model inputs, path count and immutable setting tables.
- `Events` contains the dates and editable payoff scripts; the initialization
  row is followed by twelve monthly observations.
- `Pricing` builds product/model/settings handles and displays two-column output
  arrays for the double and smoothed AAD valuations. Retain the reserved array
  ranges when editing the sheet.

Contract terms such as coupon rates and barriers are literal values in `Events`.
Edit that script text to change the contract. Model spots can be changed in
`Inputs` while initial reference levels stay fixed. Principal is included in
the PV; the purchase price is excluded. AAD differentiates the smoothed payoff
with contract terms fixed and can produce a different price from hard barriers.

To regenerate all workbooks from the shared Python event builder, install
`openpyxl>=3.1` and run from the repository root:

```bash
python dal-excel/examples/autocallables/generate_workbooks.py
```

`--output-dir <directory>` writes a separate copy. Workbook generation and
portable contract checks do not recalculate Excel formulas; native
recalculation requires Windows Excel and a matching DAL XLL.

Check the committed workbooks against the shared scripts, dates and output
array contracts with:

```bash
python -m pytest dal-excel/tests/test_autocallable_workbooks.py -q
```

These checks also regenerate each workbook in memory and compare its package
contents, excluding creation/modification timestamps. They require `pytest`,
`openpyxl>=3.1` and `defusedxml` and run in the documentation CI job.

For native recalculation, build the XLL and Python bindings from the same
checkout, and install `pytest` and `pywin32` into that Python environment.
From PowerShell at the repository root:

```powershell
$env:PYTHONPATH = (Resolve-Path build/Release-windows/dal-python).Path
$env:DAL_EXCEL_XLL = (Resolve-Path build/Release-windows/dal-excel/dal_excel.xll).Path
python -m pytest dal-excel/tests/test_autocallable_excel.py -q
```

The test opens all ten committed workbooks read-only in a separate Excel
instance, recalculates their default 16384 paths, and compares every price and
first-order AAD output with Python to an absolute tolerance of `1e-10`.
Both sides use linear barrier smoothing. The standalone Python examples also
request second derivatives and use cubic barrier smoothing, which can change
the price and first derivatives near a barrier.

The test checks worksheet errors, bumps and restores spot A, and verifies
that source file hashes stay unchanged. Without Windows and `DAL_EXCEL_XLL`,
this opt-in test is skipped.
