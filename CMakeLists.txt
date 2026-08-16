cmake_minimum_required(VERSION 3.24)
project(slopomatic LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(SLOP_BUILD_WINDOWED "Build the windowed slopomatic binary" ON)
option(SLOP_BUILD_HEADLESS "Build the headless headslop binary" ON)
option(SLOP_BUILD_TESTS    "Build the test suite" ON)
option(SLOP_WERROR         "Treat warnings as errors" ON)
set(SLOP_SDL3_TAG "release-3.4.14" CACHE STRING "SDL3 git tag to fetch")
set(SLOP_IMGUI_TAG "v1.92.9b" CACHE STRING "Dear ImGui git tag to fetch")

# address (+UB) and thread cannot coexist in one binary, so this is a choice.
set(SLOP_SANITIZER "address" CACHE STRING "Sanitizer for Debug builds: address, thread, none")
set_property(CACHE SLOP_SANITIZER PROPERTY STRINGS address thread none)

# ---------------------------------------------------------------- build flags

add_library(slop_flags INTERFACE)
target_compile_options(slop_flags INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wdouble-promotion
  $<$<BOOL:${SLOP_WERROR}>:-Werror>)
if(SLOP_SANITIZER STREQUAL "address")
  # -fno-sanitize-recover matters: without it UBSan prints and carries on, so a
  # test can pass straight through undefined behaviour.
  set(SLOP_SAN_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=undefined
                     -fno-omit-frame-pointer)
elseif(SLOP_SANITIZER STREQUAL "thread")
  set(SLOP_SAN_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
elseif(SLOP_SANITIZER STREQUAL "none")
  set(SLOP_SAN_FLAGS "")
else()
  message(FATAL_ERROR "SLOP_SANITIZER must be address, thread or none")
endif()

if(SLOP_SAN_FLAGS)
  target_compile_options(slop_flags INTERFACE $<$<CONFIG:Debug>:${SLOP_SAN_FLAGS}>)
  target_link_options(slop_flags INTERFACE $<$<CONFIG:Debug>:${SLOP_SAN_FLAGS}>)
endif()

# --------------------------------------------------------------- third party

# SYSTEM: vendored headers are not ours to keep warning-clean.
add_library(glad STATIC third_party/glad/src/gl.c)
target_include_directories(glad SYSTEM PUBLIC third_party/glad/include)
set_target_properties(glad PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(stb INTERFACE)
target_include_directories(stb SYSTEM INTERFACE third_party/stb)

# --------------------------------------------------------------------- util

add_library(slop_util STATIC
  src/util/ansi.cpp
  src/util/log.cpp
  src/util/font.cpp
  src/util/image.cpp
  src/util/png.cpp
  src/util/base64.cpp
  src/util/utf8.cpp
  src/util/cancel.cpp)
target_include_directories(slop_util PUBLIC src)
target_link_libraries(slop_util PUBLIC slop_flags PRIVATE stb)
find_package(Threads REQUIRED)
target_link_libraries(slop_util PUBLIC Threads::Threads)

# ------------------------------------------------------------------- shader

add_library(slop_shader STATIC
  src/shader/store.cpp
  src/shader/diagnostics.cpp)
target_link_libraries(slop_shader PUBLIC slop_util)

# ------------------------------------------------------------------- render

add_library(slop_render STATIC
  src/render/gl.cpp
  src/render/program.cpp
  src/render/renderer.cpp
  src/render/offscreen.cpp
  src/render/readback.cpp)
target_link_libraries(slop_render PUBLIC slop_util glad)

# -------------------------------------------------------------------- agent

# Links neither GL nor SDL nor EGL: the agent only ever sees RenderControl.
include(FetchContent)
find_package(nlohmann_json 3.11 QUIET)
if(NOT nlohmann_json_FOUND)
  message(STATUS "nlohmann_json not found on the system; fetching v3.11.3")
  # Header-only, so take the headers and skip its CMake entirely: pointing
  # SOURCE_SUBDIR at a directory with no CMakeLists.txt makes FetchContent
  # download without configuring. That also sidesteps its
  # cmake_minimum_required(3.1...3.14), which CMake 4 refuses outright.
  FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR headers-only-do-not-configure)
  FetchContent_MakeAvailable(nlohmann_json)

  add_library(slop_json INTERFACE)
  target_include_directories(slop_json SYSTEM INTERFACE ${nlohmann_json_SOURCE_DIR}/include)
  add_library(nlohmann_json::nlohmann_json ALIAS slop_json)
endif()

find_package(CURL REQUIRED)

add_library(slop_agent STATIC
  src/agent/http.cpp
  src/agent/chat.cpp
  src/agent/tools.cpp
  src/agent/loop.cpp)
target_link_libraries(slop_agent PUBLIC slop_util slop_shader PRIVATE CURL::libcurl nlohmann_json::nlohmann_json)

# ---------------------------------------------------------------------- app

add_library(slop_app STATIC
  src/app/session.cpp
  src/app/agent_runner.cpp
  src/app/stderr_sink.cpp
  src/app/edit_diff.cpp
  src/app/transcript.cpp
  src/config.cpp)
target_link_libraries(slop_app PUBLIC slop_render slop_shader slop_agent
                               PRIVATE nlohmann_json::nlohmann_json)

# ------------------------------------------------------------------ headslop

if(SLOP_BUILD_HEADLESS)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "headslop (surfaceless EGL) is Linux-only; set SLOP_BUILD_HEADLESS=OFF")
  endif()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)

  add_library(slop_platform_egl STATIC src/platform/egl_headless.cpp)
  target_link_libraries(slop_platform_egl PUBLIC slop_render PRIVATE PkgConfig::EGL)

  add_executable(headslop src/app/main_headless.cpp)
  target_link_libraries(headslop PRIVATE slop_app slop_platform_egl)
