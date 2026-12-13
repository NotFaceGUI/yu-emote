cmake_minimum_required(VERSION 3.20)
project(serica_demo LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "demo/serica-player is Windows-only (Win32 UI + ANGLE)")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The demo links the same vendored Serica core as the Rust crate.
set(SERICA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/serica")
add_subdirectory("${SERICA_ROOT}" serica)

# CLI reference renderer (CPU compositor; useful for PNG comparisons).
add_executable(serica-render src/main.cpp)
target_link_libraries(serica-render PRIVATE Serica::Motion)

# ANGLE-backed GLES renderer used by the Win32 player. Import libraries were
# generated from the libEGL.dll/libGLESv2.dll that ship next to the executable.
add_library(serica_gles_win STATIC "${SERICA_ROOT}/src/gles.cpp")
target_include_directories(serica_gles_win PRIVATE
  "${SERICA_ROOT}/src"
  "${SERICA_ROOT}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
target_include_directories(serica_gles_win PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
target_compile_definitions(serica_gles_win PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(serica_gles_win PUBLIC Serica::Motion
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/angle/libEGL.lib"
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/angle/libGLESv2.lib")

add_executable(serica-player-ui WIN32 src/ui.cpp)
target_link_libraries(serica-player-ui PRIVATE
  Serica::Motion serica_gles_win
  user32 gdi32 comdlg32 comctl32 shell32 ole32)
target_compile_options(serica-player-ui PRIVATE /utf-8)

# The UI is a local validation tool: keep the ANGLE runtime next to its exe.
add_custom_command(TARGET serica-player-ui POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/angle/bin/libEGL.dll"
    "$<TARGET_FILE_DIR:serica-player-ui>/libEGL.dll"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/angle/bin/libGLESv2.dll"
    "$<TARGET_FILE_DIR:serica-player-ui>/libGLESv2.dll")
