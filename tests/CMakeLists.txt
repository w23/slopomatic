# Unit tests link the libraries directly and never touch GL or a socket.
# Integration tests drive the real binaries against a local mock endpoint.

include(FetchContent)
find_package(doctest QUIET)
if(NOT doctest_FOUND)
  message(STATUS "doctest not found on the system; fetching v2.4.11")
  # Header-only, so take the header and skip its CMake entirely: pointing
  # SOURCE_SUBDIR at a directory with no CMakeLists.txt makes FetchContent
  # download without configuring. Its cmake_minimum_required(VERSION 3.0) is
  # rejected outright by CMake 4, and nothing in its build is used here -- the
  # test-discovery module below is just a file in the tree.
  FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG v2.4.11
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR headers-only-do-not-configure)
  FetchContent_MakeAvailable(doctest)

  add_library(slop_doctest INTERFACE)
  target_include_directories(slop_doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})
  add_library(doctest::doctest ALIAS slop_doctest)
endif()

add_executable(slop_tests
  unit/main.cpp
  unit/test_store.cpp
  unit/test_diagnostics.cpp
  unit/test_config.cpp
  unit/test_util.cpp
  unit/test_font.cpp
  unit/test_chat.cpp
  unit/test_tools.cpp
  unit/test_agent.cpp
  unit/test_transcript.cpp
  unit/test_edit_diff.cpp)
target_link_libraries(slop_tests PRIVATE
  slop_app slop_agent doctest::doctest nlohmann_json::nlohmann_json)

# Unit tests touch no driver, so leak detection stays fully on for them.
# halt_on_error matters for UBSan, which otherwise prints and carries on -- a
# test would pass straight through undefined behaviour.
set(SLOP_UNIT_ENV
  "ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=1:strict_string_checks=1"
  "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1"
  "TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1")

# One ctest entry per doctest test case, so failures name themselves. Discovery
# runs the binary at build time, which TSan refuses to do under the kernel's
# address-space randomisation -- scripts/test.sh can only wrap ctest, not the
# build. For that build, register the binary as a single test instead.
if(NOT SLOP_SANITIZER STREQUAL "thread"
   AND TARGET doctest::doctest
   AND EXISTS "${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake")
  list(APPEND CMAKE_MODULE_PATH "${doctest_SOURCE_DIR}/scripts/cmake")
  include(doctest)
  doctest_discover_tests(slop_tests
                         PROPERTIES TIMEOUT 60 LABELS unit ENVIRONMENT "${SLOP_UNIT_ENV}")
else()
  add_test(NAME unit COMMAND slop_tests)
  set_tests_properties(unit PROPERTIES
    TIMEOUT 120 LABELS unit ENVIRONMENT "${SLOP_UNIT_ENV}")
endif()

# ---------------------------------------------------------------- integration

find_package(Python3 COMPONENTS Interpreter QUIET)
if(NOT Python3_FOUND OR NOT TARGET headslop)
  message(STATUS "integration tests skipped (need python3 and headslop)")
  return()
endif()

set(SLOP_IT "${CMAKE_CURRENT_SOURCE_DIR}/integration/run.py")

# Every one of these is bounded: a hung test must fail, not wedge the run.
set(SLOP_IT_CASES
  render_basic          # renders at all, at the requested size
  orientation           # PNG is not upside down
  flat_colour           # exact pixels for a flat shader
  compile_error_lines   # driver line numbers match the file
  time_behaviour        # --time is deterministic and actually changes the frame
  cli_matrix            # exit codes for help, bad flags, missing files
  broken_no_prompt      # broken shader without a prompt writes nothing
  missing_file_uses_builtin      # absent shader falls back, writes nothing
  builtin_saved_after_first_edit # ...until an edit compiles
  agent_turn            # full scripted turn over real SSE
  agent_no_vision       # screenshot tool withheld
  agent_write_refused   # write is off by default, and says so when called
  agent_edit_budget     # editing past the budget compiles without being asked
  agent_edit_size_refused # one edit over --max-edit-size is refused, not applied
  agent_strict_edit       # --strict: one edit compiles, saves and photographs itself
  agent_strict_refuses    # ...and one that will not compile is undone
  agent_strict_line_length # ...and one that writes a long line never reaches the driver
  agent_move_block      # rearranging lines without retyping them
  agent_request_params  # --params reaches the wire; a bad one stops the run
  agent_repairs_shader  # a shader broken at startup gets fixed
  agent_http_400        # fails fast, writes nothing
  agent_retry_503       # retries and recovers
  agent_non_streaming   # server ignoring stream:true
  agent_call_streams    # a tool call echoed while it is still being typed
  agent_call_abandoned  # ...and a stream that dies half way through one
  agent_retry_budget    # budget exhausted, declines, explains how to resume
  cancel_midstream)     # SIGTERM during a live stream

# Leak detection stays on for the binaries too; the driver's own allocations are
# suppressed by module rather than by switching detection off wholesale.
set(SLOP_IT_ENV
  "ASAN_OPTIONS=detect_leaks=1"
  "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp"
  "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")

foreach(case ${SLOP_IT_CASES})
  add_test(NAME it.${case}
           COMMAND ${Python3_EXECUTABLE} ${SLOP_IT} ${case} $<TARGET_FILE:headslop>)
  set_tests_properties(it.${case} PROPERTIES
    TIMEOUT 120 LABELS integration SKIP_RETURN_CODE 77 ENVIRONMENT "${SLOP_IT_ENV}")
endforeach()

# slopomatic needs SDL's offscreen driver; the test skips itself if unavailable.
if(TARGET slopomatic)
  # The overlay build: a full turn driven through the windowed binary.
  foreach(case windowed_turn windowed_strict_turn windowed_font cancel_windowed)
    add_test(NAME it.${case}
             COMMAND ${Python3_EXECUTABLE} ${SLOP_IT} ${case} $<TARGET_FILE:slopomatic>)
    set_tests_properties(it.${case} PROPERTIES
      TIMEOUT 120 LABELS integration SKIP_RETURN_CODE 77 ENVIRONMENT "${SLOP_IT_ENV}")
  endforeach()
endif()

