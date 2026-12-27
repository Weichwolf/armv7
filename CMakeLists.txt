# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.25)
project(armv7 VERSION 0.1.0 LANGUAGES C CXX)

find_package(LLVM REQUIRED CONFIG)
if(NOT LLVM_VERSION_MAJOR EQUAL 19)
  message(FATAL_ERROR "armv7 requires LLVM 19")
endif()
if(APPLE)
  include(cmake/LLVM19Darwin.cmake)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(armv7_sources
  src/core.cpp src/runtime.hpp src/floating.cpp src/floating.hpp
  src/escape.cpp src/escape.hpp
  src/jit/decode.cpp src/jit/decode.hpp
  src/jit/image.cpp src/jit/image.hpp src/jit/native.cpp
  src/jit/calls.cpp src/jit/loops.cpp src/jit/lower.cpp src/jit/lower.hpp src/jit/arithmetic.cpp
  src/jit/memory.cpp src/jit/dsp.cpp src/jit/vfp.cpp)
add_library(armv7 STATIC ${armv7_sources})
target_include_directories(armv7 SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_link_libraries(armv7 PRIVATE LLVM)
add_library(armv7::core ALIAS armv7)
target_compile_features(armv7 PUBLIC cxx_std_23)
target_include_directories(armv7 PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_include_directories(armv7 PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_options(armv7 PRIVATE -Wall -Wextra -Wpedantic -Werror)
set_target_properties(armv7 PROPERTIES CXX_EXTENSIONS OFF EXPORT_NAME core)
# An edit to any preparation input invalidates cached compiler identities,
# including uncommitted source changes. No Git invocation is needed to build.
set(ARMV7_PREPARATION_INPUTS CMakeLists.txt cmake/LLVM19Darwin.cmake
  include/armv7/core.hpp include/armv7/memory.hpp
  src/jit/identity.hpp.in ${armv7_sources})
set(ARMV7_INPUT_HASHES "")
foreach(input IN LISTS ARMV7_PREPARATION_INPUTS)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${input}")
  file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${input}" input_hash)
  string(APPEND ARMV7_INPUT_HASHES "${input_hash}")
endforeach()
string(SHA256 ARMV7_SOURCE_ID "${ARMV7_INPUT_HASHES}")
configure_file(src/jit/identity.hpp.in generated/identity.hpp @ONLY)

include(GNUInstallDirs)
install(TARGETS armv7 EXPORT armv7Targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES include/armv7/core.hpp include/armv7/memory.hpp
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/armv7)
install(EXPORT armv7Targets NAMESPACE armv7:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/armv7)

include(CMakePackageConfigHelpers)
configure_package_config_file(cmake/armv7Config.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/armv7Config.cmake"
  INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/armv7")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/armv7ConfigVersion.cmake"
  VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/armv7Config.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/armv7ConfigVersion.cmake"
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/armv7")


option(ARMV7_BUILD_TESTING "Build instruction programs, interface tests and common kernels" ${PROJECT_IS_TOP_LEVEL})
if(ARMV7_BUILD_TESTING)
  include(CTest)
  find_program(ARMV7_AS NAMES llvm-mc-19 llvm-mc HINTS "${LLVM_TOOLS_BINARY_DIR}" REQUIRED)
  find_program(ARMV7_OBJCOPY NAMES llvm-objcopy-19 llvm-objcopy HINTS "${LLVM_TOOLS_BINARY_DIR}" REQUIRED)
  foreach(test IN ITEMS isa core bench)
    file(GLOB programs CONFIGURE_DEPENDS test/${test}/*.s)
    set(fixtures "")
    foreach(program IN LISTS programs)
      get_filename_component(stem "${program}" NAME_WE)
      set(output "${CMAKE_CURRENT_BINARY_DIR}/${test}-${stem}")
      add_custom_command(OUTPUT "${output}.bin"
        COMMAND "${ARMV7_AS}" -triple=thumbv7em-none-eabi -mcpu=cortex-m4
          -filetype=obj -o "${output}.o" "${program}"
        COMMAND "${ARMV7_OBJCOPY}" -O binary --only-section=.text "${output}.o" "${output}.bin"
        DEPENDS "${program}" VERBATIM)
      list(APPEND fixtures "${output}.bin")
    endforeach()
    add_executable(armv7_${test} test/${test}/main.cpp ${fixtures})
    target_link_libraries(armv7_${test} PRIVATE armv7::core)
    target_include_directories(armv7_${test} PRIVATE test)
    target_compile_definitions(armv7_${test} PRIVATE FIXTURE_PATH="${CMAKE_CURRENT_BINARY_DIR}/${test}-")
    target_compile_options(armv7_${test} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME ${test} COMMAND armv7_${test})
  endforeach()
  target_sources(armv7_isa PRIVATE test/isa/numeric.cpp)
  target_sources(armv7_core PRIVATE test/core/lifecycle.cpp)
  target_sources(armv7_bench PRIVATE test/bench/reference.cpp)
  target_include_directories(armv7_bench SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
  target_link_libraries(armv7_bench PRIVATE LLVM)
  target_compile_options(armv7_bench PRIVATE -O3)
  add_test(NAME calls_exact COMMAND armv7_bench calls exact)
  add_test(NAME calls_direct COMMAND armv7_bench calls direct)
  add_test(NAME bench_exact COMMAND armv7_bench all exact)
endif()

set(ARMV7_COREMARK_ROOT "" CACHE PATH "Optional local unmodified EEMBC CoreMark checkout")
if(ARMV7_BUILD_TESTING AND ARMV7_COREMARK_ROOT)
  set(port "${CMAKE_CURRENT_SOURCE_DIR}/test/bench/coremark")
  set(guest "${CMAKE_CURRENT_BINARY_DIR}/coremark")
  add_custom_command(OUTPUT "${guest}/text.bin" "${guest}/data.bin" "${guest}/functions"
    COMMAND "${CMAKE_COMMAND}" -E env "PATH=${LLVM_TOOLS_BINARY_DIR}:$ENV{PATH}"
      sh "${port}/build.sh" "${ARMV7_COREMARK_ROOT}" "${guest}"
    DEPENDS "${port}/start.s" "${port}/port.c" "${port}/build.sh" "${port}/link.ld"
      "${ARMV7_COREMARK_ROOT}/core_main.c" "${ARMV7_COREMARK_ROOT}/core_matrix.c"
      "${ARMV7_COREMARK_ROOT}/core_state.c" "${ARMV7_COREMARK_ROOT}/core_list_join.c"
      "${ARMV7_COREMARK_ROOT}/core_util.c" "${ARMV7_COREMARK_ROOT}/coremark.h"
      "${ARMV7_COREMARK_ROOT}/barebones/core_portme.h" VERBATIM)
  add_executable(armv7_coremark EXCLUDE_FROM_ALL test/bench/coremark/run.cpp
      "${guest}/text.bin" "${guest}/data.bin" "${guest}/functions")
  target_include_directories(armv7_coremark PRIVATE test)
  target_compile_definitions(armv7_coremark PRIVATE FIXTURE_PATH="${guest}/")
  target_compile_options(armv7_coremark PRIVATE -Wall -Wextra -Wpedantic -Werror)
  target_link_libraries(armv7_coremark PRIVATE armv7::core)
endif()

if(ARMV7_BUILD_TESTING)
  add_executable(armv7_differential EXCLUDE_FROM_ALL test/isa/differential.cpp)
  target_include_directories(armv7_differential PRIVATE test)
  target_compile_options(armv7_differential PRIVATE -Wall -Wextra -Wpedantic -Werror)
  target_link_libraries(armv7_differential PRIVATE armv7::core)
endif()
