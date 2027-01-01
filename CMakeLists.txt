cmake_minimum_required(VERSION 3.16)
project(nn3d VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Examples, tests, and -Werror default on only when nn3d is the top-level
# project, so a game that pulls the engine in with add_subdirectory or
# FetchContent gets just the libraries.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(NN3D_TOP_LEVEL ON)
else()
    set(NN3D_TOP_LEVEL OFF)
endif()

option(NN3D_BUILD_EXAMPLES "Build the example games" ${NN3D_TOP_LEVEL})
option(NN3D_HEADLESS "Build the SDL-free core and networking libraries" OFF)
option(NN3D_WASM_SIMD "Allow SIMD128 for WebAssembly matrix transforms" OFF)
option(NN3D_JOB_THREADS "Allow persistent POSIX workers in the optional job pool" ON)
option(NN3D_DOGEOS_DESKTOP "Enable the native DogeOS sign-in adapter" OFF)
option(NN3D_WSS "Enable native TLS WebSocket clients" OFF)
option(NN3D_DOGEOS_MATCH_SERVER "Build the private DogeOS match server" OFF)
option(NN3D_BUILD_TESTS "Build the engine tests" ${NN3D_TOP_LEVEL})
option(NN3D_BUILD_FUZZERS "Build native Clang libFuzzer targets with ASan and UBSan" OFF)
option(NN3D_WERROR "Treat engine warnings as errors" ${NN3D_TOP_LEVEL})
option(NN3D_DRAW_TRACE "Build optional per-draw timing and upload diagnostics" OFF)
option(NN3D_WITH_GLTF "Build glTF and world loading" ON)
option(NN3D_WITH_INSTANCES "Build instanced drawing and its shader variants" ON)
set(NN3D_WEB_TARGET "" CACHE STRING "Game directory or example name for tools/compile_game.py")
if(NN3D_WEB_TARGET AND (NOT EMSCRIPTEN OR NN3D_HEADLESS))
    message(FATAL_ERROR "A web game requires a windowed Emscripten build")
endif()
if(NOT NN3D_WITH_GLTF AND NN3D_BUILD_FUZZERS)
    message(FATAL_ERROR "The glTF and world fuzzers require NN3D_WITH_GLTF")
endif()
if((NOT NN3D_WITH_GLTF OR NOT NN3D_WITH_INSTANCES) AND
   (NN3D_BUILD_TESTS OR (NN3D_BUILD_EXAMPLES AND NOT NN3D_WEB_TARGET)))
    message(FATAL_ERROR "The full test suite and example set require glTF and instances")
endif()
set(NN3D_SCENE_MAX_NODES 64 CACHE STRING "Scene node capacity")
set(NN3D_PARTICLE_CAPACITY 16 CACHE STRING "Maximum particles per emitter")
set(NN3D_PHYSICS_MAX_BODIES 32 CACHE STRING "Physics body capacity")
set(NN3D_PREDICTION_STATE_BYTES 256 CACHE STRING "Local checkpoint bytes per prediction tick")
if(NOT NN3D_PREDICTION_STATE_BYTES MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "NN3D_PREDICTION_STATE_BYTES must be a positive integer")
endif()

set(NN3D_WARNINGS -Wall -Wextra -Wconversion -Wshadow)
if(NN3D_WERROR)
    list(APPEND NN3D_WARNINGS -Werror)
endif()

include(cmake/image_formats.cmake)
add_library(nn3d_stb STATIC third_party/stb_image.c)
nn3d_select_image_formats(nn3d_stb "${NN3D_IMAGE_FORMATS}")
target_include_directories(nn3d_stb PUBLIC third_party)
target_compile_options(nn3d_stb PRIVATE -w)

# nn3d_core: math, scene, physics, terrain, input state, OBJ parsing.
# No SDL and no OpenGL, so it builds and tests headless.
add_library(nn3d_core STATIC
    src/core/net.c
    src/core/net_loop.c
    src/core/server.c
    src/core/client.c
    src/core/packet.c
    src/core/packet_codec.c
    src/core/fragment.c
    src/core/delivery.c
    src/core/handshake.c
    src/core/prediction.c
    src/core/snapshot.c
    src/core/replica.c
    src/core/replica_motion.c
    src/core/generation.c
    src/core/id.c
    src/core/quat.c
    src/core/vec.c
    src/core/color.c
    src/core/calibration.c
    src/core/render_samples.c
    src/core/appearance.c
    src/core/daylight.c
    src/core/depth.c
    src/core/ease.c
    src/core/windsock.c
    src/core/light.c
    src/core/indirect.c
    src/core/planar.c
    src/core/animation.c
    src/core/mat.c
    src/core/mixer.c
    src/core/particle.c
    src/core/perf.c
    src/core/gpu_schedule.c
    src/core/quality.c
    src/core/perf_overlay.c
    src/core/inspector.c
    src/core/path.c
    src/core/compiled.c
    src/core/asset_checksum.c
    src/core/texture_ktx.c
    src/core/asset_pack.c
    src/core/utf8.c
    src/core/settings.c
    src/core/preferences.c
    src/core/timestep.c
    src/core/replay.c
    src/core/replay_file.c
    src/core/replay_hash.c
    src/core/input.c
    src/core/scene.c
    src/core/scene_origin.c
    src/core/reload.c
    src/core/draw_queue.c
    src/core/draw_occlusion.c
    src/core/scatter.c
    src/core/shadow.c
    src/core/mesh.c
    src/core/mesh_cache.c
    src/core/meshlets.c
    src/core/mesh_pages.c
    src/core/mesh_tangent.c
    src/core/terrain.c
    src/core/wheel.c
    src/core/physics_ray.c
    src/core/physics.c
    src/core/spatial.c
    src/core/camera.c
    src/core/camera_forecast.c
    src/core/control.c
    src/core/control_vehicle.c
    src/core/control_replay.c
    src/core/flight.c
    src/core/gate.c
    src/core/hud.c
    src/core/menu.c
)
if(NOT NN3D_WEB_TARGET OR NOT NN3D_GAME_BATCHES)
    target_sources(nn3d_core PRIVATE src/core/mesh_batch.c)
endif()
target_include_directories(nn3d_core PUBLIC include)
target_compile_options(nn3d_core PRIVATE ${NN3D_WARNINGS} -ffp-contract=off)
if(EMSCRIPTEN AND NN3D_WASM_SIMD)
    # Vectorize independent rows of mat_mul while preserving the order of each dot product.
    set_property(SOURCE src/core/mat.c APPEND PROPERTY COMPILE_OPTIONS -msimd128)
endif()
target_compile_definitions(nn3d_core PUBLIC
    NN3D_PARTICLE_CAPACITY=${NN3D_PARTICLE_CAPACITY}
    NN3D_SCENE_MAX_NODES=${NN3D_SCENE_MAX_NODES}
    NN3D_PHYSICS_MAX_BODIES=${NN3D_PHYSICS_MAX_BODIES}
    NN3D_PREDICTION_STATE_BYTES=${NN3D_PREDICTION_STATE_BYTES})
target_link_libraries(nn3d_core PUBLIC nn3d_stb m)
if(NN3D_WITH_GLTF)
    add_library(nn3d_cgltf STATIC third_party/cgltf.c)
    target_include_directories(nn3d_cgltf PUBLIC third_party)
    target_compile_options(nn3d_cgltf PRIVATE -w)
    target_link_libraries(nn3d_core PRIVATE nn3d_cgltf)
    target_sources(nn3d_core PRIVATE
        src/core/world.c
        src/core/gltf.c
        src/core/gltf_validate.c
        src/core/gltf_scene.c
        src/core/gltf_mesh.c
        src/core/gltf_morph.c
        src/core/gltf_deform.c
        src/core/gltf_skin.c
        src/core/gltf_clip.c
        src/core/gltf_frame.c
        src/core/gltf_image.c)
endif()

# Jobs are optional, including for headless servers. Browser builds need no shared memory.
add_library(nn3d_jobs STATIC EXCLUDE_FROM_ALL src/platform/jobs.c src/platform/jobs_world.c)
target_link_libraries(nn3d_jobs PUBLIC nn3d_core)
target_compile_options(nn3d_jobs PRIVATE ${NN3D_WARNINGS})
set(nn3d_jobs_native OFF)
if(NN3D_JOB_THREADS AND UNIX AND NOT EMSCRIPTEN)
    find_package(Threads QUIET)
    if(CMAKE_USE_PTHREADS_INIT)
        set(nn3d_jobs_native ON)
        target_compile_definitions(nn3d_jobs PRIVATE NN3D_JOB_THREADS _POSIX_C_SOURCE=200809L)
        target_link_libraries(nn3d_jobs PRIVATE Threads::Threads)
    endif()
endif()

# Games opt in by linking this target. No SDK runtime is needed by the C interface.
add_library(nn3d_dogeos STATIC EXCLUDE_FROM_ALL src/dogeos/dogeos.c)
target_include_directories(nn3d_dogeos PRIVATE src/core)
target_link_libraries(nn3d_dogeos PUBLIC nn3d_core)
target_compile_options(nn3d_dogeos PRIVATE ${NN3D_WARNINGS})

if(EMSCRIPTEN)
    add_library(nn3d_dogeos_web STATIC EXCLUDE_FROM_ALL src/dogeos/web.c)
    target_link_libraries(nn3d_dogeos_web PUBLIC nn3d_dogeos)
    target_compile_options(nn3d_dogeos_web PRIVATE ${NN3D_WARNINGS})
    set(dogeos_library "${CMAKE_CURRENT_SOURCE_DIR}/src/dogeos/web.js")
    target_link_options(nn3d_dogeos_web INTERFACE "--js-library=${dogeos_library}")
    set_property(TARGET nn3d_dogeos_web APPEND PROPERTY INTERFACE_LINK_DEPENDS "${dogeos_library}")
endif()

if(NN3D_DOGEOS_DESKTOP)
    if(EMSCRIPTEN OR NN3D_HEADLESS)
        message(FATAL_ERROR "NN3D_DOGEOS_DESKTOP requires a native SDL build")
    endif()
    find_package(SDL3 REQUIRED CONFIG)
    find_package(CURL 7.87 REQUIRED)
    find_package(json-c REQUIRED CONFIG)
    add_library(nn3d_dogeos_desktop STATIC EXCLUDE_FROM_ALL
        src/dogeos/desktop.c
        src/net/dogeos_https.c
        src/platform/dogeos_desktop.c)
    target_include_directories(nn3d_dogeos_desktop PRIVATE src/dogeos src/net)
    target_link_libraries(nn3d_dogeos_desktop PUBLIC nn3d_dogeos
        PRIVATE SDL3::SDL3 CURL::libcurl json-c::json-c)
    target_compile_options(nn3d_dogeos_desktop PRIVATE ${NN3D_WARNINGS})
endif()

add_subdirectory(src/net)

if(EMSCRIPTEN OR (NN3D_WSS AND NN3D_DOGEOS_DESKTOP))
    add_library(nn3d_dogeos_match STATIC EXCLUDE_FROM_ALL src/dogeos/match.c)
    target_compile_options(nn3d_dogeos_match PRIVATE ${NN3D_WARNINGS})
    target_link_libraries(nn3d_dogeos_match PUBLIC nn3d_net)
    if(EMSCRIPTEN)
        target_link_libraries(nn3d_dogeos_match PUBLIC nn3d_dogeos_web)
        set(match_library "${CMAKE_CURRENT_SOURCE_DIR}/src/dogeos/match.js")
        target_link_options(nn3d_dogeos_match INTERFACE "--js-library=${match_library}")
        set_property(TARGET nn3d_dogeos_match APPEND PROPERTY INTERFACE_LINK_DEPENDS
            "${match_library}")
    else()
        target_link_libraries(nn3d_dogeos_match PUBLIC nn3d_dogeos_desktop)
    endif()
endif()

if(NN3D_DOGEOS_MATCH_SERVER)
    if(NOT TARGET nn3d_server_main)
        message(FATAL_ERROR "The match server needs a native POSIX host")
    endif()
    find_package(CURL 7.87 REQUIRED)
    find_package(json-c REQUIRED CONFIG)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    add_library(nn3d_dogeos_gate STATIC src/net/dogeos_gate.c)
    target_include_directories(nn3d_dogeos_gate PRIVATE src/dogeos)
    target_compile_options(nn3d_dogeos_gate PRIVATE ${NN3D_WARNINGS})
    target_link_libraries(nn3d_dogeos_gate PUBLIC nn3d_net PRIVATE CURL::libcurl json-c::json-c)
    add_executable(nn3d_match_server src/dogeos/match_server.c)
    target_compile_options(nn3d_match_server PRIVATE ${NN3D_WARNINGS})
    target_link_libraries(nn3d_match_server PRIVATE nn3d_server_main nn3d_dogeos_gate OpenSSL::Crypto)
endif()

if(NN3D_BUILD_FUZZERS)
    if(EMSCRIPTEN OR NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "NN3D_BUILD_FUZZERS requires native Clang with a libFuzzer runtime")
    endif()
    target_compile_options(nn3d_core PRIVATE -fsanitize=fuzzer-no-link,address,undefined
        -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    target_link_options(nn3d_core INTERFACE -fsanitize=address,undefined)
    add_subdirectory(tests/fuzz)
endif()

if(NOT EMSCRIPTEN)
    add_executable(nn3d_asset_source EXCLUDE_FROM_ALL tools/asset_source.c)
    target_link_libraries(nn3d_asset_source PRIVATE nn3d_core)
    target_compile_options(nn3d_asset_source PRIVATE ${NN3D_WARNINGS} -ffp-contract=off)
    if(NN3D_BATCH_RECIPE)
        target_sources(nn3d_asset_source PRIVATE "${NN3D_BATCH_RECIPE}")
        target_compile_definitions(nn3d_asset_source PRIVATE NN3D_BATCH_RECIPE)
    endif()
endif()

if(NN3D_BUILD_TESTS)
    enable_testing()
    if(NOT EMSCRIPTEN)
        find_package(Python3 3.7 REQUIRED COMPONENTS Interpreter)
        add_test(NAME nn3d_compare_runs_test
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_compare_runs.py")
    endif()
    add_subdirectory(tests)
endif()

# Stage a native client's assets/ tree and any extra files or directories next to its binary.
# Resolve the destination at generation time to avoid a target dependency cycle on CMake 3.16.
function(nn3d_stage_assets target copy_target)
    get_target_property(nn3d_root nn3d_core SOURCE_DIR)
    set(stage "${CMAKE_CURRENT_BINARY_DIR}/${target}-assets-$<CONFIG>.cmake")
    file(GENERATE OUTPUT "${stage}" CONTENT
        "set(source [[${CMAKE_CURRENT_SOURCE_DIR}/assets]])
set(destination [[$<TARGET_FILE_DIR:${target}>/assets]])
set(extras [[${ARGN}]])
set(replay_inventory [[$<TARGET_PROPERTY:${target},NN3D_REPLAY_INVENTORY>]])
include([[${nn3d_root}/cmake/stage_assets.cmake]])\n")
    add_custom_target(${copy_target} COMMAND "${CMAKE_COMMAND}" -P "${stage}" VERBATIM)
    add_dependencies(${target} ${copy_target})
endfunction()

# The shipped names stay identical across source and compiled web packages. Link only
# explicit inputs so stale output from a previous profile can never enter the package.
function(nn3d_web_assets target)
    set_target_properties(${target} PROPERTIES SUFFIX ".html")
    set(root "${CMAKE_CURRENT_SOURCE_DIR}/assets")
    if(NN3D_WEB_TARGET)
        set(root "${NN3D_GAME_STAGE}")
        target_compile_definitions(${target} PRIVATE NN3D_COMPILED_ASSETS)
        if(NN3D_GAME_BATCHES)
            list(APPEND ARGN ${NN3D_GAME_BATCHES})
            target_compile_definitions(${target} PRIVATE NN3D_RENDER_PLAN)
        endif()
    endif()
    foreach(name IN LISTS ARGN)
        if(NN3D_WEB_TARGET AND NOT name IN_LIST NN3D_GAME_ASSETS)
            message(FATAL_ERROR "Web profile missing required asset ${name}")
        endif()
        set(input "${root}/${name}")
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${input}")
        target_link_options(${target} PRIVATE "--preload-file=${input}@/assets/${name}")
    endforeach()
endfunction()

# Examples own their headless checks even when the windowed targets are disabled.
if(NN3D_BUILD_EXAMPLES AND NOT NN3D_WEB_TARGET)
    add_subdirectory(examples/spaceship)
    add_subdirectory(examples/rover)
endif()

if(NN3D_HEADLESS)
    return()
endif()

if(EMSCRIPTEN)
    # Emscripten ships SDL3 as a port and WebGL 2 as OpenGL ES 3.0.
    add_library(nn3d_platform_deps INTERFACE)
    target_compile_options(nn3d_platform_deps INTERFACE --use-port=sdl3)
    target_link_options(nn3d_platform_deps INTERFACE
        --use-port=sdl3 -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1)
else()
    find_package(SDL3 REQUIRED CONFIG)
    find_package(OpenGL REQUIRED)
    add_library(nn3d_platform_deps INTERFACE)
    target_link_libraries(nn3d_platform_deps INTERFACE SDL3::SDL3 OpenGL::GL)
endif()

# nn3d: the core plus the window, GL resources, and the renderer.
add_library(nn3d STATIC
    src/platform/audio.c
    src/platform/window.c
    src/platform/host.c
    src/platform/preferences.c
    src/gfx/mesh_gpu.c
    src/gfx/particle_gpu.c
    src/gfx/mesh_stream.c
    src/gfx/mesh_forecast.c
    src/gfx/render_parts.c
    src/gfx/texture.c
    src/gfx/texture_ktx.c
    src/gfx/shader.c
    src/gfx/reload.c
    src/gfx/glsl.c
    src/gfx/skybox.c
    src/gfx/light_tiles.c
    src/gfx/render_forward.c
    src/gfx/sky_lighting.c
    src/gfx/render_metrics.c
    src/gfx/render.c
    src/gfx/render_graph.c
    src/gfx/render_planar.c
    src/gfx/render_post.c
    src/gfx/render_aa.c
    src/gfx/render_temporal.c
    src/gfx/render_motion.c
    src/gfx/render_shadow.c
    src/gfx/render_shadow_tiles.c
    src/gfx/render_calibration.c
    src/gfx/render_hud.c
    src/gfx/render_inspector.c
)
if(NN3D_DRAW_TRACE)
    target_compile_definitions(nn3d PUBLIC NN3D_DRAW_TRACE)
    target_sources(nn3d PRIVATE src/gfx/render_trace.c)
endif()
if(NN3D_WITH_GLTF)
    target_sources(nn3d PRIVATE src/gfx/gltf_gpu.c)
endif()
if(NN3D_WITH_INSTANCES)
    target_sources(nn3d PRIVATE src/gfx/grass.c src/gfx/crowd.c
        src/gfx/glsl_instances.c src/gfx/render_instances.c
        src/gfx/render_faces.c src/gfx/render_tints.c)
else()
    target_compile_definitions(nn3d PUBLIC NN3D_NO_INSTANCES)
    target_compile_definitions(nn3d_core PRIVATE NN3D_NO_INSTANCES)
endif()
if(EMSCRIPTEN)
    target_sources(nn3d PRIVATE src/platform/mesh_worker_web.c)
    add_executable(nn3d_mesh_worker EXCLUDE_FROM_ALL src/platform/mesh_decode.c)
    target_link_libraries(nn3d_mesh_worker PRIVATE nn3d_core)
    target_compile_options(nn3d_mesh_worker PRIVATE ${NN3D_WARNINGS})
    target_link_options(nn3d_mesh_worker PRIVATE -sENVIRONMENT=worker -sSINGLE_FILE=1
        -sWASM_ASYNC_COMPILATION=0 -sALLOW_MEMORY_GROWTH=1 -sFORCE_FILESYSTEM=1 -sEXIT_RUNTIME=0)
else()
    target_sources(nn3d PRIVATE src/platform/mesh_worker.c)
endif()
target_compile_options(nn3d PRIVATE ${NN3D_WARNINGS})
target_link_libraries(nn3d PUBLIC nn3d_core nn3d_platform_deps)

# Optional browser instance passes. Games keep the normal renderer unless explicitly linked.
if(EMSCRIPTEN AND NN3D_WITH_INSTANCES)
    add_library(nn3d_web_instances STATIC EXCLUDE_FROM_ALL src/gfx/web_instances.c)
    target_compile_options(nn3d_web_instances PRIVATE ${NN3D_WARNINGS})
    target_link_libraries(nn3d_web_instances PUBLIC nn3d)
    set(instance_bridge "${CMAKE_CURRENT_SOURCE_DIR}/src/gfx/web_instances.js")
    target_link_options(nn3d_web_instances INTERFACE "--js-library=${instance_bridge}"
        -sEXPORTED_RUNTIME_METHODS=GL)
    set_property(TARGET nn3d_web_instances APPEND PROPERTY INTERFACE_LINK_DEPENDS
        "${instance_bridge}")
    add_library(nn3d_web_inset STATIC EXCLUDE_FROM_ALL src/gfx/web_inset.c)
    target_compile_options(nn3d_web_inset PRIVATE ${NN3D_WARNINGS})
    target_link_libraries(nn3d_web_inset PUBLIC nn3d_web_instances)
    set(inset_bridge "${CMAKE_CURRENT_SOURCE_DIR}/src/gfx/web_inset.js")
    target_link_options(nn3d_web_inset INTERFACE "--js-library=${inset_bridge}")
    set_property(TARGET nn3d_web_inset APPEND PROPERTY INTERFACE_LINK_DEPENDS "${inset_bridge}")
endif()

# nn3d_main: the process entry point. A game links it and defines the four
# functions in nn3d/game.h. Kept apart so tools and tests keep their own main.
add_library(nn3d_main STATIC src/platform/entry.c)
target_compile_options(nn3d_main PRIVATE ${NN3D_WARNINGS})
target_link_libraries(nn3d_main PUBLIC nn3d)
target_sources(nn3d_main PRIVATE src/platform/runner.c)
if(NOT EMSCRIPTEN)
    # Refresh on incremental builds too. Unchanged headers do not trigger a rebuild.
    add_custom_target(nn3d_stamp
        COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/stamp.cmake"
        BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/nn3d_revision.h" VERBATIM)
    add_dependencies(nn3d_main nn3d_stamp)
    target_include_directories(nn3d_main PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(nn3d_main PRIVATE
        NN3D_TARGET="${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}"
        NN3D_BUILD="$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,unspecified>")
endif()

# A standalone game can check for nn3d_main before fetching its own copy of the engine.
if(NN3D_WEB_TARGET)
    if(NN3D_WEB_TARGET MATCHES "^[a-zA-Z0-9_-]+$" AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/${NN3D_WEB_TARGET}/CMakeLists.txt")
        add_subdirectory("examples/${NN3D_WEB_TARGET}")
    else()
        add_subdirectory("${NN3D_WEB_TARGET}" game)
    endif()
endif()

if(NN3D_BUILD_TESTS)
    add_subdirectory(tests/gpu)
    add_subdirectory(tests/storage)
    add_subdirectory(tests/audio)
endif()
