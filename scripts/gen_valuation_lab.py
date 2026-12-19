"""Build the valuation workbook. Loading the XLL is only required for live sheets."""

import argparse
from datetime import date
from pathlib import Path

from openpyxl import Workbook
from openpyxl.formatting.rule import CellIsRule
from openpyxl.styles import Alignment, Font, PatternFill
from openpyxl.utils import get_column_letter
from openpyxl.worksheet.formula import ArrayFormula

OUTPUT = Path(__file__).resolve().parents[1] / "dal-excel/examples/015.valuation_lab.xlsx"
NAVY, TEAL = "17365C", "00766C"
DECIMAL = "#,##0.00000000;[Red](#,##0.00000000);0"
TODAY, MID, END = date(2026, 9, 28), date(2027, 3, 27), date(2027, 9, 28)


def fill(rgb):
    return PatternFill("solid", fgColor=rgb)


def band(ws, row, text, color=TEAL):
    ws.merge_cells(start_row=row, start_column=1, end_row=row, end_column=7)
    cell = ws.cell(row, 1, text)
    cell.fill = fill(color)
    cell.font = Font(name="Calibri", size=13 if row == 1 else 11, bold=True, color="FFFFFF")
    cell.alignment = Alignment(vertical="center", indent=1)
    ws.row_dimensions[row].height = 28 if row == 1 else 21


def sheet(book, name, title, note, live=True):
    ws = book.create_sheet(name)
    ws.sheet_view.showGridLines = False
    ws.sheet_view.zoomScale = 85
    ws.freeze_panes = "B4"
    ws.sheet_properties.pageSetUpPr.fitToPage = True
    ws.page_setup.orientation = "landscape"
    ws.page_setup.fitToWidth = 1
    ws.page_setup.fitToHeight = 1
    ws.sheet_properties.tabColor = TEAL if live else NAVY
    for col, width in enumerate((26, 33, 19, 29, 23, 18, 18), 1):
        ws.column_dimensions[get_column_letter(col)].width = width
    band(ws, 1, title, NAVY)
    band(ws, 2, note, TEAL if live else "395B81")
    if name != "Start":
        ws["G3"] = '=HYPERLINK("#Start!A1","Back to index")'
    return ws


def fields(ws, row, *values):
    for col, value in enumerate(values, 1):
        if value is None:
            continue
        cell = ws.cell(row, col, value)
        cell.alignment = Alignment(vertical="center", wrap_text=True)
        if isinstance(value, date):
            cell.number_format = "yyyy-mm-dd"
        elif isinstance(value, float) or cell.data_type == "f":
            cell.number_format = DECIMAL
        if isinstance(value, (int, float, date)):
            cell.font = Font(name="Calibri", color="175AB1", bold=True)
            cell.fill = fill("E6F2FF")
        elif cell.data_type == "f":
            cell.fill = fill("E3F5EF")
        else:
            cell.fill = fill("F1F5F9")
    ws.row_dimensions[row].height = 32


def array(ws, area, formula):
    ws[area.split(":")[0]] = ArrayFormula(ref=area, text=formula)
    for row in ws[area]:
        for cell in row:
            cell.fill = fill("E3F5EF")
            cell.number_format = DECIMAL
            cell.alignment = Alignment(wrap_text=True, vertical="center")
            ws.row_dimensions[cell.row].height = 32


