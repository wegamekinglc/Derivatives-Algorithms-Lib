add_executable(pde_second_order pde_second_order.cpp)
target_link_libraries(pde_second_order PRIVATE DAL::cpp)
install(TARGETS pde_second_order RUNTIME DESTINATION bin)

add_test(NAME pde_second_order_wide COMMAND pde_second_order --wide)
add_test(NAME pde_second_order_refined COMMAND pde_second_order --refined)
set_tests_properties(pde_second_order_wide pde_second_order_refined PROPERTIES
    LABELS examples
    TIMEOUT 30)
set_tests_properties(pde_second_order_wide PROPERTIES
    FAIL_REGULAR_EXPRESSION "1281 fixed log-moneyness nodes|800 time intervals")
set_tests_properties(pde_second_order_refined PROPERTIES
    FAIL_REGULAR_EXPRESSION "1281 fixed log-moneyness nodes|200 time intervals")
