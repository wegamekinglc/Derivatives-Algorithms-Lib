# dal-cpp: Core C++ Quant Library
#
# Always built as a sub-project of the DAL workspace.
# Target: dal_cpp (alias DAL::cpp)

cmake_minimum_required(VERSION 3.21.0)

project(dal-cpp LANGUAGES CXX
    DESCRIPTION "DAL Core C++ Quant Library"
    VERSION 1.0.0)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(DAL_CPP_BUILD_TESTS "Build dal-cpp tests" ON)
option(DAL_CPP_BUILD_EXAMPLES "Build dal-cpp examples" ON)
option(DAL_CPP_BUILD_BENCHMARKS "Build dal-cpp benchmarks" ON)
option(DAL_CPP_BUILD_NATIVE_COMPARISONS "Build direct native third-party query comparisons" OFF)
if(DAL_CPP_BUILD_NATIVE_COMPARISONS AND NOT DAL_CPP_BUILD_BENCHMARKS)
    message(FATAL_ERROR "DAL_CPP_BUILD_NATIVE_COMPARISONS requires DAL_CPP_BUILD_BENCHMARKS=ON")
endif()
option(DAL_ENABLE_NATIVE_ARCH "Optimize DAL for the build machine's CPU" OFF)

option(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS "Check native AAD active-number ownership and lifetime" OFF)
option(DAL_ENABLE_AAD_PROFILING "Enable explicit native AAD production profiling" OFF)
option(DAL_ENABLE_AAD_JIT "Build the native AAD JIT where supported" ON)
option(DAL_USE_EIGEN "Use Eigen for the dense matrix-matrix kernel" ON)

# ---------------------------------------------------------------------------
# C++ standard, PIC, build settings
# ---------------------------------------------------------------------------
if(NOT DEFINED CMAKE_CXX_STANDARD)
    set(CMAKE_CXX_STANDARD 17)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS FALSE)

if(NOT DEFINED CMAKE_POSITION_INDEPENDENT_CODE)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()
if(CMAKE_POSITION_INDEPENDENT_CODE)
    include(CheckPIESupported)
    check_pie_supported()
endif()

if(NOT DEFINED BUILD_SHARED_LIBS)
    set(BUILD_SHARED_LIBS ${UNIX})
endif()

# Platform-specific compiler flags
set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake" ${CMAKE_MODULE_PATH})
include(Platform)

# ---------------------------------------------------------------------------
# Native AAD and removed configuration migration
# ---------------------------------------------------------------------------
foreach(removed_backend IN ITEMS DAL_USE_XAD_AAD DAL_USE_CODIPACK_AAD DAL_USE_ADEPT_AAD)
    if(${removed_backend})
        message(FATAL_ERROR "${removed_backend} is no longer supported. Reconfigure and rebuild with native AAD; remove this option or set it to OFF.")
    endif()
endforeach()
message(STATUS "Native AAD with JIT preference and AADET fallback")

if(DAL_USE_EIGEN)
    message(STATUS "USE dense matrix product: Eigen (externals/eigen)")
else()
    message(STATUS "USE dense matrix product: built-in SIMD kernel")
endif()

# ---------------------------------------------------------------------------
# External dependencies
# ---------------------------------------------------------------------------
if(DAL_CPP_BUILD_TESTS)
    dal_require_submodule("externals/googletest/CMakeLists.txt")
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(INSTALL_GMOCK OFF CACHE BOOL "" FORCE)
    add_subdirectory(${PROJECT_SOURCE_DIR}/externals/googletest)
endif()

# rapidjson headers are on the dal_cpp private include path.
dal_require_submodule("externals/rapidjson/include/rapidjson/document.h")

# Eigen headers back the dense GEMM dispatch; the hand-rolled slab kernel remains the fallback.
if(DAL_USE_EIGEN)
    dal_require_submodule("externals/eigen/Eigen/Dense")
endif()

# Machinist is an explicit source-generation tool. It is built only when
# dal_generate/dal_check_generated is requested and is never part of DAL installs.
dal_require_submodule("externals/machinist/CMakeLists.txt")
add_subdirectory(${PROJECT_SOURCE_DIR}/externals/machinist EXCLUDE_FROM_ALL)

