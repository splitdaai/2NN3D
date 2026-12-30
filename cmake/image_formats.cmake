set(NN3D_IMAGE_FORMATS ALL CACHE STRING "Image decoders to keep (ALL, NONE or a CMake list)")

function(nn3d_select_image_formats target formats)
    set(supported BMP GIF HDR JPEG PNG PNM PSD TGA)
    if(formats STREQUAL "ALL")
        set_property(TARGET ${target} PROPERTY NN3D_IMAGE_FORMATS "${supported}")
        return()
    endif()

    # Compiled meshes and RGBA images need inflate even when the PNG decoder is absent.
    target_compile_definitions(${target} PRIVATE STBI_SUPPORT_ZLIB)
    if(formats STREQUAL "NONE")
        set_property(TARGET ${target} PROPERTY NN3D_IMAGE_FORMATS "")
        target_compile_definitions(${target} PRIVATE STBI_ONLY_ZLIB)
        return()
    endif()
    if(formats STREQUAL "")
        message(FATAL_ERROR "Empty NN3D_IMAGE_FORMATS. Use NONE to omit all image decoders.")
    endif()

    set_property(TARGET ${target} PROPERTY NN3D_IMAGE_FORMATS "${formats}")
    foreach(format IN LISTS formats)
        if(NOT format IN_LIST supported)
            message(FATAL_ERROR
                "Unknown NN3D_IMAGE_FORMATS entry '${format}'. Choose from ${supported}")
        endif()
        target_compile_definitions(${target} PRIVATE STBI_ONLY_${format})
    endforeach()
endfunction()

# Check the linked engine's selection even if the game lives in a parent directory.
function(nn3d_require_image_formats consumer)
    get_target_property(formats nn3d_stb NN3D_IMAGE_FORMATS)
    foreach(format IN LISTS ARGN)
        if(NOT format IN_LIST formats)
            message(FATAL_ERROR "${consumer} requires ${format} in NN3D_IMAGE_FORMATS")
        endif()
    endforeach()
endfunction()
