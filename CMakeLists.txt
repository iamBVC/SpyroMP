# SpyroMP — native build.
#
#   tools/setup_toolchain.sh   one-time: wasi-sdk, wasm2c and static SDL3
#                              into build/toolchain (run from Git Bash)
#   ./build.ps1                configure + build into build/win64
#
# Two halves:
#   1. cmake/wasm (ExternalProject, wasi-sdk toolchain): game C + PsyZ core
#      -> spyro.wasm. ILP32 with PS1 RAM at its real addresses.
#   2. this project (host MSVC, clang or gcc): wasm2c turns the module into C,
#      which is compiled for the host and linked with the host runtime
#      (src/native/host) and PsyZ's SDL3 platform layer, built natively.

cmake_minimum_required(VERSION 3.21)
project(spyromp C CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The host C uses C11 (_Noreturn) and C99 designated initializers; MSVC's
# default C89/C90 rejects both. The wasm sub-build keeps its own flags.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# MSVC's C11 has no _Atomic keyword; the wasm2c runtime only uses it for the
# (single-threaded, unused) shared-memory path.
if(MSVC)
  add_compile_definitions("_Atomic=")
endif()
if(POLICY CMP0225)
  cmake_policy(SET CMP0225 NEW)
endif()

if(APPLE)
  if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    message(FATAL_ERROR "the native build targets macOS on arm64 only")
  endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|x86_64|AMD64")
    message(FATAL_ERROR "the native build targets Linux on arm64 or x86_64 only")
  endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "the native build targets Windows x64 only (the PS1 "
                        "address space needs a 64-bit process)")
  endif()
else()
  message(FATAL_ERROR "unsupported platform ${CMAKE_SYSTEM_NAME}")
endif()

if(MSVC)
  set(NATIVE_OPT /O2)
  set(NATIVE_NOWARN /W0)
else()
  set(NATIVE_OPT -O2)
  set(NATIVE_NOWARN -w)
endif()

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(PSYZ ${ROOT}/third_party/psyz/psyz)
set(TOMLC17 ${ROOT}/third_party/tomlc17/src)
set(IMGUI ${ROOT}/third_party/imgui)
set(IMPLOT ${ROOT}/third_party/implot)

set(TOOLCHAIN ${ROOT}/build/toolchain CACHE PATH "tools/setup_toolchain.sh output")
set(WASI_SDK ${TOOLCHAIN}/wasi-sdk-34.0)
set(WASM2C_RT ${TOOLCHAIN}/wasm2c-runtime)
find_program(WASM2C wasm2c PATHS ${TOOLCHAIN}/wabt-1.0.42/bin NO_DEFAULT_PATH)
if(NOT WASM2C OR NOT EXISTS ${WASM2C_RT}/wasm-rt-impl.c
   OR NOT (EXISTS ${WASI_SDK}/bin/clang OR EXISTS ${WASI_SDK}/bin/clang.exe))
  message(FATAL_ERROR "toolchain missing in ${TOOLCHAIN}: run tools/setup_toolchain.sh")
endif()
# SDL3: the pinned static build from tools/setup_toolchain.sh; only that prefix
# is searched, so a system (shared) SDL3 is never picked up instead.
find_package(SDL3 REQUIRED CONFIG COMPONENTS SDL3-static
    PATHS ${TOOLCHAIN}/sdl3 NO_DEFAULT_PATH)
