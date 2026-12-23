# Optional sample UI adapters: Dear ImGui (developer tooling) and RmlUi (player-facing UI).
#
# WHY THIS LIVES IN contrib/ AND IS OFF BY DEFAULT: the engine core must not depend on any
# UI library (architecture.md §12). It exposes a library-agnostic seam instead —
# Renderer::addOverlayPass() for drawing and Window::input() for events. These adapters
# are reference implementations of that seam, so a game can copy or link them. Build with
#   cmake -DLATTICE_BUILD_UI_ADAPTERS=ON ...
# They fetch ImGui and RmlUi from GitHub (needs network) and RmlUi needs FreeType dev
# headers (apt: libfreetype-dev).

include(FetchContent)

# ── Dear ImGui (MIT) — plain sources, upstream ships no CMake project ─────────────────
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG        v1.91.5)
FetchContent_GetProperties(imgui)
if(NOT imgui_POPULATED)
  FetchContent_Populate(imgui)
endif()

add_library(lattice-imgui-adapter STATIC
  imgui/ImGuiAdapter.cpp
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp)
target_include_directories(lattice-imgui-adapter
  PUBLIC  imgui ${imgui_SOURCE_DIR}
  # bgfx ships precompiled ImGui shaders (all backends) next to its examples; reusing
  # them means the adapter needs no shaderc step.
  PRIVATE ${bgfx_cmake_SOURCE_DIR}/bgfx/examples/common/imgui)
target_link_libraries(lattice-imgui-adapter PUBLIC voxel-engine PRIVATE bgfx bx)

# ── RmlUi (MIT) ───────────────────────────────────────────────────────────────────────
set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
set(RMLUI_TESTS   OFF CACHE BOOL "" FORCE)
FetchContent_Declare(rmlui
  GIT_REPOSITORY https://github.com/mikke89/RmlUi.git
  GIT_TAG        6.0)
FetchContent_MakeAvailable(rmlui)

add_library(lattice-rmlui-adapter STATIC rmlui/RmlUiAdapter.cpp)
target_include_directories(lattice-rmlui-adapter
  PUBLIC  rmlui
  PRIVATE ${bgfx_cmake_SOURCE_DIR}/bgfx/examples/common/imgui)
target_link_libraries(lattice-rmlui-adapter PUBLIC voxel-engine RmlUi::RmlUi PRIVATE bgfx bx)
# A font to load in the sample; RmlUi's own sample asset (Lato, SIL OFL 1.1).
target_compile_definitions(lattice-rmlui-adapter PRIVATE
  LATTICE_RMLUI_SAMPLE_FONT="${rmlui_SOURCE_DIR}/Samples/assets/LatoLatin-Regular.ttf")

# ── Smoke demo (needs a display + GPU to run; builds anywhere) ────────────────────────
add_executable(ui-adapters-demo demo/main.cpp)
target_link_libraries(ui-adapters-demo PRIVATE lattice-imgui-adapter lattice-rmlui-adapter voxel-engine)

# ── Headless mapping tests ────────────────────────────────────────────────────────────
# Separate executable (not folded into voxel-engine-tests) so the engine's own test
# build never needs ImGui/RmlUi. Run with: ./build/contrib/ui-adapters/lattice-ui-adapter-tests
if(TARGET gtest_main)
  add_executable(lattice-ui-adapter-tests tests/MappingTest.cpp)
  target_link_libraries(lattice-ui-adapter-tests PRIVATE lattice-imgui-adapter lattice-rmlui-adapter gtest gtest_main)
endif()
