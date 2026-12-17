add_executable(xccy_cash_switch xccy_cash_switch.cpp)
target_link_libraries(xccy_cash_switch PRIVATE DAL::cpp)
install(TARGETS xccy_cash_switch RUNTIME DESTINATION bin)
