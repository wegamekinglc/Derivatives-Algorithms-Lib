add_executable(strict_curve_routing strict_curve_routing.cpp)
target_link_libraries(strict_curve_routing PRIVATE DAL::cpp)
install(TARGETS strict_curve_routing RUNTIME DESTINATION bin)
