add_executable(nn3d_gpu_test game.c fixture.c checks.c golden.c profile.c output.c bloom.c
    queue.c day.c field.c instances.c material.c mapped.c bar.c lights.c indirect.c timer.c)
target_link_libraries(nn3d_gpu_test PRIVATE nn3d_main nn3d)
target_compile_options(nn3d_gpu_test PRIVATE ${NN3D_WARNINGS})
target_sources(nn3d_gpu_test PRIVATE texture_memory.c appearance.c planar.c reload.c temporal.c
               crowd.c tints.c)

set(fixtures assets/ridge.obj assets/white.ppm assets/grey.ppm assets/llvmpipe.ppm)
list(APPEND fixtures assets/red.material assets/swap.frag assets/wrong.frag assets/copy.frag)
list(APPEND fixtures assets/green.material assets/block.obj)
set(block "${CMAKE_CURRENT_SOURCE_DIR}/../assets/gltf/block.glb")
set(mapped "${CMAKE_CURRENT_SOURCE_DIR}/../assets/gltf/mapped.gltf")
set(strip "${CMAKE_CURRENT_SOURCE_DIR}/../assets/SimpleSkin")
list(APPEND fixtures assets/noon.ppm assets/midnight.ppm
    assets/probe-half-red.ppm assets/probe-split.ppm assets/memory.png)
set(triangle "${CMAKE_CURRENT_SOURCE_DIR}/../fuzz/corpus/gltf/triangle.gltf")
set(toy "${CMAKE_CURRENT_SOURCE_DIR}/../assets/ToyCar")
if(EMSCRIPTEN)
    configure_file("${mapped}" assets/mapped.gltf COPYONLY)
    configure_file("${block}" assets/block.glb COPYONLY)
    configure_file("${triangle}" assets/triangle.gltf COPYONLY)
    foreach(map IN ITEMS basecolor normal occlusion_roughness_metallic)
        set(asset "ToyCar_${map}.png")
        configure_file("${toy}/${asset}" "assets/ToyCar/${asset}" COPYONLY)
        set_property(TARGET nn3d_gpu_test APPEND PROPERTY LINK_DEPENDS "${toy}/${asset}")
    endforeach()
    set(strip_files SimpleSkin.gltf SimpleSkin_geometry.bin SimpleSkin_skinningData.bin
                    SimpleSkin_inverseBindMatrices.bin SimpleSkin_animation.bin)
    foreach(part IN LISTS strip_files)
        configure_file("${strip}/${part}" "assets/SimpleSkin/${part}" COPYONLY)
        set_property(TARGET nn3d_gpu_test APPEND PROPERTY LINK_DEPENDS "${strip}/${part}")
    endforeach()
    foreach(fixture IN LISTS fixtures)
        configure_file("${fixture}" "${fixture}" COPYONLY)
    endforeach()
    set_target_properties(nn3d_gpu_test PROPERTIES SUFFIX ".html")
    set(shell "${CMAKE_CURRENT_SOURCE_DIR}/shell.html")
    set_property(TARGET nn3d_gpu_test APPEND PROPERTY LINK_DEPENDS
        "${shell}" "${block}" "${triangle}" "${mapped}")
    foreach(fixture IN LISTS fixtures)
        set_property(TARGET nn3d_gpu_test APPEND PROPERTY LINK_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/${fixture}")
    endforeach()
    target_link_options(nn3d_gpu_test PRIVATE -sSTACK_OVERFLOW_CHECK=2 "--shell-file=${shell}"
        "--preload-file=${CMAKE_CURRENT_BINARY_DIR}/assets@/assets")
else()
    target_sources(nn3d_gpu_test PRIVATE stream.c)
    string(REPEAT "x" 400 long_line)
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:nn3d_gpu_test>/overlong.obj"
        CONTENT "${long_line}\n")
    nn3d_stage_assets(nn3d_gpu_test nn3d_gpu_assets
        "${block}" "${triangle}" "${mapped}" "${toy}" "${strip}")
    add_test(NAME nn3d_gpu_test COMMAND nn3d_gpu_test)
    # Also exercise a launch outside the fixture directory. Failure images go here.
    set_tests_properties(nn3d_gpu_test PROPERTIES LABELS gpu
        WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
endif()
