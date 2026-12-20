"""Check the worksheet array dimensions and the barrier model's grid inputs."""

from pathlib import Path
import unittest

from openpyxl import load_workbook
from openpyxl.utils.cell import range_boundaries


EXCEL = Path(__file__).resolve().parents[2] / "dal-excel"


class RandomWorkbookTest(unittest.TestCase):
    def test_array_sizes_match_the_requested_draws(self):
        book = load_workbook(EXCEL / "examples/002.random numbers.xlsx")
        for sheet in book:
            for cell, count in (("A10", "B3"), ("A112", "B4")):
                with self.subTest(sheet=sheet.title, cell=cell):
                    result = sheet[cell].value
                    self.assertIn(f"(A6,{count})", result.text)
                    left, top, right, bottom = range_boundaries(result.ref)
                    self.assertEqual(right - left + 1, sheet["B2"].value)
                    self.assertEqual(bottom - top + 1, sheet[count].value)


class LocalVolWorkbookTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        book = load_workbook(EXCEL / "examples/004.up and out call.xlsx")
        cls.bs, cls.local = book.worksheets

    def test_surface_and_model_use_registered_constructors(self):
        for name, formula in (
            ("LocalVolSurfaceData_New", self.local["D5"].value),
            ("BSLocalVolModelData_New", self.local["A7"].value.text),
        ):
            function = name.replace("_", ".").upper()
            registration = (EXCEL / "auto" / f"MG_{name}_public.inc").read_text(encoding="utf-8")
            self.assertIn(f'"{function}"', registration)
            self.assertTrue(formula.startswith(f"=_xll.{function}("))
        self.assertIn("A10:A60,B9:BJ9,B10:BJ60", self.local["D5"].value)
        self.assertIn("BSMODELDATA.NEW", self.local["D3"].value)
        self.assertIn("D3,D5", self.local["A7"].value.text)

    def test_aad_array_includes_the_entire_grid(self):
        result = self.local["A63"].value
        self.assertIn(f"'{self.bs.title}'!A7,A7", result.text)
        self.assertIn("FALSE,TRUE,", result.text)
        first_col, first_row, last_col, last_row = range_boundaries(result.ref)
        self.assertEqual(last_col - first_col + 1, 2)
        nodes = sum(len(row) for row in self.local["B10:BJ60"])
        # PV, spot, rate, dividend, strike, barrier, and one risk per volatility.
        self.assertEqual(last_row - first_row + 1, nodes + 6)
