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
option(NN3D_BUILD_TESTS "Build the engine tests" ${NN3D_TOP_LEVEL})
option(NN3D_BUILD_FUZZERS "Build native Clang libFuzzer targets with ASan and UBSan" OFF)
option(NN3D_WERROR "Treat engine warnings as errors" ${NN3D_TOP_LEVEL})
option(NN3D_BLOCK_BROADPHASE "Filter collision pairs with spatial bit masks in slot order" OFF)
option(NN3D_BUILD_LAB "Build the preview timing and simulation trace clients" OFF)
option(NN3D_HEADLESS "Build the SDL-free core and networking libraries" OFF)
set(NN3D_SCENE_MAX_NODES 64 CACHE STRING "Scene node capacity")
set(NN3D_PARTICLE_CAPACITY 16 CACHE STRING "Maximum particles per emitter")
set(NN3D_PHYSICS_MAX_BODIES 32 CACHE STRING "Physics body capacity")

if(MSVC)
    set(NN3D_WARNINGS /W4 /experimental:c11atomics)
    set(NN3D_FLOAT_FLAGS /fp:precise)
    set(NN3D_QUIET /w)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    if(NN3D_WERROR)
        list(APPEND NN3D_WARNINGS /WX)
    endif()
else()
    set(NN3D_WARNINGS -Wall -Wextra -Wconversion -Wshadow)
    set(NN3D_FLOAT_FLAGS -ffp-contract=off)
    set(NN3D_QUIET -w)
    if(NN3D_WERROR)
        list(APPEND NN3D_WARNINGS -Werror)
    endif()
endif()

add_library(nn3d_stb STATIC third_party/stb_image.c)
target_include_directories(nn3d_stb PUBLIC third_party)
target_compile_options(nn3d_stb PRIVATE ${NN3D_QUIET})

# nn3d_core: math, scene, physics, terrain, input state, OBJ parsing.
# No SDL and no OpenGL, so it builds and tests headless.
add_library(nn3d_core STATIC
    src/core/net.c
    src/core/net_loop.c
    src/core/generation.c
    src/core/id.c
    src/core/quat.c
    src/core/vec.c
    src/core/ease.c
    src/core/mat.c
    src/core/particle.c
    src/core/perf.c
    src/core/perf_overlay.c
    src/core/path.c
    src/core/timestep.c
    src/core/replay.c
    src/core/replay_file.c
    src/core/replay_hash.c
    src/core/input.c
    src/core/scene.c
    src/core/shadow.c
    src/core/mesh.c
    src/core/terrain.c
    src/core/physics_ray.c
    src/core/physics.c
    src/core/camera.c
    src/core/control.c
    src/core/hud.c
)
target_include_directories(nn3d_core PUBLIC include)
target_compile_options(nn3d_core PRIVATE ${NN3D_WARNINGS} ${NN3D_FLOAT_FLAGS})
target_compile_definitions(nn3d_core PUBLIC NN3D_BLOCK_BROADPHASE=$<BOOL:${NN3D_BLOCK_BROADPHASE}>)
target_compile_definitions(nn3d_core PUBLIC
    NN3D_PARTICLE_CAPACITY=${NN3D_PARTICLE_CAPACITY}
    NN3D_SCENE_MAX_NODES=${NN3D_SCENE_MAX_NODES}
    NN3D_PHYSICS_MAX_BODIES=${NN3D_PHYSICS_MAX_BODIES})
target_link_libraries(nn3d_core PUBLIC nn3d_stb)
if(NOT MSVC)
    target_link_libraries(nn3d_core PUBLIC m)
endif()

if(WIN32 AND NOT EMSCRIPTEN)
    message(STATUS "Windows preview builds core, loopback and WebSocket codecs without POSIX sockets")
    if(NN3D_BUILD_FUZZERS OR NOT NN3D_HEADLESS)
        message(FATAL_ERROR "Use -DNN3D_HEADLESS=ON without fuzzers for the Windows preview")
    endif()
else()
    add_subdirectory(src/net)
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

if(NN3D_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(NN3D_BUILD_LAB)
    add_executable(nn3d_cost bench/cost.c)
    add_executable(nn3d_physics_trace tests/physics_trace.c)
    foreach(client IN ITEMS nn3d_cost nn3d_physics_trace)
        target_compile_options(${client} PRIVATE ${NN3D_WARNINGS} ${NN3D_FLOAT_FLAGS})
        target_link_libraries(${client} PRIVATE nn3d_core)
    endforeach()
    if(NOT WIN32)
        target_compile_definitions(nn3d_cost PRIVATE _POSIX_C_SOURCE=200809L)
    endif()
endif()

# Everything below needs a window and a GL context. NN3D_HEADLESS builds
# the core and network libraries and their tests.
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
    src/gfx/mesh_gpu.c
    src/gfx/texture.c
    src/gfx/shader.c
    src/gfx/glsl.c
    src/gfx/skybox.c
    src/gfx/render_metrics.c
    src/gfx/render.c
    src/gfx/render_post.c
    src/gfx/render_shadow.c
    src/gfx/render_hud.c
)
target_compile_options(nn3d PRIVATE ${NN3D_WARNINGS})
target_link_libraries(nn3d PUBLIC nn3d_core nn3d_platform_deps)

# nn3d_main: the process entry point. A game links it and defines the four
# functions in nn3d/game.h. Kept apart so tools and tests keep their own main.
add_library(nn3d_main STATIC src/platform/entry.c)
target_compile_options(nn3d_main PRIVATE ${NN3D_WARNINGS})
target_link_libraries(nn3d_main PUBLIC nn3d)

if(NN3D_BUILD_TESTS)
    add_subdirectory(tests/gpu)
endif()

if(NN3D_BUILD_EXAMPLES)
    add_subdirectory(examples/rover)
endif()
