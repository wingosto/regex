# Builds the library, the rx program and the tests on Windows, Linux and macOS, with GCC or clang (on Windows: MinGW-w64).
#
#     cmake -S . -B build/cmake && cmake --build build/cmake -j && ctest --test-dir build/cmake -j 4
#
# In another project: add_subdirectory(regex) and target_link_libraries(yours PRIVATE rx::rx).
cmake_minimum_required(VERSION 3.16)
project(rx C)

if(NOT CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" OR MSVC)
  message(FATAL_ERROR "rx needs GCC or clang; on Windows those of MinGW-w64. This is ${CMAKE_C_COMPILER_ID}.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "rx needs a 64-bit system")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, Release, ..." FORCE)
endif()
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(top ON)
else()
  set(top OFF)
endif()

option(RX_TESTS "Build the tests" ${top})
option(RX_TOOL "Build the rx program" ${top})
option(RX_WERROR "Stop at warnings" OFF)
option(RX_GUARD "Stop on any access past an allocation or after a free, see tests/guard.c; slow" OFF)
set(RX_SANITIZE "" CACHE STRING "For -fsanitize=, such as address,undefined or thread")
set(RX_DEFINE "" CACHE STRING "Switches of src/rx_config.h, such as RX_WITH_UNICODE_AGE=0;RX_WITH_LOGGING=1")
set(RX_ARCH "x86-64-v2" CACHE STRING "For -march=, on x86-64 only; AVX2 is used where there is one, whatever this says")

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

add_library(rx STATIC
  src/automata.c src/batch.c src/captures.c src/dfa.c src/literal.c src/nfa.c src/parse.c src/pikevm.c src/prefilter.c src/regex.c
  src/strategy.c src/syntax.c src/table.c src/team.c src/unicode.c src/unicode_tables.c src/util.c src/word_tables.c)
add_library(rx::rx ALIAS rx)
target_include_directories(rx PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src> $<INSTALL_INTERFACE:include>)
target_compile_definitions(rx PUBLIC ${RX_DEFINE})
target_link_libraries(rx PUBLIC Threads::Threads)

add_library(rx_flags INTERFACE)
target_compile_features(rx_flags INTERFACE c_std_17)
target_compile_options(rx_flags INTERFACE $<$<CONFIG:Release>:-O2>)       # after the -O3 of CMake: what everything was measured with
target_compile_options(rx_flags INTERFACE -fno-math-errno -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wcast-qual -Wundef
  $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-string-conversion -Wno-pass-failed>
  $<$<C_COMPILER_ID:AppleClang>:-Wno-deprecated-declarations>      # sprintf in the tests
  $<$<AND:$<C_COMPILER_ID:GNU>,$<VERSION_LESS:$<C_COMPILER_VERSION>,16>>:-Wno-clobbered>      # sees things around setjmp that are not there
  $<$<BOOL:${RX_WERROR}>:-Werror>)
# A universal binary for macOS is compiled for both processors at once: there -Xarch_x86_64 keeps the option from the other one.
if(APPLE AND CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
  target_compile_options(rx_flags INTERFACE "SHELL:-Xarch_x86_64 -march=${RX_ARCH}")
elseif(NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND RX_ARCH)
  target_compile_options(rx_flags INTERFACE -march=${RX_ARCH})
endif()
if(WIN32)
  target_compile_definitions(rx_flags INTERFACE __USE_MINGW_ANSI_STDIO=1)      # or GCC before 14 does not know %zu
endif()
if(RX_SANITIZE)
  target_compile_options(rx_flags INTERFACE -fsanitize=${RX_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
  target_link_options(rx PUBLIC -fsanitize=${RX_SANITIZE})
endif()
if(RX_GUARD)
  add_library(rx_guard OBJECT tests/guard.c)
  target_link_libraries(rx_guard PRIVATE rx_flags)
  target_sources(rx PRIVATE $<TARGET_OBJECTS:rx_guard>)
  target_compile_options(rx_flags INTERFACE -fstack-protector-strong $<$<NOT:$<STREQUAL:$<TARGET_PROPERTY:NAME>,rx_guard>>:SHELL:-g$<SEMICOLON>SHELL:-include$<SEMICOLON>${CMAKE_CURRENT_SOURCE_DIR}/tests/guard.h>)
endif()
target_link_libraries(rx PRIVATE $<BUILD_INTERFACE:rx_flags>)

if(RX_DEFINE MATCHES "RX_WITH_STD=0")   # then whoever uses the library has to provide three functions; the programs here take these
  add_library(rx_port OBJECT tests/port.c)
  set(port $<TARGET_OBJECTS:rx_port>)
endif()

if(RX_TOOL OR RX_TESTS)
  add_executable(rx_tool src/tools/rx.c ${port})
  set_target_properties(rx_tool PROPERTIES OUTPUT_NAME rx)
  target_link_libraries(rx_tool PRIVATE rx rx_flags)
  if(WIN32)
    target_link_options(rx_tool PRIVATE -municode)
  endif()
endif()

if(RX_TESTS)
  enable_testing()
  set(programs vec suite features)
  if(NOT RX_DEFINE MATCHES "=0")        # these need everything
    list(APPEND programs unit automata fuzz bench cores)
  endif()
  foreach(t IN LISTS programs)
    add_executable(rx_${t} tests/${t}.c ${port})
    set_target_properties(rx_${t} PROPERTIES OUTPUT_NAME ${t})
    target_link_libraries(rx_${t} PRIVATE rx rx_flags)
  endforeach()
  set(RX_FUZZ 6000 CACHE STRING "Patterns in each of the 6 fuzz tests")
  add_test(NAME vec COMMAND rx_vec)
  add_test(NAME suite COMMAND rx_suite)
  add_test(NAME features COMMAND rx_features)
  if("unit" IN_LIST programs)
    add_test(NAME unit COMMAND rx_unit)
    foreach(i RANGE 3)
      add_test(NAME automata${i} COMMAND rx_automata "#${i}")
    endforeach()
    foreach(i RANGE 5)
      add_test(NAME fuzz${i} COMMAND rx_fuzz ${RX_FUZZ} 1${i})
    endforeach()
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
      foreach(i RANGE 3)
        add_test(NAME python${i} COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/diff_python.py" 5000 1${i} $<TARGET_FILE:rx_tool>)
      endforeach()
    endif()
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS rx ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES src/rx.h src/rx_config.h src/rx_automata.h src/rx_syntax.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if(RX_TOOL)
  install(TARGETS rx_tool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
