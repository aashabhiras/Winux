set(UX_CLI_SOURCES
    src/main.cpp
)

if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/res/ux-agent.bin")
    list(APPEND UX_CLI_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/res/ux_agent.rc")
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/res/ux_agent.rc"
        PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/res/ux-agent.bin")
    set(UX_HAS_EMBEDDED_AGENT ON)
else()
    set(UX_HAS_EMBEDDED_AGENT OFF)
endif()

add_executable(ux_cli ${UX_CLI_SOURCES})
set_target_properties(ux_cli PROPERTIES OUTPUT_NAME "ux")
if(UX_HAS_EMBEDDED_AGENT)
    target_compile_definitions(ux_cli PRIVATE UX_HAS_EMBEDDED_AGENT=1)
endif()
target_link_libraries(ux_cli PRIVATE
    ux_core
    ux_builtins
    ux_win32
    ws2_32
    bcrypt
    ole32
    advapi32
)
ux_apply_compiler_flags(ux_cli)
