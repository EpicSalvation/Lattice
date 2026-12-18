cmake_minimum_required(VERSION 3.16)
project(voxel-game-engine)

# bgfx's bx library requires C++20 (designated initializers in its SIMD headers).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# Some pinned dependencies (yaml-cpp 0.8.0, glm 1.0.1) declare a
# cmake_minimum_required below 3.5. Modern CMake has removed compatibility with
# those policy versions and errors out. This raises the effective minimum for
# such subprojects so they configure under newer CMake.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

# bgfx.cmake — CMake wrapper for bgfx/bimg/bx maintained by bgfx's author.
# Provides the bgfx, bimg, bx CMake targets.
# Pinned to a specific release tag for reproducible builds.
set(BGFX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
# Building shaders from source needs bgfx's shaderc, which unconditionally links
# tint/Dawn (bgfx's WebGPU backend) — thousands of translation units that blow
# past CI runner limits. Shaders are therefore precompiled and committed
# (shaders/generated/); the toolchain is built only when explicitly regenerating
# them. See the "Shaders" section below and docs/ARCHITECTURE.md §9.
option(LATTICE_BUILD_UI_ADAPTERS "Build the optional ImGui/RmlUi sample adapters (contrib/ui-adapters)" OFF)
option(VOXEL_BUILD_SHADERS "Build shaderc and recompile shaders from source" OFF)
if(VOXEL_BUILD_SHADERS)
  set(BGFX_BUILD_TOOLS          ON  CACHE BOOL "" FORCE)
  set(BGFX_BUILD_TOOLS_SHADER   ON  CACHE BOOL "" FORCE)
  set(BGFX_BUILD_TOOLS_GEOMETRY OFF CACHE BOOL "" FORCE)
  set(BGFX_BUILD_TOOLS_TEXTURE  OFF CACHE BOOL "" FORCE)
else()
  set(BGFX_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(
  bgfx_cmake
  GIT_REPOSITORY https://github.com/bkaradzic/bgfx.cmake.git
  GIT_TAG        v1.143.9257-544
  GIT_SUBMODULES_RECURSE TRUE
)
FetchContent_MakeAvailable(bgfx_cmake)

# Raise bgfx's static buffer-handle caps above the stock 4096. These are
# compile-time constants inside bgfx (BGFX_CONFIG_MAX_*; the matching Caps::Limits
# fields are read-only and there is no bgfx::Init knob), so they must be defined on
# the bgfx target itself. The asteroid-belt miner (demos/17) decomposes solid
# bodies into a deep 1 m grid; at large approach radii its peak resident non-empty
# chunk count — each chunk costs one static vertex + one static index buffer —
# exceeds 4096, which would otherwise exhaust the pools and drop geometry.
target_compile_definitions(bgfx PRIVATE
  BGFX_CONFIG_MAX_VERTEX_BUFFERS=16384
  BGFX_CONFIG_MAX_INDEX_BUFFERS=16384)

# GLM — math library required by WorldCoord (dvec3 / vec3)
FetchContent_Declare(
  glm
  GIT_REPOSITORY https://github.com/g-truc/glm.git
  GIT_TAG        1.0.1
)
FetchContent_MakeAvailable(glm)

# yaml-cpp — YAML parser for LayerConfig
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  yaml-cpp
  GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
  GIT_TAG        0.8.0
)
FetchContent_MakeAvailable(yaml-cpp)

# GLFW — windowing and input. bgfx renders into the native window handle GLFW
# creates; GLFW itself creates no graphics context (the renderer sets
# GLFW_NO_API). On Linux this pulls X11 (and optionally Wayland) dev libraries.
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  glfw
  GIT_REPOSITORY https://github.com/glfw/glfw.git
  GIT_TAG        3.4
)
FetchContent_MakeAvailable(glfw)

# ENet — lightweight UDP networking library (MIT), transport backend for M11.
# ENet v1.3.17 ships no CMakeLists.txt, so we populate and build it manually.
FetchContent_Declare(
  enet
  GIT_REPOSITORY https://github.com/lsalzman/enet.git
  GIT_TAG        v1.3.17
)
FetchContent_GetProperties(enet)
if(NOT enet_POPULATED)
  FetchContent_Populate(enet)
  # Build the platform-correct set of C files.
  set(ENET_SOURCES
    ${enet_SOURCE_DIR}/callbacks.c
    ${enet_SOURCE_DIR}/compress.c
    ${enet_SOURCE_DIR}/host.c
    ${enet_SOURCE_DIR}/list.c
    ${enet_SOURCE_DIR}/packet.c
    ${enet_SOURCE_DIR}/peer.c
    ${enet_SOURCE_DIR}/protocol.c
  )
  if(WIN32)
    list(APPEND ENET_SOURCES ${enet_SOURCE_DIR}/win32.c)
  else()
    list(APPEND ENET_SOURCES ${enet_SOURCE_DIR}/unix.c)
  endif()
  add_library(enet STATIC ${ENET_SOURCES})
  target_include_directories(enet PUBLIC "${enet_SOURCE_DIR}/include")
  if(WIN32)
    target_link_libraries(enet PRIVATE ws2_32 winmm)
  else()
    # HAS_SOCKLEN_T suppresses ENet's `typedef int socklen_t` which conflicts
    # with the POSIX definition already provided by <sys/socket.h> on Linux/macOS.
    target_compile_definitions(enet PRIVATE HAS_SOCKLEN_T=1)
  endif()
  # Suppress warnings in fetched code.
  set_target_properties(enet PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
    "${enet_SOURCE_DIR}/include")
