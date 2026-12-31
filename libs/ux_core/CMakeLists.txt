add_library(ux_core STATIC
    src/version.cpp
    src/utf.cpp
    src/exit.cpp
    src/path.cpp
    src/lexer.cpp
    src/router.cpp
    src/io.cpp
    src/rpc.cpp
)
target_include_directories(ux_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
ux_apply_compiler_flags(ux_core)
if(WIN32)
    target_link_libraries(ux_core PUBLIC kernel32)
endif()
