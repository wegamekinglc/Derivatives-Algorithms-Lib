add_executable(valuation_lab_public main.cpp pricing.cpp scenarios.cpp delivery.cpp assets.cpp)
target_link_libraries(valuation_lab_public PRIVATE DAL::public)
install(TARGETS valuation_lab_public RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
