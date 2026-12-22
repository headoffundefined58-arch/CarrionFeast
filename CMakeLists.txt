cmake_minimum_required(VERSION 3.21)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

project(CarrionFeast LANGUAGES CXX VERSION 0.1.0)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /utf-8 /EHsc /permissive-")

# Release keeps full optimisation but emits a .pdb so CrashLogger frames
# resolve to real symbol names.
set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /Zi /FS")
set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} /DEBUG:FULL")

option(ENABLE_SKYRIM_SE "Skyrim SE (1.5.x)" ON)
option(ENABLE_SKYRIM_AE "Skyrim AE (1.6.x)" ON)
option(ENABLE_SKYRIM_VR "Skyrim VR" OFF)

# Cloud path: pinned CommonLibSSE-NG checked out by the workflow into
# external/CommonLibSSE-NG. No vcpkg find_package here (keeps it identical to
# the proven SSS-Ultra build).
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_XBYAK OFF CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_SE ${ENABLE_SKYRIM_SE} CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ${ENABLE_SKYRIM_AE} CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR ${ENABLE_SKYRIM_VR} CACHE BOOL "" FORCE)

add_subdirectory("external/CommonLibSSE-NG" CommonLibSSE)

set(SOURCES
    src/main.cpp
    src/Settings.cpp
    src/DeathWatcher.cpp
    src/DietTable.cpp
    src/CarrionManager.cpp
    src/FeedingAnimator.cpp
)

add_library(${PROJECT_NAME} SHARED ${SOURCES})
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(${PROJECT_NAME} PRIVATE CommonLibSSE::CommonLibSSE)
target_precompile_headers(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/PCH.h")

set_target_properties(${PROJECT_NAME} PROPERTIES
    OUTPUT_NAME "CarrionFeast"
    PREFIX ""
)
