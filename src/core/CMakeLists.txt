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
    PcbWriter.cpp
    AutorouterCore.cpp
)

# Headers are included as "core/PcbData.h" etc.
target_include_directories(AutorouterCore PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/..
)

# The KiCad s-expression reader is an implementation detail of the parser.
target_link_libraries(AutorouterCore PRIVATE KiCadParser)

# GPU path search, when the CUDA toolkit was found (see the top-level CMakeLists).
if(CUDAToolkit_FOUND)
    target_sources(AutorouterCore PRIVATE CudaSearch.cu)
    target_compile_definitions(AutorouterCore PRIVATE AUTOROUTER_HAS_CUDA)
    target_link_libraries(AutorouterCore PRIVATE CUDA::cudart_static)
    target_compile_options(AutorouterCore PRIVATE $<$<COMPILE_LANGUAGE:CUDA>:--expt-relaxed-constexpr>)
    # cudart_static asks for the static CRT; everything else uses the DLL CRT.
    if(MSVC)
        target_link_options(AutorouterCore INTERFACE /NODEFAULTLIB:LIBCMT)
    endif()
endif()
