add_executable(asset_collateral asset_collateral.cpp)
target_link_libraries(asset_collateral PRIVATE DAL::cpp)
install(TARGETS asset_collateral RUNTIME DESTINATION bin)
