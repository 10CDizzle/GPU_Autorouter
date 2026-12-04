# Core routing logic and board model. Plain C++17: no wxWidgets dependency,
# so it can be shared by the GUI, the tests and (later) CUDA code.
add_library(AutorouterCore
    Geometry.cpp
    PcbData.cpp
    Json.cpp
    PcbParser.cpp
    RoutingTypes.cpp
    RoutingGrid.cpp
    PathSearch.cpp
    GridRouter.cpp
    BoardCheck.cpp
    SvgExport.cpp
    AutorouterCore.cpp
)

# Headers are included as "core/PcbData.h" etc.
target_include_directories(AutorouterCore PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/..
)

# The KiCad s-expression reader is an implementation detail of the parser.
target_link_libraries(AutorouterCore PRIVATE KiCadParser)
