"""Test basic DAL Python module import and type availability."""

import os
from pathlib import Path
import subprocess
import sys

import pytest

import dal


def test_import_dal():
    """Verify the dal module can be imported."""
    assert dal is not None  # nosec B101 - pytest assertions are intentional


@pytest.mark.skipif(sys.platform != "linux", reason="glibc loader tunable")
def test_import_without_optional_static_tls():
    # glibc reserves this space at startup, before Python loads any extensions.
    subprocess.run(
        [sys.executable, "-E", "-S", "-c", "import dal"],
        cwd=Path(dal.__file__).resolve().parents[1],
        env={**os.environ, "GLIBC_TUNABLES": "glibc.rtld.optional_static_tls=0"},
        check=True,
        timeout=30,
    )


def test_module_has_expected_attributes():
    """Verify dal module exposes expected API surfaces."""
    attrs = dir(dal)
    assert (
        len(attrs) > 0
    ), "dal module should have attributes"  # nosec B101 - pytest assertions are intentional


def test_core_types_available():
    """Verify all core pybind11-wrapped types are importable."""
    for type_name in [
        "Date_",
        "String_",
        "Cell_",
        "DoubleVector",
        "StrVector",
        "CellVector",
        "DateVector",
        "DoubleMatrix_",
        "Dictionary",
    ]:
        assert hasattr(
            dal, type_name
        ), f"Missing type: {type_name}"  # nosec B101 - pytest assertions are intentional


def test_factory_functions_available():
    """Verify all factory functions are importable."""
    for fn_name in [
        "BSModelData_New",
        "LocalVolSurfaceData_New",
        "BSLocalVolModelData_New",
        "Product_New",
        "Product_Debug",
        "PseudoRSG_New",
        "SobolRSG_New",
        "PseudoRSG_Get_Uniform",
        "PseudoRSG_Get_Normal",
        "SobolRSG_Get_Uniform",
        "SobolRSG_Get_Normal",
        "MonteCarlo_Value",
        "EvaluationDate_Get",
        "EvaluationDate_Set",
    ]:
        assert hasattr(
            dal, fn_name
        ), f"Missing function: {fn_name}"  # nosec B101 - pytest assertions are intentional
        assert callable(
            getattr(dal, fn_name)
        ), f"Not callable: {fn_name}"  # nosec B101 - pytest assertions are intentional


def test_date_functions_available():
    """Verify Date accessor functions are available at module level."""
    for fn_name in ["Year", "Month", "Day"]:
        assert hasattr(
            dal, fn_name
        ), f"Missing function: {fn_name}"  # nosec B101 - pytest assertions are intentional
        assert callable(
            getattr(dal, fn_name)
        ), f"Not callable: {fn_name}"  # nosec B101 - pytest assertions are intentional


def test_dal_submodule_importable():
    """The dal.dal build-generated shim submodule is directly importable."""
    import dal.dal

    assert dal.dal is not None  # nosec B101 - pytest assertions are intentional


def test_api_submodule_importable():
    """The dal.api submodule is directly importable."""
    import dal.api

    assert dal.api is not None  # nosec B101 - pytest assertions are intentional
