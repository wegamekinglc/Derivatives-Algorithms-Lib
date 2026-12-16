add_executable(ois_trade_script ois_trade_script.cpp)
target_link_libraries(ois_trade_script PRIVATE DAL::cpp)
install(TARGETS ois_trade_script RUNTIME DESTINATION bin)
