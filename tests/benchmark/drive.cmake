# Configure an unmodified target checkout with -DCMAKE_PROJECT_INCLUDE=/.../drive.cmake.
# Register the benchmark after the target has declared its compiler flags and engine.
cmake_minimum_required(VERSION 3.19)
function(nn3d_add_orbit_drive)
    add_executable(orbit_drive EXCLUDE_FROM_ALL "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/drive.c")
    if(EMSCRIPTEN)
        target_link_libraries(orbit_drive PRIVATE nn3d)
        set_target_properties(orbit_drive PROPERTIES SUFFIX ".mjs")
        target_link_options(orbit_drive PRIVATE --no-entry -sMODULARIZE=1 -sEXPORT_ES6=1
            -sEXPORTED_RUNTIME_METHODS=FS -sENVIRONMENT=web -sEXPORTED_FUNCTIONS=_game_destroy)
    else()
        target_link_libraries(orbit_drive PRIVATE nn3d_main)
    endif()
    target_compile_options(orbit_drive PRIVATE ${NN3D_WARNINGS})
endfunction()
cmake_language(DEFER CALL nn3d_add_orbit_drive)
