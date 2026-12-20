cmake_minimum_required(VERSION 3.16)
project(TaskScheduler VERSION 1.0.0 LANGUAGES CXX)

# ---------------------------------------------------------------- options
option(TS_BUILD_TESTS       "Build the unit / concurrency tests"      ON)
option(TS_BUILD_BENCHMARKS  "Build the benchmark executable"          ON)
option(TS_ENABLE_ASAN       "AddressSanitizer"                        OFF)
option(TS_ENABLE_UBSAN      "UndefinedBehaviorSanitizer"              OFF)
option(TS_ENABLE_TSAN       "ThreadSanitizer (cannot be combined with ASan)" OFF)
option(TS_WARNINGS_AS_ERRORS "Treat warnings as errors"               OFF)

# Release is the default build type (-O3 -DNDEBUG). Use -DCMAKE_BUILD_TYPE=Debug for debugging.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Threads REQUIRED)

# ------------------------------------------------------------ sanitizers
include(CheckCXXSourceCompiles)
function(ts_check_sanitizer flag out_var)
  set(CMAKE_REQUIRED_FLAGS "${flag}")
  set(CMAKE_REQUIRED_LINK_OPTIONS "${flag}")
  check_cxx_source_compiles("int main() { return 0; }" ${out_var})
  set(${out_var} ${${out_var}} PARENT_SCOPE)
endfunction()

if(TS_ENABLE_TSAN AND TS_ENABLE_ASAN)
  message(FATAL_ERROR "ThreadSanitizer cannot be combined with AddressSanitizer")
endif()

set(TS_SANITIZER_LIST "")
if(TS_ENABLE_ASAN)
  ts_check_sanitizer("-fsanitize=address" TS_HAVE_ASAN)
  if(NOT TS_HAVE_ASAN)
    message(FATAL_ERROR "AddressSanitizer is not supported by this compiler")
  endif()
  list(APPEND TS_SANITIZER_LIST address)
endif()
if(TS_ENABLE_UBSAN)
  ts_check_sanitizer("-fsanitize=undefined" TS_HAVE_UBSAN)
  if(NOT TS_HAVE_UBSAN)
    message(FATAL_ERROR "UndefinedBehaviorSanitizer is not supported by this compiler")
  endif()
  list(APPEND TS_SANITIZER_LIST undefined)
endif()
if(TS_ENABLE_TSAN)
  ts_check_sanitizer("-fsanitize=thread" TS_HAVE_TSAN)
  if(NOT TS_HAVE_TSAN)
    message(FATAL_ERROR "ThreadSanitizer is not supported on this platform/compiler")
  endif()
  list(APPEND TS_SANITIZER_LIST thread)
endif()

if(TS_SANITIZER_LIST)
  string(REPLACE ";" "," TS_SANITIZER_STR "${TS_SANITIZER_LIST}")
  add_compile_options(-fsanitize=${TS_SANITIZER_STR} -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${TS_SANITIZER_STR})
  if(TS_ENABLE_UBSAN)
    add_compile_options(-fno-sanitize-recover=undefined)  # make UB failures fatal
  endif()
else()
  set(TS_SANITIZER_STR "none")
endif()

# ---------------------------------------------------------------- warnings
add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)
if(TS_WARNINGS_AS_ERRORS)
  add_compile_options(-Werror)
endif()

# --------------------------------------------------------- build info header
if(CMAKE_BUILD_TYPE)
  set(TS_BUILD_TYPE_STR "${CMAKE_BUILD_TYPE}")
  string(TOUPPER "${CMAKE_BUILD_TYPE}" _ts_cfg)
  set(TS_EFFECTIVE_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_ts_cfg}}")
else()
  set(TS_BUILD_TYPE_STR "multi-config")
  set(TS_EFFECTIVE_FLAGS "${CMAKE_CXX_FLAGS}")
endif()
string(STRIP "${TS_EFFECTIVE_FLAGS}" TS_EFFECTIVE_FLAGS)
configure_file(cmake/build_info.hpp.in ${CMAKE_BINARY_DIR}/generated/build_info.hpp @ONLY)

# ------------------------------------------------------------------ library
add_library(tasksched STATIC
  src/indexed_min_heap.cpp
  src/task_scheduler.cpp
  src/thread_pool.cpp)
target_include_directories(tasksched PUBLIC include)
target_link_libraries(tasksched PUBLIC Threads::Threads)
target_compile_features(tasksched PUBLIC cxx_std_17)

# ------------------------------------------------------------- executables
add_executable(task_scheduler_demo src/main.cpp)
target_link_libraries(task_scheduler_demo PRIVATE tasksched)

if(TS_BUILD_BENCHMARKS)
  add_executable(benchmark_runner benchmarks/benchmark.cpp)
  target_include_directories(benchmark_runner PRIVATE benchmarks ${CMAKE_BINARY_DIR}/generated)
  target_link_libraries(benchmark_runner PRIVATE tasksched)
endif()

# ------------------------------------------------------------------- tests
if(TS_BUILD_TESTS)
  enable_testing()
  foreach(t heap_tests scheduler_tests concurrency_tests)
    add_executable(${t} tests/${t}.cpp tests/test_main.cpp)
    target_include_directories(${t} PRIVATE tests)
    target_link_libraries(${t} PRIVATE tasksched)
    add_test(NAME ${t} COMMAND ${t})
    set_tests_properties(${t} PROPERTIES TIMEOUT 600)
  endforeach()
endif()

message(STATUS "Build type: ${TS_BUILD_TYPE_STR} | compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} | sanitizers: ${TS_SANITIZER_STR}")
