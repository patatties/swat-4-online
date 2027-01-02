cmake_minimum_required(VERSION 3.16)
project(swat4-online CXX C RC)

# SWAT 4 is a 32-bit game, so everything here is built for 32-bit Windows.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "Bouw 32-bit: cmake -A Win32")
endif()

file(STRINGS "${CMAKE_SOURCE_DIR}/VERSION" SWAT4ONLINE_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/VERSION")
if(NOT SWAT4ONLINE_VERSION MATCHES "^[0-9]+[.][0-9]+[.][0-9]+$")
  message(FATAL_ERROR "VERSION moet drie getallen bevatten: major.minor.patch")
endif()
string(REPLACE "." "," VERSION_WORDS "${SWAT4ONLINE_VERSION}")
function(add_version_resource TARGET_NAME TYPE FILENAME DESCRIPTION)
  set(resource "${CMAKE_CURRENT_BINARY_DIR}/${TARGET_NAME}-version.rc")
  configure_file(src/common/version.rc.in "${resource}" @ONLY)
  target_sources(${TARGET_NAME} PRIVATE "${resource}")
endfunction()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(SWAT4ONLINE_VERSION="${SWAT4ONLINE_VERSION}" UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
                        _WIN32_WINNT=0x0601 _CRT_SECURE_NO_WARNINGS)
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)

add_library(common STATIC src/common/dat.cpp src/common/util.cpp)
target_link_libraries(common PUBLIC shell32 ole32 uuid)

add_library(minhook STATIC
  third_party/minhook/src/buffer.c
  third_party/minhook/src/hook.c
  third_party/minhook/src/trampoline.c
  third_party/minhook/src/hde/hde32.c)

# The launcher: "SWAT 4.exe", with the game in "SWAT 4.bin" next to it.
add_executable(launcher WIN32 src/launcher/main.cpp src/launcher/pack.cpp src/launcher/update.cpp src/launcher/helper.cpp
               src/launcher/brand.cpp src/launcher/feedback.cpp src/launcher/launcher.rc)
add_version_resource(launcher VFT_APP "SWAT 4.exe" "SWAT 4 (swat4-online)")
set_target_properties(launcher PROPERTIES OUTPUT_NAME "SWAT 4")
if(SWAT4ONLINE_PAIR_SHA256)
  target_compile_definitions(launcher PRIVATE SWAT4ONLINE_PAIR_SHA256="${SWAT4ONLINE_PAIR_SHA256}")
endif()
target_link_options(launcher PRIVATE /MANIFEST:NO)
target_link_libraries(launcher PRIVATE common winhttp bcrypt wintrust crypt32 advapi32 user32 gdi32 shlwapi)

# The mod: loaded into the game by the launcher before the game's own code runs.
add_library(mod SHARED src/mod/dllmain.cpp src/mod/vfs.cpp src/mod/registry.cpp src/mod/testmode.cpp
            src/mod/net.cpp src/mod/steam.cpp src/mod/d3d.cpp src/mod/engine.cpp src/mod/display.cpp src/mod/borderless.cpp
            src/mod/audio.cpp)
add_version_resource(mod VFT_DLL "swat4online.dll" "SWAT 4 online mod")
set_target_properties(mod PROPERTIES OUTPUT_NAME "swat4online" PREFIX "")
target_link_libraries(mod PRIVATE common minhook d3d9 ws2_32 gdi32 shell32 shlwapi advapi32 user32 ole32 uuid dxguid winmm)

add_executable(probe EXCLUDE_FROM_ALL tests/probe.cpp)
target_link_libraries(probe PRIVATE advapi32)

# Loopback only: real hook functions with a stand-in for the native LAN browser and engine Exec.
add_executable(party-contract EXCLUDE_FROM_ALL tests/party.cpp)
target_link_libraries(party-contract PRIVATE ws2_32)

# Offline fixture only. The test executable replaces WinHttpOpen with abort.
add_executable(signed-channel-test EXCLUDE_FROM_ALL tests/signed-channel.cpp src/launcher/helper.cpp)
target_link_libraries(signed-channel-test PRIVATE common winhttp bcrypt wintrust crypt32 advapi32)

add_executable(helper-test EXCLUDE_FROM_ALL tests/helper-test.cpp tests/helper-test.rc)
target_link_libraries(helper-test PRIVATE common winhttp bcrypt wintrust crypt32 advapi32)
