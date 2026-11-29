add_executable(lsmc_second_order lsmc_second_order.cpp)
target_link_libraries(lsmc_second_order PRIVATE DAL::cpp)
install(TARGETS lsmc_second_order RUNTIME DESTINATION bin)
