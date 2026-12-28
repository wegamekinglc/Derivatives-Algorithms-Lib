"""Check the UOC example's ordinary and selected second-order output."""

import math
import re
import sys
import unittest


class UocOutputTest(unittest.TestCase):
    def test_price_and_named_second_order_output(self):
        output = sys.stdin.read()
        self.assertIn("Up-and-out call: smoothed local-vol MC", output)
        self.assertIn("plain PV", output)
        self.assertIn("d2_Strike", output)
        numbers = re.findall(r"(?:plain PV|PV|Delta|dStrike|Gamma|d2_Strike)\s+([-+0-9.eE]+)", output)
        self.assertGreaterEqual(len(numbers), 6)
        self.assertTrue(all(math.isfinite(float(value)) for value in numbers))


if __name__ == "__main__":
    unittest.main()
