file(GLOB_RECURSE TAPE_PERF_FILES CONFIGURE_DEPENDS "*.hpp" "*.cpp")

add_executable(tape_perf ${TAPE_PERF_FILES})
target_link_libraries(tape_perf dal_library)
target_include_directories(tape_perf PRIVATE "${PROJECT_SOURCE_DIR}/test-support")

set(DAL_CPP_XAD_BENCHMARK_SOURCE "" CACHE PATH "Optional clean XAD v1.8.0 checkout for tape_perf")
if(DAL_CPP_XAD_BENCHMARK_SOURCE)
    find_package(Git REQUIRED)
    set(xad_commit 52d5513513286d67be081761761a2363060e5cd1)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${DAL_CPP_XAD_BENCHMARK_SOURCE}" rev-parse HEAD
        OUTPUT_VARIABLE xad_head OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE xad_revision_status)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${DAL_CPP_XAD_BENCHMARK_SOURCE}" status --porcelain
        OUTPUT_VARIABLE xad_edits RESULT_VARIABLE xad_edit_status)
    if(NOT xad_revision_status EQUAL 0 OR NOT xad_edit_status EQUAL 0
       OR NOT xad_head STREQUAL xad_commit OR xad_edits)
        message(FATAL_ERROR "The second-order comparison requires a clean XAD v1.8.0 checkout at ${xad_commit}")
    endif()
    set(XAD_ENABLE_TESTS OFF)
    add_subdirectory("${DAL_CPP_XAD_BENCHMARK_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/xad" EXCLUDE_FROM_ALL)
    target_compile_definitions(tape_perf PRIVATE DAL_TAPE_PERF_WITH_XAD)
    target_link_libraries(tape_perf xad)
    add_test(NAME tape_perf_first_order COMMAND tape_perf --first-order)
    set_tests_properties(tape_perf_first_order PROPERTIES LABELS "benchmark")
endif()

if(MSVC)
else()
    target_link_libraries(tape_perf pthread)
endif()

if(NOT DAL_CPP_XAD_BENCHMARK_SOURCE)
    install(TARGETS tape_perf
            RUNTIME DESTINATION bin
            PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endif()

add_test(NAME tape_perf COMMAND tape_perf)
set_tests_properties(tape_perf PROPERTIES LABELS "benchmark")
add_test(NAME tape_perf_mc_second_order COMMAND tape_perf --financial-mc-curvature --case spot)
set_tests_properties(tape_perf_mc_second_order PROPERTIES LABELS "benchmark")
add_test(NAME tape_perf_second_order_greeks COMMAND tape_perf --second-order-greeks --verify-only)
set_tests_properties(tape_perf_second_order_greeks PROPERTIES LABELS "benchmark")
