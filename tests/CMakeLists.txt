# Headless tests need no window, GPU or SDL. The core suite takes a scratch directory.

nn3d_require_image_formats("Engine fixtures" PNM PNG)
if(EMSCRIPTEN)
    # Check the default stack in every Node and browser test in this directory tree.
    add_link_options(-sSTACK_OVERFLOW_CHECK=2)
endif()

# The browser package selector needs no GPU, SDL or compiled WebAssembly.
find_program(NN3D_NODE NAMES node nodejs NO_CMAKE_FIND_ROOT_PATH)
if(NN3D_NODE)
    add_test(NAME nn3d_web_build_test
        COMMAND "${NN3D_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/web_build.mjs")
else()
    message(STATUS "Skipping nn3d_web_build_test because Node.js was not found")
endif()

if(NOT EMSCRIPTEN)
    nn3d_require_image_formats("The native asset compilation test" TGA)
    # Exercise a restricted build alongside the normal decoder in the headless suite.
    add_executable(nn3d_image_formats_test image_formats.c ../third_party/stb_image.c)
    set_source_files_properties(../third_party/stb_image.c PROPERTIES COMPILE_OPTIONS -w)
    nn3d_select_image_formats(nn3d_image_formats_test "BMP;PNM")
    target_include_directories(nn3d_image_formats_test PRIVATE ../third_party)
    target_compile_options(nn3d_image_formats_test PRIVATE ${NN3D_WARNINGS})
    target_link_libraries(nn3d_image_formats_test PRIVATE m)
    add_test(NAME nn3d_image_formats_test COMMAND nn3d_image_formats_test
        "${CMAKE_CURRENT_SOURCE_DIR}/../examples/rover/assets/textures/rover.bmp"
        "${CMAKE_CURRENT_SOURCE_DIR}/gpu/assets/white.ppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/gpu/assets/memory.png")

    add_executable(nn3d_compiled_test compiled.c)
    target_link_libraries(nn3d_compiled_test PRIVATE nn3d_core)
    target_compile_options(nn3d_compiled_test PRIVATE ${NN3D_WARNINGS})
    add_dependencies(nn3d_compiled_test nn3d_asset_source)
    add_test(NAME nn3d_compiled_test COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/test_compile_game.py"
        "$<TARGET_FILE:nn3d_asset_source>" "$<TARGET_FILE:nn3d_compiled_test>")
endif()

if(TARGET nn3d_dogeos_desktop)
    add_executable(nn3d_dogeos_desktop_test test_dogeos_desktop.c)
    target_link_libraries(nn3d_dogeos_desktop_test PRIVATE nn3d_dogeos_desktop)
    target_compile_options(nn3d_dogeos_desktop_test PRIVATE ${NN3D_WARNINGS})
    find_program(NN3D_OPENSSL openssl)
    if(NN3D_NODE AND NN3D_OPENSSL)
        add_test(NAME nn3d_dogeos_desktop_test COMMAND "${NN3D_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/dogeos_desktop.mjs"
            $<TARGET_FILE:nn3d_dogeos_desktop_test> "${NN3D_OPENSSL}")
        set_tests_properties(nn3d_dogeos_desktop_test PROPERTIES TIMEOUT 60)
    else()
        message(STATUS "Skipping desktop HTTPS test (needs Node.js and openssl)")
    endif()
endif()

add_executable(nn3d_core_test
    test_main.c
    test_settings.c
    test_utf8.c
    test_mixer.c
    test_replay.c
    test_perf.c
    test_gpu_schedule.c
    test_quality.c
    test_hud.c
    test_menu.c
    test_shadow.c
    ../src/gfx/render_shadow_tiles.c
    test_render_graph.c
    ../src/gfx/render_graph.c
    test_calibration.c
    ../src/gfx/render_calibration.c
    test_render_samples.c
    test_planar.c
    ../src/gfx/render_planar.c
    test_color.c
    test_appearance.c
    test_daylight.c
    test_light.c
    ../src/gfx/light_tiles.c
    test_indirect.c
    test_frame.c
    test_interpolation.c
    test_scene.c
    test_queue.c
    test_depth.c
    test_scatter.c
    test_timestep.c
    test_input.c
    test_quat.c
    test_ease.c
    test_animation.c
    test_rig.c
    test_camera.c
    test_control.c
    test_vehicle.c
    test_control_replay.c
    test_flight.c
    test_gate.c
    test_physics.c
    test_spatial.c
    test_terrain.c
    test_wheel.c
    test_windsock.c
    test_particle.c
    test_mesh.c
    test_world.c
    test_gltf.c
    test_morph.c
    test_asset_pack.c
    test_ktx.c
)
target_compile_definitions(nn3d_core_test PRIVATE NN3D_TEST_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nn3d_core_test PRIVATE nn3d_core)
target_compile_options(nn3d_core_test PRIVATE ${NN3D_WARNINGS})

# Under Emscripten ctest runs the test with Node. The suites write fixture
# files, so the test alone gets Node's real filesystem. This flag must not
# reach a browser target.
if(EMSCRIPTEN)
    target_link_options(nn3d_core_test PRIVATE -sNODERAWFS=1)
endif()

add_test(NAME nn3d_core_test COMMAND nn3d_core_test ${CMAKE_CURRENT_BINARY_DIR})

if(NN3D_DRAW_TRACE)
    # Use the real scheduler with a deterministic test clock and GPU timer.
    add_executable(nn3d_trace_test test_trace.c ../src/gfx/render_trace.c)
    target_compile_definitions(nn3d_trace_test PRIVATE NN3D_DRAW_TRACE)
    target_compile_options(nn3d_trace_test PRIVATE ${NN3D_WARNINGS})
    target_link_libraries(nn3d_trace_test PRIVATE nn3d_core)
    add_test(NAME nn3d_trace_test COMMAND nn3d_trace_test)
