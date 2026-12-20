# The excelwriter example needs MSVC's #import COM support plus the Microsoft
# Office type libraries on the build machine (see excelimport.hpp). Detect
# them; users may also pass the OFFICE_* paths explicitly as cache variables.
set(DAL_HAS_EXCEL OFF)
if(WIN32 AND MSVC)
    set(_OFFICE_SEARCH_PATHS
        "C:/Program Files/Microsoft Office/root/VFS/ProgramFilesCommonX86/Microsoft Shared/OFFICE16"
        "C:/Program Files (x86)/Common Files/microsoft shared/OFFICE16"
        "C:/Program Files/Common Files/Microsoft Shared/OFFICE16")
    set(_VBA_SEARCH_PATHS
        "C:/Program Files/Microsoft Office/root/VFS/ProgramFilesCommonX86/Microsoft Shared/VBA/VBA6"
        "C:/Program Files (x86)/Common Files/microsoft shared/VBA/VBA6"
        "C:/Program Files/Common Files/Microsoft Shared/VBA/VBA6")
    set(_EXCEL_SEARCH_PATHS
        "C:/Program Files/Microsoft Office/root/Office16"
        "C:/Program Files (x86)/Microsoft Office/Office16"
        "C:/Program Files/Microsoft Office/Office16")
    find_file(OFFICE_MSO_DLL NAMES "MSO.DLL" PATHS ${_OFFICE_SEARCH_PATHS} NO_DEFAULT_PATH)
    find_file(OFFICE_VBE_OLB NAMES "VBE6EXT.OLB" PATHS ${_VBA_SEARCH_PATHS} NO_DEFAULT_PATH)
    find_file(OFFICE_EXCEL_EXE NAMES "EXCEL.EXE" PATHS ${_EXCEL_SEARCH_PATHS} NO_DEFAULT_PATH)
    if(OFFICE_MSO_DLL AND OFFICE_VBE_OLB AND OFFICE_EXCEL_EXE)
        set(DAL_HAS_EXCEL ON)
        message(STATUS "Office found - excelwriter example enabled")
    else()
        message(STATUS "Office not found - excelwriter example skipped")
    endif()
endif()

add_subdirectory(products)
add_subdirectory(curves)
add_subdirectory(models)
add_subdirectory(methods)

# Keep FP-contraction policy consistent with the library, tests, and benchmarks
# (see dal_apply_platform_options in cmake/Platform.cmake).
set(DAL_EXAMPLE_TARGETS
    aad
    aad_operators
    aad_financial
    aad_second_order
    lsmc_second_order
    pde_second_order
    digital
    concurrency
    curve_calibration
    compounded_ois
    ois_trade_script
    euribor3m_curve
    interpolate_curve
    joint_multi_curve_calibration
    joint_basis_script
    nanoql_multi_curve
    overnight_future
    overnight_convexity
    quote_risk
    strict_curve_routing
    term_projection_keys
    meeting_turns
    meeting_turn_fit
    rate_portfolio_pnl
    ccp_basis
    quote_hedge
    asset_collateral
    xccy_cash_collateral
    xccy_cash_switch
    xccy_rfr
    xccy_rfr_reset
    xccy_rfr_calibration
    xccy_curve_calibration
    xccy_mtm_calibration
    xccy_mtm_principal
    xccy_reset_pricing
    american_put_mc
    average_option_script
    basket_mc
    fixing_window
    bermudan_swaption
    european_mc
    european_fd
    early_exercise_pde_risk
    european_aad_fd
    fix_mc
    gsr_swap_swaption
    gsr_slv_calibration
    gsr_tenor_basis
    dal_hybrid_script_example
    dal_market_iv_local_vol_example
    dupire_quote_second_order
    snowball
    sobol
    script
    script_tree
    dal_script_settings_example
    underdetermined
    uoc
    vanilla
    yield_curve_jacobian)

if(DAL_HAS_EXCEL)
    list(APPEND DAL_EXAMPLE_TARGETS excelwriter)
endif()

# Register examples as CTest smoke tests so CI exercises them at runtime, not
# only at compile time (commit 05cd72c0 fixed a compile-clean example that
# aborted at runtime). An example joins the "examples" label only when it is
# self-contained: exits 0 in well under 30 s with no input files, no network,
# and no file outputs. The uoc smoke test uses fewer paths than its standalone
# default; its full-scale run takes about six minutes with coverage enabled.
# Exclusions:
#   european_mc - ~35 s runtime; runs under "examples_slow", kept out of CI
#   excelwriter - drives a live Excel COM instance (Windows/MSVC only)
set(DAL_EXAMPLE_SLOW_TARGETS european_mc)
set(DAL_EXAMPLE_UNREGISTERED_TARGETS excelwriter)

foreach(example_target IN LISTS DAL_EXAMPLE_TARGETS)
    dal_apply_platform_options(${example_target})
    if(example_target IN_LIST DAL_EXAMPLE_UNREGISTERED_TARGETS)
        continue()
    endif()
    if(example_target IN_LIST DAL_EXAMPLE_SLOW_TARGETS)
        set(example_label examples_slow)
    else()
        set(example_label examples)
    endif()
    set(example_test_name ${example_target})
    if(example_target STREQUAL "dal_script_settings_example")
        set(example_test_name ScriptSettingsExample)
    elseif(example_target STREQUAL "dal_hybrid_script_example")
        set(example_test_name HybridScriptExample)
    endif()
    if(example_target STREQUAL "uoc")
        add_test(NAME uoc COMMAND uoc 2048)
        set_tests_properties(uoc PROPERTIES TIMEOUT 60)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME uoc_output
                COMMAND ${CMAKE_COMMAND} -E env "UOC_BINARY=$<TARGET_FILE:uoc>"
                    ${CMAKE_COMMAND} "-DUOC_PYTHON=${Python3_EXECUTABLE}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/products/uoc/test_uoc_output.cmake")
            set_tests_properties(uoc_output PROPERTIES LABELS examples TIMEOUT 60)
        endif()
        add_test(NAME uoc_rejects_zero COMMAND uoc 0)
        add_test(NAME uoc_rejects_invalid COMMAND uoc bad)
        add_test(NAME uoc_rejects_overflow COMMAND uoc 2147483648)
        add_test(NAME uoc_rejects_extra_args COMMAND uoc 32768 extra)
        set_tests_properties(
            uoc_rejects_zero uoc_rejects_invalid uoc_rejects_overflow uoc_rejects_extra_args
            PROPERTIES LABELS examples WILL_FAIL TRUE TIMEOUT 5)
    else()
        add_test(NAME ${example_test_name} COMMAND ${example_target})
    endif()
    set_tests_properties(${example_test_name} PROPERTIES LABELS ${example_label})
endforeach()

add_test(NAME aad_explicit_aadet COMMAND aad)
set_tests_properties(aad_explicit_aadet PROPERTIES LABELS examples ENVIRONMENT "DAL_AAD_ENGINE=AADET"
    FAIL_REGULAR_EXPRESSION "Native AAD \\(JIT\\)")

add_test(NAME american_put_mc_compare COMMAND american_put_mc --compare)
set_tests_properties(american_put_mc_compare PROPERTIES LABELS examples TIMEOUT 60)