add_custom_target(dal_generate
    COMMAND ${CMAKE_COMMAND} -E env
            "MACHINIST_TEMPLATE_DIR=${PROJECT_SOURCE_DIR}/externals/machinist/template/"
            $<TARGET_FILE:Machinist>
            -c ${PROJECT_SOURCE_DIR}/config/dal.ifc
            -l ${PROJECT_SOURCE_DIR}/config/dal.mgl
            -d ${PROJECT_SOURCE_DIR}/dal
    COMMAND ${CMAKE_COMMAND}
            -DDAL_REPOSITORY_ROOT=${PROJECT_SOURCE_DIR}/..
            -P ${PROJECT_SOURCE_DIR}/cmake/normalize-calibration-generated-enums.cmake
    COMMAND ${CMAKE_COMMAND} -E env
            "MACHINIST_TEMPLATE_DIR=${PROJECT_SOURCE_DIR}/externals/machinist/template/"
            $<TARGET_FILE:Machinist>
            -c ${PROJECT_SOURCE_DIR}/config/dal.ifc
            -l ${PROJECT_SOURCE_DIR}/config/dal.mgl
            -d ${PROJECT_SOURCE_DIR}/../dal-excel
    DEPENDS Machinist
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/..
    COMMENT "Regenerating DAL core and Excel sources with Machinist"
    VERBATIM)

find_package(Git QUIET)
if(Git_FOUND)
    add_custom_target(dal_check_generated
        COMMAND ${CMAKE_COMMAND}
                -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
                -DDAL_REPOSITORY_ROOT=${PROJECT_SOURCE_DIR}/..
                -P ${PROJECT_SOURCE_DIR}/cmake/check-generated.cmake
        DEPENDS dal_generate
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/..
        COMMENT "Checking generated DAL sources for drift"
        VERBATIM)
endif()

# ---------------------------------------------------------------------------
# Library target: dal_cpp (alias DAL::cpp)
# ---------------------------------------------------------------------------
if(MSVC)
    # Template-heavy debug objects can exceed the default COFF section limit.
    add_compile_options("$<$<CONFIG:Debug>:/bigobj>")
endif()

