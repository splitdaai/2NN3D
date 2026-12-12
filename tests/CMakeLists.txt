# Headless tests: they link only nn3d_core, so they need no window, no GPU,
# and no SDL. The argument is a scratch directory for generated fixtures.

add_executable(nn3d_core_test
    test_main.c
    test_replay.c
    test_perf.c
    test_hud.c
    test_shadow.c
    test_frame.c
    test_interpolation.c
    test_scene.c
    test_timestep.c
    test_input.c
    test_quat.c
    test_camera.c
    test_control.c
    test_physics.c
    test_terrain.c
    test_particle.c
    test_mesh.c
)
target_link_libraries(nn3d_core_test PRIVATE nn3d_core)
target_compile_options(nn3d_core_test PRIVATE ${NN3D_WARNINGS})

# Under Emscripten ctest runs the test with Node. The suites write fixture
# files, so the test alone gets Node's real filesystem. This flag must not
# reach a browser target.
if(EMSCRIPTEN)
    target_link_options(nn3d_core_test PRIVATE -sNODERAWFS=1)
endif()

add_test(NAME nn3d_core_test COMMAND nn3d_core_test ${CMAKE_CURRENT_BINARY_DIR})
if(NN3D_PIPELINE)
    add_executable(nn3d_pipeline_test road/headless.c)
    target_link_libraries(nn3d_pipeline_test PRIVATE nn3d_core)
    target_compile_options(nn3d_pipeline_test PRIVATE ${NN3D_WARNINGS})
    if(EMSCRIPTEN)
        target_link_options(nn3d_pipeline_test PRIVATE -sNODERAWFS=1 -sSTACK_SIZE=1048576)
    endif()
    add_test(NAME nn3d_pipeline_test COMMAND nn3d_pipeline_test
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/assets/road")
endif()

# The example's data reader also runs without SDL or a GPU.
if(NN3D_BUILD_EXAMPLES)
    set(rover_source "${PROJECT_SOURCE_DIR}/examples/rover")
    add_executable(rover_course_test "${rover_source}/test_course.c" "${rover_source}/course.c")
    target_link_libraries(rover_course_test PRIVATE nn3d_core)
    target_compile_options(rover_course_test PRIVATE ${NN3D_WARNINGS})
    if(EMSCRIPTEN)
        target_link_options(rover_course_test PRIVATE -sNODERAWFS=1)
    endif()
    add_test(NAME rover_course_test COMMAND rover_course_test
        "${CMAKE_CURRENT_BINARY_DIR}/course-fixture.txt" "${rover_source}/assets/course.txt")
endif()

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
