add_library(ux_win32 STATIC
    src/registry.cpp
    src/cmd_proc.cpp
    src/cmd_sys.cpp
    src/cmd_net.cpp
    src/cmd_desktop.cpp
)
target_include_directories(ux_win32 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(ux_win32 PUBLIC
    ux_core
    kernel32
    iphlpapi
    ws2_32
    shell32
    user32
    advapi32
    ntdll
    psapi
)
ux_apply_compiler_flags(ux_win32)
