# Configure an unmodified target checkout with -DCMAKE_PROJECT_INCLUDE=/.../drive.cmake.
# Register the benchmark after the target has declared its compiler flags and engine.
cmake_minimum_required(VERSION 3.19)
function(nn3d_add_orbit_drive)
    add_executable(orbit_drive EXCLUDE_FROM_ALL "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/drive.c")
    target_link_libraries(orbit_drive PRIVATE nn3d_main)
    target_compile_options(orbit_drive PRIVATE ${NN3D_WARNINGS})
endfunction()
cmake_language(DEFER CALL nn3d_add_orbit_drive)
