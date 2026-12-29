cmake_minimum_required(VERSION 3.16)
project(acr_server VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ACR_BUILD_TESTS "Build unit tests" ON)

find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

# Core library: everything except main(). Embeddable (e.g. into an emulator).
set(ACR_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
include(cmake/acr_core_sources.cmake)
add_library(acr_core STATIC ${ACR_CORE_SOURCES})
target_include_directories(acr_core PUBLIC src)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE ACR_GIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT ACR_GIT)
  set(ACR_GIT unknown)
endif()
target_compile_definitions(acr_core PRIVATE ACR_VERSION="${PROJECT_VERSION}-${ACR_GIT}")
target_link_libraries(acr_core PUBLIC ZLIB::ZLIB Threads::Threads)
if(WIN32)
  target_link_libraries(acr_core PUBLIC ws2_32)
endif()
if(MSVC)
  target_compile_options(acr_core PRIVATE /W4)
else()
  target_compile_options(acr_core PRIVATE -Wall -Wextra)
endif()

add_executable(acr-dedicated src/main.cpp)
target_link_libraries(acr-dedicated PRIVATE acr_core)

if(ACR_BUILD_TESTS)
  enable_testing()
  add_executable(acr_tests tests/tests.cpp)
  target_link_libraries(acr_tests PRIVATE acr_core)
  add_test(NAME acr_tests COMMAND acr_tests)
endif()
