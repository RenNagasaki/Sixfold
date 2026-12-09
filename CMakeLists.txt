cmake_minimum_required(VERSION 3.24)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "Target architectures")
set(CMAKE_OSX_DEPLOYMENT_TARGET 14.2 CACHE STRING "Minimum macOS version")

project(Sixfold LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Asserts stay active in every configuration, the tests rely on them.
foreach(config RELEASE RELWITHDEBINFO MINSIZEREL)
  string(REPLACE "-DNDEBUG" "" CMAKE_C_FLAGS_${config} "${CMAKE_C_FLAGS_${config}}")
  string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_${config} "${CMAKE_CXX_FLAGS_${config}}")
endforeach()

option(SIXFOLD_LONG_TESTS "Run the long test suites" OFF)

set(SIXFOLD_WARNINGS -Wall -Wextra -Werror)
set(SIXFOLD_SANITIZERS -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)

set(CORE_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/Sources/SixfoldCore/include)
set(ENGINE_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/Sources/SixfoldEngine/include)
set(DOCTEST_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty)

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Sources/SixfoldCore/*.cpp)
file(GLOB ENGINE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Sources/SixfoldEngine/*.cpp)
file(GLOB CORE_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Tests/CoreTests/*.cpp)
file(GLOB ENGINE_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Tests/EngineTests/*.cpp)
file(GLOB WAV_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/render/wav*.cpp)
file(GLOB RENDER_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/render/*.cpp)

set(ENGINE_FRAMEWORKS "-framework CoreAudio" "-framework AudioToolbox" "-framework CoreFoundation")

function(sixfold_core_library name)
  add_library(${name} STATIC ${CORE_SOURCES})
  target_include_directories(${name} PUBLIC ${CORE_INCLUDE})
  target_compile_options(${name} PRIVATE ${SIXFOLD_WARNINGS})
endfunction()

function(sixfold_engine_library name core)
  add_library(${name} STATIC ${ENGINE_SOURCES})
  target_include_directories(${name} PUBLIC ${ENGINE_INCLUDE})
  target_link_libraries(${name} PUBLIC ${core} ${ENGINE_FRAMEWORKS})
  target_compile_options(${name} PRIVATE ${SIXFOLD_WARNINGS})
endfunction()

function(sixfold_instrument name)
  target_compile_options(${name} PRIVATE ${SIXFOLD_SANITIZERS})
  target_link_options(${name} PUBLIC -fsanitize=address,undefined)
endfunction()

sixfold_core_library(sixfold_core)
sixfold_engine_library(sixfold_engine sixfold_core)

sixfold_core_library(sixfold_core_asan)
sixfold_instrument(sixfold_core_asan)
sixfold_engine_library(sixfold_engine_asan sixfold_core_asan)
sixfold_instrument(sixfold_engine_asan)

add_executable(sixfold_core_tests ${CORE_TEST_SOURCES} ${WAV_SOURCES})
target_include_directories(sixfold_core_tests SYSTEM PRIVATE ${DOCTEST_INCLUDE})
target_include_directories(sixfold_core_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tools/render)
target_link_libraries(sixfold_core_tests PRIVATE sixfold_core)
target_compile_options(sixfold_core_tests PRIVATE ${SIXFOLD_WARNINGS})

add_executable(sixfold_engine_tests ${ENGINE_TEST_SOURCES})
target_include_directories(sixfold_engine_tests SYSTEM PRIVATE ${DOCTEST_INCLUDE})
target_include_directories(sixfold_engine_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Sources/SixfoldEngine)
target_link_libraries(sixfold_engine_tests PRIVATE sixfold_engine_asan)
target_compile_options(sixfold_engine_tests PRIVATE ${SIXFOLD_WARNINGS})
sixfold_instrument(sixfold_engine_tests)

add_executable(sixfold-render ${RENDER_SOURCES})
target_link_libraries(sixfold-render PRIVATE sixfold_core)
target_compile_options(sixfold-render PRIVATE ${SIXFOLD_WARNINGS})

if(SIXFOLD_LONG_TESTS)
  set(SIXFOLD_SUITE_ARG "--test-suite=*")
else()
  set(SIXFOLD_SUITE_ARG "--test-suite-exclude=long")
endif()

enable_testing()
add_test(NAME sixfold_core_tests COMMAND sixfold_core_tests ${SIXFOLD_SUITE_ARG})
add_test(NAME sixfold_engine_tests COMMAND sixfold_engine_tests ${SIXFOLD_SUITE_ARG})
