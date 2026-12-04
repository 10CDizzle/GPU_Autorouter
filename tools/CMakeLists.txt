# Command-line tools built on the core library (no wxWidgets).
add_executable(RouteBoard RouteBoard.cpp)
target_link_libraries(RouteBoard PRIVATE AutorouterCore)
set_target_properties(RouteBoard PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
