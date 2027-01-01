//
// core.cpp - core DAL types (Date_, String_, Cell_, vectors, DoubleMatrix_)
//

#include "bindings.h"

#include <pybind11/operators.h>
#include <pybind11/stl.h>
#include <pybind11/stl_bind.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <sstream>

#include <dal-public/src/types.hpp>

using namespace Dal;

// Opaque vector types for pybind11 STL bindings
PYBIND11_MAKE_OPAQUE(std::vector<double>);
PYBIND11_MAKE_OPAQUE(std::vector<std::string>);
PYBIND11_MAKE_OPAQUE(std::vector<Dal::Date_>);
PYBIND11_MAKE_OPAQUE(std::vector<Dal::Cell_>);

namespace {

    struct MatrixDimensions_ {
        int rows_;
        int cols_;
    };

    MatrixDimensions_ ValidateMatrixDimensions(size_t nRows, size_t nCols) {
        const size_t maxInt = static_cast<size_t>(std::numeric_limits<int>::max());
        if (nRows >= maxInt || (nCols > 0 && nRows + 1 > maxInt / nCols))
            throw py::value_error("DoubleMatrix_ dimensions exceed native sentinel storage");

        const size_t storageSize = (nRows + 1) * nCols;
        if (storageSize > std::vector<double>().max_size() || nRows > std::vector<Matrix_<>::I_>().max_size())
            throw py::value_error("DoubleMatrix_ dimensions exceed native storage limits");
        return {static_cast<int>(nRows), static_cast<int>(nCols)};
    }

    size_t ParseMatrixDimension(const py::handle& value) {
        if (!PyIndex_Check(value.ptr()))
            throw py::type_error("DoubleMatrix_ dimensions must be integers");

        const py::object index = py::reinterpret_steal<py::object>(PyNumber_Index(value.ptr()));
        if (!index)
            throw py::error_already_set();

        const size_t result = PyLong_AsSize_t(index.ptr());
        if (result == std::numeric_limits<size_t>::max() && PyErr_Occurred()) {
            PyErr_Clear();
            throw py::value_error("DoubleMatrix_ dimensions must be non-negative and fit the native size range");
        }
        return result;
    }

    Matrix_<> MatrixFromDimensions(const py::handle& nRows, const py::handle& nCols, double fill) {
        const size_t parsedRows = ParseMatrixDimension(nRows);
        const size_t parsedCols = ParseMatrixDimension(nCols);
        const MatrixDimensions_ dimensions = ValidateMatrixDimensions(parsedRows, parsedCols);
        return Matrix_<>(dimensions.rows_, dimensions.cols_, fill);
    }

    py::sequence MatrixRowSequence(const py::handle& rowHandle) {
        if (!py::isinstance<py::sequence>(rowHandle) || py::isinstance<py::str>(rowHandle) || py::isinstance<py::bytes>(rowHandle))
            throw py::value_error("DoubleMatrix_ rows must be numeric sequences");
        return py::reinterpret_borrow<py::sequence>(rowHandle);
    }

    void SetOrValidateColumnCount(size_t rowIndex, size_t rowSize, size_t* nCols) {
        if (rowIndex == 0)
            *nCols = rowSize;
        else if (rowSize != *nCols)
            throw py::value_error("DoubleMatrix_ rows must form a rectangular matrix");
    }

    template <class T_> std::vector<double> ConvertDoubles(const T_& values, size_t sizeHint) {
        std::vector<double> converted;
        converted.reserve(sizeHint);
        for (const py::handle value : values)
            converted.push_back(py::cast<double>(value));
        return converted;
    }

    Matrix_<> MatrixFromValues(const std::vector<std::vector<double>>& values, const MatrixDimensions_& dimensions) {
        Matrix_<> result(dimensions.rows_, dimensions.cols_);
        for (size_t i = 0; i < values.size(); ++i) {
            for (size_t j = 0; j < static_cast<size_t>(dimensions.cols_); ++j)
                result(static_cast<int>(i), static_cast<int>(j)) = values[i][j];
        }
        return result;
    }

    template <class T_> bool IsPlainArray(const py::handle& source) {
        // Subclasses can mask or replace values. Check exact type without importing optional NumPy.
        const auto type = py::type::handle_of(source);
        if (type.is(py::type::handle_of<T_>()))
            return true;
        PyObject* numpy = PyDict_GetItemString(PyImport_GetModuleDict(), "numpy");
        return numpy && PyModule_Check(numpy) && type.ptr() == PyDict_GetItemString(PyModule_GetDict(numpy), "ndarray");
    }

    bool IsDoubleBuffer(const py::buffer_info& info) {
        return info.itemsize == static_cast<py::ssize_t>(sizeof(double)) && info.format == py::format_descriptor<double>::format();
    }

