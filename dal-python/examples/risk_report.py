"""Aligned reference checks shared by the native AAD examples."""

import math


def print_reference_header(title):
    print(f"\n{title}")
    print(f"{'Quantity':<36}  {'Native':>16}  {'Reference':>16}  {'Absolute error':>14}")
    print("-" * 88)


def print_reference_footer():
    print("-" * 88)


def compare(label, actual, reference, tolerance=1e-8):
    error = abs(actual - reference)
    print(f"{label:<36}  {actual:>16.8f}  {reference:>16.8f}  {error:>14.3e}")
    if not math.isfinite(actual) or error > tolerance:
        raise RuntimeError(f"{label}: expected {reference}, received {actual}")
