# Unit and regression tests. These link only the core libraries and Catch2:
# no wxWidgets, which also guards that the core stays wx-free.
add_executable(AutorouterTests
    TestMain.cpp
    TestBoards.cpp
    SexpParserTests.cpp
    GeometryTests.cpp
    PcbParserTests.cpp
    BoardRegressionTests.cpp
    RoutingTests.cpp
    BoardCheckTests.cpp
    JsonTests.cpp
    CudaSearchTests.cpp
    SearchBoundTests.cpp
    KeepRoutingTests.cpp
    PourTests.cpp
    WriterTests.cpp
)

# Absolute path of the sample boards, so tests run from any directory.
target_compile_definitions(AutorouterTests PRIVATE
    PCB_FILES_PATH="${CMAKE_CURRENT_SOURCE_DIR}/pcb_files"
)

target_link_libraries(AutorouterTests PRIVATE
    AutorouterCore
    KiCadParser      # SexpParserTests use the s-expression reader directly
    Catch2::Catch2
)

add_test(NAME AutorouterTests COMMAND AutorouterTests)
