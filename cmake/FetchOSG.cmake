# Fetch OpenSceneGraph from the official GitHub repository.
# Pinned to the latest stable release tag to avoid floating on master.

include(FetchContent)

set(FETCHCONTENT_QUIET OFF)

set(SNOWGROUND_OSG_GIT_TAG "OpenSceneGraph-3.6.5" CACHE STRING
    "Git tag / commit of OpenSceneGraph to fetch")

FetchContent_Declare(
    osg
    GIT_REPOSITORY https://github.com/openscenegraph/OpenSceneGraph.git
    GIT_TAG        ${SNOWGROUND_OSG_GIT_TAG}
    GIT_SHALLOW    TRUE
)

# Keep the OSG build lean for now; tighten further when snow effects land.
set(BUILD_OSG_APPLICATIONS OFF CACHE BOOL "" FORCE)
set(BUILD_OSG_EXAMPLES OFF CACHE BOOL "" FORCE)

# RenderDoc requires GL 3.2+ via wglCreateContextAttribsARB.
# OSG only takes that path when built with OPENGL_PROFILE=GL3 (OSG_GL3_FEATURES=1).
# GL2 builds fall back to legacy wglCreateContext → RenderDoc: "Captures disabled".
#
# FORCE related options: plain OPTION() will not flip values already in CMakeCache.
set(OPENGL_PROFILE "GL3" CACHE STRING "OpenGL Profile to use, choose from GL1, GL2, GL3, GLES1, GLES2, GLES3" FORCE)
set(OSG_GL1_AVAILABLE OFF CACHE BOOL "" FORCE)
set(OSG_GL2_AVAILABLE OFF CACHE BOOL "" FORCE)
set(OSG_GL3_AVAILABLE ON CACHE BOOL "" FORCE)
set(OSG_GL_DISPLAYLISTS_AVAILABLE OFF CACHE BOOL "" FORCE)
set(OSG_GL_FIXED_FUNCTION_AVAILABLE OFF CACHE BOOL "" FORCE)
set(OSG_GL_MATRICES_AVAILABLE OFF CACHE BOOL "" FORCE)
set(OSG_GL_VERTEX_FUNCS_AVAILABLE OFF CACHE BOOL "" FORCE)
set(OSG_GL_VERTEX_ARRAY_FUNCS_AVAILABLE OFF CACHE BOOL "" FORCE)
set(OSG_GL_CONTEXT_VERSION "4.6" CACHE STRING "" FORCE)

# Provide zlib/libpng before OSG configure so the PNG reader/writer plugin builds.
include("${CMAKE_CURRENT_LIST_DIR}/FetchZlibPng.cmake")

# OSG 3.6.5 still declares cmake_minimum_required < 3.5; CMake 4.x rejects that
# unless CMAKE_POLICY_VERSION_MINIMUM is set (or the OSG CMakeLists is patched).
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)

# OSG 3.6.x is not C++17-clean: `using namespace std` + Windows SDK `byte`
# clashes with `std::byte` under MSVC. Build OSG as C++14 and disable std::byte.
set(_SNOWGROUND_SAVE_CXX_STANDARD "${CMAKE_CXX_STANDARD}")
set(CMAKE_CXX_STANDARD 14)
if(MSVC)
    add_compile_definitions(_HAS_STD_BYTE=0)
endif()

message(STATUS "SnowGround: fetching OpenSceneGraph (${SNOWGROUND_OSG_GIT_TAG})")

FetchContent_MakeAvailable(osg)

# Restore the application C++ standard after OSG configure.
set(CMAKE_CXX_STANDARD "${_SNOWGROUND_SAVE_CXX_STANDARD}")
unset(_SNOWGROUND_SAVE_CXX_STANDARD)

# OSG 3.6.x CMake does not export modern INTERFACE include dirs for consumers.
# Expose source + generated headers so targets linking osg* can #include <osg/...>.
set(_SNOWGROUND_OSG_INCLUDE_DIRS
    "${osg_SOURCE_DIR}/include"
    "${osg_BINARY_DIR}/include"
)
foreach(_osg_target IN ITEMS
        OpenThreads osg osgDB osgUtil osgGA osgText osgViewer)
    if(TARGET ${_osg_target})
        target_include_directories(${_osg_target}
            INTERFACE
                "${osg_SOURCE_DIR}/include"
                "${osg_BINARY_DIR}/include"
        )
    endif()
endforeach()
unset(_SNOWGROUND_OSG_INCLUDE_DIRS)

# Make sure the PNG plugin links real CMake targets (and rebuilds after zlib/png).
if(TARGET osgdb_png)
    target_include_directories(osgdb_png PRIVATE
        "${zlib_SOURCE_DIR}"
        "${zlib_BINARY_DIR}"
        "${libpng_SOURCE_DIR}"
        "${libpng_BINARY_DIR}"
    )
    # OSG uses plain signature; keep matching style.
    target_link_libraries(osgdb_png png_static zlibstatic)
    add_dependencies(osgdb_png png_static zlibstatic)
endif()
