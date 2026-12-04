add_executable(pde_second_order pde_second_order.cpp)
target_link_libraries(pde_second_order PRIVATE DAL::cpp)
install(TARGETS pde_second_order RUNTIME DESTINATION bin)
