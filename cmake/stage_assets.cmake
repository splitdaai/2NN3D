# Called by nn3d_stage_assets with a configuration-specific destination.
cmake_minimum_required(VERSION 3.16)

# Keep the tree layout. Additional inputs retain their basename under assets/.
file(GLOB_RECURSE assets RELATIVE "${source}" "${source}/*")
foreach(asset IN LISTS assets)
    configure_file("${source}/${asset}" "${destination}/${asset}" COPYONLY)
endforeach()
foreach(extra IN LISTS extras)
    get_filename_component(name "${extra}" NAME)
    if(IS_DIRECTORY "${extra}")
        file(GLOB_RECURSE files RELATIVE "${extra}" "${extra}/*")
        list(TRANSFORM files PREPEND "${name}/")
        list(APPEND assets ${files})
    else()
        list(APPEND assets "${name}")
    endif()
    file(COPY "${extra}" DESTINATION "${destination}")
endforeach()

# Prune only copies previously staged for this target. Preserve unrelated local files.
set(inventory "${CMAKE_SCRIPT_MODE_FILE}.files")
if(EXISTS "${inventory}")
    file(STRINGS "${inventory}" previous)
    foreach(asset IN LISTS previous)
        if(NOT asset IN_LIST assets AND NOT IS_ABSOLUTE "${asset}"
           AND NOT asset MATCHES "(^|/)[.][.](/|$)")
            file(REMOVE "${destination}/${asset}")
        endif()
    endforeach()
endif()
string(REPLACE ";" "\n" files "${assets}")
file(WRITE "${inventory}" "${files}\n")

# A replay client can request the exact staged list next to its executable.
if(replay_inventory)
    list(TRANSFORM assets PREPEND "assets/")
    string(REPLACE ";" "\n" paths "${assets}")
    file(WRITE "${destination}/../${replay_inventory}" "${paths}\n")
endif()
