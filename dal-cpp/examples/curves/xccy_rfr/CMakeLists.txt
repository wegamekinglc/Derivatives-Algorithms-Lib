add_executable(xccy_rfr xccy_rfr.cpp)
target_link_libraries(xccy_rfr PRIVATE DAL::cpp)
install(TARGETS xccy_rfr RUNTIME DESTINATION bin)
