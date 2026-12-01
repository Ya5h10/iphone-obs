cmake_minimum_required(VERSION 3.16)
project(iphone_obs_camera VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

if(OBS_DIR)
  list(PREPEND CMAKE_PREFIX_PATH "${OBS_DIR}")
endif()
if(DEFINED ENV{OBS_DIR})
  list(APPEND CMAKE_PREFIX_PATH "$ENV{OBS_DIR}")
endif()
if(FFMPEG_ROOT)
  list(APPEND CMAKE_PREFIX_PATH "${FFMPEG_ROOT}")
endif()
if(DEFINED ENV{FFMPEG_ROOT})
  list(APPEND CMAKE_PREFIX_PATH "$ENV{FFMPEG_ROOT}")
endif()

find_package(Threads REQUIRED)
find_package(libobs QUIET CONFIG)
if(NOT TARGET OBS::libobs)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBOBS REQUIRED IMPORTED_TARGET libobs)
endif()

set(IOBS_FFMPEG_TARGET "")
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(FFMPEG IMPORTED_TARGET libavcodec libavutil)
  if(TARGET PkgConfig::FFMPEG)
    set(IOBS_FFMPEG_TARGET PkgConfig::FFMPEG)
  endif()
endif()

if(NOT IOBS_FFMPEG_TARGET)
  find_path(AVCODEC_INCLUDE_DIR libavcodec/avcodec.h
    HINTS "${FFMPEG_ROOT}" "$ENV{FFMPEG_ROOT}"
    PATH_SUFFIXES include)
  find_library(AVCODEC_LIBRARY NAMES avcodec
    HINTS "${FFMPEG_ROOT}" "$ENV{FFMPEG_ROOT}"
    PATH_SUFFIXES lib lib/x64)
  find_library(AVUTIL_LIBRARY NAMES avutil
    HINTS "${FFMPEG_ROOT}" "$ENV{FFMPEG_ROOT}"
    PATH_SUFFIXES lib lib/x64)
  if(NOT AVCODEC_INCLUDE_DIR OR NOT AVCODEC_LIBRARY OR NOT AVUTIL_LIBRARY)
    message(FATAL_ERROR
      "FFmpeg not found. Install libavcodec-dev and libavutil-dev (pkg-config), or set FFMPEG_ROOT to a prefix with include/libavcodec and lib/avcodec.")
  endif()
endif()

add_library(iphone_obs_camera MODULE
  src/plugin-main.cpp
  src/iphone-source.cpp
  src/discovery.cpp
  src/decoder.cpp
  ../protocol/framing.c
)

target_include_directories(iphone_obs_camera PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/../protocol"
)

if(TARGET OBS::libobs)
  target_link_libraries(iphone_obs_camera PRIVATE OBS::libobs)
else()
  target_link_libraries(iphone_obs_camera PRIVATE PkgConfig::LIBOBS)
endif()

if(IOBS_FFMPEG_TARGET)
  target_link_libraries(iphone_obs_camera PRIVATE ${IOBS_FFMPEG_TARGET})
else()
  target_include_directories(iphone_obs_camera PRIVATE "${AVCODEC_INCLUDE_DIR}")
  target_link_libraries(iphone_obs_camera PRIVATE "${AVCODEC_LIBRARY}" "${AVUTIL_LIBRARY}")
endif()

target_link_libraries(iphone_obs_camera PRIVATE Threads::Threads)
if(WIN32)
  target_link_libraries(iphone_obs_camera PRIVATE ws2_32)
endif()

if(MSVC)
  target_compile_options(iphone_obs_camera PRIVATE /W4 /permissive-)
else()
  target_compile_options(iphone_obs_camera PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

set_target_properties(iphone_obs_camera PROPERTIES PREFIX "")
if(APPLE)
  set_target_properties(iphone_obs_camera PROPERTIES SUFFIX ".so")
endif()

if(APPLE)
  set(IOBS_PLUGIN_BIN_DIR "iphone_obs_camera/bin")
else()
  set(IOBS_PLUGIN_BIN_DIR "iphone_obs_camera/bin/64bit")
endif()

install(TARGETS iphone_obs_camera
  LIBRARY DESTINATION "${IOBS_PLUGIN_BIN_DIR}"
  RUNTIME DESTINATION "${IOBS_PLUGIN_BIN_DIR}")
install(DIRECTORY data/ DESTINATION "iphone_obs_camera/data")

add_executable(iobs_protocol_test
  ../protocol/test_roundtrip.c
  ../protocol/framing.c
)
target_include_directories(iobs_protocol_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../protocol")
if(NOT MSVC)
  target_compile_options(iobs_protocol_test PRIVATE -Wall -Wextra -Werror)
endif()
