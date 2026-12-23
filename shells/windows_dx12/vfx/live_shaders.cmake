include_guard(GLOBAL)

function(nova_add_live_vfx_shaders target)
    if(NOT TARGET nova_live_vfx_shaders)
        find_program(NOVA_LIVE_VFX_DXC NAMES dxc.exe
            HINTS "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64"
            "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/10.0.22621.0/x64"
            REQUIRED)
        set(_src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/live_burst.hlsl")
        set(_out "${CMAKE_CURRENT_BINARY_DIR}/live_vfx_shaders")
        file(MAKE_DIRECTORY "${_out}")
        foreach(_entry IN ITEMS "simulate:cs" "position:vs" "shade:ps" "simulateHistory:cs")
            string(REPLACE ":" ";" _pair "${_entry}")
            list(GET _pair 0 _name)
            list(GET _pair 1 _stage)
            set(_symbol "${_stage}")
            if(_name STREQUAL "simulateHistory")
                set(_symbol "history")
            endif()
            set(_header "${_out}/live_vfx_${_symbol}.inc")
            add_custom_command(OUTPUT "${_header}" DEPENDS "${_src}" "${NOVA_LIVE_VFX_DXC}"
                COMMAND "${NOVA_LIVE_VFX_DXC}" -WX -O3 -T "${_stage}_6_0" -E "${_name}"
                        -Fh "${_header}" -Vn "kLiveVfx_${_symbol}" "${_src}" VERBATIM)
            list(APPEND _headers "${_header}")
        endforeach()
        add_custom_target(nova_live_vfx_shaders DEPENDS ${_headers})
        set_property(TARGET nova_live_vfx_shaders PROPERTY NOVA_INCLUDE_DIR "${_out}")
    endif()
    add_dependencies(${target} nova_live_vfx_shaders)
    get_target_property(_dir nova_live_vfx_shaders NOVA_INCLUDE_DIR)
    target_include_directories(${target} PRIVATE "${_dir}")
endfunction()
