cmake_minimum_required(VERSION 3.24)

project(SnowGround LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Pull OpenSceneGraph from the official remote (pinned stable tag).
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchOSG.cmake")

# ---------------------------------------------------------------------------
# Application target (plan/08 — volume-conserving rim + snowfall + GPU deform)
# ---------------------------------------------------------------------------

add_executable(SnowGround
    src/main.cpp
)

set_target_properties(SnowGround PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_link_libraries(SnowGround PRIVATE
    osg
    osgDB
    osgViewer
    osgGA
    osgUtil
)

# Resource root for shaders/assets regardless of process working directory.
# Use forward slashes so the macro is a valid C string on Windows.
file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}" SNOWGROUND_ROOT_PATH)
target_compile_definitions(SnowGround PRIVATE
    SNOWGROUND_ROOT="${SNOWGROUND_ROOT_PATH}"
)

set_target_properties(SnowGround PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

# Ensure image plugins build with the app (PNG capture + JPG snow textures).
if(TARGET osgdb_png)
    add_dependencies(SnowGround osgdb_png)
endif()
if(TARGET osgdb_jpeg)
    add_dependencies(SnowGround osgdb_jpeg)
endif()

# Copy OSG runtime DLLs + plugins next to SnowGround.exe for local runs.
# OSG 3.6.5 places plugins under bin/osgPlugins-3.6.5 on Windows.
set(_SNOWGROUND_OSG_PLUGIN_DIR "${osg_BINARY_DIR}/bin/osgPlugins-3.6.5")
add_custom_command(TARGET SnowGround POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${osg_BINARY_DIR}/bin"
            "$<TARGET_FILE_DIR:SnowGround>"
    COMMENT "Copy OSG runtime DLLs and plugins beside SnowGround"
)

message(STATUS "SnowGround: executable target configured (SNOWGROUND_ROOT=${SNOWGROUND_ROOT_PATH})")
