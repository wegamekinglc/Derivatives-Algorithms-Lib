file(GLOB_RECURSE SCRIPT_MC_PERF_FILES CONFIGURE_DEPENDS "*.hpp" "*.cpp")

add_executable(script_mc_perf ${SCRIPT_MC_PERF_FILES})

target_link_libraries(script_mc_perf dal_library)
target_include_directories(script_mc_perf PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../externals/rapidjson/include")


if(MSVC)
else()
    target_link_libraries(script_mc_perf pthread)
endif()

install(TARGETS script_mc_perf
        RUNTIME DESTINATION bin
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
        )

add_test(NAME script_mc_perf COMMAND script_mc_perf)
set_tests_properties(script_mc_perf PROPERTIES LABELS "benchmark")
add_test(NAME script_mc_compiled_soa_profile COMMAND script_mc_perf --compiled-soa weekly 32 65 1 steady)
set_tests_properties(script_mc_compiled_soa_profile PROPERTIES LABELS "benchmark")
add_test(NAME script_mc_market_iv_local_vol COMMAND script_mc_perf --market-iv-local-vol small prepare 64)
set_tests_properties(script_mc_market_iv_local_vol PROPERTIES LABELS "benchmark")
add_test(NAME script_mc_market_iv_monthly COMMAND script_mc_perf --market-iv-local-vol monthly-asian steady 64)
add_test(NAME script_mc_market_iv_flat_pair COMMAND script_mc_perf --market-iv-local-vol flat-pair steady 64)
set_tests_properties(script_mc_market_iv_monthly script_mc_market_iv_flat_pair PROPERTIES LABELS "benchmark")
add_test(NAME script_mc_market_iv_portfolio_refit_singleton COMMAND script_mc_perf --market-iv-portfolio-refit singleton shared)
add_test(NAME script_mc_market_iv_portfolio_refit_multiple COMMAND script_mc_perf --market-iv-portfolio-refit multiple shared)
set_tests_properties(script_mc_market_iv_portfolio_refit_singleton script_mc_market_iv_portfolio_refit_multiple PROPERTIES LABELS "benchmark")
