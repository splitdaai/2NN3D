# The rover example. Outside this repository the same file works after
# add_subdirectory(nn3d) or FetchContent: link nn3d_main and nn3d.

add_executable(rover game.c rover.c demo.c course.c selftest.c windsock.c)
target_link_libraries(rover PRIVATE nn3d_main nn3d)
target_compile_options(rover PRIVATE ${NN3D_WARNINGS})

# The rover loads assets/ from the directory it runs in.
if(EMSCRIPTEN)
    set_target_properties(rover PROPERTIES SUFFIX ".html")
    set(web_options "${CMAKE_CURRENT_SOURCE_DIR}/web_options.js")
    set_property(TARGET rover APPEND PROPERTY LINK_DEPENDS "${web_options}")
    target_link_options(rover PRIVATE "--pre-js=${web_options}"
        "--preload-file=${CMAKE_CURRENT_SOURCE_DIR}/assets@/assets")
else()
    add_custom_command(TARGET rover POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${CMAKE_CURRENT_SOURCE_DIR}/assets $<TARGET_FILE_DIR:rover>/assets
        COMMENT "Copying rover assets beside the executable")
endif()

# Needs a display and a GL context, so it carries the gpu label:
# ctest -LE gpu skips it on a headless machine.
if(NN3D_BUILD_TESTS AND NOT EMSCRIPTEN)
    add_test(NAME rover_self_test COMMAND rover --self-test)
    add_test(NAME rover_grayscale_test COMMAND rover --grayscale --self-test)
    set_tests_properties(rover_self_test rover_grayscale_test PROPERTIES LABELS gpu)
endif()

if(NN3D_BUILD_TESTS AND NOT EMSCRIPTEN)
    add_executable(rover_audio_test audio_test.c)
    target_link_libraries(rover_audio_test PRIVATE nn3d)
    target_compile_options(rover_audio_test PRIVATE ${NN3D_WARNINGS})
    add_test(NAME rover_audio_test COMMAND rover_audio_test
             ${CMAKE_CURRENT_SOURCE_DIR}/assets/switch.wav)
    set_tests_properties(rover_audio_test PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
endif()
