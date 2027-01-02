//
// global.cpp - global state bindings (evaluation date, opaque types)
//

#include "bindings.h"

#include <dal-public/src/global.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/random.hpp>
#include <dal-public/src/script.hpp>
#include <dal-public/src/types.hpp>

using namespace Dal;

void init_bindings_global(py::module_& m) {
    // Handle_<T> inherits std::shared_ptr<const T>.  These types are bound
    // with std::shared_ptr<T> as their holder (pybind11 requires a mutable
    // shared_ptr to manage the object lifetime; const-correctness is
    // irrelevant for opaque types with no exposed methods).
    py::class_<ModelData_, std::shared_ptr<ModelData_>>(m, "ModelData_");
    py::class_<ScriptProductData_, std::shared_ptr<ScriptProductData_>>(m, "ScriptProductData_");
    py::class_<PseudoRSG_, std::shared_ptr<PseudoRSG_>>(m, "PseudoRSG_");
    py::class_<SobolRSG_, std::shared_ptr<SobolRSG_>>(m, "SobolRSG_");
    py::class_<Storable_, std::shared_ptr<Storable_>>(m, "Storable_")
        .def_property_readonly(
            "name",
            [](const Storable_& value) {
                return std::string(value.Name().data(), value.Name().size());
            })
        .def_property_readonly(
            "type",
            [](const Storable_& value) {
                return std::string(value.Type().data(), value.Type().size());
            });

    m.def("EvaluationDate_Get", []() {
        py::gil_scoped_release release;
        return GetEvaluationDate();
    });

    m.def("EvaluationDate_Set", [](const Date_& d) {
        py::gil_scoped_release release;
        SetEvaluationDate(d);
    });

    m.def("_EvaluationDateBarrier_AvailableForTesting", []() {
        py::gil_scoped_release release;
        return IsEvaluationDateMutationAvailable();
    });

    m.def("Jit_Available", []() { return JitAvailable(); });
    m.def("Jit_Avx512Available", []() { return JitAvx512Available(); });
    m.def("Jit_KernelCacheStats", []() {
        const auto stats = JitKernelCacheStats();
        py::dict out;
        out["entries"] = stats.entries_;
        out["code_bytes"] = stats.codeBytes_;
        out["max_entries"] = stats.maxEntries_;
        out["max_code_bytes"] = stats.maxCodeBytes_;
        out["hits"] = stats.hits_;
        out["misses"] = stats.misses_;
        out["evictions"] = stats.evictions_;
        return out;
    });
    m.def("Jit_ConfigureKernelCache",
          [](size_t maxEntries, size_t maxCodeBytes) { ConfigureJitKernelCache(maxEntries, maxCodeBytes); },
          py::arg("max_entries"), py::arg("max_code_bytes"));
    m.def("Jit_ClearKernelCache",
          [](bool resetStats) { ClearJitKernelCache(resetStats); },
          py::arg("reset_stats") = true);
    m.def("Jit_ExecutionStats", []() {
        const auto stats = JitExecutionStats();
        py::dict out;
        out["hits"] = stats.hits_;
        out["fallbacks"] = stats.fallbacks_;
        out["compilations"] = stats.compilations_;
        out["total_compile_seconds"] = stats.totalCompileSeconds_;
        py::dict reasons;
        for (const auto& [reason, count] : stats.fallbacksByReason_)
            reasons[py::str(reason.c_str(), reason.size())] = count;
        out["fallbacks_by_reason"] = std::move(reasons);
        return out;
    });
    m.def("Jit_ResetExecutionStats", []() { ResetJitExecutionStats(); });
}
