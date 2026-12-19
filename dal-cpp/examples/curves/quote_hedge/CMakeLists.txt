add_executable(quote_hedge quote_hedge.cpp)
target_link_libraries(quote_hedge PRIVATE DAL::cpp)
install(TARGETS quote_hedge RUNTIME DESTINATION bin)
