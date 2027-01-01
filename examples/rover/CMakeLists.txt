# The rover example. Outside this repository the same file works after
# add_subdirectory(nn3d) or FetchContent: link nn3d_main, nn3d and nn3d_dogeos.

set(rover_asset_dir "${CMAKE_CURRENT_SOURCE_DIR}/assets")

# Game-specific checks run without a window.
if(NN3D_BUILD_TESTS)
    add_executable(rover_course_test tests/test_course.c course.c)
    add_executable(rover_preferences_test tests/test_preferences.c preferences.c pause.c course.c
                   login.c)
    target_link_libraries(rover_preferences_test PRIVATE nn3d_preferences_fixture nn3d_dogeos)
    add_executable(rover_login_test tests/test_login.c login.c course.c)
    target_link_libraries(rover_login_test PRIVATE nn3d_dogeos)
    foreach(check IN ITEMS rover_course_test rover_preferences_test rover_login_test)
        target_include_directories(${check} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_link_libraries(${check} PRIVATE nn3d_core)
        target_compile_options(${check} PRIVATE ${NN3D_WARNINGS})
        if(EMSCRIPTEN)
            target_link_options(${check} PRIVATE -sSTACK_OVERFLOW_CHECK=2)
        endif()
    endforeach()
    if(EMSCRIPTEN)
        target_link_options(rover_course_test PRIVATE -sNODERAWFS=1)
        target_link_options(rover_preferences_test PRIVATE -sNODERAWFS=1)
        target_link_options(rover_login_test PRIVATE -sNODERAWFS=1)
    endif()
    add_test(NAME rover_login_test COMMAND rover_login_test "${rover_asset_dir}/course.txt")
    add_test(NAME rover_course_test COMMAND rover_course_test
        "${CMAKE_CURRENT_BINARY_DIR}/course-fixture.txt" "${rover_asset_dir}/course.txt")
    add_executable(rover_truck_core_test tests/test_truck.c)
    target_link_libraries(rover_truck_core_test PRIVATE nn3d_core)
    target_compile_options(rover_truck_core_test PRIVATE ${NN3D_WARNINGS})
    if(EMSCRIPTEN)
        target_link_options(rover_truck_core_test PRIVATE -sSTACK_OVERFLOW_CHECK=2 -sNODERAWFS=1)
    endif()
    add_test(NAME rover_truck_core_test COMMAND rover_truck_core_test
        "${rover_asset_dir}/meshes/public-truck.glb"
        "${rover_asset_dir}/meshes/fir.glb" "${rover_asset_dir}/meshes/boulder.glb"
        "${rover_asset_dir}/meshes/trail-post.glb")
    add_test(NAME rover_preferences_test COMMAND rover_preferences_test
        "${rover_asset_dir}/course.txt")
endif()

if(NN3D_HEADLESS)
    return()
endif()

nn3d_require_image_formats(Rover BMP PNG)
add_executable(rover game.c convoy.c convoy_link.c lod.c rollback.c rover.c pause.c demo.c course.c
               preferences.c tests/selftest.c turf.c pennant.c login.c)
target_include_directories(rover PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(rover PRIVATE nn3d_main nn3d)
target_compile_options(rover PRIVATE ${NN3D_WARNINGS})
option(NN3D_ROVER_SHADOW_REGIONS "Redraw only changed regions of cached shadow maps" OFF)
if(NN3D_ROVER_SHADOW_REGIONS)
    target_compile_definitions(rover PRIVATE NN3D_ROVER_SHADOW_REGIONS)
endif()
option(NN3D_ROVER_ROTATE_UPLOADS "Rotate the grass preview's instance uploads" OFF)
if(NN3D_ROVER_ROTATE_UPLOADS)
    target_compile_definitions(rover PRIVATE NN3D_ROVER_ROTATE_UPLOADS)
endif()
option(NN3D_ROVER_PENNANT_CROWD "Draw a line of GPU-animated flags beside the pennant" OFF)
if(NN3D_ROVER_PENNANT_CROWD)
    target_compile_definitions(rover PRIVATE NN3D_ROVER_PENNANT_CROWD)
endif()

if(EMSCRIPTEN)
    option(NN3D_ROVER_DOGEOS_WEB "Bind the optional browser sign-in host" OFF)
endif()
if(TARGET nn3d_dogeos_desktop)
    cmake_minimum_required(VERSION 3.19) # string(JSON)
    set(NN3D_ROVER_DOGEOS_ORIGIN "https://localhost:8443" CACHE STRING "Rover sign-in site")
    set(config "${CMAKE_CURRENT_SOURCE_DIR}/dogeos.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${config}")
    file(READ "${config}" settings)
    string(JSON pair_path GET "${settings}" pairPath)
    string(JSON chain GET "${settings}" chainId)
    if(NOT NN3D_ROVER_DOGEOS_ORIGIN MATCHES "^https://[a-zA-Z0-9.:-]+$"
       OR NOT pair_path MATCHES "^/[a-zA-Z0-9_./-]*$" OR NOT chain MATCHES "^[0-9]+$")
        message(FATAL_ERROR "Invalid sign-in origin, pairing path or chain")
    endif()
    if(NOT TARGET nn3d_dogeos_match)
        target_link_libraries(rover PRIVATE nn3d_dogeos_desktop)
    endif()
    target_compile_definitions(rover PRIVATE NN3D_ROVER_DOGEOS_DESKTOP
        ROVER_LOGIN_ORIGIN="${NN3D_ROVER_DOGEOS_ORIGIN}"
        ROVER_LOGIN_PATH="${pair_path}" ROVER_LOGIN_CHAIN=${chain})
elseif(EMSCRIPTEN AND NN3D_ROVER_DOGEOS_WEB)
    target_compile_definitions(rover PRIVATE NN3D_ROVER_DOGEOS_WEB)
else()
    target_link_libraries(rover PRIVATE nn3d_dogeos)
endif()

if(TARGET nn3d_dogeos_match AND (NN3D_DOGEOS_DESKTOP OR NN3D_ROVER_DOGEOS_WEB))
    set(NN3D_ROVER_MATCH_ID "practice" CACHE STRING "Match served at the sign-in site")
    string(LENGTH "${NN3D_ROVER_MATCH_ID}" match_length)
    if(NOT NN3D_ROVER_MATCH_ID MATCHES "^[A-Za-z0-9_-]+$" OR match_length GREATER 48)
        message(FATAL_ERROR "Invalid match name")
    endif()
    target_link_libraries(rover PRIVATE nn3d_dogeos_match)
    target_compile_definitions(rover PRIVATE NN3D_ROVER_MATCH ROVER_MATCH_ID="${NN3D_ROVER_MATCH_ID}")
    if(NOT EMSCRIPTEN)
        if(NOT NN3D_ROVER_DOGEOS_ORIGIN MATCHES "^https://([a-zA-Z0-9.-]+)(:([0-9]+))?$")
            message(FATAL_ERROR "Invalid match authority")
        endif()
        set(match_host "${CMAKE_MATCH_1}")
        set(match_port "${CMAKE_MATCH_3}")
        if(match_port STREQUAL "")
            set(match_port 443)
        elseif(NOT match_port MATCHES "^[1-9][0-9]*$" OR match_port GREATER 65535)
            message(FATAL_ERROR "Invalid match port")
        endif()
        target_compile_definitions(rover PRIVATE
            ROVER_MATCH_HOST="${match_host}" ROVER_MATCH_PORT=${match_port})
    endif()
endif()

set(NN3D_ROVER_KTX2 "" CACHE FILEPATH "Optional GPU-ready KTX2 rock texture")
if(NN3D_ROVER_KTX2)
    set(rock_texture "${CMAKE_CURRENT_BINARY_DIR}/rock.ktx2")
    configure_file("${NN3D_ROVER_KTX2}" "${rock_texture}" COPYONLY)
    target_compile_definitions(rover PRIVATE NN3D_ROVER_KTX2)
    if(EMSCRIPTEN)
        set_property(TARGET rover APPEND PROPERTY LINK_DEPENDS "${rock_texture}")
        target_link_options(rover PRIVATE "--preload-file=${rock_texture}@/assets/rock.ktx2")
    endif()
endif()

# The rover loads assets/ from the directory it runs in.
if(EMSCRIPTEN)
    # Emscripten packages the asset directory at link time. Track membership as well as bytes.
    file(GLOB_RECURSE rover_files CONFIGURE_DEPENDS "${rover_asset_dir}/*")
    set(inventory "${CMAKE_CURRENT_BINARY_DIR}/preload-files.txt")
    file(GENERATE OUTPUT "${inventory}" CONTENT "$<JOIN:${rover_files},\n>\n")
    set_property(TARGET rover APPEND PROPERTY LINK_DEPENDS "${inventory}" ${rover_files})

    option(NN3D_ROVER_THIN "Omit the finest crate from Rover's web preload" OFF)
    if(NN3D_ROVER_THIN)
        target_compile_definitions(rover PRIVATE NN3D_ROVER_THIN)
        target_link_options(rover PRIVATE "--exclude-file=*crate-fine.obj")
    endif()
    option(NN3D_ROVER_STREAM "Load crate pages on demand from a Web Worker" OFF)
    if(NN3D_ROVER_STREAM)
        if(NN3D_ROVER_THIN)
            message(FATAL_ERROR "Choose either streamed or thin crate detail")
        endif()
        target_compile_definitions(rover PRIVATE NN3D_ROVER_STREAM)
        target_link_options(rover PRIVATE "--exclude-file=*crate-fine.obj"
                                          "--exclude-file=*crate-trim.obj")
        add_dependencies(rover nn3d_mesh_worker)
        set_property(TARGET rover APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:nn3d_mesh_worker>")
        add_custom_command(TARGET rover POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:nn3d_mesh_worker>" "$<TARGET_FILE_DIR:rover>"
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:rover>/assets/meshes"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${rover_asset_dir}/meshes/crate-fine.obj"
                "${rover_asset_dir}/meshes/crate-trim.obj"
                "$<TARGET_FILE_DIR:rover>/assets/meshes"
            VERBATIM)
    endif()
    option(NN3D_ROVER_SPLIT_ASSETS "Serve the terrain shard beside the Rover web preload" OFF)
    if(NN3D_ROVER_SPLIT_ASSETS)
        set(terrain_pack "${rover_asset_dir}/textures/terrain.pack")
        file(SIZE "${terrain_pack}" terrain_bytes)
        if(terrain_bytes LESS 1)
            message(FATAL_ERROR "Rover practice terrain pack is empty")
        elseif(terrain_bytes GREATER 65536)
            message(FATAL_ERROR "Rover practice terrain pack exceeds its byte budget")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${terrain_pack}")
        set(web_manifest "${CMAKE_CURRENT_BINARY_DIR}/web_asset_manifest.js")
        file(WRITE "${web_manifest}" "const roverTerrainBytes = ${terrain_bytes};\n")
        set(web_pack "${CMAKE_CURRENT_SOURCE_DIR}/web_asset_pack.js")
        set_property(TARGET rover APPEND PROPERTY LINK_DEPENDS "${web_manifest}" "${web_pack}")
        target_link_options(rover PRIVATE "--pre-js=${web_manifest}" "--pre-js=${web_pack}"
            "--exclude-file=*terrain.pack")
        add_custom_command(TARGET rover POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:rover>/assets/textures"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${terrain_pack}" "$<TARGET_FILE_DIR:rover>/assets/textures/terrain.pack"
            VERBATIM)
    endif()
    set_target_properties(rover PROPERTIES SUFFIX ".html")
    set(web_options "${CMAKE_CURRENT_SOURCE_DIR}/web_options.js")
    set_property(TARGET rover APPEND PROPERTY LINK_DEPENDS "${web_options}")
    target_link_options(rover PRIVATE "--pre-js=${web_options}"
        "--preload-file=${rover_asset_dir}@/assets")
else()
    # Update the replay inventory on asset-only builds without relinking the executable.
    set_property(TARGET rover PROPERTY NN3D_REPLAY_INVENTORY "rover-replay-assets.txt")
    nn3d_stage_assets(rover rover_assets "${rock_texture}")
endif()

# Window tests require a display. The audio check uses SDL's dummy driver.
if(NN3D_BUILD_TESTS AND NOT EMSCRIPTEN)
    # An invalid game option also stops startup before a window if the parser regresses.
    add_test(NAME rover_duplicate_actions_test
        COMMAND rover --nn3d-replay unused.nnrp unused.ppm 0,0,25 --invalid-replay-option)
    set_tests_properties(rover_duplicate_actions_test PROPERTIES PASS_REGULAR_EXPRESSION
        "RUNNER_ERR_ARG")
    add_test(NAME rover_compare_test
        COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tools/compare_runs.py"
            run --spec "${CMAKE_CURRENT_SOURCE_DIR}/compare.json" --binary "$<TARGET_FILE:rover>")
    set_tests_properties(rover_compare_test PROPERTIES LABELS gpu TIMEOUT 360)
    add_test(NAME rover_self_test COMMAND rover --self-test)
    add_test(NAME rover_hybrid_test
        COMMAND rover --wet-track --hybrid-reflections --self-test)
    set_tests_properties(rover_hybrid_test PROPERTIES LABELS gpu)
    add_test(NAME rover_warm_detail_test COMMAND rover --warm-detail --self-test)
    set_tests_properties(rover_warm_detail_test PROPERTIES LABELS gpu)
    add_test(NAME rover_low_quality_test COMMAND rover --self-test --quality=low)
    add_test(NAME rover_adaptive_quality_test
        COMMAND rover --quality=auto60 --quality-check --self-test)
    add_test(NAME rover_grayscale_test COMMAND rover --grayscale --self-test)
    add_test(NAME rover_live_bounce_test COMMAND rover --self-test --live-bounce)
    set_tests_properties(rover_live_bounce_test PROPERTIES LABELS gpu)
    add_test(NAME rover_probe_bounce_test COMMAND rover --self-test --probe-bounce)
    set_tests_properties(rover_probe_bounce_test PROPERTIES LABELS gpu)
    add_test(NAME rover_multiplayer_test COMMAND rover --multiplayer --self-test)
    add_test(NAME rover_rewind_test COMMAND rover --rewind --self-test)
    set_tests_properties(rover_self_test rover_low_quality_test
                         rover_grayscale_test rover_adaptive_quality_test rover_multiplayer_test
                         rover_rewind_test PROPERTIES LABELS gpu)

    add_executable(rover_audio_test tests/audio_test.c)
    target_link_libraries(rover_audio_test PRIVATE nn3d)
    target_compile_options(rover_audio_test PRIVATE ${NN3D_WARNINGS})
    add_test(NAME rover_audio_test COMMAND rover_audio_test
             "${rover_asset_dir}/switch.wav")
    set_tests_properties(rover_audio_test PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
endif()
