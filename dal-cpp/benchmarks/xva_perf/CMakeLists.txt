file(GLOB_RECURSE XVA_PERF_FILES CONFIGURE_DEPENDS "*.hpp" "*.cpp")

add_executable(xva_perf ${XVA_PERF_FILES})

target_link_libraries(xva_perf dal_library)

if(NOT MSVC)
    target_link_libraries(xva_perf pthread)
endif()

install(TARGETS xva_perf
        RUNTIME DESTINATION bin
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                    GROUP_READ GROUP_EXECUTE
                    WORLD_READ WORLD_EXECUTE)

add_test(NAME xva_perf COMMAND xva_perf)
set_tests_properties(xva_perf PROPERTIES LABELS "benchmark")