def engines(book):
    ws = sheet(book, "Engines", "01    /    A put on two exercise calendars",
               "XLL    •    Change the blue inputs. Read the rejection reason before selecting an engine.")
    fields(ws, 4, "Spot", 100, None, "Valuation", TODAY)
    fields(ws, 5, "Strike", 100, None, "First opportunity", MID)
    fields(ws, 6, "Volatility", 0.2, None, "Expiry", END)
    fields(ws, 7, "Rate", 0.05, None, "Dividend yield", 0)
    fields(ws, 8, "Model", '=BSMODELDATA.NEW("BS",B4,B6,B7,E7)')
    fields(ws, 9, "European", '=EQUITYVANILLA.NEW("PUT",B5,E6)', None,
           "First order", "=PRICINGREQUEST.NEW(B9,B8,E4,1)")
    fields(ws, 10, "Bermudan", '=EQUITYVANILLA.NEW("PUT",B5,E5:E6)', None,
           "Price only", "=PRICINGREQUEST.NEW(B10,B8,E4,0,65536)")
    band(ws, 12, "Bermudan eligibility    /    A blank reason means the engine accepts this request")
    array(ws, "A13:D16", "=DA.INSPECTPRICINGMETHODS(E10)")
    band(ws, 18, "European    /    automatic selection with Delta")
    array(ws, "A19:E21", "=DA.VALUEBYPRICINGMETHOD(E9)")
    band(ws, 23, "Bermudan    /    same dates and market, different estimators")
    array(ws, "A24:E25", '=DA.VALUEBYPRICINGMETHOD(E10,"PDE")')
    array(ws, "A27:E28", '=DA.VALUEBYPRICINGMETHOD(E10,"MonteCarlo")')
    fields(ws, 30, "PDE less European", "=E25-E20", None, "LSMC less PDE", "=E28-E25")


def settlement(book):
    ws = sheet(book, "Settlement", "02    /    From fixing to payment",
               "XLL    •    Change the observation from 91 to 105. Compare PV and rate risk before moving valuation to the payment date.")
    fields(ws, 4, "EQ[A]", date(2026, 9, 21), 91, "evaluation_date", TODAY)
    fields(ws, 5, "Payment", END, None, "enable_aad", "=TRUE()")
    fields(ws, 6, "Event", "=B4", '="coupon PAYS FIX(EQ[A]) ON "&YEAR(B5)&"-"&RIGHT("0"&MONTH(B5),2)&"-"&RIGHT("0"&DAY(B5),2)')
    ws.merge_cells("C6:G6")
    fields(ws, 7, "Snapshot", "=MARKETFIXINGSNAPSHOT.NEW(A4,B4,C4)")
    fields(ws, 8, "Valuation", '=SCRIPTVALUATIONSETTINGS.NEW("fixed",D4:E4,B7)')
    fields(ws, 9, "Simulation", '=MONTECARLOSETTINGS.NEW("aad",D5:E5)')
    fields(ws, 10, "Trade", '=PRODUCT.NEW("fixed",B6,C6)')
    band(ws, 12, "Monte Carlo with AAD    /    expected PV = observed amount × discount factor")
    array(ws, "A13:B17", "=MONTECARLO.VALUEWITHSETTINGS(B10,Engines!B8,128,B8,B9)")
    fields(ws, 19, "Expected PV", "=C4*EXP(-Engines!B7*(B5-E4)/365)", None, "Residual", '=VLOOKUP("PV",A13:B17,2,FALSE)-B19')
    fields(ws, 20, "Expected d_rate", "=-(B5-E4)/365*B19", None, "Residual", '=VLOOKUP("d_rate",A13:B17,2,FALSE)-B20')


def orders(book):
    ws = sheet(book, "Orders", "03    /    Stress an option in two orders",
               "XLL    •    The underlying starts at Engines!B4. The two reports start from the same European option.")
    fields(ws, 4, "usd", '=DISCOUNTZERORATE.NEW("usd","USD",Engines!E4,A5:A6,B5:B6)', None,
           "Market", '=RATEPRICINGMARKET.NEW(Engines!E4,"USD",A4,B4)')
    fields(ws, 5, END, 0.02, None, "Position", '=SCENARIOOPTION.NEW("put","USD",Engines!B9,Engines!B8)')
    fields(ws, 6, date(2028, 9, 28), 0.02, None, "Portfolio", "=SCENARIOPORTFOLIO.NEW(E4,E5)")
    fields(ws, 8, "Addition", 10, None, "Multiplier", 0.8)
    fields(ws, 9, "Add", '=SPOTSHIFT.NEW("put",1,B8)', None, "Scale", '=SPOTSHIFT.NEW("put",E8,0)')
    fields(ws, 10, "Scale", "=E9", None, "Add", "=B9")
    fields(ws, 11, "Add then scale", "=DA.REVALUEPORTFOLIO(E6,B9:B10)", None, "Scale then add", "=DA.REVALUEPORTFOLIO(E6,E9:E10)")
    band(ws, 13, "Spot after each step    /    compare the final column")
    array(ws, "A14:G16", '=SCENARIOREPORT.GET(B11,"Steps")')
    array(ws, "A18:G20", '=SCENARIOREPORT.GET(E11,"Steps")')
    band(ws, 22, "USD change    /    full repricing on the left, first-order estimate on the right")
    fields(ws, 23, "Add then scale", "=B11", None, "Estimate", "=DA.ESTIMATEPORTFOLIOCHANGE(E6,B9:B10)")
    array(ws, "A24:B25", '=SCENARIOREPORT.GET(B23,"Totals")')
    array(ws, "D24:E25", '=SCENARIOREPORT.GET(E23,"Totals")')
    fields(ws, 27, "Scale then add", "=E11", None, "Estimate", "=DA.ESTIMATEPORTFOLIOCHANGE(E6,E9:E10)")
    array(ws, "A28:B29", '=SCENARIOREPORT.GET(B27,"Totals")')
    array(ws, "D28:E29", '=SCENARIOREPORT.GET(E27,"Totals")')


