add_executable(xccy_mtm_principal xccy_mtm_principal.cpp)
target_link_libraries(xccy_mtm_principal PRIVATE DAL::cpp)
install(TARGETS xccy_mtm_principal RUNTIME DESTINATION bin)
