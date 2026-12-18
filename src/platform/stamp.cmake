# Use the application's revision when the engine is built as a subdirectory.
execute_process(COMMAND git -c "safe.directory=${ROOT}" rev-parse --verify HEAD
    WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE revision
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT revision)
    set(revision "unknown")
endif()
file(WRITE nn3d_revision.tmp "#define NN3D_REVISION \"${revision}\"\n")
configure_file(nn3d_revision.tmp nn3d_revision.h COPYONLY)
