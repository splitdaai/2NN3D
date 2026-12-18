add_custom_target(nn3d_fuzz_smoke)

# Each loader gets an independent binary, a checked-in corpus and writable scratch coverage.
function(nn3d_add_fuzzer loader)
    set(target "nn3d_fuzz_${loader}")
    add_executable(${target} "${loader}.c" ${ARGN})
    target_link_libraries(${target} PRIVATE nn3d_core)
    target_compile_options(${target} PRIVATE ${NN3D_WARNINGS} -fsanitize=fuzzer,address,undefined
        -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=fuzzer,address,undefined)

    set(scratch "${CMAKE_CURRENT_BINARY_DIR}/corpus/${loader}")
    set(seeds "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${loader}")
    add_custom_target("smoke_${target}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${scratch}"
        COMMAND ${target} -max_total_time=30 "${scratch}" "${seeds}"
        DEPENDS ${target} VERBATIM)
    add_dependencies(nn3d_fuzz_smoke "smoke_${target}")
endfunction()

nn3d_add_fuzzer(snapshot)
nn3d_add_fuzzer(obj obj_result.c)
nn3d_add_fuzzer(packet)
# Reuse the GPU test's binary scene without duplicating it in the source tree.
configure_file(../assets/gltf/block.glb corpus/gltf/block.glb COPYONLY)
nn3d_add_fuzzer(gltf)
nn3d_add_fuzzer(world)

nn3d_add_fuzzer(asset_pack)

foreach(parser IN ITEMS ws_handshake ws_frame)
    nn3d_add_fuzzer(${parser})
    target_include_directories(nn3d_fuzz_${parser} PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
    target_link_libraries(nn3d_fuzz_${parser} PRIVATE nn3d_net)
endforeach()