endif()

add_executable(nn3d_jobs_test test_jobs.c)
target_link_libraries(nn3d_jobs_test PRIVATE nn3d_jobs)
target_compile_options(nn3d_jobs_test PRIVATE ${NN3D_WARNINGS})
if(nn3d_jobs_native)
    target_compile_definitions(nn3d_jobs_test PRIVATE NN3D_JOB_THREADS _POSIX_C_SOURCE=200809L)
    target_link_libraries(nn3d_jobs_test PRIVATE Threads::Threads)
endif()
add_test(NAME nn3d_jobs_test COMMAND nn3d_jobs_test)
set_tests_properties(nn3d_jobs_test PROPERTIES TIMEOUT 30)

add_executable(nn3d_dogeos_test test_dogeos.c)
target_link_libraries(nn3d_dogeos_test PRIVATE nn3d_dogeos)
target_compile_options(nn3d_dogeos_test PRIVATE ${NN3D_WARNINGS})
add_test(NAME nn3d_dogeos_test COMMAND nn3d_dogeos_test)

if(EMSCRIPTEN)
    # Keep the reference arithmetic scalar even when mat.c uses SIMD.
    add_executable(nn3d_matrix_test wasm_matrix.c)
    target_link_libraries(nn3d_matrix_test PRIVATE nn3d_core)
    target_compile_options(nn3d_matrix_test PRIVATE ${NN3D_WARNINGS} -ffp-contract=off -mno-simd128)
    add_test(NAME nn3d_matrix_test COMMAND nn3d_matrix_test)

    add_executable(nn3d_dogeos_web_test test_dogeos_web.c)
    target_link_libraries(nn3d_dogeos_web_test PRIVATE nn3d_dogeos_web)
    target_compile_options(nn3d_dogeos_web_test PRIVATE ${NN3D_WARNINGS})
    set(test_host "${CMAKE_CURRENT_SOURCE_DIR}/dogeos_web_host.js")
    target_link_options(nn3d_dogeos_web_test PRIVATE "--js-library=${test_host}")
    set_property(TARGET nn3d_dogeos_web_test APPEND PROPERTY LINK_DEPENDS "${test_host}")
    add_test(NAME nn3d_dogeos_web_test COMMAND nn3d_dogeos_web_test)
endif()

add_executable(nn3d_preferences_test storage/test_preferences.c)
target_link_libraries(nn3d_preferences_test PRIVATE nn3d_core)
target_compile_options(nn3d_preferences_test PRIVATE ${NN3D_WARNINGS})
add_test(NAME nn3d_preferences_test COMMAND nn3d_preferences_test)

# Exercise the platform adapter separately from the core-only policy tests.
add_library(nn3d_preferences_fixture STATIC storage/preferences_host.c
    ../src/platform/preferences.c)
target_include_directories(nn3d_preferences_fixture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/storage")
target_compile_options(nn3d_preferences_fixture PRIVATE ${NN3D_WARNINGS})
target_link_libraries(nn3d_preferences_fixture PUBLIC nn3d_core)
add_executable(nn3d_preferences_adapter_test storage/test_preferences_adapter.c)
target_compile_options(nn3d_preferences_adapter_test PRIVATE ${NN3D_WARNINGS})
target_link_libraries(nn3d_preferences_adapter_test PRIVATE nn3d_preferences_fixture)
add_test(NAME nn3d_preferences_adapter_test COMMAND nn3d_preferences_adapter_test)

# A second public core client plays the checked-in input through a small simulation.
add_executable(nn3d_replay_test replay/driver.c)
target_link_libraries(nn3d_replay_test PRIVATE nn3d_core)
target_compile_options(nn3d_replay_test PRIVATE ${NN3D_WARNINGS} -ffp-contract=off)
if(EMSCRIPTEN)
    target_link_options(nn3d_replay_test PRIVATE -sNODERAWFS=1)
endif()
add_test(NAME nn3d_replay_test COMMAND nn3d_replay_test
    "${CMAKE_CURRENT_SOURCE_DIR}/replay/push-jump.nnrp")

# Replay every tracked OBJ seed and future regression without requiring libFuzzer or Clang.
file(GLOB obj_corpus CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/obj/*.obj")
add_executable(nn3d_obj_corpus_test fuzz/corpus_test.c fuzz/obj_result.c)
target_link_libraries(nn3d_obj_corpus_test PRIVATE nn3d_core)
target_compile_options(nn3d_obj_corpus_test PRIVATE ${NN3D_WARNINGS})
if(EMSCRIPTEN)
    target_link_options(nn3d_obj_corpus_test PRIVATE -sNODERAWFS=1)
endif()
add_test(NAME nn3d_obj_corpus_test COMMAND nn3d_obj_corpus_test ${obj_corpus})

add_executable(nn3d_property_test properties/main.c properties/scene.c
    properties/physics.c properties/math.c)
target_link_libraries(nn3d_property_test PRIVATE nn3d_core)
target_compile_options(nn3d_property_test PRIVATE ${NN3D_WARNINGS} -ffp-contract=off)
# Keep any seed that reveals a defect here so ordinary CTest always replays it.
foreach(seed IN ITEMS 0x13579bdf 0x2468ace1 0xc001d00d)
    add_test(NAME "nn3d_property_${seed}" COMMAND nn3d_property_test ${seed})
endforeach()

add_subdirectory(net)