endif()

# miniaudio — single-header audio library (public-domain/MIT-0) for M12.
# Downloaded as a single file; no git clone needed for a header-only library.
# MiniaudioBackend.cpp is the ONLY file that includes it (MINIAUDIO_IMPLEMENTATION).
# No miniaudio type appears in any public header (include/) — same PRIVATE rule as
# bgfx and ENet (ARCHITECTURE §12/§16).
set(MINIAUDIO_VERSION "0.11.21")
set(MINIAUDIO_DIR "${CMAKE_BINARY_DIR}/_miniaudio")
set(MINIAUDIO_HEADER "${MINIAUDIO_DIR}/miniaudio.h")
if(NOT EXISTS "${MINIAUDIO_HEADER}")
  message(STATUS "Downloading miniaudio ${MINIAUDIO_VERSION}...")
  file(MAKE_DIRECTORY "${MINIAUDIO_DIR}")
  file(DOWNLOAD
    "https://raw.githubusercontent.com/mackron/miniaudio/${MINIAUDIO_VERSION}/miniaudio.h"
    "${MINIAUDIO_HEADER}"
    STATUS _ma_status
    TLS_VERIFY ON
  )
  list(GET _ma_status 0 _ma_code)
  if(NOT _ma_code EQUAL 0)
    list(GET _ma_status 1 _ma_msg)
    message(FATAL_ERROR "Failed to download miniaudio.h: ${_ma_msg}")
  endif()
  message(STATUS "miniaudio downloaded to ${MINIAUDIO_HEADER}")
endif()
# Expose miniaudio's directory as a PRIVATE include so only engine internals see it.

# GoogleTest
set(gtest_SOURCE_DIR "${CMAKE_SOURCE_DIR}/external/googletest")
if(EXISTS "${gtest_SOURCE_DIR}/CMakeLists.txt")
  message(STATUS "Using local GoogleTest from ${gtest_SOURCE_DIR}")
  add_subdirectory(${gtest_SOURCE_DIR} external/googletest_build)
else()
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        main
  )
  FetchContent_MakeAvailable(googletest)
endif()

# Build-commit stamp for the engine's build-info string (docs/architecture.md
# §19). Captured once here at configure time, rather than as a target-wide
# compile definition, so that only src/core/EngineId.cpp recompiles when HEAD
# moves — the rest of the engine's translation units stay untouched.
find_package(Git QUIET)
set(LATTICE_BUILD_COMMIT "unknown")
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
  execute_process(
    COMMAND ${GIT_EXECUTABLE} rev-parse --short=12 HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE LATTICE_BUILD_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _lattice_git_rc
  )
  if(NOT _lattice_git_rc EQUAL 0 OR LATTICE_BUILD_COMMIT STREQUAL "")
    set(LATTICE_BUILD_COMMIT "unknown")
  endif()
endif()

