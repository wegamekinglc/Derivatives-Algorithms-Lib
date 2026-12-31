"""Logical input values take precedence over an exporter's raw storage."""

from array import array
import gc
from pickle import PickleBuffer
import warnings

import dal
import pytest


@pytest.mark.parametrize("dtype", ["int64", "float32", "float64"])
def test_numeric_arrays_are_copied_like_lists(dtype):
    np = pytest.importorskip("numpy")
    data = np.arange(6, dtype=dtype).reshape(2, 3)
    vector = dal.DoubleVector(data[0])
    matrix = dal.DoubleMatrix_(data)
    expected = data.tolist()
    data[:] = -1
    assert list(vector) == list(dal.DoubleVector(expected[0]))
    assert matrix.to_rows() == dal.DoubleMatrix_(expected).to_rows()


@pytest.mark.parametrize("construct, shape, first, second", [
    (dal.DoubleVector, (2,), 0, 1),
    (dal.DoubleMatrix_, (1, 2), (0, 0), (0, 1)),
])
def test_masked_values_follow_scalar_conversion(construct, shape, first, second):
    np = pytest.importorskip("numpy")
    data = np.ma.array([1.0, 999.0], mask=[False, True], fill_value=-7.0).reshape(shape)
    for source in (data, list(data)):
        result = construct(source)
        assert result[first] == 1.0
        assert np.isnan(result[second])
        if construct is dal.DoubleMatrix_:
            with pytest.raises(ValueError, match="non-finite"):
                result.to_rows()

    with warnings.catch_warnings():
        warnings.simplefilter("error")
        try:
            reference = construct(list(data))
        except (Warning, RuntimeError, TypeError, ValueError) as exc:
            with pytest.raises(type(exc)):
                construct(data)
        else:
            assert np.isnan(reference[second])
            assert np.isnan(construct(data)[second])


def _custom_array(construct, iterate):
    np = pytest.importorskip("numpy")

    class CustomArray(np.ndarray):
        __iter__ = iterate

    data = np.array([1.0, 2.0])
    return (data if construct is dal.DoubleVector else data.reshape(1, 2)).view(CustomArray)


@pytest.mark.parametrize("construct, logical", [
    (dal.DoubleVector, [7.0, 8.0]),
    (dal.DoubleMatrix_, [[7.0, 8.0]]),
])
def test_array_subclass_controls_values_and_length(construct, logical):
    data = _custom_array(construct, lambda self: iter(logical))
    result = construct(data)
    assert (list(result) if construct is dal.DoubleVector else result.to_rows()) == logical
    empty = construct(_custom_array(construct, lambda self: iter(())))
    if construct is dal.DoubleVector:
        assert list(empty) == []
    else:
        assert empty.shape == (0, 0)


@pytest.mark.parametrize("construct", [dal.DoubleVector, dal.DoubleMatrix_])
def test_iterator_creation_failure_is_not_retried(construct):
    calls = 0

    def fail_once(self):
        nonlocal calls
        calls += 1
        if calls == 1:
            raise TypeError("iterator unavailable")
        return iter([7.0, 8.0] if construct is dal.DoubleVector else [[7.0, 8.0]])

    data = _custom_array(construct, fail_once)
    with pytest.raises(TypeError, match="iterator unavailable"):
        construct(data)
    assert calls == 1


@pytest.mark.parametrize("construct", [dal.DoubleVector, dal.DoubleMatrix_])
def test_iteration_and_conversion_errors_never_use_backing_values(construct):
    def interrupted(self):
        yield 7.0 if construct is dal.DoubleVector else [7.0]
        raise RuntimeError("interrupted")

    with pytest.raises(RuntimeError, match="interrupted"):
        construct(_custom_array(construct, interrupted))
    bad_values = [object()] if construct is dal.DoubleVector else [[object()]]
    with pytest.raises(RuntimeError):
        construct(_custom_array(construct, lambda self: iter(bad_values)))


