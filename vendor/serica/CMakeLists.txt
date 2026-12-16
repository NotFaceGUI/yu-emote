# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
project(Serica VERSION 0.1.1 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(cmake/Sources.cmake)
find_package(Threads REQUIRED)
option(SERICA_GLES "Build the EGL/OpenGL ES renderer" OFF)

if(MSVC)
  add_compile_options(/utf-8)
endif()

set(serica_library_type STATIC)
set(serica_android_shared OFF)
if(ANDROID)
  if(NOT ANDROID_STL STREQUAL "c++_shared" AND NOT CMAKE_ANDROID_STL_TYPE STREQUAL "c++_shared")
    message(FATAL_ERROR "Build Android Serica with -DANDROID_STL=c++_shared. Its public C++ API shares ownership and exceptions across libraries.")
  endif()
  # 默认仍按共享库产出，保持既有 Android 使用方行为；需要把 Serica 静态
  # 链进单个宿主 so 时显式传 -DSERICA_ANDROID_SHARED=OFF。
  option(SERICA_ANDROID_SHARED "Build Serica as a shared library on Android" ON)
  if(SERICA_ANDROID_SHARED)
    set(serica_library_type SHARED)
    set(serica_android_shared ON)
  endif()
endif()
add_library(serica_headers INTERFACE)
add_library(Serica::Headers ALIAS serica_headers)
set_target_properties(serica_headers PROPERTIES EXPORT_NAME Headers)
target_compile_features(serica_headers INTERFACE cxx_std_17)
target_include_directories(serica_headers INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
add_library(serica ${serica_library_type} ${motion_sources} src/runtime_api.cpp)
add_library(Serica::Motion ALIAS serica)
target_compile_features(serica PUBLIC cxx_std_17)
option(SERICA_STRICT_CAPACITY_AUDIT "Use the small limits for contract tests" OFF)
if(SERICA_STRICT_CAPACITY_AUDIT)
  target_compile_definitions(serica_headers INTERFACE SERICA_STRICT_CAPACITY_AUDIT=1)
  target_compile_definitions(serica PUBLIC SERICA_STRICT_CAPACITY_AUDIT=1)
endif()
target_include_directories(serica PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(serica PRIVATE Threads::Threads)
set_target_properties(serica PROPERTIES
  EXPORT_NAME Motion CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

set(strict_arithmetic
  src/psb_physics.cpp src/psb_mesh_combinator.cpp src/psb_wind.cpp src/psb_blink.cpp src/psb_stereovision.cpp
  src/psb_player_metadata.cpp src/psb_controls.cpp src/psb_graph_control.cpp)
if(MSVC)
  set_source_files_properties(${strict_arithmetic} PROPERTIES COMPILE_OPTIONS "/fp:strict")
  set_source_files_properties(src/psb_compositor.cpp src/psb_player.cpp PROPERTIES COMPILE_OPTIONS "/fp:strict")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  set_source_files_properties(${strict_arithmetic} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()

set(serica_gles_uses_pkgconfig OFF)
if(SERICA_GLES)
  if(ANDROID)
    target_sources(serica PRIVATE src/gles.cpp)
    target_compile_definitions(serica PRIVATE SERICA_RUNTIME_GLES=1)
    target_link_libraries(serica PRIVATE EGL GLESv2)
    add_library(serica_gles INTERFACE)
    target_link_libraries(serica_gles INTERFACE serica EGL GLESv2)
  else()
    add_library(serica_gles STATIC src/gles.cpp)
    target_include_directories(serica_gles PRIVATE src)
    target_link_libraries(serica_gles PUBLIC serica)
    set_target_properties(serica_gles PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
    set(serica_gles_uses_pkgconfig ON)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SERICA_EGL REQUIRED IMPORTED_TARGET egl)
    pkg_check_modules(SERICA_GLES2 REQUIRED IMPORTED_TARGET glesv2)
    target_link_libraries(serica_gles PUBLIC PkgConfig::SERICA_EGL PkgConfig::SERICA_GLES2)
  endif()
  add_library(Serica::Gles ALIAS serica_gles)
  set_target_properties(serica_gles PROPERTIES EXPORT_NAME Gles)
endif()

set(config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/Serica")
install(TARGETS serica serica_headers EXPORT SericaMotionTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(EXPORT SericaMotionTargets NAMESPACE Serica:: DESTINATION "${config_dir}")
install(DIRECTORY include/serica DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
  PATTERN "gles.hpp" EXCLUDE PATTERN "gles_context.hpp" EXCLUDE)
if(SERICA_GLES)
  install(TARGETS serica_gles EXPORT SericaGlesTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(EXPORT SericaGlesTargets NAMESPACE Serica:: DESTINATION "${config_dir}")
  install(FILES include/serica/gles.hpp include/serica/gles_context.hpp DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/serica")
endif()
install(FILES LICENSE README.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")

configure_package_config_file(cmake/SericaConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/SericaConfig.cmake" INSTALL_DESTINATION "${config_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/SericaConfigVersion.cmake"
  COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/SericaConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/SericaConfigVersion.cmake"
        DESTINATION "${config_dir}")

option(SERICA_THIN_LTO "Build hot Serica translation units with ThinLTO" OFF)
if(SERICA_THIN_LTO)
  set_property(SOURCE src/psb_player.cpp src/psb_compositor.cpp APPEND PROPERTY COMPILE_OPTIONS -flto=thin)
endif()