# ─── Engine library ──────────────────────────────────────────────────
# The engine is a library; games and demos are separate executables that
# link it (see demos/ below). Builds static by default; pass
# -DBUILD_SHARED_LIBS=ON to produce a shared library instead (the plugin
# ABI is unaffected either way — plugins receive a function-pointer table,
# see include/plugin_api.h).
file(GLOB_RECURSE ENGINE_SOURCES
    src/audio/*.cpp
    src/core/*.cpp
    src/io/*.cpp
    src/net/*.cpp
    src/platform/*.cpp
    src/plugins/*.cpp
    src/renderer/*.cpp
    src/simulation/*.cpp
    src/world/*.cpp
)

add_library(voxel-engine ${ENGINE_SOURCES})

set_source_files_properties(src/core/EngineId.cpp PROPERTIES
  COMPILE_DEFINITIONS "LATTICE_BUILD_COMMIT=\"${LATTICE_BUILD_COMMIT}\"")

# include/ is the public API and propagates to consumers; src/ holds engine
# internals and is private to the library's own compilation. The committed
# public surface is WorldCoord.h, plugin_api.h, the consumer front-end types
# (core/Engine.h, core/LayerConfig.h), and the renderer seam (renderer/Renderer.h
# + renderer/RendererFactory.h, with platform/NativeWindowHandles.h) — the
# concrete bgfx renderer stays under src/ behind createRenderer() (§12).
# In-tree demos/tests opt into src/ explicitly when they need engine internals.
target_include_directories(voxel-engine
  PUBLIC  include
  PRIVATE src
)

target_link_libraries(voxel-engine
  PUBLIC
    glm::glm              # glm types appear in public headers (WorldCoord)
    ${CMAKE_DL_LIBS}      # dlopen/dlsym/dlclose (libdl on Linux; empty elsewhere)
  PRIVATE
    bgfx                  # renderer internals only; not exposed in the public API
    bx
    bimg
    bimg_decode           # image decode (PNG/JPEG/…) for the M15 texture atlas
    glfw                  # windowing/input; native handles wrapped by src/platform
    yaml-cpp::yaml-cpp
    enet                  # M11 networking transport (ENet types must not appear in include/)
)

# miniaudio: header-only, so only the include path is needed (no static library).
# MiniaudioBackend.cpp is the sole consumer; PRIVATE keeps it out of include/.
target_include_directories(voxel-engine PRIVATE ${MINIAUDIO_DIR})

# Platform audio libraries required by miniaudio's device I/O layer (not needed
# for the null device / headless test path, but needed to link for real playback).
if(WIN32)
  target_link_libraries(voxel-engine PRIVATE ole32 user32)
  # winmm is already pulled in by ENet on Windows; no duplicate needed.
elseif(APPLE)
  target_link_libraries(voxel-engine PRIVATE
    "-framework CoreAudio"
    "-framework AudioToolbox"
    "-framework AudioUnit")
else()
  # Linux: try ALSA and/or PulseAudio; miniaudio picks whichever backend it finds.
  find_package(ALSA QUIET)
  if(ALSA_FOUND)
    target_link_libraries(voxel-engine PRIVATE ALSA::ALSA)
  endif()
  find_library(PULSE_LIB pulse)
  if(PULSE_LIB)
    target_link_libraries(voxel-engine PRIVATE ${PULSE_LIB})
  endif()
  target_link_libraries(voxel-engine PRIVATE m pthread)
endif()

# Warning flags applied to first-party targets only (not fetched dependencies).
function(voxel_set_warnings tgt)
  if(MSVC)
    target_compile_options(${tgt} PRIVATE /W4 /MP)
    target_compile_definitions(${tgt} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endfunction()

voxel_set_warnings(voxel-engine)

# ─── Shaders ─────────────────────────────────────────────────────────
# Shaders are authored in shaders/*.sc and precompiled to per-backend bytecode
# headers committed under shaders/generated/. Normal builds (and CI) consume the
# committed headers and need no shader toolchain. BgfxRenderer includes the
# per-backend headers and selects the right one at runtime via
# bgfx::createEmbeddedShader. <generated/<profile>/<name>.sc.bin.h> resolves here:
target_include_directories(voxel-engine PRIVATE ${CMAKE_SOURCE_DIR}/shaders)

# Opt-in regeneration. After editing a shader:
#   cmake -B build -DVOXEL_BUILD_SHADERS=ON
#   cmake --build build --target voxel-shaders   # then commit shaders/generated/
# All backends are produced from one host (shaderc cross-compiles), so the
# committed set covers every platform: SPIR-V/GLSL/ESSL plus DXBC (Direct3D11)
# and Metal. Direct3D12 (DXIL) and WebGPU (WGSL) are intentionally omitted —
# see docs/ARCHITECTURE.md §9.
if(VOXEL_BUILD_SHADERS)
  set(BGFX_SHADER_INCLUDE_PATH ${bgfx_cmake_SOURCE_DIR}/bgfx/src)
  set(VOXEL_SHADER_GEN ${CMAKE_SOURCE_DIR}/shaders/generated)
  # Synchronized rows: target platform | shaderc profile | output dir | array suffix
  set(_voxel_plats    linux  linux android windows osx)
  set(_voxel_profiles spirv  120   100_es  s_5_0   metal)
  set(_voxel_pdirs    spirv  glsl  essl    dxbc    metal)
  set(_voxel_exts     spv    glsl  essl    dxbc    mtl)
  list(LENGTH _voxel_profiles _voxel_n)
  math(EXPR _voxel_last "${_voxel_n} - 1")
  set(_voxel_shader_outputs)
  foreach(_stage "vertex|vs_voxel" "fragment|fs_voxel" "vertex|vs_instanced")
    string(REPLACE "|" ";" _stage_pair "${_stage}")
    list(GET _stage_pair 0 _stage_type)
    list(GET _stage_pair 1 _stage_name)
    foreach(_i RANGE ${_voxel_last})
      list(GET _voxel_plats    ${_i} _plat)
      list(GET _voxel_profiles ${_i} _prof)
      list(GET _voxel_pdirs    ${_i} _pdir)
      list(GET _voxel_exts     ${_i} _ext)
      set(_out ${VOXEL_SHADER_GEN}/${_pdir}/${_stage_name}.sc.bin.h)
      add_custom_command(
        OUTPUT  ${_out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${VOXEL_SHADER_GEN}/${_pdir}
        COMMAND bgfx::shaderc --type ${_stage_type} --platform ${_plat} -p ${_prof} -O 3
                --varyingdef ${CMAKE_SOURCE_DIR}/shaders/varying.def.sc
                -f ${CMAKE_SOURCE_DIR}/shaders/${_stage_name}.sc
                -o ${_out} --bin2c ${_stage_name}_${_ext}
                -i ${BGFX_SHADER_INCLUDE_PATH}
        MAIN_DEPENDENCY ${CMAKE_SOURCE_DIR}/shaders/${_stage_name}.sc
        DEPENDS ${CMAKE_SOURCE_DIR}/shaders/varying.def.sc
        VERBATIM
      )
      list(APPEND _voxel_shader_outputs ${_out})
    endforeach()
  endforeach()
  add_custom_target(voxel-shaders DEPENDS ${_voxel_shader_outputs})
endif()

# ─── Plugins ─────────────────────────────────────────────────────────
# Runtime-loadable plugins, each built as a MODULE shared library from
# plugins/<name>/plugin.cpp and loaded via PluginManager::loadPlugin at runtime.
# Plugins link ZERO engine symbols (see docs/architecture.md §12): they see only
# the public API in include/ — plus src/ for the in-tree Voxel definition a
# generator fills — and receive a function-pointer table (PluginContext). All
# plugin binaries land in one folder under the build tree. Adding a plugin is
# just dropping in plugins/<name>/plugin.cpp — no edits here are needed.
set(VOXEL_PLUGIN_OUTDIR ${CMAKE_BINARY_DIR}/plugins)
file(GLOB _voxel_plugin_dirs RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/plugins
     ${CMAKE_CURRENT_SOURCE_DIR}/plugins/*)
list(SORT _voxel_plugin_dirs)
set(VOXEL_PLUGIN_TARGETS)
foreach(_plug ${_voxel_plugin_dirs})
  set(_plug_dir  ${CMAKE_CURRENT_SOURCE_DIR}/plugins/${_plug})
  set(_plug_main ${_plug_dir}/plugin.cpp)
  if(IS_DIRECTORY ${_plug_dir} AND EXISTS ${_plug_main})
    add_library(${_plug} MODULE ${_plug_main})
    target_include_directories(${_plug} PRIVATE include src)
    target_link_libraries(${_plug} PRIVATE glm::glm)
    # PREFIX "" so the artifact is e.g. water.so (not libwater.so) on every OS.
    set_target_properties(${_plug} PROPERTIES
      PREFIX ""
      LIBRARY_OUTPUT_DIRECTORY ${VOXEL_PLUGIN_OUTDIR}
      RUNTIME_OUTPUT_DIRECTORY ${VOXEL_PLUGIN_OUTDIR})
    voxel_set_warnings(${_plug})
    list(APPEND VOXEL_PLUGIN_TARGETS ${_plug})
  endif()
endforeach()

# ─── Demos ───────────────────────────────────────────────────────────
# The demos form a progressive series of reference examples, each a standalone
# executable linking the engine library. Every immediate subdirectory of demos/
# that contains a main.cpp becomes its own build target named after the folder
# (e.g. demos/01-single-voxel/ → target 01-single-voxel). Adding a demo is just
# dropping in demos/<NN-name>/main.cpp — no edits here are needed. The numeric
# prefix keeps the series ordered and maps to the README milestones. As in-tree
# demos they are allowed to reach engine internals under src/.
file(GLOB _voxel_demo_dirs RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/demos
     ${CMAKE_CURRENT_SOURCE_DIR}/demos/*)
list(SORT _voxel_demo_dirs)
foreach(_demo ${_voxel_demo_dirs})
  set(_demo_dir  ${CMAKE_CURRENT_SOURCE_DIR}/demos/${_demo})
  set(_demo_main ${_demo_dir}/main.cpp)
  if(IS_DIRECTORY ${_demo_dir} AND EXISTS ${_demo_main})
    add_executable(${_demo} ${_demo_main})
    target_link_libraries(${_demo} PRIVATE voxel-engine bgfx bx glfw)
    target_include_directories(${_demo} PRIVATE src)
    voxel_set_warnings(${_demo})
    # The plugin-driven demo loads these from disk; build them first and inject
    # their per-config paths. Harmless no-ops for demos that don't use them.
    if(VOXEL_PLUGIN_TARGETS)
      add_dependencies(${_demo} ${VOXEL_PLUGIN_TARGETS})
    endif()
    if(TARGET base-terrain)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_BASE_PLUGIN_PATH="$<TARGET_FILE:base-terrain>")
    endif()
    if(TARGET water)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_WATER_PLUGIN_PATH="$<TARGET_FILE:water>")
    endif()
    if(TARGET overworld)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_OVERWORLD_PLUGIN_PATH="$<TARGET_FILE:overworld>")
    endif()
    if(TARGET trees)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_TREES_PLUGIN_PATH="$<TARGET_FILE:trees>")
    endif()
    if(TARGET layered-world)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_LAYERED_PLUGIN_PATH="$<TARGET_FILE:layered-world>")
    endif()
    if(TARGET arena)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_ARENA_PLUGIN_PATH="$<TARGET_FILE:arena>")
    endif()
    if(TARGET hazards)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_HAZARDS_PLUGIN_PATH="$<TARGET_FILE:hazards>")
    endif()
    if(TARGET material-showcase)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_SHOWCASE_PLUGIN_PATH="$<TARGET_FILE:material-showcase>")
    endif()
    if(TARGET recipe-world)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_RECIPE_PLUGIN_PATH="$<TARGET_FILE:recipe-world>")
    endif()
    if(TARGET drill-world)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_DRILL_PLUGIN_PATH="$<TARGET_FILE:drill-world>")
    endif()
    if(TARGET server-authority)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_AUTHORITY_PLUGIN_PATH="$<TARGET_FILE:server-authority>")
    endif()
    if(TARGET chat)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_CHAT_PLUGIN_PATH="$<TARGET_FILE:chat>")
    endif()
    if(TARGET material-audio)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_MATERIAL_AUDIO_PLUGIN_PATH="$<TARGET_FILE:material-audio>")
    endif()
    if(TARGET crumble)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_CRUMBLE_PLUGIN_PATH="$<TARGET_FILE:crumble>")
    endif()
    if(TARGET falling-debris)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_FALLING_DEBRIS_PLUGIN_PATH="$<TARGET_FILE:falling-debris>")
    endif()
    if(TARGET flow)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_FLOW_PLUGIN_PATH="$<TARGET_FILE:flow>")
    endif()
    if(TARGET field-sources)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_FIELD_SOURCES_PLUGIN_PATH="$<TARGET_FILE:field-sources>")
    endif()
    if(TARGET blockbench)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_BLOCKBENCH_PLUGIN_PATH="$<TARGET_FILE:blockbench>")
    endif()
    if(TARGET floating-playspace)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_FLOATING_PLAYSPACE_PLUGIN_PATH="$<TARGET_FILE:floating-playspace>")
    endif()
    if(TARGET asteroid-field)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_ASTEROID_FIELD_PLUGIN_PATH="$<TARGET_FILE:asteroid-field>")
      # The asteroid-belt-miner demo shares the body lattice with the plugin
      # (asteroid_field.h), so it needs the plugin's dir plus include/ (for the
      # header-only RNG that header pulls in). Harmless for other demos.
      target_include_directories(${_demo} PRIVATE
        include ${CMAKE_CURRENT_SOURCE_DIR}/plugins/asteroid-field)
    endif()
    if(TARGET kinematic-body)
      target_compile_definitions(${_demo} PRIVATE
        VOXEL_KINEMATIC_BODY_PLUGIN_PATH="$<TARGET_FILE:kinematic-body>")
      # The kinematic-body plugin shares its API header (kinematic_body.h) with
      # demos that use it, mirroring the asteroid-field pattern.
      target_include_directories(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/kinematic-body)
    endif()
    # The asteroid-belt-miner demo (M17 distance obscurance) compiles in the
    # atmospheric-mist supplier plugin so its mist::api() inline static resolves in
    # the demo's address space — the same compile-in wiring demo 18 uses for the
    # reference plugins. MIST_COMPILED_IN drops the plugin's generic
    # voxel_plugin_init; VOXEL_PLUGIN_NO_ABI_STAMP drops its (here-unused) ABI stamp.
    # (asteroid-field is still loaded from disk via VOXEL_ASTEROID_FIELD_PLUGIN_PATH,
    # so it keeps its stamp as a separate MODULE target.)
    if(_demo STREQUAL "17-asteroid-belt-miner")
      target_sources(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/atmospheric-mist/plugin.cpp)
      target_compile_definitions(${_demo} PRIVATE
        MIST_COMPILED_IN VOXEL_PLUGIN_NO_ABI_STAMP)
      target_include_directories(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/atmospheric-mist)
    endif()
    # The HUD-and-controls demo (M17 C2) field-tests all three reference plugins
    # together, so it COMPILES them into the binary (with each plugin's
    # *_COMPILED_IN guard) — their inline-static api() singletons must resolve in
    # one address space, the same wiring the plugins' own tests use. The defines
    # are target-wide; main.cpp ignores them, each plugin source checks only its
    # own. (material-showcase still loads from disk via VOXEL_SHOWCASE_PLUGIN_PATH.)
    if(_demo STREQUAL "18-hud-and-controls")
      target_sources(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/kinematic-body/plugin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/keyboard-mouse/plugin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/gamepad/plugin.cpp)
      # *_COMPILED_IN suppress each plugin's generic voxel_plugin_init wrapper;
      # VOXEL_PLUGIN_NO_ABI_STAMP drops their (here-unused) ABI stamps so the
      # single exported symbol isn't multiply defined in this binary.
      target_compile_definitions(${_demo} PRIVATE
        KINBODY_COMPILED_IN KBINPUT_COMPILED_IN GPINPUT_COMPILED_IN
        VOXEL_PLUGIN_NO_ABI_STAMP)
      target_include_directories(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/kinematic-body
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/keyboard-mouse
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/gamepad)
    endif()
    # The M18 mega-demo compiles in the same three reference plugins demo 18 uses
    # PLUS the new mob plugin, so every shared api() singleton (kinbody/kbinput/
    # gpinput/mob) resolves in this one binary's address space. The *_COMPILED_IN
    # guards drop each plugin's generic voxel_plugin_init wrapper; the target-wide
    # VOXEL_PLUGIN_NO_ABI_STAMP drops their ABI stamps so no symbol multiply-defines.
    # (overworld/trees/water still load from disk via their *_PLUGIN_PATH defines.)
    if(_demo STREQUAL "20-mega-demo")
      target_sources(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/kinematic-body/plugin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/keyboard-mouse/plugin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/gamepad/plugin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/mob/plugin.cpp)
      target_compile_definitions(${_demo} PRIVATE
        KINBODY_COMPILED_IN KBINPUT_COMPILED_IN GPINPUT_COMPILED_IN MOB_COMPILED_IN
        VOXEL_PLUGIN_NO_ABI_STAMP)
      target_include_directories(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/kinematic-body
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/keyboard-mouse
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/gamepad
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/mob)
    endif()
    # The Voxel World demo (demos/21) COMPILES IN its worldgen plugin (voxel-world)
    # rather than loading it from disk, so it can call the plugin's custom entry
    # points directly — voxelworld_biome_name() for the HUD and voxelworld_set_seed_ptr()
    # for the seed. VOXELWORLD_COMPILED_IN drops the plugin's generic voxel_plugin_init
    # wrapper; VOXEL_PLUGIN_NO_ABI_STAMP drops its (here-unused) ABI stamp. The water
    # plugin still loads from disk via VOXEL_WATER_PLUGIN_PATH. (voxel-world is ALSO
    # built as a disk MODULE for consistency with the other worldgen plugins.)
    # The Voxel World (demos/21) and No Man's Voxel (demos/22) demos COMPILE IN the
    # voxel-world worldgen plugin so they can call its custom entry points directly:
    # voxelworld_biome_name() for the HUD, voxelworld_set_seed_ptr() (demo 21), and
    # voxelworld_set_profile() (demo 22's per-world profile). The include dir lets the
    # demo see the plugin's shared headers (voxel_world_profile.h).
    if(_demo STREQUAL "21-voxel-world" OR _demo STREQUAL "22-no-mans-voxel")
      target_sources(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/voxel-world/plugin.cpp)
      target_compile_definitions(${_demo} PRIVATE
        VOXELWORLD_COMPILED_IN VOXEL_PLUGIN_NO_ABI_STAMP)
      target_include_directories(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/voxel-world)
    endif()
    # No Man's Voxel additionally uses the procedural-sky header (psky::blend / presets).
    if(_demo STREQUAL "22-no-mans-voxel")
      target_include_directories(${_demo} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/procedural-sky)
    endif()
    # Inject the assets directory path for demos that bundle asset files.
    set(_demo_assets ${_demo_dir}/assets)
    if(EXISTS ${_demo_assets})
      target_compile_definitions(${_demo} PRIVATE
        DEMO_ASSET_DIR="${_demo_assets}")
    endif()
    # Inject the repo root (which holds the top-level assets/ directory) so a demo
    # can fall back to it when launched from a directory that lacks assets/ — e.g.
    # 12-soundscape, whose material-audio plugin resolves sounds relative to cwd.
    target_compile_definitions(${_demo} PRIVATE
      VOXEL_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
  endif()
endforeach()

# ─── Benchmarks ──────────────────────────────────────────────────────
# Headless performance harness for the M17 profiling pass (docs/m17-performance-
# profiling.md). Links the engine library and drives decomposition, chunk
# management, and the CPU mesher with the Profiler enabled — no window, no GPU.
# Like the demos it links bgfx/bx/glfw (the engine pulls them in PRIVATE) and may
# reach engine internals under src/.
set(_bench_main ${CMAKE_CURRENT_SOURCE_DIR}/bench/profile_pass.cpp)
if(EXISTS ${_bench_main})
  add_executable(profile-pass ${_bench_main})
  target_link_libraries(profile-pass PRIVATE voxel-engine bgfx bx glfw)
  target_include_directories(profile-pass PRIVATE src)
  voxel_set_warnings(profile-pass)
endif()

# ─── Tests ───────────────────────────────────────────────────────────
enable_testing()

# Fixture plugins for the PluginManager disk-load tests — real MODULE shared
# libraries built from tests/fixtures/*.cpp. Excluded from the test executable's
# own sources below; their on-disk paths are injected as compile definitions.
set(VOXEL_TEST_PLUGINS)
foreach(_fx good badinit nosym badabi)
  set(_fx_src ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/${_fx}_plugin.cpp)
  if(EXISTS ${_fx_src})
    add_library(test-plugin-${_fx} MODULE ${_fx_src})
    target_include_directories(test-plugin-${_fx} PRIVATE include src)
    target_link_libraries(test-plugin-${_fx} PRIVATE glm::glm)
    set_target_properties(test-plugin-${_fx} PROPERTIES
      PREFIX ""
      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins
      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test-plugins)
    voxel_set_warnings(test-plugin-${_fx})
    list(APPEND VOXEL_TEST_PLUGINS test-plugin-${_fx})
  endif()
endforeach()

# Public-API tripwire: compiled against voxel-engine's PUBLIC include dirs only (no
# src/), so it fails to build if a promoted header regresses to private or leaks
# bgfx/GLFW/ENet. See tests/public_headers/check.cpp.
add_library(public-headers-check OBJECT tests/public_headers/check.cpp)
target_link_libraries(public-headers-check PRIVATE voxel-engine)
# voxel-engine links bgfx/glfw/enet PRIVATE, so none of their headers reach this target.

file(GLOB_RECURSE TEST_SOURCES tests/*.cpp)
list(FILTER TEST_SOURCES EXCLUDE REGEX "/fixtures/")
list(FILTER TEST_SOURCES EXCLUDE REGEX "/public_headers/")  # built by public-headers-check below
if(TEST_SOURCES)
  # KinematicBodyTest.cpp wires in the kinematic-body plugin directly (via
  # wireInPlugin), so its source is compiled into the test binary so the
  # kinbody::api() inline static resolves in one address space.
  set(_kb_plugin_src ${CMAKE_CURRENT_SOURCE_DIR}/plugins/kinematic-body/plugin.cpp)
  # The reference input plugins (M17 C1) are likewise compiled in so their
  # kbinput::api() / gpinput::api() inline statics resolve in one address space.
  set(_km_plugin_src ${CMAKE_CURRENT_SOURCE_DIR}/plugins/keyboard-mouse/plugin.cpp)
  set(_gp_plugin_src ${CMAKE_CURRENT_SOURCE_DIR}/plugins/gamepad/plugin.cpp)
  # ExampleHooksTest.cpp wires in the example-hooks plugin (M17) to verify it
  # registers every otherwise-unexampled hook; compiled in so example_hooks::
  # observed() resolves in one address space.
  set(_eh_plugin_src ${CMAKE_CURRENT_SOURCE_DIR}/plugins/example-hooks/plugin.cpp)
  # FogTest.cpp wires in the two distance-obscurance supplier plugins (M17) so
  # their mist::api() / rangefog::api() inline statics resolve in one address space.
  set(_mist_plugin_src ${CMAKE_CURRENT_SOURCE_DIR}/plugins/atmospheric-mist/plugin.cpp)
  set(_ra_plugin_src   ${CMAKE_CURRENT_SOURCE_DIR}/plugins/range-attenuation/plugin.cpp)
  # SkyTest.cpp wires in the procedural-sky supplier plugin (M17) so its psky::api()
  # inline static resolves in one address space.
  set(_sky_plugin_src  ${CMAKE_CURRENT_SOURCE_DIR}/plugins/procedural-sky/plugin.cpp)
  # MegaDemoDeterminismTest.cpp wires in the M18 overworld + trees worldgen plugins
  # to verify the seed → world determinism guarantee on the real generators.
  set(_ow_plugin_src    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/overworld/plugin.cpp)
  set(_tr_plugin_src    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/trees/plugin.cpp)
  # VoxelWorldDeterminismTest.cpp wires in the demos/21 six-biome worldgen plugin
  # to verify its seed -> world determinism and that all six biomes are reachable.
  set(_vw_plugin_src    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/voxel-world/plugin.cpp)
  add_executable(voxel-engine-tests ${TEST_SOURCES}
    ${_kb_plugin_src} ${_km_plugin_src} ${_gp_plugin_src} ${_eh_plugin_src}
    ${_mist_plugin_src} ${_ra_plugin_src} ${_sky_plugin_src}
    ${_ow_plugin_src} ${_tr_plugin_src} ${_vw_plugin_src})
  # The compiled-in plugins are wired in (wireInPlugin) and never ABI-checked, so
  # drop their stamps target-wide — several stamps of the one exported symbol would
  # collide at link. The disk-loaded fixture plugins (test-plugin-*) are separate
  # MODULE targets without this define, so they keep their stamps for the loader's
  # version-check tests.
  target_compile_definitions(voxel-engine-tests PRIVATE VOXEL_PLUGIN_NO_ABI_STAMP)
  # Suppress each plugin's generic voxel_plugin_init wrapper so they don't clash
  # with each other or with ExamplePlugin's voxel_plugin_init in the engine lib.
  set_source_files_properties(${_kb_plugin_src} PROPERTIES
    COMPILE_DEFINITIONS KINBODY_COMPILED_IN)
  set_source_files_properties(${_km_plugin_src} PROPERTIES
    COMPILE_DEFINITIONS KBINPUT_COMPILED_IN)
  set_source_files_properties(${_gp_plugin_src} PROPERTIES
    COMPILE_DEFINITIONS GPINPUT_COMPILED_IN)
  set_source_files_properties(${_eh_plugin_src} PROPERTIES
    COMPILE_DEFINITIONS EXAMPLE_HOOKS_COMPILED_IN)
  set_source_files_properties(${_mist_plugin_src} PROPERTIES
    COMPILE_DEFINITIONS MIST_COMPILED_IN)
  set_source_files_properties(${_ra_plugin_src} PROPERTIES
    COMPILE_DEFINITIONS RANGEFOG_COMPILED_IN)
  set_source_files_properties(${_sky_plugin_src} PROPERTIES
    COMPILE_DEFINITIONS PSKY_COMPILED_IN)
  # overworld/trees are ALSO built as disk MODULE plugins that the mega-demo loads
  # at runtime; scope their COMPILED_IN guard to THIS target (not the shared source
  # file) so it does not leak onto the MODULE and suppress its voxel_plugin_init
  # export. Each plugin source only checks its own macro, so a target-wide define is
  # safe here.
  target_compile_definitions(voxel-engine-tests PRIVATE
    OVERWORLD_COMPILED_IN TREES_COMPILED_IN VOXELWORLD_COMPILED_IN)
  target_link_libraries(voxel-engine-tests PRIVATE voxel-engine gtest gtest_main)
  # Building the tests also builds the public-API tripwire, so `ctest` flows catch regressions.
  add_dependencies(voxel-engine-tests public-headers-check)
  target_include_directories(voxel-engine-tests PRIVATE src)
  # AsteroidFieldTest.cpp checks the body lattice the asteroid-field plugin and
  # the demo share (plugins/asteroid-field/asteroid_field.h, header-only).
  # KinematicBodyTest.cpp uses the kinematic-body plugin's shared header.
  # InputPluginsTest.cpp uses the keyboard-mouse / gamepad shared headers.
  target_include_directories(voxel-engine-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/asteroid-field
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/kinematic-body
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/keyboard-mouse
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/gamepad
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/example-hooks
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/atmospheric-mist
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/range-attenuation
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/procedural-sky
    ${CMAKE_CURRENT_SOURCE_DIR}/plugins/voxel-world)
  voxel_set_warnings(voxel-engine-tests)
  if(VOXEL_TEST_PLUGINS)
    add_dependencies(voxel-engine-tests ${VOXEL_TEST_PLUGINS})
    target_compile_definitions(voxel-engine-tests PRIVATE
      VOXEL_FIXTURE_GOOD="$<TARGET_FILE:test-plugin-good>"
      VOXEL_FIXTURE_BADINIT="$<TARGET_FILE:test-plugin-badinit>"
      VOXEL_FIXTURE_NOSYM="$<TARGET_FILE:test-plugin-nosym>"
      VOXEL_FIXTURE_BADABI="$<TARGET_FILE:test-plugin-badabi>")
  endif()
  # The M9 recipe tests load the recipe-world plugin to exercise its real
  # cave/ore feature generators through the registered FeatureGeneratorFn.
  if(TARGET recipe-world)
    add_dependencies(voxel-engine-tests recipe-world)
    target_compile_definitions(voxel-engine-tests PRIVATE
      VOXEL_RECIPE_PLUGIN_PATH="$<TARGET_FILE:recipe-world>")
  endif()
  # The M16 resolve_noise test loads base-terrain / layered-world to confirm
  # their generators consume the built-in noise registry through resolve_noise.
  if(TARGET base-terrain)
    add_dependencies(voxel-engine-tests base-terrain)
    target_compile_definitions(voxel-engine-tests PRIVATE
      VOXEL_BASE_PLUGIN_PATH="$<TARGET_FILE:base-terrain>")
  endif()
  if(TARGET layered-world)
    add_dependencies(voxel-engine-tests layered-world)
    target_compile_definitions(voxel-engine-tests PRIVATE
      VOXEL_LAYERED_PLUGIN_PATH="$<TARGET_FILE:layered-world>")
  endif()
  # The M15 Blockbench import test loads the blockbench plugin to exercise its
  # real .bbmodel importer through the registered ImporterFn.
  if(TARGET blockbench)
    add_dependencies(voxel-engine-tests blockbench)
    target_compile_definitions(voxel-engine-tests PRIVATE
      VOXEL_BLOCKBENCH_PLUGIN_PATH="$<TARGET_FILE:blockbench>")
  endif()
  add_test(NAME AllTests COMMAND voxel-engine-tests)
endif()

# Optional sample UI adapters (ImGui + RmlUi). Off by default so the engine core and a
# plain build never fetch or link a UI library. See contrib/ui-adapters/CMakeLists.txt.
if(LATTICE_BUILD_UI_ADAPTERS)
  add_subdirectory(contrib/ui-adapters)
endif()
