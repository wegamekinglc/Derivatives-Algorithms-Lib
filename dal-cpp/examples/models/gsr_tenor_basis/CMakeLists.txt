add_executable(gsr_tenor_basis gsr_tenor_basis.cpp)
target_link_libraries(gsr_tenor_basis PRIVATE DAL::cpp)
install(TARGETS gsr_tenor_basis RUNTIME DESTINATION bin)
