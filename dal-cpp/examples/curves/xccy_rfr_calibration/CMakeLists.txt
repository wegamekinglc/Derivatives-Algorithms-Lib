add_executable(xccy_rfr_calibration xccy_rfr_calibration.cpp)
target_link_libraries(xccy_rfr_calibration PRIVATE DAL::cpp)
install(TARGETS xccy_rfr_calibration RUNTIME DESTINATION bin)
