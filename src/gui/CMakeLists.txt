add_executable(PCBAutorouterApp WIN32
    main.cpp
    PcbCanvas.cpp
    LayerColors.cpp
    LayerControlPanel.cpp
    AutorouterDialog.cpp
)

set_target_properties(PCBAutorouterApp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# The GUI is the only part of the project that depends on wxWidgets.
target_link_libraries(PCBAutorouterApp PRIVATE
    AutorouterCore
    wx::core
    wx::base
)