def policy(book):
    ws = sheet(book, "Policy", "04    /    Exercise policy and spot risk",
               "XLL    •    Both runs use the same paths and smoothing. Compare d_spot under the two risk modes.")
    payoff = "EXERCISE MAX(100 - SPOT(), 0)"
    fields(ws, 4, MID, payoff, None, "evaluation_date", TODAY)
    fields(ws, 5, END, payoff, None, "Valuation", '=SCRIPTVALUATIONSETTINGS.NEW("amc",D4:E4)')
    fields(ws, 6, "Trade", '=PRODUCT.NEW("exercise",A4:A5,B4:B5)', None, "Pricing paths", 4096)
    fields(ws, 8, "enable_aad", "=TRUE()", None, "enable_aad", "=B8")
    fields(ws, 9, "smooth", 0.5, None, "smooth", "=B9")
    fields(ws, 10, "lsmc_training_paths", 4096, None, "lsmc_training_paths", "=B10")
    fields(ws, 11, "lsmc_policy_risk_mode", "Frozen", None, "lsmc_policy_risk_mode", "RetrainedBump")
    fields(ws, 12, "Simulation", '=MONTECARLOSETTINGS.NEW("frozen",A8:B11)', None,
           "Simulation", '=MONTECARLOSETTINGS.NEW("retrained",D8:E11)')
    band(ws, 14, "Frozen gradient    /    total gradient including policy retraining")
    array(ws, "A15:B19", "=MONTECARLO.VALUEWITHSETTINGS(B6,Engines!B8,E6,E5,B12)")
    array(ws, "D15:E19", "=MONTECARLO.VALUEWITHSETTINGS(B6,Engines!B8,E6,E5,E12)")
    for row, key, label in ((21, "d_spot", "Policy contribution"), (22, "PV", "Base PV difference")):
        fields(ws, row, label, f'=VLOOKUP("{key}",D15:E19,2,FALSE)-VLOOKUP("{key}",A15:B19,2,FALSE)')


