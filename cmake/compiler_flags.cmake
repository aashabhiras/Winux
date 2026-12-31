function(ux_apply_compiler_flags target_name)
    target_compile_features(${target_name} PUBLIC cxx_std_20)
    set_target_properties(${target_name} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )

    if(MSVC)
        target_compile_options(${target_name} PRIVATE
            /W4
            /WX
            /permissive-
            /utf-8
            /Zc:__cplusplus
        )
        target_compile_definitions(${target_name} PUBLIC
            WIN32_LEAN_AND_MEAN
            NOMINMAX
            UNICODE
            _UNICODE
        )
    else()
        target_compile_options(${target_name} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
        target_link_options(${target_name} PRIVATE $<$<CONFIG:Release>:-s>)
        if(WIN32)
            target_compile_definitions(${target_name} PUBLIC
                WIN32_LEAN_AND_MEAN
                NOMINMAX
                UNICODE
                _UNICODE
            )
        endif()
    endif()
endfunction()
