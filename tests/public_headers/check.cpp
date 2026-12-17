// Compile-only tripwire for the committed public API (architecture.md §12).
//
// WHY THIS EXISTS: voxel-engine-tests puts src/ on its include path, so a test
// there cannot prove a header is genuinely public — it would compile even if the
// header still lived under src/. This TU is built by the `public-headers-check`
// OBJECT library, which links voxel-engine and therefore sees ONLY include/ (+ glm).
// It plays the role of an out-of-tree game: if any header below is moved back to
// src/, or starts including a private header or a bgfx/GLFW/ENet type, the build fails.
//
// The file is excluded from the gtest executable's source glob (see CMakeLists.txt).

#include "world/World.h"
#include "world/Layer.h"
#include "world/Chunk.h"
#include "world/DecompositionManager.h"
#include "core/PluginManager.h"
#include "io/ChunkPersistence.h"
#include "platform/Window.h"
#include "renderer/Renderer.h"

// Touch one type from each header so the includes cannot be optimised into nothing
// by a "unused include" cleanup, and so incomplete-type regressions are caught.
static_assert(sizeof(World*) > 0, "World must be declared");
static_assert(sizeof(Layer*) > 0, "Layer must be declared");
static_assert(sizeof(Chunk*) > 0, "Chunk must be declared");
static_assert(sizeof(PluginManager*) > 0, "PluginManager must be declared");
static_assert(sizeof(DecompositionManager*) > 0, "DecompositionManager must be declared");
static_assert(sizeof(persistence::WorldSave*) > 0, "WorldSave must be declared");
static_assert(sizeof(platform::Window*) > 0, "platform::Window must be declared");
