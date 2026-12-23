cmake_minimum_required(VERSION 3.16)
project(bluefs VERSION 0.1.0 LANGUAGES CXX)

# Builds libbluefs.so and libbluefs.a from one set of position-independent
# objects. The include root is the top of this source tree: consumers add
# it to their include path and include "bluefs/BlueFS.h".

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(BLUEFS_BUILD_SHARED "Build libbluefs.so" ON)
option(BLUEFS_BUILD_STATIC "Build libbluefs.a" ON)
option(BLUEFS_BUILD_TESTS "Build bluefs_test" ON)

if(NOT BLUEFS_BUILD_SHARED AND NOT BLUEFS_BUILD_STATIC)
  message(FATAL_ERROR
    "Enable at least one of BLUEFS_BUILD_SHARED and BLUEFS_BUILD_STATIC")
endif()

set(BLUEFS_SOURCES
  bluefs/Allocator.cc
  bluefs/AllocatorBase.cc
  bluefs/BlueFS.cc
  bluefs/StupidAllocator.cc
  bluefs/bluefs_types.cc
  bluefs/compat/blk/Device.cc
  bluefs/compat/blk/PosixBlockDevice.cc
  bluefs/compat/common/JSONFormatter.cc
  bluefs/compat/common/Thread.cc
  bluefs/compat/common/buffer.cc
  bluefs/compat/common/ceph_context.cc
  bluefs/compat/common/ceph_hash.cc
  bluefs/compat/common/ceph_time.cc
  bluefs/compat/common/crc32c.cc
  bluefs/compat/common/page.cc
  bluefs/compat/common/perf_counters.cc
  bluefs/compat/include/utime.cc
  bluefs/compat/include/uuid.cc
)

find_package(Threads REQUIRED)

set(BLUEFS_INCLUDE_DIRS
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
  $<INSTALL_INTERFACE:include>)

add_library(bluefs_objects OBJECT ${BLUEFS_SOURCES})
set_target_properties(bluefs_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(bluefs_objects PUBLIC ${BLUEFS_INCLUDE_DIRS})
target_link_libraries(bluefs_objects PUBLIC Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(bluefs_objects PRIVATE -Wall -Wextra)
endif()

set(BLUEFS_TARGETS)

if(BLUEFS_BUILD_SHARED)
  add_library(bluefs SHARED $<TARGET_OBJECTS:bluefs_objects>)
  target_include_directories(bluefs PUBLIC ${BLUEFS_INCLUDE_DIRS})
  target_link_libraries(bluefs PUBLIC Threads::Threads)
  list(APPEND BLUEFS_TARGETS bluefs)
endif()

if(BLUEFS_BUILD_STATIC)
  # The output is libbluefs.a; the target is named apart from the shared
  # one so that both can be built into the same directory.
  add_library(bluefs_static STATIC $<TARGET_OBJECTS:bluefs_objects>)
  set_target_properties(bluefs_static PROPERTIES OUTPUT_NAME bluefs)
  target_include_directories(bluefs_static PUBLIC ${BLUEFS_INCLUDE_DIRS})
  target_link_libraries(bluefs_static PUBLIC Threads::Threads)
  list(APPEND BLUEFS_TARGETS bluefs_static)
endif()

if(BLUEFS_BUILD_TESTS)
  enable_testing()
  # Google Test 1.8.1 as a single source file, as the RocksDB tree vendors it.
  set(BLUEFS_GTEST_DIR
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/gtest-1.8.1/fused-src)
  if(BLUEFS_BUILD_SHARED)
    set(BLUEFS_TEST_LIBRARY bluefs)
  else()
    set(BLUEFS_TEST_LIBRARY bluefs_static)
  endif()
  # bluefs_add_test(<name> <source>...)
  function(bluefs_add_test name)
    add_executable(${name} ${ARGN}
      ${BLUEFS_GTEST_DIR}/gtest/gtest-all.cc
      ${BLUEFS_GTEST_DIR}/gtest/gtest_main.cc)
    target_include_directories(${name} PRIVATE ${BLUEFS_GTEST_DIR})
    target_link_libraries(${name} PRIVATE ${BLUEFS_TEST_LIBRARY})
    add_test(NAME ${name} COMMAND ${name})
  endfunction()

  bluefs_add_test(bluefs_test test/bluefs_test.cc)
  # The tests of bluefs-tool call its commands in-process.
  bluefs_add_test(bluefs_tool_test test/bluefs_tool_test.cc tools/bluefs_tool.cc)
  # The tests ported from Ceph: test_bluefs.cc, test_bluefs_ex.cc and
  # test_bluestore_vselector.cc.
  bluefs_add_test(bluefs_ceph_test test/bluefs_ceph_test.cc)
  bluefs_add_test(bluefs_ex_test test/bluefs_ex_test.cc)
  bluefs_add_test(bluefs_vselector_test test/bluefs_vselector_test.cc)
endif()

# bluefs-tool: the offline commands for a BlueFS volume (tools/bluefs_tool.cc).
if(BLUEFS_BUILD_SHARED)
  set(BLUEFS_TOOL_LIBRARY bluefs)
else()
  set(BLUEFS_TOOL_LIBRARY bluefs_static)
endif()
add_executable(bluefs_tool tools/bluefs_tool.cc tools/bluefs_tool_main.cc)
set_target_properties(bluefs_tool PROPERTIES OUTPUT_NAME bluefs-tool)
target_link_libraries(bluefs_tool PRIVATE ${BLUEFS_TOOL_LIBRARY})

include(GNUInstallDirs)
install(TARGETS ${BLUEFS_TARGETS}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY bluefs DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
  FILES_MATCHING PATTERN "*.h")
install(FILES bluefs/COPYING-LGPL2.1 bluefs/COPYING-LGPL3
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/licenses/bluefs)
