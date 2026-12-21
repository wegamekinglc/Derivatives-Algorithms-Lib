cmake_minimum_required(VERSION 3.21)
project(aad_jit_study LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    message(FATAL_ERROR "The experimental kernel requires the x86-64 Linux ABI and AVX2")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
foreach(component IN ITEMS DAL_BUILD_PUBLIC DAL_BUILD_PYTHON DAL_BUILD_EXCEL DAL_BUILD_EXCEL_PORTABLE_TESTS
        DAL_CPP_BUILD_TESTS DAL_CPP_BUILD_EXAMPLES)
    set(${component} OFF CACHE BOOL "" FORCE)
endforeach()
set(DAL_CPP_BUILD_BENCHMARKS ON CACHE BOOL "" FORCE)
add_subdirectory("../../.." dal EXCLUDE_FROM_ALL)

include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(adept
    URL https://codeload.github.com/rjhogan/Adept-2/tar.gz/b44ae4974e8983666dc2ec34cf067c527eb58d03
    URL_HASH SHA256=9d6073013785e12582ebee700ac7c73bac8dac50660c3778127a239cc6ce325f
    SOURCE_SUBDIR skip-upstream-build)
FetchContent_Declare(xbyak
    URL https://codeload.github.com/herumi/xbyak/tar.gz/860169b08e8f0f104fd483222659871b4c8e70cd
    URL_HASH SHA256=fda80df3b9c5b978ab771966d7061139cff2b12d99ae33db47437c5874fec54b
    SOURCE_SUBDIR skip-upstream-build)
FetchContent_MakeAvailable(adept xbyak)

add_library(study_flags INTERFACE)
target_compile_options(study_flags INTERFACE -mavx2 -ffp-contract=off)
find_package(OpenMP REQUIRED COMPONENTS CXX)
target_link_libraries(study_flags INTERFACE OpenMP::OpenMP_CXX)
add_library(adept_scalar STATIC "${adept_SOURCE_DIR}/adept/Stack.cpp" "${adept_SOURCE_DIR}/adept/StackStorageOrig.cpp")
target_include_directories(adept_scalar SYSTEM PUBLIC "${adept_SOURCE_DIR}/include")
target_link_libraries(adept_scalar PUBLIC study_flags)
add_library(jit_kernel INTERFACE)
target_include_directories(jit_kernel SYSTEM INTERFACE "${xbyak_SOURCE_DIR}")
target_link_libraries(jit_kernel INTERFACE study_flags)

add_executable(adept_study study.cpp)
target_link_libraries(adept_study PRIVATE adept_scalar)
add_executable(aadet_study study.cpp)
target_compile_definitions(aadet_study PRIVATE STUDY_AADET)
target_link_libraries(aadet_study PRIVATE study_flags DAL::cpp)
add_executable(jit_study study.cpp)
target_compile_definitions(jit_study PRIVATE STUDY_JIT)
target_link_libraries(jit_study PRIVATE jit_kernel)

set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
add_subdirectory("../../externals/googletest" googletest EXCLUDE_FROM_ALL)
add_executable(aadjit_tests test_jit.cpp)
target_link_libraries(aadjit_tests PRIVATE gtest_main adept_scalar jit_kernel DAL::cpp)
enable_testing()
include(GoogleTest)
gtest_discover_tests(aadjit_tests)

add_subdirectory(script)
add_subdirectory(extended)