endif()

# ---------------------------------------------------------------- slopomatic

if(SLOP_BUILD_WINDOWED)
  find_package(SDL3 QUIET)
  if(NOT SDL3_FOUND)
    message(STATUS "SDL3 not found on the system; fetching ${SLOP_SDL3_TAG}")
    include(FetchContent)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON  CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
      GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
      GIT_TAG ${SLOP_SDL3_TAG}
      GIT_SHALLOW TRUE
      EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(SDL3)
  endif()

  add_library(slop_platform_sdl STATIC src/platform/sdl_window.cpp)
  target_link_libraries(slop_platform_sdl PUBLIC slop_render PRIVATE SDL3::SDL3)

  # ---- Dear ImGui: only slopomatic ever sees it, never headslop ----
  find_package(imgui QUIET)
  if(NOT imgui_FOUND)
    message(STATUS "Dear ImGui not found on the system; fetching ${SLOP_IMGUI_TAG}")
    FetchContent_Declare(imgui
      GIT_REPOSITORY https://github.com/ocornut/imgui.git
      GIT_TAG ${SLOP_IMGUI_TAG}
      GIT_SHALLOW TRUE
      EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(imgui)
  endif()

  add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
  # SYSTEM: vendored headers are not ours to keep warning-clean.
  target_include_directories(imgui SYSTEM PUBLIC
    ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  # Point ImGui at our glad rather than letting it load GL a second time. The
  # define only suppresses ImGui's built-in loader; it does not pull anything
  # in, so glad has to be force-included ahead of every ImGui translation unit.
  # (-include is gcc/clang; MSVC would want /FI when Windows comes around.)
  target_compile_definitions(imgui PUBLIC
    IMGUI_IMPL_OPENGL_LOADER_CUSTOM
    IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
  target_compile_options(imgui PRIVATE -include glad/gl.h)
  target_link_libraries(imgui PUBLIC glad PRIVATE SDL3::SDL3)

  add_library(slop_ui STATIC src/ui/overlay.cpp)
  target_link_libraries(slop_ui PUBLIC slop_app slop_platform_sdl PRIVATE imgui SDL3::SDL3)

  add_executable(slopomatic src/app/main_windowed.cpp)
  target_link_libraries(slopomatic PRIVATE slop_app slop_platform_sdl slop_ui)
endif()

# --------------------------------------------------------------------- tests

if(SLOP_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
