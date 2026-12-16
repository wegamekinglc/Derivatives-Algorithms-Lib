add_executable(overnight_convexity overnight_convexity.cpp)
target_link_libraries(overnight_convexity PRIVATE DAL::cpp)
install(TARGETS overnight_convexity RUNTIME DESTINATION bin)
