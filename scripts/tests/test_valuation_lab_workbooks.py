"""Verify the shipped lab against the generator and Excel registration tables."""

import importlib.util
import io
from pathlib import Path
import re
import unittest

from openpyxl import load_workbook
from openpyxl.worksheet.formula import ArrayFormula


def contents(book):
    for ws in book:
        for row in ws:
            for cell in row:
                value = cell.value
                if isinstance(value, ArrayFormula):
                    value = (value.ref, value.text)
                if value is not None:
                    yield ws.title, cell.coordinate, value, cell.number_format


class ValuationWorkbookTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = Path(__file__).resolve().parents[1] / "gen_valuation_lab.py"
        spec = importlib.util.spec_from_file_location("lab", path)
        lab = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(lab)
        stream = io.BytesIO()
        lab.workbook().save(stream)
        cls.generated = load_workbook(stream)
        cls.book = load_workbook(lab.OUTPUT)
        cls.exports = lab.OUTPUT.parents[1] / "auto"

    def test_checked_in_workbook(self):
        self.assertEqual(list(contents(self.book)), list(contents(self.generated)))
        self.assertEqual(self.book.sheetnames, [
            "Start", "Engines", "Settlement", "Orders", "Policy", "Delivery", "Controls", "Window",
        ])
        self.assertTrue(self.book.calculation.fullCalcOnLoad)

    def test_registered_functions(self):
        registered = set()
        for path in self.exports.glob("MG_*_public.inc"):
            registered.update(re.findall(r'Excel::Register\("[^"]+", "[^"]+", "([^"]+)"', path.read_text(encoding="utf-8")))
        calls = set()
        for sheet, _, value, _ in contents(self.book):
            formula = value[1] if isinstance(value, tuple) else str(value)
            for call in re.findall(r"\b([A-Z]+\.[A-Z.]+)\(", formula):
                self.assertNotIn(sheet, {"Controls", "Window"})
                calls.add(call)
        self.assertIn("DA.VALUEBYPRICINGMETHOD", calls)
        self.assertIn("DA.SNAPSHOTGSRTERMCURVES", calls)
        self.assertIn("MONTECARLO.VALUEWITHSETTINGS", calls)
        self.assertEqual(calls - registered, set())

    def test_array_ranges(self):
        arrays = {
            "Engines": ["A13:D16", "A19:E21", "A24:E25", "A27:E28"],
            "Settlement": ["A13:B17"],
            "Orders": ["A14:G16", "A18:G20", "A24:B25", "D24:E25", "A28:B29", "D28:E29"],
            "Policy": ["A15:B19", "D15:E19"],
            "Delivery": ["A23:E24"],
        }
        for name, areas in arrays.items():
            sheet = self.book[name]
            self.assertEqual(set(sheet.array_formulae.values()), set(areas))
            for area in areas:
                occupied = [c.coordinate for row in sheet[area] for c in row if c.value is not None]
                self.assertEqual(occupied, [area.split(":")[0]])

    def test_market_and_risk_modes(self):
        order = self.book["Orders"]
        self.assertEqual(order["B10"].value, "=E9")
        self.assertEqual(order["E10"].value, "=B9")
        self.assertIn("B9:B10", order["B11"].value)
        self.assertIn("E9:E10", order["E11"].value)
        self.assertEqual(self.book["Policy"]["B11"].value, "Frozen")
        self.assertEqual(self.book["Policy"]["E11"].value, "RetrainedBump")
        self.assertIn("B12:B13", self.book["Delivery"]["B14"].value)
        self.assertIn("E5:E6", self.book["Engines"]["B10"].value)
