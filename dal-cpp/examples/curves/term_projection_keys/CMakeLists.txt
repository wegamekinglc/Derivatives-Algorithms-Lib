add_executable(term_projection_keys term_projection_keys.cpp)
target_link_libraries(term_projection_keys PRIVATE DAL::cpp)
install(TARGETS term_projection_keys RUNTIME DESTINATION bin)
