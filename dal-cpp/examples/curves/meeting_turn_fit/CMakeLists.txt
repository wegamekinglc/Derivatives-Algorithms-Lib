add_executable(meeting_turn_fit meeting_turn_fit.cpp)
target_link_libraries(meeting_turn_fit PRIVATE DAL::cpp)
install(TARGETS meeting_turn_fit RUNTIME DESTINATION bin)
