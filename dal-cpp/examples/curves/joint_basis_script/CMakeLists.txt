add_executable(joint_basis_script joint_basis_script.cpp)
target_link_libraries(joint_basis_script PRIVATE DAL::cpp)
install(TARGETS joint_basis_script RUNTIME DESTINATION bin)
