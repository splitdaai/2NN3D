# File I/O needs the host but no window. Never use a real game's data directory.
add_executable(nn3d_storage_test storage.c)
target_link_libraries(nn3d_storage_test PRIVATE nn3d)
target_include_directories(nn3d_storage_test PRIVATE "${PROJECT_SOURCE_DIR}/src/platform")
target_compile_options(nn3d_storage_test PRIVATE ${NN3D_WARNINGS})
if(EMSCRIPTEN)
    # Keep the application's normal MEMFS backend, including under Node.
    add_test(NAME nn3d_storage_session COMMAND nn3d_storage_test session)
else()
    # Linux can redirect SDL's per-user directory into the build tree. Elsewhere
    # give the test its build directory explicitly to avoid changing user data.
    set(storage_root ".")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(storage_root "")
    endif()
    add_test(NAME nn3d_storage_write COMMAND nn3d_storage_test write ${storage_root})
    add_test(NAME nn3d_storage_read COMMAND nn3d_storage_test read ${storage_root})
    set_tests_properties(nn3d_storage_write PROPERTIES FIXTURES_SETUP storage_file)
    set_tests_properties(nn3d_storage_read PROPERTIES FIXTURES_REQUIRED storage_file)
    set_tests_properties(nn3d_storage_write nn3d_storage_read PROPERTIES
        ENVIRONMENT "XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}")
endif()
