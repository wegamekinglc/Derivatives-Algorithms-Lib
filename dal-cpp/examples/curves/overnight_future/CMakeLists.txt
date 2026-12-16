add_executable(overnight_future overnight_future.cpp)
target_link_libraries(overnight_future PRIVATE DAL::cpp)
install(TARGETS overnight_future RUNTIME DESTINATION bin)
