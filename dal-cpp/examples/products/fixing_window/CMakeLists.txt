add_executable(fixing_window fixing_window.cpp)
target_link_libraries(fixing_window PRIVATE DAL::cpp)
install(TARGETS fixing_window RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
