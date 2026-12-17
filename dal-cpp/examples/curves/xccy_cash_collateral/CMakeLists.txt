add_executable(xccy_cash_collateral xccy_cash_collateral.cpp)
target_link_libraries(xccy_cash_collateral PRIVATE DAL::cpp)
install(TARGETS xccy_cash_collateral RUNTIME DESTINATION bin)
