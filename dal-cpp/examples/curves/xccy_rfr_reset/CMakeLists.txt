add_executable(xccy_rfr_reset xccy_rfr_reset.cpp)
target_link_libraries(xccy_rfr_reset PRIVATE DAL::cpp)
install(TARGETS xccy_rfr_reset RUNTIME DESTINATION bin)
