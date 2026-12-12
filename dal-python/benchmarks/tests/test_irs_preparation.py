from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from measure_irs_preparation import Portfolio, sample, series


def test_preparation_and_reuse_timing_boundaries():
    events = []

    def clock():
        events.append("clock")
        return len(events)

    def price(**kwargs):
        events.append(kwargs.get("prepared", "ordinary"))
        return [SimpleNamespace(succeeded=True, pv=1.0)]

    def prepare(**_kwargs):
        events.append("prepare")
        return "plan"

    dal = SimpleNamespace(
        PriceRateTrades=price,
        PreparedRateTrades_New=prepare,
        PreparedRateTrades_Get_Prices=price,
    )
    inputs = Portfolio(dal, [], None, [1.0])
    assert sample(inputs, 0, True, clock) == 2
    assert events == ["clock", "prepare", "clock", "plan"]
    events.clear()
    assert sample(inputs, 2, False, clock) == 3
    assert events == ["clock", "ordinary", "ordinary", "clock"]
    events.clear()
    assert sample(inputs, 2, True, clock) == 4
    assert events == ["clock", "prepare", "plan", "plan", "clock"]


def test_reuse_checks_every_price_including_intermediate_failures():
    dal = Mock()
    dal.PreparedRateTrades_Get_Prices.side_effect = [
        [SimpleNamespace(succeeded=ok, pv=1.0)] for ok in (True, False, True)
    ]
    with pytest.raises(ValueError, match="numerical mismatch"):
        sample(Portfolio(dal, [], None, [1.0]), 3, True)


def test_paired_order_reverses_for_next_sample_and_round():
    dal = Mock()
    dal.PriceRateTrades.return_value = dal.PreparedRateTrades_Get_Prices.return_value = [
        SimpleNamespace(succeeded=True, pv=1.0)
    ]
    records = list(series(Portfolio(dal, [], None, [1.0]), samples=2, rounds=2))
    assert len(records) == 4 * 9
    assert [r["mode"] for r in records if r["calls"] == 1] == [
        "ordinary", "prepared", "prepared", "ordinary",
        "prepared", "ordinary", "ordinary", "prepared",
    ]
    assert {r["calls"] for r in records} == {0, 1, 2, 10, 100}
    assert dal.PreparedRateTrades_New.call_count == 5 * (3 + 2) * 2