def test_matrix_uses_sequence_indices_and_checks_row_width():
    class BrokenRow:
        def __len__(self):
            return 2

        def __getitem__(self, index):
            raise LookupError("bad column")

    with pytest.raises(LookupError, match="bad column"):
        dal.DoubleMatrix_(_custom_array(dal.DoubleMatrix_, lambda self: iter([BrokenRow()])))
    with pytest.raises(ValueError, match="rectangular"):
        dal.DoubleMatrix_(_custom_array(dal.DoubleMatrix_, lambda self: iter([[7.0], [8.0, 9.0]])))


def test_matrix_row_keeps_temporary_scalar_alive_during_conversion():
    finalized = []

    class Scalar:
        def __float__(self):
            return -1.0 if gc.is_finalized(self) else 7.0

        def __del__(self):
            # Keep a prematurely finalized scalar safe to inspect on the failing path.
            finalized.append(self)

    class Row:
        def __len__(self):
            return 1

        def __getitem__(self, index):
            if index != 0:
                raise IndexError(index)
            return Scalar()

    data = _custom_array(dal.DoubleMatrix_, lambda self: iter([Row()]))
    assert dal.DoubleMatrix_(data).to_rows() == [[7.0]]


def test_matrix_row_reads_only_the_validated_width():
    class Row:
        def __init__(self):
            self.length_calls = 0
            self.indices = []

        def __len__(self):
            self.length_calls += 1
            return self.length_calls

        def __getitem__(self, index):
            self.indices.append(index)
            return (7.0, 8.0)[index]

    rows = [Row(), Row()]
    data = _custom_array(dal.DoubleMatrix_, lambda self: iter(rows))
    assert dal.DoubleMatrix_(data).to_rows() == [[7.0], [7.0]]
    for row in rows:
        assert row.length_calls == 1
        assert row.indices == [0]


@pytest.mark.parametrize("buffer_only", [False, True])
def test_vector_strides_with_and_without_iteration(buffer_only):
    np = pytest.importorskip("numpy")
    for data in (np.broadcast_to(2.5, (4,)), np.arange(6.0)[::-2], np.empty(0)):
        source = PickleBuffer(data) if buffer_only else data
        assert list(dal.DoubleVector(source)) == data.tolist()


def test_vector_rejects_misaligned_buffer_stride():
    np = pytest.importorskip("numpy")
    odd_stride = np.ndarray((2,), dtype="d", buffer=bytearray(17), strides=(9,))
    with pytest.raises(TypeError):
        dal.DoubleVector(PickleBuffer(odd_stride))


def test_buffer_only_inputs_and_memoryviews():
    data = array("d", [1, 2, 3, 4])
    vector = dal.DoubleVector(PickleBuffer(data))
    data[0] = 5
    assert list(vector) == [1, 2, 3, 4]
    with pytest.raises(TypeError):
        dal.DoubleVector(PickleBuffer(array("f", [1, 2])))

    view = memoryview(data).cast("B").cast("d", (2, 2))
    with pytest.raises(TypeError):
        dal.DoubleVector(PickleBuffer(view))
    with pytest.raises(TypeError):
        dal.DoubleMatrix_(PickleBuffer(view))
    try:
        iter(view)
    except (TypeError, NotImplementedError):
        with pytest.raises(TypeError):
            dal.DoubleMatrix_(view)
    else:
        assert dal.DoubleMatrix_(view).to_rows() == [[5, 2], [3, 4]]

    matrix = dal.DoubleMatrix_([[1.0]])
    assert dal.DoubleMatrix_(matrix).to_rows() == [[1.0]]
    for obj, index in ((vector, 0), (matrix, (0, 0))):
        exported = memoryview(obj)
        assert exported.format == "d"
        obj[index] = 7.0
        assert exported[index] == 7.0
        exported[index] = 8.0
        assert obj[index] == 8.0
