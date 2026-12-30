set(route "${CMAKE_CURRENT_SOURCE_DIR}/assets/route.txt")

# Use the same pilot, route loader and wind response in native and Node checks.
if(NN3D_BUILD_TESTS)
    add_executable(spaceship_pilot_test tests/test_pilot.c pilot.c view.c wind.c)
    add_executable(spaceship_course_test tests/test_course.c route.c)
    add_executable(spaceship_windsock_test tests/test_wind.c wind.c)
    add_executable(spaceship_session_test tests/test_session.c tests/multiplayer.c
        tests/multiplayer_link.c tests/rewind.c pilot.c route.c)
    foreach(check IN ITEMS spaceship_pilot_test spaceship_course_test spaceship_windsock_test
                           spaceship_session_test)
        target_include_directories(${check} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_link_libraries(${check} PRIVATE nn3d_core)
        target_compile_options(${check} PRIVATE ${NN3D_WARNINGS} -ffp-contract=off)
        if(EMSCRIPTEN)
            target_link_options(${check} PRIVATE -sSTACK_OVERFLOW_CHECK=2)
        endif()
    endforeach()
    if(EMSCRIPTEN)
        target_link_options(spaceship_course_test PRIVATE -sNODERAWFS=1)
        target_link_options(spaceship_session_test PRIVATE -sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1)
    endif()
    add_test(NAME spaceship_session_test COMMAND spaceship_session_test "${route}")
    add_test(NAME spaceship_pilot_test COMMAND spaceship_pilot_test)
    add_test(NAME spaceship_course_test COMMAND spaceship_course_test
        "${CMAKE_CURRENT_BINARY_DIR}/course-fixture.txt" "${route}")
    add_test(NAME spaceship_windsock_test COMMAND spaceship_windsock_test)
endif()

if(NN3D_HEADLESS)
    return()
endif()

add_executable(spaceship game.c course.c pilot.c route.c view.c wind.c)
target_link_libraries(spaceship PRIVATE nn3d_main)
target_compile_options(spaceship PRIVATE ${NN3D_WARNINGS} -ffp-contract=off)

set(cue "${CMAKE_CURRENT_SOURCE_DIR}/assets/switch.wav")
if(EMSCRIPTEN)
    option(SPACESHIP_WEB_CHART "Build the browser flight chart" OFF)
    if(SPACESHIP_WEB_CHART)
        if(NOT NN3D_WITH_INSTANCES)
            message(FATAL_ERROR "The flight chart requires NN3D_WITH_INSTANCES")
        endif()
        target_sources(spaceship PRIVATE chart.c)
        target_compile_definitions(spaceship PRIVATE SPACESHIP_WEB_CHART)
        target_link_libraries(spaceship PRIVATE nn3d_web_inset)
        set(chart_files "${PROJECT_SOURCE_DIR}/src/gfx/web_instances.mjs"
                        "${PROJECT_SOURCE_DIR}/src/gfx/web_instances.wgsl")
        set_property(TARGET spaceship APPEND PROPERTY LINK_DEPENDS ${chart_files})
        add_custom_command(TARGET spaceship POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${chart_files}
                    "$<TARGET_FILE_DIR:spaceship>" VERBATIM)
        target_link_options(spaceship PRIVATE "--pre-js=${CMAKE_CURRENT_SOURCE_DIR}/chart.js")
        set_property(TARGET spaceship APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/chart.js")
    endif()
    set(web_options "${CMAKE_CURRENT_SOURCE_DIR}/web_options.js")
    set(airframe meshes/body.obj meshes/wings.obj)
    if(NN3D_WEB_TARGET)
        set(airframe meshes/hull.obj)
    endif()
    nn3d_web_assets(spaceship route.txt ${airframe} meshes/rail.obj grayscale.frag switch.wav)
    set_property(TARGET spaceship APPEND PROPERTY LINK_DEPENDS "${web_options}")
    target_link_options(spaceship PRIVATE "--pre-js=${web_options}")
else()
    set_property(TARGET spaceship PROPERTY NN3D_REPLAY_INVENTORY "spaceship-replay-assets.txt")
    target_sources(spaceship PRIVATE wings.c)
    nn3d_stage_assets(spaceship spaceship_assets)
endif()

if(NN3D_BUILD_TESTS AND NOT EMSCRIPTEN)
    target_compile_definitions(spaceship PRIVATE SPACESHIP_TESTS)
    target_include_directories(spaceship PRIVATE tests "${CMAKE_CURRENT_SOURCE_DIR}")
    target_sources(spaceship PRIVATE tests/scenario.c
        tests/multiplayer.c tests/multiplayer_link.c tests/rewind.c)
    add_test(NAME spaceship_inspector_test
        COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tools/compare_runs.py"
            run --spec "${CMAKE_CURRENT_SOURCE_DIR}/inspect.json" --binary "$<TARGET_FILE:spaceship>")
    set_tests_properties(spaceship_inspector_test PROPERTIES LABELS gpu TIMEOUT 360
        ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
    add_test(NAME spaceship_render_test COMMAND spaceship --self-test)
    add_test(NAME spaceship_self_test COMMAND spaceship --flight --self-test)
    add_test(NAME spaceship_preview_test COMMAND spaceship --preview --self-test)
    add_test(NAME spaceship_grayscale_test COMMAND spaceship --grayscale --self-test)
    add_test(NAME spaceship_morph_test COMMAND spaceship --wing-morph --self-test)
    add_test(NAME spaceship_lacquer_test COMMAND spaceship --lacquer --self-test)
    add_test(NAME spaceship_exhaust_test COMMAND spaceship --exhaust --self-test)
    add_test(NAME spaceship_comparison_test COMMAND spaceship --compare-grayscale --self-test)
    add_test(NAME spaceship_clustered_test COMMAND spaceship --clustered --self-test)
    add_test(NAME spaceship_pyramid_test COMMAND spaceship --depth-pyramid --self-test)
    add_test(NAME spaceship_lights_test COMMAND spaceship --gate-lights --self-test)
    set_tests_properties(spaceship_lights_test PROPERTIES LABELS gpu TIMEOUT 30)
    add_test(NAME spaceship_occlusion_test COMMAND spaceship --occlusion --self-test)
    add_test(NAME spaceship_motion_test COMMAND spaceship --motion-vectors --self-test)
    add_test(NAME spaceship_temporal_test COMMAND spaceship --adaptive-temporal --self-test)
    add_test(NAME spaceship_multiplayer_test COMMAND spaceship --multiplayer --self-test)
    add_test(NAME spaceship_rewind_test COMMAND spaceship --rewind --self-test)
    set_tests_properties(spaceship_render_test spaceship_self_test spaceship_grayscale_test
        spaceship_preview_test spaceship_occlusion_test spaceship_temporal_test spaceship_motion_test
        spaceship_morph_test spaceship_lacquer_test spaceship_exhaust_test spaceship_comparison_test
        spaceship_clustered_test spaceship_pyramid_test spaceship_multiplayer_test
        spaceship_rewind_test PROPERTIES LABELS gpu TIMEOUT 30)

    add_executable(spaceship_audio_test tests/test_audio.c)
    target_link_libraries(spaceship_audio_test PRIVATE nn3d)
    target_compile_options(spaceship_audio_test PRIVATE ${NN3D_WARNINGS})
    add_test(NAME spaceship_audio_test COMMAND spaceship_audio_test "${cue}")
    set_tests_properties(spaceship_audio_test PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
endif()
