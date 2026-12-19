add_executable(meeting_turns meeting_turns.cpp)
target_link_libraries(meeting_turns PRIVATE DAL::cpp)
install(TARGETS meeting_turns RUNTIME DESTINATION bin)