def delivery(book):
    ws = sheet(book, "Delivery", "05    /    Deliver a named term spread",
               "XLL    •    Both indices have a three-month tenor. B uses A plus a named spread. Volatility is zero.")
    fields(ws, 4, "Anchor", TODAY, None, "Discount log DF", "A log DF", "Spread log DF")
    fields(ws, 5, "Exercise", END, None, -0.04, -0.08, -0.02)
    fields(ws, 6, "Final node", date(2028, 9, 28), None, "Zero rates", "ACT/365F")
    for row in (7, 8):
        fields(ws, row, "Curve node", f"=B{row - 2}", None, *(f"=-{col}5*365/($B$6-$B$4)" for col in "DEF"))
        ws[f"B{row}"].number_format = "yyyy-mm-dd"
    for row, name, col in ((9, "ois", "D"), (10, "A", "E"), (11, "spread", "F")):
        fields(ws, row, name, f'=DISCOUNTZERORATE.NEW(A{row},"USD",B4,B7:B8,{col}7:{col}8)')
    fields(ws, 12, "B over A", '=GSRTERMPROJECTION.NEW("B","3M",B11,"A","3M")', None, "Snapshot nodes", "=B4")
    fields(ws, 13, "A direct", '=GSRTERMPROJECTION.NEW("A","3M",B10)', None, "Final node", "=B6")
    fields(ws, 14, "Snapshot", '=DA.SNAPSHOTGSRTERMCURVES("usd","OIS","CSA1",B9,B12:B13,E12:E13)')
    fields(ws, 15, "Volatility", '=GSRVOLDATA.NEW("vol",B4,0,B4,1)', None, "Model", '=GSRMODELDATA.NEW("gsr",B14,B15)')
    band(ws, 17, "Exercise into the stream    /    91-day forward rates, coupon paid 456 days after valuation")
    fields(ws, 18, "STREAM swap", "USD")
    fields(ws, 19, "=B5", "EXERCISE INTO swap")
    fields(ws, 20, "=B5", "swap PAYS FIX(IR[USD,TERM,B,3M,2027-09-28,2027-12-28,ACT_365F]) "
           "- FIX(IR[USD,TERM,A,3M,2027-09-28,2027-12-28,ACT_365F]) ON 2027-12-28")
    ws.merge_cells("B20:G20")
    fields(ws, 21, "Product", '=PRODUCT.NEW("delivery",A18:A20,B18:B20)', None, "Request", "=PRICINGREQUEST.NEW(B21,E15,B4,0,128)")
    array(ws, "A23:E24", "=DA.VALUEBYPRICINGMETHOD(E21)")
    fields(ws, 26, "Coupon if exercised", "=(EXP(-(E5+F5)*91/731)-EXP(-E5*91/731))*365/91",
           None, "PV residual", "=E24-MAX(0,B26)*EXP(D5*456/731)")
    for address in ("E12", "E13", "A19", "A20"):
        ws[address].number_format = "yyyy-mm-dd"


def controls(book):
    ws = sheet(book, "Controls", "06    /    Independent checks on the C++ examples",
               "Excel formulas only    •    Change an input and compare the new value with the original run. Amber flags a difference.", False)
    band(ws, 4, "Observed amount    /    change the current fixing without rewriting the archived one")
    fields(ws, 5, "Original fixing", 91, None, "Correction", 105, "Rate", 0.05)
    fields(ws, 6, "2Y initial quote", 0.04, None, "Bumps in bp", 10, -2)
    fields(ws, 7, "Swap change", 77.06761704778091, None, "Put change", 7.018167115736134)
    band(ws, 9, "FX and foreign equity    /    1.2 dollars per euro, 5% USD, 3% EUR, 1% dividend yield")
    fields(ws, 10, "Spot (EUR)", 100, None, "FX", 1.2, "Correlation", 0.4)
    fields(ws, 11, "Stock volatility", 0.2, None, "FX volatility", 0.1)
    band(ws, 13, "CDS, inflation and equity    /    hazards and signed PV01 come from the fitted C++ example")
    fields(ws, 14, "Year 1 hazard", 0.01657005612627498, None, "Year 2 hazard", 0.03369885371333926)
    fields(ws, 15, "Coupon (bp)", 120, None, "Par (bp)", 150, "PV01", -187.1695193617339)
    fields(ws, 16, "Forecast CPI", 105, None, "Published CPI", 108, "Base CPI", 100)
    fields(ws, 17, "Cash day 210", 2, None, "Cash day 455", 1, "Fraction", 0.1)
    band(ws, 19, "Reconciliation    /    fixed baseline from valuation_lab_public all, tolerances in absolute units")
    fields(ws, 20, "Metric", "New result", "C++ baseline", "Difference", "Tolerance", "Status")
    checks = [
        ("replayed_pv", "B5*EXP(-G5)", 86.56187762956503, 1e-9),
        ("corrected_pv", "E5*EXP(-G5)", 99.87908957257507, 1e-9),
        ("shifted_quote", "B6+(E6+F6)/10000", 0.0408, 1e-10),
        ("refit_change", "B7+E7", 84.08578416351705, 1e-7),
        ("quanto_pv", "B10*EXP(0.03-0.01-G5-G10*B11*E11)", 96.26954742424302, 0.02),
        ("quanto_fx_vega", "-G10*B11*B25", -7.701563793939447, 0.02),
        ("converted_pv", "E10*B10*EXP(-0.01)", 118.803225767094, 0.03),
        ("survival_year2", "EXP(-B14-E14)", 0.9509736639385422, 1e-9),
        ("buyer_pv", "(B15-E15)*G15", 5615.085580852003, 1e-6),
        ("release_change", "(E16-B16)/G16*1000*0.98", 29.4, 1e-9),
        ("dividend_pv", "(100-B17*EXP(-G5*210/365))*(1-G17)-E17*EXP(-G5*455/365)-90*EXP(-G5)", 1.700820980000742, 1e-9),
    ]
    for i, (metric, formula, baseline, tolerance) in enumerate(checks, 21):
        fields(ws, i, metric, "=" + formula, baseline, f"=B{i}-C{i}", tolerance, f'=IF(ABS(D{i})<=E{i},"OK","Review")')
        ws[f"E{i}"].number_format = "0.0E+00"
        ws[f"C{i}"].font = Font(name="Calibri", color=NAVY)
        ws[f"C{i}"].fill = fill("EFF1F5")
    ws.conditional_formatting.add("F21:F31", CellIsRule(operator="equal", formula=['"Review"'], fill=fill("FFDF95")))


