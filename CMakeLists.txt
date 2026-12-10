cmake_minimum_required(VERSION 3.20)
# Major and minor are set here; CI supplies the last number for each release.
project(OmenWinDrv VERSION 1.5.0 LANGUAGES CXX RC)

set(OMEN_BUILD_NUMBER "" CACHE STRING "Replaces the last number of the version")
# CI marks builds that are not a release, e.g. "+g1a2b3c4".
set(OMEN_VERSION_SUFFIX "" CACHE STRING "Appended to the version")
set(OMEN_PATCH ${PROJECT_VERSION_PATCH})
if(NOT OMEN_BUILD_NUMBER STREQUAL "")
    set(OMEN_PATCH ${OMEN_BUILD_NUMBER})
endif()
set(OMEN_VERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${OMEN_PATCH}${OMEN_VERSION_SUFFIX}")
configure_file(src/version.h.in generated/version.h @ONLY)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static C runtime: the binaries need nothing but Windows itself.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/permissive->")
add_link_options(/DYNAMICBASE /NXCOMPAT /guard:cf)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/guard:cf>")

add_library(omencore STATIC src/parse.cpp src/lighting.cpp src/fan.cpp src/gpu.cpp src/driver.cpp)
target_include_directories(omencore PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")

# Version details shown in each file's Properties.
foreach(target omenrgb omen-key-agent)
    if(target STREQUAL "omenrgb")
        set(OMEN_DESCRIPTION "OMEN keyboard lighting and fan control")
    else()
        set(OMEN_DESCRIPTION "OMEN key agent")
    endif()
    set(OMEN_FILENAME "${target}.exe")
    configure_file(src/version.rc.in "generated/${target}.rc" @ONLY)
endforeach()

add_executable(omenrgb "${CMAKE_CURRENT_BINARY_DIR}/generated/omenrgb.rc" src/main.cpp src/bios_wmi.cpp src/platform_win.cpp src/pipe.cpp src/metrics.cpp)
target_link_libraries(omenrgb PRIVATE omencore wbemuuid ole32 oleaut32 comsuppw pdh advapi32 shell32 setupapi cfgmgr32 iphlpapi)

add_executable(omen-key-agent WIN32 src/agent.cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/omen-key-agent.rc")
target_link_libraries(omen-key-agent PRIVATE advapi32 user32)

enable_testing()
add_executable(omentests tests/tests.cpp)
target_link_libraries(omentests PRIVATE omencore)
add_test(NAME omentests COMMAND omentests)
