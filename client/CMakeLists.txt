# Windows client for Assassin's Creed Revelations multiplayer (PC):
#   dinput8.dll     - the injector (Orbit/Uplay replacement + hostname redirect), 32-bit like the game
#   acr-launcher.exe - installs/updates the client files from a server and starts the game
#
# Visual Studio:  cmake -S client -B build-client -A Win32 && cmake --build build-client --config Release
# MinGW (Linux):  cmake -S client -B build-client -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake && cmake --build build-client
cmake_minimum_required(VERSION 3.16)
project(acr_client VERSION 0.1.0 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "The client is Windows-only; use the MinGW toolchain file to cross-compile.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "ACRMP.exe is a 32-bit program: build the client for 32-bit (-A Win32).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)

add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0601)
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # no VC++ redistributable needed
  add_compile_options(/W4 /utf-8)
else()
  add_compile_options(-Wall -Wextra)
  add_link_options(-static -static-libgcc -static-libstdc++ $<$<CONFIG:Release>:-s>)
endif()

add_library(acr_client_common STATIC common/log.cpp)
target_include_directories(acr_client_common PUBLIC common)

# ---- server core for offline mode (runs inside the game when no server answers) ----
# zlib is built from source so the 32-bit client needs nothing preinstalled.
include(FetchContent)
FetchContent_Declare(zlib URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
  URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23)
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(zlib)
set(ACR_ROOT ${ROOT})
include(${ROOT}/cmake/acr_core_sources.cmake)
add_library(acr_core_client STATIC ${ACR_CORE_SOURCES})
target_include_directories(acr_core_client PUBLIC ${ROOT}/src ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
target_compile_definitions(acr_core_client PRIVATE ACR_VERSION="${PROJECT_VERSION}-client" $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:__USE_MINGW_ANSI_STDIO=1>)
target_link_libraries(acr_core_client PUBLIC zlibstatic ws2_32)

# ---- injector ----
if(MSVC)
  set(DINPUT8_DEF injector/dinput8.def)
else()
  set(DINPUT8_DEF injector/dinput8_mingw.def)
endif()
add_library(acr_injector SHARED
  injector/dllmain.cpp
  injector/config.cpp
  injector/iat.cpp
  injector/net_redirect.cpp
  injector/bot_test.cpp
  injector/crash_log.cpp
  injector/hook.cpp
  injector/probe.cpp
  injector/console.cpp
  injector/peerlog.cpp
  injector/animlog.cpp
  injector/breakers.cpp
  injector/menu_movie.cpp
  injector/menu_page.cpp
  injector/profile.cpp
  injector/rules.cpp
  injector/pb_bots.cpp
  injector/orbit_api.cpp
  injector/uplay_r1.cpp
  injector/dinput8_proxy.cpp
  injector/offline.cpp
  injector/input.cpp
  ${DINPUT8_DEF}
)
set_target_properties(acr_injector PROPERTIES OUTPUT_NAME dinput8 PREFIX "")
target_link_libraries(acr_injector PRIVATE acr_client_common acr_core_client ws2_32)

# ---- launcher ----
add_executable(acr-launcher
  launcher/main.cpp
  launcher/http.cpp
  launcher/install.cpp
  ${ROOT}/src/crypto/sha256.cpp
  ${ROOT}/src/dist/client_manifest.cpp
)
target_include_directories(acr-launcher PRIVATE ${ROOT}/src)
target_link_libraries(acr-launcher PRIVATE acr_client_common winhttp)
if(NOT MSVC)
  target_link_options(acr-launcher PRIVATE -municode)
endif()

install(TARGETS acr_injector acr-launcher RUNTIME DESTINATION .)
install(FILES acr-client.ini.example DESTINATION .)

# ---- mock game test (MinGW only: it needs GCC's thiscall attribute and quoted asm symbols) ----
# Builds tests/mockgame/{ACRMP.exe, ubiorbitapi_r2_loader.dll, uplay_r1_loader.dll}: a stand-in for
# the game that calls every redirected import like ACRMP.exe does. Run it on Windows next to a
# dinput8.dll with client/tests/run_mock_game.ps1 (CI does this for the MinGW and MSVC builds).
option(ACR_CLIENT_MOCK_TEST "Build the mock game test" ON)
if(ACR_CLIENT_MOCK_TEST AND NOT MSVC)
  set(MOCK_DIR ${CMAKE_BINARY_DIR}/mockgame)
  find_program(DLLTOOL NAMES i686-w64-mingw32-dlltool dlltool REQUIRED)
  foreach(lib orbit uplay)
    add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/libmock_${lib}.a
      COMMAND ${DLLTOOL} -d ${CMAKE_CURRENT_SOURCE_DIR}/tests/mock_${lib}_imports.def -l ${CMAKE_BINARY_DIR}/libmock_${lib}.a
      DEPENDS tests/mock_${lib}_imports.def)
  endforeach()
  add_custom_target(mock_import_libs DEPENDS ${CMAKE_BINARY_DIR}/libmock_orbit.a ${CMAKE_BINARY_DIR}/libmock_uplay.a)
  add_library(mock_orbit SHARED tests/mock_platform.cpp tests/mock_orbit.def)
  add_library(mock_uplay SHARED tests/mock_platform.cpp tests/mock_uplay.def)
  set_target_properties(mock_orbit PROPERTIES OUTPUT_NAME ubiorbitapi_r2_loader PREFIX "" RUNTIME_OUTPUT_DIRECTORY ${MOCK_DIR})
  set_target_properties(mock_uplay PROPERTIES OUTPUT_NAME uplay_r1_loader PREFIX "" RUNTIME_OUTPUT_DIRECTORY ${MOCK_DIR})
  add_executable(mock_game tests/mock_game.cpp)
  add_dependencies(mock_game mock_import_libs)
  set_target_properties(mock_game PROPERTIES OUTPUT_NAME ACRMP RUNTIME_OUTPUT_DIRECTORY ${MOCK_DIR})
  target_compile_options(mock_game PRIVATE -Wno-cast-function-type)
  target_link_libraries(mock_game PRIVATE ${CMAKE_BINARY_DIR}/libmock_orbit.a ${CMAKE_BINARY_DIR}/libmock_uplay.a dinput8 ws2_32)
endif()
