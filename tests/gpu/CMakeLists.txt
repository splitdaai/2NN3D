add_executable(nn3d_gpu_test game.c fixture.c checks.c golden.c profile.c output.c bloom.c
    queue.c depth.c day.c field.c instances.c material.c mapped.c bar.c lights.c indirect.c timer.c)
target_sources(nn3d_gpu_test PRIVATE calibration.c)
target_link_libraries(nn3d_gpu_test PRIVATE nn3d_main nn3d)
if(NN3D_DRAW_TRACE)
    target_sources(nn3d_gpu_test PRIVATE trace.c)
endif()
target_compile_options(nn3d_gpu_test PRIVATE ${NN3D_WARNINGS})
target_sources(nn3d_gpu_test PRIVATE texture_memory.c appearance.c planar.c crowd.c prepare.c temporal.c)
target_sources(nn3d_gpu_test PRIVATE reload.c tints.c morph.c)
target_sources(nn3d_gpu_test PRIVATE grain.c particles.c)

set(fixtures assets/ridge.obj assets/white.ppm assets/grey.ppm assets/llvmpipe.ppm)
list(APPEND fixtures assets/red.material assets/swap.frag assets/wrong.frag assets/copy.frag)
list(APPEND fixtures assets/green.material assets/block.obj)
set(block "${CMAKE_CURRENT_SOURCE_DIR}/../assets/gltf/block.glb")
set(morph "${CMAKE_CURRENT_SOURCE_DIR}/../fuzz/corpus/gltf/morph.gltf")
set(mapped "${CMAKE_CURRENT_SOURCE_DIR}/../assets/gltf/mapped.gltf")
set(strip "${CMAKE_CURRENT_SOURCE_DIR}/../assets/SimpleSkin")
list(APPEND fixtures assets/noon.ppm assets/midnight.ppm
    assets/probe-half-red.ppm assets/probe-split.ppm assets/memory.png
    assets/probe-stripes.png assets/probe-stripes-green.png
    assets/rows.ktx2 assets/plain.ktx2)
set(triangle "${CMAKE_CURRENT_SOURCE_DIR}/../fuzz/corpus/gltf/triangle.gltf")
set(toy "${CMAKE_CURRENT_SOURCE_DIR}/../assets/ToyCar")
if(EMSCRIPTEN)
    configure_file("${morph}" assets/morph.gltf COPYONLY)
    set_property(TARGET nn3d_gpu_test APPEND PROPERTY LINK_DEPENDS "${morph}")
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
        "${block}" "${triangle}" "${mapped}" "${morph}" "${toy}" "${strip}")
    add_test(NAME nn3d_gpu_test COMMAND nn3d_gpu_test)
    # Also exercise a launch outside the fixture directory. Failure images go here.
    set_tests_properties(nn3d_gpu_test PROPERTIES LABELS gpu
        WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
endif()

# Exercise GPU selection and the WebGL 2 fallback on the same mesh and views.
if(EMSCRIPTEN)
    set(hull "${CMAKE_CURRENT_SOURCE_DIR}/../assets/formation/hull.obj")
    add_executable(formation EXCLUDE_FROM_ALL formation.c web_instances.c)
    target_link_libraries(formation PRIVATE nn3d_web_instances)
    target_compile_options(formation PRIVATE ${NN3D_WARNINGS} -ffp-contract=off)
    set_target_properties(formation PROPERTIES SUFFIX ".mjs")
    set(formation_files "${CMAKE_CURRENT_SOURCE_DIR}/formation.html"
        "${PROJECT_SOURCE_DIR}/src/gfx/web_instances.mjs"
        "${PROJECT_SOURCE_DIR}/src/gfx/web_instances.wgsl")
    set_property(TARGET formation APPEND PROPERTY LINK_DEPENDS "${hull}" ${formation_files})
    set(formation_exports "_formation_init,_formation_draw,_formation_leader,_formation_deinit")
    target_link_options(formation PRIVATE
        --no-entry -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=web
        "-sEXPORTED_FUNCTIONS=${formation_exports},_formation_check,_formation_visible"
        "--preload-file=${hull}@/hull.obj")
    add_custom_command(TARGET formation POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${formation_files}
                "$<TARGET_FILE_DIR:formation>" VERBATIM)
endif()