def window(book):
    ws = sheet(book, "Window", "07    /    Sample the history at 10 am",
               "Excel formulas only    •    The first timestamp is included and the end is excluded. Clear a scheduled value to see the missing data flag.", False)
    fields(ws, 4, "Start", date(2026, 9, 21), None, "End", date(2026, 9, 23))
    fields(ws, 5, "Floor", 95, None, "Cap", 105)
    fields(ws, 7, "Timestamp", "Level", "On grid", "Collared", "Inside 90 to 110")
    for i, (day, hour, level) in enumerate(((0, 10, 93), (0, 12, 140), (1, 10, 108), (2, 10, 60)), 8):
        fields(ws, i, f"=B4+{day}+TIME({hour},0,0)", level,
               f"=AND(A{i}>=B4,A{i}<E4,HOUR(A{i})=10)",
               f'=IF(C{i},MAX(B5,MIN(E5,B{i})),"")', f"=OR(NOT(C{i}),AND(B{i}>=90,B{i}<=110))")
        ws[f"A{i}"].number_format = "yyyy-mm-dd hh:mm"
    fields(ws, 13, "Observation count", '=SUMPRODUCT(--C8:C11,--ISNUMBER(B8:B11))', None,
           "Coverage", '=IF(B13=E4-B4,"OK","Missing")')
    fields(ws, 14, "Low", '=IF(E13="OK",MIN(D8:D11),NA())', None, "High", '=IF(E13="OK",MAX(D8:D11),NA())')
    fields(ws, 15, "All inside", '=IF(E13="OK",AND(E8:E11),NA())')


def workbook():
    book = Workbook()
    book.remove(book.active)
    ws = sheet(book, "Start", "DAL     /     Valuation lab",
               "Load the DAL XLL in Windows Excel and recalculate. Controls and Window also work without the add-in.", False)
    fields(ws, 4, "Open a sheet", "Calculation", "C++ case", "Python example")
    rows = [
        (engines, "engines", "027.engine_comparison"),
        (settlement, "settlement", "026.fixing_lifecycle"),
        (orders, "portfolio", "028.portfolio_shocks"),
        (policy, "policy", "030.policy_risk"),
        (delivery, "delivery", "029.term_delivery"),
        (controls, "all", "031.valuation_crosscheck"),
        (window, "fixing_window", "Core example"),
    ]
    for i, (builder, case, example) in enumerate(rows, 5):
        builder(book)
        name = book.sheetnames[-1]
        fields(ws, i, f'=HYPERLINK("#{name}!A1","{name}")', "XLL" if i < 10 else "Excel formulas", case, example)
        ws.merge_cells(f"D{i}:G{i}")
    band(ws, 13, "Blue cells contain inputs. Green cells contain formulas or XLL output. Grey numbers are fixed reference values.")
    band(ws, 15, "Start with Engines, then change the shocks on Orders. Keep the calendar dates fixed when comparing the supplied examples.")
    band(ws, 17, "Run valuation_lab_public all for the reference portfolio. Orders isolates the equity position. Controls uses saved results.")
    book.calculation.fullCalcOnLoad = True
    return book


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    workbook().save(parser.parse_args().output)
