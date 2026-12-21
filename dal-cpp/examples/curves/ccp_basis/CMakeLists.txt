add_executable(ccp_basis ccp_basis.cpp)
target_link_libraries(ccp_basis PRIVATE DAL::cpp)
install(TARGETS ccp_basis RUNTIME DESTINATION bin)
