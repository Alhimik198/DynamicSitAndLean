cmake_minimum_required(VERSION 3.23)

cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "" FORCE)

project(
    DynamicSitAndLean
    VERSION 1.3.15
    DESCRIPTION "Dynamic Sit & Lean - procedural invisible furniture markers for NPC sitting and wall/rail leaning"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DSL_BUILD_TESTS "Build standalone C++23 unit tests" ON)

if(NOT DEFINED COMMONLIB_SSE_FOLDER)
    if(DEFINED ENV{COMMONLIB_SSE_FOLDER})
        set(COMMONLIB_SSE_FOLDER "$ENV{COMMONLIB_SSE_FOLDER}")
    else()
        set(COMMONLIB_SSE_FOLDER "${CMAKE_CURRENT_SOURCE_DIR}/../donors/CommonLibSSE-NG-alandtse")
    endif()
endif()

set(SKSE_SUPPORT_XBYAK OFF CACHE BOOL "Disable Xbyak" FORCE)
set(ENABLE_SKYRIM_SE ON CACHE BOOL "Enable Skyrim SE 1.5.97" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "Enable Skyrim AE 1.6.x" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "Enable Skyrim VR" FORCE)

set(_saved_build_tests ${BUILD_TESTS})
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
find_package(spdlog CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
add_subdirectory("${COMMONLIB_SSE_FOLDER}" _deps/clib-build EXCLUDE_FROM_ALL)
include("${COMMONLIB_SSE_FOLDER}/cmake/CommonLibSSE.cmake")
set(BUILD_TESTS ${_saved_build_tests} CACHE BOOL "" FORCE)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/include/Version.h"
    @ONLY
)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
    @ONLY
)

set(HEADERS
    include/PCH.h
    include/Core/MathUtils.h
    include/Core/Settings.h
    include/Physics/SurfaceScanner.h
    include/World/MarkerManager.h
    include/World/NavMeshValidator.h
    include/World/PresetData.h
    include/World/PresetStore.h
    include/AI/IdleDirector.h
    include/Editor/EditorInput.h
    include/Editor/EditorMode.h
    include/Editor/EditorGizmo.h
    include/Editor/EditorOverlay.h
    include/Hooks.h
    include/UI/MenuAndDebugUI.h
)

set(SOURCES
    src/main.cpp
    src/Core/Settings.cpp
    src/Physics/SurfaceScanner.cpp
    src/Telemetry.cpp
    src/World/MarkerManager.cpp
    src/World/WaterQuery.cpp
    src/World/SpotClearance.cpp
    src/Core/TextUtils.cpp
    src/World/NavMeshValidator.cpp
    src/World/PresetData.cpp
    src/World/PresetStore.cpp
    src/AI/IdleDirector.cpp
    src/Editor/EditorInput.cpp
    src/Editor/EditorMode.cpp
    src/Editor/EditorGizmo.cpp
    src/Editor/EditorOverlay.cpp
    src/Hooks.cpp
    src/UI/MenuAndDebugUI.cpp
)

add_commonlibsse_plugin(
    ${PROJECT_NAME}
    AUTHOR "Alhimik"
    VERSION ${PROJECT_VERSION}
    USE_ADDRESS_LIBRARY
    SOURCES
        ${HEADERS}
        ${SOURCES}
        "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
)

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_precompile_headers(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/PCH.h")
target_compile_definitions(${PROJECT_NAME} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(
    ${PROJECT_NAME}
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_BINARY_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/extern/SKSEMenuFramework"
)
target_link_libraries(
    ${PROJECT_NAME}
    PRIVATE
        spdlog::spdlog
        imgui::imgui
        nlohmann_json::nlohmann_json
        d3d11.lib
        dxgi.lib
)

if(MSVC)
    target_compile_options(
        ${PROJECT_NAME}
        PRIVATE
            /utf-8
            /W4
            /permissive-
            /Zc:preprocessor
            /wd4100
            /wd4201
            /Zi
    )
    target_link_options(${PROJECT_NAME} PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
endif()

set(DIST_DEPLOY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/dist/SKSE/Plugins")
set(DSL_DEPLOY_DIR_AE "" CACHE PATH "Optional AE MO2 deploy dir (empty = skip)")
set(DSL_DEPLOY_DIR_SE "" CACHE PATH "Optional SE MO2 deploy dir (empty = skip)")

add_custom_command(
    TARGET ${PROJECT_NAME}
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DEPLOY_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${PROJECT_NAME}>" "${DIST_DEPLOY_DIR}/${PROJECT_NAME}.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/config/${PROJECT_NAME}.ini" "${DIST_DEPLOY_DIR}/${PROJECT_NAME}.ini"
    COMMAND ${CMAKE_COMMAND}
        "-DSRC_DLL=$<TARGET_FILE:${PROJECT_NAME}>"
        "-DSRC_INI=${CMAKE_CURRENT_SOURCE_DIR}/config/${PROJECT_NAME}.ini"
        "-DDST_DIR=${DSL_DEPLOY_DIR_AE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/DeployToDir.cmake"
    COMMAND ${CMAKE_COMMAND}
        "-DSRC_DLL=$<TARGET_FILE:${PROJECT_NAME}>"
        "-DSRC_INI=${CMAKE_CURRENT_SOURCE_DIR}/config/${PROJECT_NAME}.ini"
        "-DDST_DIR=${DSL_DEPLOY_DIR_SE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/DeployToDir.cmake"
    COMMENT "Deploying ${PROJECT_NAME}.dll and default INI"
    VERBATIM
)

if(DSL_BUILD_TESTS)
    add_executable(
        DynamicSitAndLeanTests
        tests/test_main.cpp
        src/Core/Settings.cpp
        src/World/NavMeshValidator.cpp
        src/World/PresetData.cpp
        src/World/WaterQuery.cpp
    src/World/SpotClearance.cpp
    src/Core/TextUtils.cpp
    )
    target_compile_features(DynamicSitAndLeanTests PRIVATE cxx_std_23)
    target_compile_definitions(DynamicSitAndLeanTests PRIVATE DSL_UNIT_TEST WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(DynamicSitAndLeanTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(DynamicSitAndLeanTests PRIVATE nlohmann_json::nlohmann_json)
    if(MSVC)
        target_compile_options(DynamicSitAndLeanTests PRIVATE /utf-8 /EHsc /permissive- /W4 /wd4100)
    endif()
    enable_testing()
    add_test(NAME DynamicSitAndLeanUnitTests COMMAND DynamicSitAndLeanTests)
endif()
