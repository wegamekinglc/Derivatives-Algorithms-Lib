add_executable(rate_portfolio_pnl rate_portfolio_pnl.cpp)
target_link_libraries(rate_portfolio_pnl PRIVATE DAL::cpp)
install(TARGETS rate_portfolio_pnl RUNTIME DESTINATION bin)