    bool IsDoubleVectorBuffer(const py::buffer_info& info) {
        return info.ndim == 1 && IsDoubleBuffer(info) && info.strides[0] % static_cast<py::ssize_t>(sizeof(double)) == 0;
    }

    void CopyDoubleBuffer(const py::buffer_info& info, py::ssize_t rows, py::ssize_t cols, double* result) {
        if (rows == 0 || cols == 0)
            return;
        const auto elem = static_cast<py::ssize_t>(sizeof(double));
        const auto colStride = info.strides.back();
        if (colStride == elem && (rows == 1 || info.strides[0] == cols * elem)) {
            std::memcpy(result, info.ptr, static_cast<size_t>(info.size) * sizeof(double));
            return;
        }
        const auto* base = static_cast<const char*>(info.ptr);
        for (py::ssize_t i = 0; i < rows; ++i) {
            const char* row = base + i * info.strides[0];
            for (py::ssize_t j = 0; j < cols; ++j)
                std::memcpy(result + i * cols + j, row + j * colStride, sizeof(double));
        }
    }

    std::vector<double> VectorFromValues(const py::handle& source) {
        // Probing iterability would discard the first iterator and clear any creation error.
        const bool bufferOnly = !Py_TYPE(source.ptr())->tp_iter && !PySequence_Check(source.ptr());
        if (PyObject_CheckBuffer(source.ptr()) && (bufferOnly || IsPlainArray<std::vector<double>>(source))) {
            const auto info = py::reinterpret_borrow<py::buffer>(source).request();
            if (IsDoubleVectorBuffer(info)) {
                std::vector<double> result(static_cast<size_t>(info.shape[0]));
                CopyDoubleBuffer(info, 1, info.shape[0], result.data());
                return result;
            }
            if (bufferOnly)
                throw py::type_error("DoubleVector requires a one-dimensional native double buffer with a whole-element stride");
        }
        return ConvertDoubles(source, py::len_hint(source));
    }

    bool TryMatrixFromBuffer(const py::handle& source, Matrix_<>* out) {
        if (!PyObject_CheckBuffer(source.ptr()))
            return false;
        if (PyMemoryView_Check(source.ptr())) {
            // Some Python versions can create a 2D view iterator but cannot yield its rows.
            if (!py::isinstance<py::iterable>(source))
                throw py::type_error("DoubleMatrix_ rows must be iterable");
        } else if (!IsPlainArray<Matrix_<>>(source))
            return false;
        const auto info = py::reinterpret_borrow<py::buffer>(source).request();
        if (info.ndim != 2 || !IsDoubleBuffer(info))
            return false;
        const auto dims = ValidateMatrixDimensions(static_cast<size_t>(info.shape[0]), static_cast<size_t>(info.shape[1]));
        Matrix_<> result(dims.rows_, dims.cols_);
        CopyDoubleBuffer(info, dims.rows_, dims.cols_, result.Data());
        *out = std::move(result);
        return true;
    }

    py::buffer_info MatrixBufferInfo(Matrix_<>& mat) {
        const auto rows = static_cast<py::ssize_t>(mat.Rows());
        const auto cols = static_cast<py::ssize_t>(mat.Cols());
        const auto elem = static_cast<py::ssize_t>(sizeof(double));
        return py::buffer_info(mat.Data(), elem, py::format_descriptor<double>::format(), 2, {rows, cols}, {cols * elem, elem});
    }

    Matrix_<> MatrixFromRows(const py::handle& rows) {
        Matrix_<> fromBuf;
        if (TryMatrixFromBuffer(rows, &fromBuf))
            return fromBuf;
        std::vector<std::vector<double>> values;
        size_t nCols = 0;
        for (const py::handle rowHandle : rows) {
            const py::sequence row = MatrixRowSequence(rowHandle);
            const size_t rowSize = static_cast<size_t>(py::len(row));
            SetOrValidateColumnCount(values.size(), rowSize, &nCols);
            ValidateMatrixDimensions(values.size() + 1, nCols);
            auto& converted = values.emplace_back();
            converted.reserve(rowSize);
            for (size_t j = 0; j < rowSize; ++j)
                converted.push_back(row[j].cast<double>());
        }

        return MatrixFromValues(values, ValidateMatrixDimensions(values.size(), nCols));
    }

    int NormalizeMatrixIndex(int index, int size) {
        if (index < 0)
            index += size;
        if (index < 0 || index >= size)
            throw py::index_error("DoubleMatrix_ index out of range");
        return index;
    }

