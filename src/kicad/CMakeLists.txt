add_library(KiCadParser
    Sexp.cpp
    SexpParser.cpp
    KicadPcb.cpp
)

# Add the parent directory (src) to the include path so that headers are
# found as "kicad/Sexp.h", "kicad/KicadPcb.h", etc.
target_include_directories(KiCadParser
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..
)
