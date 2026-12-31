add_executable(ux_wsl_agent
    src/main.cpp
)
set_target_properties(ux_wsl_agent PROPERTIES OUTPUT_NAME "ux-agent")
target_link_libraries(ux_wsl_agent PRIVATE
    ux_core
    pthread
    util
)
ux_apply_compiler_flags(ux_wsl_agent)