    std::pair<int, int> NormalizeMatrixIndices(const Matrix_<>& matrix, std::pair<int, int> indices) {
        indices.first = NormalizeMatrixIndex(indices.first, matrix.Rows());
        indices.second = NormalizeMatrixIndex(indices.second, matrix.Cols());
        return indices;
    }

    py::list MatrixToRows(const Matrix_<>& matrix) {
        ValidateMatrixDimensions(static_cast<size_t>(matrix.Rows()), static_cast<size_t>(matrix.Cols()));
        py::list rows(static_cast<size_t>(matrix.Rows()));
        for (int i = 0; i < matrix.Rows(); ++i) {
            py::list row(static_cast<size_t>(matrix.Cols()));
            for (int j = 0; j < matrix.Cols(); ++j) {
                const double value = matrix(i, j);
                if (!std::isfinite(value))
                    throw py::value_error("DoubleMatrix_ contains a non-finite value");
                row[static_cast<size_t>(j)] = py::float_(value);
            }
            rows[static_cast<size_t>(i)] = std::move(row);
        }
        return rows;
    }

} // namespace

void init_bindings_core(py::module_& m) {
    py::class_<Date_>(m, "Date_")
        .def(py::init<int, int, int>(), py::arg("yyyy"), py::arg("mm"), py::arg("dd"))
        .def("AddDays", &Date_::AddDays, py::arg("days"))
        .def("__repr__",
             [](const Date_& d) -> std::string {
                 std::ostringstream out;
                 out << Date::ToString(d);
                 return out.str();
             })
        .def("__lt__", [](const Date_& a, const Date_& b) { return a < b; })
        .def("__le__", [](const Date_& a, const Date_& b) { return a <= b; })
        .def("__gt__", [](const Date_& a, const Date_& b) { return a > b; })
        .def("__ge__", [](const Date_& a, const Date_& b) { return a >= b; })
        .def("__eq__", [](const Date_& a, const Date_& b) { return a == b; })
        .def("__hash__", [](const Date_& d) { return Date::ToExcel(d); })
        .def("__sub__", [](const Date_& a, const Date_& b) { return a - b; });

    // Module-level date accessor functions
    m.def("Year", [](const Date_& d) { return Date::Year(d); });
    m.def("Month", [](const Date_& d) { return Date::Month(d); });
    m.def("Day", [](const Date_& d) { return Date::Day(d); });

    py::class_<String_>(m, "String_")
        .def(py::init<const char*>(), py::arg("src"))
        .def(py::init<const std::string&>(), py::arg("src"))
        .def("__repr__", [](const String_& s) -> std::string { return s.c_str(); });

    py::class_<Cell_>(m, "Cell_")
        .def(py::init<bool>(), py::arg("b"))
        .def(py::init<double>(), py::arg("d"))
        .def(py::init<const Date_&>(), py::arg("dt"))
        .def(py::init<const String_&>(), py::arg("s"))
        .def(py::init<const char*>(), py::arg("s"));

    py::bind_vector<std::vector<double>>(m, "DoubleVector", py::buffer_protocol()).def(py::init(&VectorFromValues), py::prepend());
    py::bind_vector<std::vector<std::string>>(m, "StrVector");
    py::bind_vector<std::vector<Date_>>(m, "DateVector");
    py::bind_vector<std::vector<Cell_>>(m, "CellVector");

    py::class_<Matrix_<>>(m, "DoubleMatrix_", py::buffer_protocol())
        .def_buffer(&MatrixBufferInfo)
        .def(py::init(&MatrixFromDimensions), py::arg("rows"), py::arg("cols"), py::arg("fill") = 0.0)
        .def(py::init(&MatrixFromRows), py::arg("rows"))
        .def("__call__",
             [](const Matrix_<>& m, int i, int j) -> double {
                 const auto indices = NormalizeMatrixIndices(m, {i, j});
                 return m(indices.first, indices.second);
             })
        .def("__getitem__",
             [](const Matrix_<>& m, std::pair<int, int> indices) -> double {
                 indices = NormalizeMatrixIndices(m, indices);
                 return m(indices.first, indices.second);
             })
        .def("__setitem__",
             [](Matrix_<>& m, std::pair<int, int> indices, double value) {
                 indices = NormalizeMatrixIndices(m, indices);
                 m(indices.first, indices.second) = value;
             })
        .def("Rows", &Matrix_<>::Rows)
        .def("Cols", &Matrix_<>::Cols)
        .def_property_readonly("shape", [](const Matrix_<>& m) { return py::make_tuple(m.Rows(), m.Cols()); })
        .def_property_readonly("data_ptr", [](const Matrix_<>& m) { return reinterpret_cast<std::uintptr_t>(m.Data()); })
        .def("to_rows", &MatrixToRows);
}
