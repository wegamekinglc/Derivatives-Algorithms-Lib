"""Zero-base polynomial Greeks through both script evaluation modes."""

import dal
import pytest


@pytest.mark.parametrize("compiled", [True, False])
def test_power_of_zero_matches_multiplication(compiled):
    model = dal.BSModelData_New(spot=100.0, vol=0.2, rate=0.02, div=0.0)

    def price(expression):
        product = dal.Product_New([dal.Date_(2023, 9, 25)], ["call pays " + expression])
        return dal.MonteCarlo_Value(
            product, model, 512, "sobol", enable_aad=True, compiled=compiled
        )

    zero = "(spot() - spot())"
    square = price(f"{zero} ^ 2")
    assert square == price(f"{zero} * {zero}")
    assert square == {"PV": 0.0, "d_spot": 0.0, "d_vol": 0.0, "d_rate": 0.0, "d_div": 0.0}
