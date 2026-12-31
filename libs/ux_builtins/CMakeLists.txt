add_library(ux_builtins STATIC
    src/registry.cpp
    src/cmd_text.cpp
    src/cmd_fs.cpp
    src/cmd_micro.cpp
    src/cmd_pipe.cpp
)
target_include_directories(ux_builtins PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(ux_builtins PUBLIC ux_core kernel32 advapi32 bcrypt)
ux_apply_compiler_flags(ux_builtins)
