# Always creates DST_DIR if its mod-root parent (e.g. MO2/mods) exists.
# Overwrites the DLL; copies the default INI only if missing so user edits persist.
string(STRIP "${DST_DIR}" DST_DIR)
if(NOT DST_DIR)
    return()
endif()

get_filename_component(_MODS_DIR "${DST_DIR}/../../.." ABSOLUTE)
if(EXISTS "${_MODS_DIR}")
    file(MAKE_DIRECTORY "${DST_DIR}")
    file(COPY_FILE "${SRC_DLL}" "${DST_DIR}/DynamicSitAndLean.dll" ONLY_IF_DIFFERENT)
    if(NOT EXISTS "${DST_DIR}/DynamicSitAndLean.ini")
        file(COPY_FILE "${SRC_INI}" "${DST_DIR}/DynamicSitAndLean.ini")
    endif()
    message(STATUS "Deployed DynamicSitAndLean to ${DST_DIR}")
else()
    message(STATUS "Skipping deploy (parent not found): ${_MODS_DIR}")
endif()
