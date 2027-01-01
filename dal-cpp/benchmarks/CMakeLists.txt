set(DAL_BENCHMARK_TARGETS
    matrix_perf
    script_perf
    tape_perf
    jacobian_perf
    pde_perf
    rng_perf
    interp_perf
    json_perf
    krylov_perf
    banded_perf
    cholesky_perf
    specialfunctions_perf
    black_perf
    iv_brent_perf
    script_mc_perf
    jit_perf
    xccy_perf
    ycinstrument_perf
    curve_calibration_perf
    threadpool_perf
    stacks_perf
    rate_risk_perf
    quote_risk_perf
    xva_perf)

foreach(benchmark_target IN LISTS DAL_BENCHMARK_TARGETS)
    add_subdirectory(${benchmark_target})
    dal_apply_platform_options(${benchmark_target})
endforeach()

if(DAL_CPP_BUILD_NATIVE_COMPARISONS)
    find_package(QuantLib 1.43 EXACT CONFIG REQUIRED)
    add_subdirectory(native_query_comparison)
    dal_apply_platform_options(native_query_comparison)
endif()
