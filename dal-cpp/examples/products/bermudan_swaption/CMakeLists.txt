add_executable(bermudan_swaption bermudan_swaption.cpp)
target_link_libraries(bermudan_swaption PRIVATE DAL::cpp)
install(TARGETS bermudan_swaption RUNTIME DESTINATION bin)