# The code generators in tools/spyrotool.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(SPYROTOOL ${Python3_EXECUTABLE} -m spyrotool)
file(GLOB spyrotool_sources CONFIGURE_DEPENDS ${ROOT}/tools/spyrotool/*.py)

# --- 1. wasm module -----------------------------------------------------------
include(ExternalProject)
set(WASM_BIN ${CMAKE_BINARY_DIR}/wasm)
ExternalProject_Add(wasm_modules
    SOURCE_DIR ${ROOT}/cmake/wasm
    BINARY_DIR ${WASM_BIN}
    CMAKE_ARGS
        -DCMAKE_TOOLCHAIN_FILE=${WASI_SDK}/share/cmake/wasi-sdk-p1.cmake
        -DWASI_SDK_PREFIX=${WASI_SDK}
        -DCMAKE_BUILD_TYPE=Release
        -DSPYROMP_ROOT=${ROOT}
    BUILD_ALWAYS ON
    INSTALL_COMMAND ""
    BUILD_BYPRODUCTS ${WASM_BIN}/spyro.wasm)

# wasm2c the module into spyro_w.c / spyro_w.h, plus its GOT.mem table. Overlay
# C reaches overlay data at its PS1 address through GOT.mem imports too.
file(GLOB overlay_syms CONFIGURE_DEPENDS
    ${ROOT}/config/overlays/*.symbols.txt
    ${ROOT}/config/overlays/*.undefined_syms.auto.txt
    ${ROOT}/config/overlays/undefined_syms_manual.txt)
set(overlay_sym_args)
foreach(f ${overlay_syms})
  list(APPEND overlay_sym_args --syms ${f})
endforeach()

set(out ${CMAKE_BINARY_DIR}/spyro_w)
add_custom_command(
    OUTPUT ${out}.c ${out}.h ${out}_got.c
    COMMAND ${WASM2C} ${WASM_BIN}/spyro.wasm -n spyro -o ${out}.c
    COMMAND ${SPYROTOOL} got-table ${out}.h --module spyro -o ${out}_got.c
            ${overlay_sym_args}
    WORKING_DIRECTORY ${ROOT}/tools
    DEPENDS wasm_modules ${WASM_BIN}/spyro.wasm ${spyrotool_sources}
    COMMENT "wasm2c spyro.wasm")

# The game's data bytes (main and overlay .rodata/.data) from the data asm,
# built into the binary (src/native/host/data_image.h).
file(GLOB data_asm CONFIGURE_DEPENDS
    ${ROOT}/asm/data/*.s ${ROOT}/asm/overlays/*/data/*.s)
file(GLOB overlay_text_asm CONFIGURE_DEPENDS
    ${ROOT}/asm/overlays/*/text.s ${ROOT}/config/overlays/*.undefined_funcs.auto.txt)
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/data_image.c
    COMMAND ${SPYROTOOL} data-image -o ${CMAKE_BINARY_DIR}/data_image.c
    WORKING_DIRECTORY ${ROOT}/tools
    DEPENDS ${data_asm} ${ROOT}/asm/text.s ${overlay_text_asm} ${overlay_syms}
            ${ROOT}/config/symbol_addrs.txt ${ROOT}/config/undefined_syms_auto.txt
            ${ROOT}/config/undefined_syms_manual.txt ${ROOT}/config/undefined_funcs_auto.txt
            ${ROOT}/config/overlays.json ${ROOT}/config/wad.json
            ${spyrotool_sources}
    COMMENT "data-image: main + overlay data from asm")

# A hash of the game and host code (mp_build_id): players on different builds
# are refused (src/native/host/mp_net.c).
file(GLOB host_sources CONFIGURE_DEPENDS
    ${ROOT}/src/native/host/*.c ${ROOT}/src/native/host/*.cpp
    ${ROOT}/src/native/host/*.h)
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/build_id.c
    COMMAND ${Python3_EXECUTABLE} ${ROOT}/tools/build_id.py
            -o ${CMAKE_BINARY_DIR}/build_id.c
            ${out}.c ${CMAKE_BINARY_DIR}/data_image.c ${host_sources}
    DEPENDS ${ROOT}/tools/build_id.py ${out}.c ${CMAKE_BINARY_DIR}/data_image.c
            ${host_sources}
    COMMENT "build id")

set(WASM2C_SOURCES ${WASM2C_RT}/wasm-rt-impl.c ${WASM2C_RT}/wasm-rt-mem-impl.c)

# --- 2. PsyZ platform layer, native ------------------------------------------
# The SDL3 GPU backend (D3D12 / Vulkan / Metal) and its software fallback,
# plus logging. Threads, audio and card files are single-threaded wasm-side
# stubs (src/native/wasm/psyz_bridge.c); audio output is src/native/host/audio.c.
add_library(psyz_platform STATIC
    ${PSYZ}/src/platform/sdl3_gpu.c
    ${PSYZ}/src/platform/sdl3_software.c
    ${PSYZ}/src/platform/sdl3_log.c)
target_compile_definitions(psyz_platform PUBLIC __psyz
    PRIVATE _FILE_OFFSET_BITS=64 "PSYZ_TITLE=\"SpyroMP\"")
# PRIVATE: PsyZ's include/ shadows system headers (setjmp.h) that the wasm2c
# runtime needs; only imports.c sees it (below).
target_include_directories(psyz_platform PRIVATE ${PSYZ}/include ${PSYZ}/src)
target_compile_options(psyz_platform PRIVATE ${NATIVE_OPT} ${NATIVE_NOWARN})
target_link_libraries(psyz_platform PUBLIC SDL3::SDL3-static)

# --- 3. Dear ImGui + ImPlot, for the diagnostics overlay ----------------------
add_library(imgui STATIC
    ${IMGUI}/imgui.cpp
    ${IMGUI}/imgui_draw.cpp
    ${IMGUI}/imgui_tables.cpp
    ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/backends/imgui_impl_sdl3.cpp
    ${IMGUI}/backends/imgui_impl_sdlgpu3.cpp
    ${IMPLOT}/implot.cpp
    ${IMPLOT}/implot_items.cpp)
target_include_directories(imgui PUBLIC ${IMGUI} ${IMGUI}/backends ${IMPLOT})
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_compile_options(imgui PRIVATE ${NATIVE_OPT} ${NATIVE_NOWARN})
target_link_libraries(imgui PUBLIC SDL3::SDL3-static)
set_target_properties(imgui PROPERTIES CXX_STANDARD 17)

# --- 4. executable ------------------------------------------------------------
add_executable(spyro
    ${ROOT}/src/native/host/main.c
    ${ROOT}/src/native/host/mp_net.c
    ${ROOT}/src/native/host/firewall.c
    ${ROOT}/src/native/host/crash.c
    ${ROOT}/src/native/host/voice.c
    ${ROOT}/src/native/host/config.c
    ${ROOT}/src/native/host/diag.cpp
    ${ROOT}/src/native/host/diag_stats.c
    ${ROOT}/src/native/host/imports.c
    ${ROOT}/src/native/host/keymap.c
    ${ROOT}/src/native/host/audio.c
    ${ROOT}/src/native/host/audio_format.c
    ${ROOT}/src/native/host/host_io.c
    ${ROOT}/src/native/host/script.c
    ${ROOT}/src/native/host/stick.c
    ${ROOT}/src/native/host/start_save.c
    ${ROOT}/src/native/host/virtual_clock.c
    ${ROOT}/src/native/host/psx_memory.c
    ${TOMLC17}/tomlc17.c
    ${CMAKE_BINARY_DIR}/spyro_w.c
    ${CMAKE_BINARY_DIR}/spyro_w_got.c
    ${CMAKE_BINARY_DIR}/data_image.c
    ${CMAKE_BINARY_DIR}/build_id.c
    ${WASM2C_SOURCES})
target_include_directories(spyro PRIVATE
    ${CMAKE_BINARY_DIR} ${WASM2C_RT} ${ROOT}/src/native/host ${TOMLC17})
target_compile_options(spyro PRIVATE ${NATIVE_OPT})
# A trap in the game's code is logged, then ends the program (crash.c).
target_compile_definitions(spyro PRIVATE WASM_RT_TRAP_HANDLER=native_trap)
set_source_files_properties(${CMAKE_BINARY_DIR}/spyro_w.c PROPERTIES
    COMPILE_OPTIONS "${NATIVE_NOWARN}")
set_source_files_properties(${ROOT}/src/native/host/imports.c PROPERTIES
    INCLUDE_DIRECTORIES ${PSYZ}/include)
target_link_libraries(spyro PRIVATE psyz_platform imgui)
if(WIN32)
  target_link_libraries(spyro PRIVATE ws2_32 shell32)
endif()
if(NOT MSVC)
  target_link_libraries(spyro PRIVATE m)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_options(spyro PRIVATE -static-libstdc++ -static-libgcc)
endif()