file(GLOB_RECURSE DAL_CPP_SOURCES CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/dal/*.h"
    "${PROJECT_SOURCE_DIR}/dal/*.hpp"
    "${PROJECT_SOURCE_DIR}/dal/*.cpp"
    "${PROJECT_SOURCE_DIR}/dal/*.inc")
list(FILTER DAL_CPP_SOURCES EXCLUDE REGEX "${PROJECT_SOURCE_DIR}/dal/storage/_repository.*")

add_library(dal_cpp ${DAL_CPP_SOURCES})
add_library(DAL::cpp ALIAS dal_cpp)

if(DAL_ENABLE_AAD_JIT AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Windows")
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$"
   AND (MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU") AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set_source_files_properties(dal/math/aad/jit.cpp dal/math/aad/tapejit.cpp PROPERTIES
        COMPILE_DEFINITIONS DAL_AAD_JIT_X64
        INCLUDE_DIRECTORIES "${PROJECT_SOURCE_DIR}/externals/xbyak")
    if(WIN32)
        set_source_files_properties(dal/math/aad/jitmathavx2.cpp PROPERTIES
            COMPILE_DEFINITIONS DAL_AAD_JIT_X64)
    else()
        # Clang selects the calling convention for YMM arguments from the translation unit's target.
        set_source_files_properties(dal/math/aad/jitmathavx2.cpp PROPERTIES
            COMPILE_DEFINITIONS DAL_AAD_JIT_X64
            COMPILE_OPTIONS "-mavx2")
    endif()
    message(STATUS "AAD JIT: x86-64 with runtime AVX2 detection")
else()
    message(STATUS "AAD JIT unavailable: using AADET")
endif()

# Propagate C++17 to consumers (dal-public, examples, tests).
target_compile_features(dal_cpp PUBLIC cxx_std_17)

if(BUILD_SHARED_LIBS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(dal_cpp PUBLIC DAL_AAD_SHARED_TLS)
endif()

foreach(diagnostic_option IN ITEMS DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS DAL_ENABLE_AAD_PROFILING)
    if(${diagnostic_option})
        target_compile_definitions(dal_cpp PUBLIC ${diagnostic_option})
    endif()
endforeach()

# Make <dal/...> available to consumers (dal-public, etc.)
target_include_directories(dal_cpp
    PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE
        ${PROJECT_SOURCE_DIR}/externals/rapidjson/include)

dal_apply_platform_options(dal_cpp SOURCE_FP_OPTIONS)

set(strict_fp_sources
    dal/math/analytics/spotcallrisk.cpp
    dal/math/analytics/conditionalbasketcallrisk.cpp
    dal/math/aad/sharedsecondorder.cpp
    dal/model/dupirequotesecondorder.cpp
    # Keep scalar AMC training aligned with the JIT's unfused regression inputs.
    dal/script/amc.cpp)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT MSVC)
    set_source_files_properties(dal/math/inversenormal.cpp dal/math/inversenormalavx2.cpp dal/math/inversenormalfma.cpp dal/math/inversenormalavx512.cpp ${strict_fp_sources}
        PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
elseif(MSVC)
    list(TRANSFORM strict_fp_sources PREPEND "${PROJECT_SOURCE_DIR}/")
    set(contract_fp_sources ${DAL_CPP_SOURCES})
    list(FILTER contract_fp_sources INCLUDE REGEX "\\.cpp$")
    list(REMOVE_ITEM contract_fp_sources ${strict_fp_sources})
    # cl rejects /fp:strict together with /fp:contract, even if strict is last.
    set_property(SOURCE ${strict_fp_sources} APPEND PROPERTY COMPILE_OPTIONS "/fp:strict")
    set_property(SOURCE ${contract_fp_sources} APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Release>:/fp:contract>")
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND (MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU"))
    set_source_files_properties(dal/math/inversenormal.cpp dal/math/inversenormalavx2.cpp dal/math/inversenormalfma.cpp dal/math/inversenormalavx512.cpp
        PROPERTIES COMPILE_DEFINITIONS "DAL_NORMAL_AVX2;DAL_NORMAL_AVX512")
    if(MSVC)
        set_property(SOURCE dal/math/inversenormalavx2.cpp dal/math/inversenormalfma.cpp APPEND PROPERTY COMPILE_OPTIONS "/arch:AVX2")
        set_property(SOURCE dal/math/inversenormalavx512.cpp APPEND PROPERTY COMPILE_OPTIONS "/arch:AVX512")
    else()
        set_property(SOURCE dal/math/inversenormalavx2.cpp APPEND PROPERTY COMPILE_OPTIONS "-mavx2;-mno-fma")
        set_property(SOURCE dal/math/inversenormalfma.cpp APPEND PROPERTY COMPILE_OPTIONS "-mavx2;-mfma")
        set_property(SOURCE dal/math/inversenormalavx512.cpp APPEND PROPERTY COMPILE_OPTIONS "-mavx512f;-mavx512dq;-mavx512vl;-mfma")
    endif()
endif()

if(DAL_USE_EIGEN)
    target_include_directories(dal_cpp PRIVATE ${PROJECT_SOURCE_DIR}/externals/eigen)
    target_compile_definitions(dal_cpp PRIVATE DAL_USE_EIGEN EIGEN_DONT_PARALLELIZE)
endif()

if(MSVC)
    target_compile_definitions(dal_cpp PRIVATE IS_BASE)
endif()

set(DAL_CPP_AAD_BACKEND "Native")

set_target_properties(dal_cpp PROPERTIES
    EXPORT_NAME cpp
    OUTPUT_NAME dal_cpp
    VERSION ${PROJECT_VERSION})

# Capture the runtime ABI from the target that is actually installed. The
# configured package republishes this value so MSVC consumers can match it.
set(DAL_CPP_MSVC_RUNTIME_LIBRARY "")
if(MSVC)
    get_target_property(DAL_CPP_MSVC_RUNTIME_LIBRARY dal_cpp MSVC_RUNTIME_LIBRARY)
    if(NOT DAL_CPP_MSVC_RUNTIME_LIBRARY)
        message(FATAL_ERROR "dal_cpp target does not declare an MSVC runtime library")
    endif()
endif()

install(DIRECTORY ${PROJECT_SOURCE_DIR}/dal/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/dal
        FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h"
        PATTERN "spotcallrisk.hpp" EXCLUDE
        PATTERN "conditionalbasketcallrisk.hpp" EXCLUDE
        PATTERN "eigenbridge.hpp" EXCLUDE)

install(TARGETS dal_cpp
        EXPORT DALCppTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

set(DAL_CPP_CONFIG_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/dal-cpp")

configure_package_config_file(
    ${PROJECT_SOURCE_DIR}/cmake/dal-cppConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/dal-cppConfig.cmake
    INSTALL_DESTINATION ${DAL_CPP_CONFIG_INSTALL_DIR})
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/dal-cppConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

install(EXPORT DALCppTargets
        FILE dal-cppTargets.cmake
        NAMESPACE DAL::
        DESTINATION ${DAL_CPP_CONFIG_INSTALL_DIR})
install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/dal-cppConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/dal-cppConfigVersion.cmake
        DESTINATION ${DAL_CPP_CONFIG_INSTALL_DIR})
install(FILES ${PROJECT_SOURCE_DIR}/../LICENSE
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/dal RENAME DAL.txt)
install(FILES ${PROJECT_SOURCE_DIR}/externals/xbyak/COPYRIGHT
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/dal RENAME Xbyak.txt)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(DAL_CPP_BUILD_TESTS)
    include(GoogleTest)

    if(BUILD_SHARED_LIBS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(dal_cpp_hidden_recording_tests test-support/test_hidden_recording.cpp tests/test_main.cpp)
        target_link_libraries(dal_cpp_hidden_recording_tests PRIVATE dal_cpp gtest)
        set_target_properties(dal_cpp_hidden_recording_tests PROPERTIES CXX_VISIBILITY_PRESET hidden)
        dal_apply_platform_options(dal_cpp_hidden_recording_tests)
        gtest_discover_tests(dal_cpp_hidden_recording_tests)
    endif()

    file(GLOB_RECURSE TEST_FILES CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/tests/*.hpp"
        "${PROJECT_SOURCE_DIR}/tests/*.cpp")

    set(DAL_CPP_BCG_WORKSPACE_BOUNDARY_TEST_FILTER
        "MatrixTest.TestCGSolveAndBCGSolveProductionExactWorkspaceConstructionBoundary")
    set(DAL_CPP_BCG_WORKSPACE_BOUNDARY_TEST_SOURCES
        "${PROJECT_SOURCE_DIR}/dal/math/matrix/bcg.cpp"
        "${PROJECT_SOURCE_DIR}/tests/math/matrix/test_bcg.cpp"
        "${PROJECT_SOURCE_DIR}/test-support/bcg_allocation_probe.cpp"
        "${PROJECT_SOURCE_DIR}/tests/test_main.cpp")

    add_executable(dal_cpp_tests ${TEST_FILES})
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i.86)$")
        # Consumers with different ISA flags must share the library's reduction order.
        target_sources(dal_cpp_tests PRIVATE
            "${PROJECT_SOURCE_DIR}/test-support/simdkernels_sse2.cpp"
            "${PROJECT_SOURCE_DIR}/test-support/simdkernels_avx2.cpp")
        set_source_files_properties("${PROJECT_SOURCE_DIR}/test-support/simdkernels_sse2.cpp"
            PROPERTIES COMPILE_OPTIONS "-msse2;-mno-avx;-mno-avx2;-mno-fma")
        set_source_files_properties("${PROJECT_SOURCE_DIR}/test-support/simdkernels_avx2.cpp"
            PROPERTIES COMPILE_OPTIONS "-mavx2")
        target_compile_definitions(dal_cpp_tests PRIVATE DAL_TEST_MIXED_SIMD)
    endif()
    target_link_libraries(dal_cpp_tests PRIVATE dal_cpp gtest gtest_main gmock gmock_main)
    target_include_directories(dal_cpp_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/test-support"
        "${PROJECT_SOURCE_DIR}/externals/rapidjson/include")
    dal_apply_platform_options(dal_cpp_tests)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT MSVC)
        # The fixed-plan Dupire tests instantiate the passive oracle here and
        # compare its rollback bit-for-bit with dupirequotesecondorder.cpp.
        set_property(SOURCE tests/model/test_dupire_quote_second_order.cpp
            APPEND PROPERTY COMPILE_OPTIONS "-ffp-contract=off")
    endif()

    # Instrumented startup and listing can exceed CMake's five-second default.
    gtest_discover_tests(dal_cpp_tests DISCOVERY_TIMEOUT 60)
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/label-qualification-tests.cmake")

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT MSVC AND NOT CMAKE_CROSSCOMPILING)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
            set(DAL_DUPIRE_REPLAY_FMA_SUPPORTED TRUE)
        elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i.86)$")
            include(CheckCXXSourceRuns)
            check_cxx_source_runs(
                "int main() { return __builtin_cpu_supports(\"fma\") ? 0 : 1; }"
                DAL_DUPIRE_REPLAY_FMA_SUPPORTED)
        endif()
        if(DAL_DUPIRE_REPLAY_FMA_SUPPORTED)
            # Check exact scalar snapshots and bounded active replay across different contraction settings.
            add_executable(dal_cpp_dupire_replay_rounding_tests
                "${PROJECT_SOURCE_DIR}/dal/model/dupirerisk.cpp"
                "${PROJECT_SOURCE_DIR}/tests/model/test_dupire_snapshot.cpp"
                "${PROJECT_SOURCE_DIR}/tests/model/test_dupire_risk.cpp")
            target_link_libraries(dal_cpp_dupire_replay_rounding_tests PRIVATE dal_cpp gtest_main)
            dal_apply_platform_options(dal_cpp_dupire_replay_rounding_tests)
            if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
                target_compile_options(dal_cpp_dupire_replay_rounding_tests PRIVATE -ffp-contract=on)
            endif()
            if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i.86)$")
                target_compile_options(dal_cpp_dupire_replay_rounding_tests PRIVATE -mfma)
            endif()
            gtest_discover_tests(dal_cpp_dupire_replay_rounding_tests TEST_PREFIX "dupire_rounding::")
        endif()
    endif()

    # Count libm calls without intercepting exp in the ordinary test executable.
    if(DAL_ENABLE_AAD_JIT AND NOT BUILD_SHARED_LIBS AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
       AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        add_executable(dal_cpp_jit_barrier_tests
            "${PROJECT_SOURCE_DIR}/test-support/test_jit_barrier.cpp"
            "${PROJECT_SOURCE_DIR}/tests/test_main.cpp")
        target_link_libraries(dal_cpp_jit_barrier_tests PRIVATE dal_cpp gtest)
        target_link_options(dal_cpp_jit_barrier_tests PRIVATE "LINKER:--wrap=exp")
        dal_apply_platform_options(dal_cpp_jit_barrier_tests)
        gtest_discover_tests(dal_cpp_jit_barrier_tests)
    endif()

    # Keep the global allocation probe out of the ordinary test executable.
    add_executable(dal_cpp_forward_over_reverse_allocation_tests
        "${PROJECT_SOURCE_DIR}/test-support/test_forward_over_reverse_allocations.cpp"
        "${PROJECT_SOURCE_DIR}/test-support/bcg_allocation_probe.cpp"
        "${PROJECT_SOURCE_DIR}/tests/test_main.cpp")
    target_link_libraries(dal_cpp_forward_over_reverse_allocation_tests PRIVATE dal_cpp gtest)
    dal_apply_platform_options(dal_cpp_forward_over_reverse_allocation_tests)
    gtest_discover_tests(dal_cpp_forward_over_reverse_allocation_tests TEST_PREFIX "forward_over_reverse_allocation::")

    add_executable(dal_cpp_pwl_allocation_tests
        "${PROJECT_SOURCE_DIR}/test-support/test_pwl_allocations.cpp"
        "${PROJECT_SOURCE_DIR}/test-support/bcg_allocation_probe.cpp"
        "${PROJECT_SOURCE_DIR}/tests/test_main.cpp")
    target_link_libraries(dal_cpp_pwl_allocation_tests PRIVATE dal_cpp gtest)
    dal_apply_platform_options(dal_cpp_pwl_allocation_tests)
    gtest_discover_tests(dal_cpp_pwl_allocation_tests TEST_PREFIX "pwl_allocation::")

    add_executable(dal_cpp_schedule_allocation_tests
        "${PROJECT_SOURCE_DIR}/test-support/test_schedule_allocations.cpp"
        "${PROJECT_SOURCE_DIR}/test-support/bcg_allocation_probe.cpp"
        "${PROJECT_SOURCE_DIR}/tests/test_main.cpp")
    target_link_libraries(dal_cpp_schedule_allocation_tests PRIVATE dal_cpp gtest)
    dal_apply_platform_options(dal_cpp_schedule_allocation_tests)
    gtest_discover_tests(dal_cpp_schedule_allocation_tests TEST_PREFIX "schedule_allocation::")

    add_executable(dal_cpp_script_observation_allocation_tests
        "${PROJECT_SOURCE_DIR}/test-support/test_script_observation_allocations.cpp"
        "${PROJECT_SOURCE_DIR}/test-support/bcg_allocation_probe.cpp"
        "${PROJECT_SOURCE_DIR}/tests/test_main.cpp")
    target_link_libraries(dal_cpp_script_observation_allocation_tests PRIVATE dal_cpp gtest)
    target_include_directories(dal_cpp_script_observation_allocation_tests PRIVATE "${PROJECT_SOURCE_DIR}/test-support")
    dal_apply_platform_options(dal_cpp_script_observation_allocation_tests)
    gtest_discover_tests(dal_cpp_script_observation_allocation_tests TEST_PREFIX "script_observation_allocation::")

    add_executable(dal_cpp_bcg_workspace_boundary_tests
        ${DAL_CPP_BCG_WORKSPACE_BOUNDARY_TEST_SOURCES})
    target_compile_definitions(dal_cpp_bcg_workspace_boundary_tests PRIVATE DAL_BCG_WORKSPACE_BOUNDARY_TEST_SEAM)
    target_link_libraries(dal_cpp_bcg_workspace_boundary_tests PRIVATE dal_cpp gtest gtest_main gmock gmock_main)
    dal_apply_platform_options(dal_cpp_bcg_workspace_boundary_tests)
    if(MSVC)
        target_compile_definitions(dal_cpp_bcg_workspace_boundary_tests PRIVATE IS_BASE)
    endif()

    add_test(
        NAME "bcg_workspace_boundary::${DAL_CPP_BCG_WORKSPACE_BOUNDARY_TEST_FILTER}"
        COMMAND dal_cpp_bcg_workspace_boundary_tests
                "--gtest_filter=${DAL_CPP_BCG_WORKSPACE_BOUNDARY_TEST_FILTER}"
                "--gtest_fail_if_no_test_selected")

    add_test(
        NAME "bcg_allocation_boundary::MatrixTest.TestCGSolveAndBCGSolveScaledAlphaAddsNoHeapAllocations"
        COMMAND dal_cpp_bcg_workspace_boundary_tests
                "--gtest_filter=MatrixTest.TestCGSolveAndBCGSolveScaledAlphaAddsNoHeapAllocations"
                "--gtest_fail_if_no_test_selected")

    install(TARGETS dal_cpp_tests
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                        GROUP_READ GROUP_EXECUTE
                        WORLD_READ WORLD_EXECUTE)
endif()

# ---------------------------------------------------------------------------
# Examples and benchmarks
# ---------------------------------------------------------------------------
if(DAL_CPP_BUILD_EXAMPLES OR DAL_CPP_BUILD_BENCHMARKS)
    # Examples and benchmarks reference dal_library - provide compatibility alias
    if(NOT TARGET dal_library)
        add_library(dal_library ALIAS dal_cpp)
    endif()
endif()

if(DAL_CPP_BUILD_EXAMPLES)
    add_subdirectory(${PROJECT_SOURCE_DIR}/examples)
endif()

if(DAL_CPP_BUILD_BENCHMARKS)
    if(PROJECT_IS_TOP_LEVEL)
        enable_testing()
    endif()
    add_subdirectory(${PROJECT_SOURCE_DIR}/benchmarks)
endif()
