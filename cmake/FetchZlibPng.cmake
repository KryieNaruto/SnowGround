# Fetch zlib + libpng so OSG can build osgdb_png (needed for --capture PNG).

include(FetchContent)

set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(zlib)

if(NOT TARGET zlibstatic)
    message(FATAL_ERROR "SnowGround: zlibstatic target not found after FetchContent")
endif()

# OSG's FindPNG/FindZLIB store library *paths* into link lines. Passing a CMake
# target name makes MSVC look for "zlibstatic.obj". Point at the multi-config
# output libs (Debug is the preset we use; Release names omit the 'd' suffix).
set(ZLIB_INCLUDE_DIR "${zlib_SOURCE_DIR};${zlib_BINARY_DIR}" CACHE PATH "" FORCE)
set(ZLIB_LIBRARY
    "${zlib_BINARY_DIR}/Debug/zlibstaticd.lib"
    CACHE FILEPATH "" FORCE)
set(ZLIB_FOUND TRUE CACHE BOOL "" FORCE)

set(PNG_SHARED OFF CACHE BOOL "" FORCE)
set(PNG_STATIC ON CACHE BOOL "" FORCE)
set(PNG_TESTS OFF CACHE BOOL "" FORCE)
set(PNG_TOOLS OFF CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)

FetchContent_Declare(
    libpng
    GIT_REPOSITORY https://github.com/pnggroup/libpng.git
    GIT_TAG        v1.6.43
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(libpng)

if(NOT TARGET png_static)
    message(FATAL_ERROR "SnowGround: png_static target not found after FetchContent")
endif()

set(PNG_PNG_INCLUDE_DIR "${libpng_SOURCE_DIR};${libpng_BINARY_DIR}" CACHE PATH "" FORCE)
set(PNG_LIBRARY
    "${libpng_BINARY_DIR}/Debug/libpng16_staticd.lib"
    CACHE FILEPATH "" FORCE)
set(PNG_FOUND TRUE CACHE BOOL "" FORCE)

message(STATUS "SnowGround: zlib/libpng ready for OSG PNG plugin")
